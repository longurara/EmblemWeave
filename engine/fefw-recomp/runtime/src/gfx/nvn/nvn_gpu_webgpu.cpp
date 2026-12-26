// SPDX-License-Identifier: GPL-3.0-or-later
// WebGPU back end of the NVN boundary for the paged wasm64 runtime (C2).
//
// Replays recorded command lists (nvn_cmd.h) directly on Dawn's Emscripten C API (webgpu.h) inside
// the Emscripten main pthread worker. The first slice tracks render targets and colour clears,
// presents the game's window texture to the transferred OffscreenCanvas through a WebGPU render
// pass. Draws, pipelines, shader cache and texture uploads are layered on next.
//
// Device acquisition: web/c2/wg_pre.js pre-requests adapter/device in the tagged main pthread
// worker before wasm main() starts and wg_post.js exposes Module.__nxWgImportDevice/Adapter. This
// file calls those helpers synchronously (emdawnwebgpu's emscripten_webgpu_get_device() passes a
// Number 0 to wasm64 exports expecting BigInt in importJsDevice(), so the JS bridge imports the
// objects itself with 0n).
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <emscripten.h>
#include <webgpu/webgpu.h>

#include "nxrt/guest_memory.h"
#include "nxrt/log.h"
#include "nvn_cmd.h"
#include "nvn_core.h"
#include "nvn_format.h"
#include "nvn_gpu.h"

namespace nxrt::nvn::be {
struct TexGpu;  // forward declared in nvn_core.h (WebGPU side not allocated yet for non-display textures)
}

namespace nxrt::nvn::be {

// Host objects own GPU wrappers; this slice keeps the WebGPU resources in the backend maps until
// texture creation/upload lands, so these wrappers are just bookkeeping for now.
struct TexGpu {
    WGPUTexture tex = nullptr;
    WGPUTextureView view = nullptr;
    uint32_t width = 0, height = 0;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
};

Texture::~Texture() {
    lifetime_texture_freed(this);
    if (gpu) gpu::destroy_texture_gpu(gpu);
    gpu = nullptr;
}

MemoryPool::~MemoryPool() {
    lifetime_pool_freed(this);
    if (gpu) gpu::destroy_pool_gpu(gpu);
    gpu = nullptr;
}

}  // namespace nxrt::nvn::be

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.webgpu";

EM_JS(WGPUDevice, nx_wgpu_import_device, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportDevice) ? Module.__nxWgImportDevice() : 0n;
});

EM_JS(WGPUAdapter, nx_wgpu_import_adapter, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportAdapter) ? Module.__nxWgImportAdapter() : 0n;
});

EM_JS(int, nx_wgpu_preferred_format, (), {
    var s = (typeof Module !== 'undefined' && Module.__nxWgCanvasFormat) || 'bgra8unorm';
    // WGPUTextureFormat_RGBA8Unorm = 0x16, WGPUTextureFormat_BGRA8Unorm = 0x1b
    return s === 'rgba8unorm' ? 22 : 27;
});

EM_JS(int, nx_wgpu_worker_device_available, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportDevice) ? 1 : 0;
});

EM_JS(void, nx_wgpu_presenter_frame, (int w, int h, float r, float g, float b, float a), {
    if (typeof BroadcastChannel === 'undefined') return;
    if (!self.__nxNvnBc) self.__nxNvnBc = new BroadcastChannel('nxrt-nvn-webgpu');
    self.__nxNvnBc.postMessage({ type: 'frame', w: w, h: h, r: r, g: g, b: b, a: a });
});

WGPUStringView sv(const char* s) {
    WGPUStringView v{};
    v.data = s;
    v.length = s ? std::strlen(s) : 0;
    return v;
}

struct ClearState {
    bool has = false;
    float color[4] = {0, 0, 0, 1};
    uint32_t mask = 0;
    int kind = 0;   // 0 float, 1 int, 2 uint
    bool from_texture_op = false;
    uint64_t serial = 0;
};

struct TexGpuNode {
    WGPUTexture tex = nullptr;
    WGPUTextureView render_view = nullptr;
    WGPUTextureView sample_view = nullptr;
    WGPUBindGroup bind_group = nullptr;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    uint32_t width = 0, height = 0;
    bool initialized = false;
    Ref<Texture> keep;   // keeps the host texture alive while the GPU image is mapped
};

struct PendingClear {
    Ref<Texture> tex;
    float color[4] = {0, 0, 0, 1};
};

// Present blit: one WGSL fullscreen triangle sampling a game texture onto the canvas swapchain.
constexpr const char* kBlitWgsl = R"WGSL(
struct VsOut {
  @builtin(position) pos: vec4f,
  @location(0) uv: vec2f,
};
@vertex fn vs(@builtin(vertex_index) vi: u32) -> VsOut {
  var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
  var o: VsOut;
  o.pos = vec4f(p[vi], 0.0, 1.0);
  o.uv = vec2f((p[vi].x + 1.0) * 0.5, 1.0 - (p[vi].y + 1.0) * 0.5);
  return o;
}
@group(0) @binding(0) var src_tex: texture_2d<f32>;
@group(0) @binding(1) var src_sampler: sampler;
@fragment fn fs(in: VsOut) -> @location(0) vec4f {
  return textureSample(src_tex, src_sampler, in.uv);
}
)WGSL";

struct BlitState {
    WGPUShaderModule shader = nullptr;
    WGPURenderPipeline pipeline = nullptr;
    WGPUBindGroupLayout layout = nullptr;
    WGPUSampler sampler = nullptr;
    WGPUTextureFormat target_format = WGPUTextureFormat_Undefined;
    bool attempted = false;
    bool failed = false;
};

struct GpuState {
    std::mutex mu;                 // protects backend state for the GPU worker
    WGPUInstance instance = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;
    WGPUSurface surface = nullptr;
    WGPUTextureFormat surface_format = WGPUTextureFormat_BGRA8Unorm;
    int surface_w = 0, surface_h = 0;
    bool init_attempted = false;
    bool ready = false;
    bool failed = false;
    bool presenter_mode = false;
    BlitState blit;
    std::unordered_map<Texture*, TexGpuNode> textures;
    std::vector<PendingClear> pending_clears;

    // Replay state (persists across command lists like the console's GPU state).
    Ref<Texture> color_target[8];
    Ref<Texture> depth_target;
    uint32_t color_targets = 0;
    bool window_modes_set = false;
    int window_origin = 0, depth_mode = 0;

    std::unordered_map<Texture*, ClearState> clear_by_texture;
    std::atomic<uint64_t> serial{0};
    std::atomic<uint64_t> submits{0};
    std::atomic<uint64_t> presents{0};
    std::atomic<uint64_t> clears{0};
    std::atomic<uint64_t> ops{0};
};

GpuState& S() {
    static GpuState* s = new GpuState();   // intentionally leaked: lives for the process/wasm
    return *s;
}

bool ensure_device_locked() {
    GpuState& g = S();
    if (g.ready) return true;
    if (g.init_attempted) return false;
    g.init_attempted = true;
    if (!nx_wgpu_worker_device_available()) {
        // The page presenter owns the WebGPU device/canvas: the blocking wasm main worker sends
        // present frames over BroadcastChannel (presenter.js renders them on the page event loop).
        g.presenter_mode = true;
        NXLOG_I(kTag, "WebGPU page presenter mode (wasm main worker has no local device; frames go to BroadcastChannel)");
        return false;
    }
    g.device = nx_wgpu_import_device();
    if (!g.device) {
        g.failed = true;
        NXLOG_W(kTag, "no preinitialized WebGPU device (run with web/c2/wg_pre.js + wg_post.js and the transferred canvas); rendering falls back to clears only");
        return false;
    }
    g.adapter = nx_wgpu_import_adapter();
    g.queue = wgpuDeviceGetQueue(g.device);
    g.instance = wgpuCreateInstance(nullptr);
    if (!g.instance) {
        g.failed = true;
        NXLOG_W(kTag, "wgpuCreateInstance failed");
        return false;
    }
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector sel = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    sel.selector = sv("#canvas");
    sd.nextInChain = &sel.chain;
    g.surface = wgpuInstanceCreateSurface(g.instance, &sd);
    if (!g.surface) {
        g.failed = true;
        NXLOG_W(kTag, "wgpuInstanceCreateSurface(#canvas) failed; rendering falls back to clears only");
        return false;
    }
    g.surface_format = static_cast<WGPUTextureFormat>(nx_wgpu_preferred_format());
    g.ready = true;
    NXLOG_I(kTag, "WebGPU back end ready: device=%p adapter=%p surface=%p format=%d", static_cast<void*>(g.device),
            static_cast<void*>(g.adapter), static_cast<void*>(g.surface), static_cast<int>(g.surface_format));
    return true;
}

WGPUTextureFormat wgpu_format_of(int nvn_format) {
    switch (nvn_format) {
    case NVN_FORMAT_RGBA8: return WGPUTextureFormat_RGBA8Unorm;
    case NVN_FORMAT_RGBA8_SRGB: return WGPUTextureFormat_RGBA8UnormSrgb;
    case NVN_FORMAT_RGB10A2: return WGPUTextureFormat_RGB10A2Unorm;
    case NVN_FORMAT_R11G11B10F: return WGPUTextureFormat_RGBA16Float;   // WebGPU core has no R11G11B10UFloat; clear/blit stand-in
    case NVN_FORMAT_RGBA16F: return WGPUTextureFormat_RGBA16Float;
    case NVN_FORMAT_RGBA32F: return WGPUTextureFormat_RGBA32Float;
    case NVN_FORMAT_R8: return WGPUTextureFormat_R8Unorm;
    case NVN_FORMAT_RG8: return WGPUTextureFormat_RG8Unorm;
    default: return WGPUTextureFormat_Undefined;
    }
}

void destroy_gpu_texture_node(GpuState& g, TexGpuNode& n) {
    if (n.bind_group) { wgpuBindGroupRelease(n.bind_group); n.bind_group = nullptr; }
    if (n.sample_view) { wgpuTextureViewRelease(n.sample_view); n.sample_view = nullptr; }
    if (n.render_view) { wgpuTextureViewRelease(n.render_view); n.render_view = nullptr; }
    if (n.tex) { wgpuTextureRelease(n.tex); n.tex = nullptr; }
    (void)g;
}

TexGpuNode* ensure_gpu_texture_locked(GpuState& g, Texture* t) {
    if (!t || !g.ready) return nullptr;
    const uint32_t w = static_cast<uint32_t>(t->b.width > 0 ? t->b.width : 0);
    const uint32_t h = static_cast<uint32_t>(t->b.height > 0 ? t->b.height : 0);
    const WGPUTextureFormat fmt = wgpu_format_of(t->b.format);
    if (fmt == WGPUTextureFormat_Undefined || w == 0 || h == 0) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
            NXLOG_W(kTag, "no WebGPU texture for NVN format %d (%ux%u, id %u): unsupported by this slice", t->b.format, w, h, t->id);
        return nullptr;
    }
    auto it = g.textures.find(t);
    if (it != g.textures.end() && it->second.tex && it->second.width == w && it->second.height == h && it->second.format == fmt)
        return &it->second;
    TexGpuNode fresh;
    fresh.width = w;
    fresh.height = h;
    fresh.format = fmt;
    fresh.keep = Ref<Texture>::share(t);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("nxrt nvn texture");
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
    td.dimension = WGPUTextureDimension_2D;
    td.size.width = w;
    td.size.height = h;
    td.size.depthOrArrayLayers = 1;
    td.format = fmt;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    fresh.tex = wgpuDeviceCreateTexture(g.device, &td);
    if (!fresh.tex) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
            NXLOG_W(kTag, "wgpuDeviceCreateTexture failed for texture id %u %ux%u format %d", t->id, w, h, static_cast<int>(fmt));
        return nullptr;
    }
    WGPUTextureViewDescriptor rv = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    rv.format = fmt;
    rv.dimension = WGPUTextureViewDimension_2D;
    rv.mipLevelCount = 1;
    rv.arrayLayerCount = 1;
    rv.aspect = WGPUTextureAspect_All;
    rv.usage = WGPUTextureUsage_RenderAttachment;
    fresh.render_view = wgpuTextureCreateView(fresh.tex, &rv);
    WGPUTextureViewDescriptor svd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    svd.format = fmt;
    svd.dimension = WGPUTextureViewDimension_2D;
    svd.mipLevelCount = 1;
    svd.arrayLayerCount = 1;
    svd.aspect = WGPUTextureAspect_All;
    svd.usage = WGPUTextureUsage_TextureBinding;
    fresh.sample_view = wgpuTextureCreateView(fresh.tex, &svd);
    if (!fresh.render_view || !fresh.sample_view) {
        NXLOG_W(kTag, "wgpuTextureCreateView failed for texture id %u", t->id);
        destroy_gpu_texture_node(g, fresh);
        return nullptr;
    }
    if (it != g.textures.end()) {
        destroy_gpu_texture_node(g, it->second);
        it->second = std::move(fresh);
        return &it->second;
    }
    auto [ins, ok] = g.textures.emplace(t, std::move(fresh));
    static std::atomic<uint32_t> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
        NXLOG_I(kTag, "created WebGPU texture for NVN texture id %u: %ux%u format %d", t->id, w, h, static_cast<int>(fmt));
    return ok ? &ins->second : nullptr;
}

void clear_gpu_texture_locked(GpuState& g, TexGpuNode& n, const float rgba[4]) {
    WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g.device, &ced);
    if (!enc) return;
    WGPURenderPassColorAttachment att = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    att.view = n.render_view;
    att.loadOp = WGPULoadOp_Clear;
    att.storeOp = WGPUStoreOp_Store;
    att.clearValue.r = rgba[0];
    att.clearValue.g = rgba[1];
    att.clearValue.b = rgba[2];
    att.clearValue.a = rgba[3];
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &att;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    if (pass) {
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }
    WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
    if (cmd) {
        wgpuQueueSubmit(g.queue, 1, &cmd);
        wgpuCommandBufferRelease(cmd);
    }
    wgpuCommandEncoderRelease(enc);
    n.initialized = true;
}

bool init_blit_locked(GpuState& g) {
    if (g.blit.attempted) return g.blit.pipeline != nullptr;
    g.blit.attempted = true;
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = sv(kBlitWgsl);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
    smd.nextInChain = &wgsl.chain;
    smd.label = sv("nxrt blit shader");
    WGPUShaderModule mod = wgpuDeviceCreateShaderModule(g.device, &smd);
    if (!mod) {
        NXLOG_W(kTag, "blit shader creation failed; presenting the clear colour only");
        return false;
    }
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = g.surface_format;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = mod;
    frag.entryPoint = sv("fs");
    frag.targetCount = 1;
    frag.targets = &target;
    WGPURenderPipelineDescriptor rpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    rpd.label = sv("nxrt blit pipeline");
    rpd.vertex.module = mod;
    rpd.vertex.entryPoint = sv("vs");
    rpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    rpd.primitive.frontFace = WGPUFrontFace_CCW;
    rpd.primitive.cullMode = WGPUCullMode_None;
    rpd.multisample.count = 1;
    rpd.multisample.mask = 0xFFFFFFFFu;
    rpd.fragment = &frag;
    WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(g.device, &rpd);
    if (!pipe) {
        NXLOG_W(kTag, "blit render pipeline creation failed; presenting the clear colour only");
        wgpuShaderModuleRelease(mod);
        return false;
    }
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.label = sv("nxrt blit sampler");
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    sd.addressModeW = WGPUAddressMode_ClampToEdge;
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    sd.mipmapFilter = WGPUMipmapFilterMode_Linear;
    sd.lodMinClamp = 0.0f;
    sd.lodMaxClamp = 32.0f;
    WGPUSampler sampler = wgpuDeviceCreateSampler(g.device, &sd);
    if (!sampler) {
        NXLOG_W(kTag, "blit sampler creation failed; presenting the clear colour only");
        wgpuRenderPipelineRelease(pipe);
        wgpuShaderModuleRelease(mod);
        return false;
    }
    g.blit.shader = mod;
    g.blit.pipeline = pipe;
    g.blit.layout = wgpuRenderPipelineGetBindGroupLayout(pipe, 0);
    g.blit.sampler = sampler;
    g.blit.target_format = g.surface_format;
    NXLOG_I(kTag, "blit render pipeline ready (WGSL, target format %d, layout=%p)", static_cast<int>(g.surface_format),
            static_cast<void*>(g.blit.layout));
    return true;
}

WGPUBindGroup ensure_bind_group_locked(GpuState& g, TexGpuNode& n) {
    if (n.bind_group) return n.bind_group;
    if (!g.blit.layout || !g.blit.sampler || !n.sample_view) return nullptr;
    WGPUBindGroupEntry entries[2] = {WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT};
    entries[0].binding = 0;
    entries[0].textureView = n.sample_view;
    entries[1].binding = 1;
    entries[1].sampler = g.blit.sampler;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.label = sv("nxrt blit bind group");
    bgd.layout = g.blit.layout;
    bgd.entryCount = 2;
    bgd.entries = entries;
    n.bind_group = wgpuDeviceCreateBindGroup(g.device, &bgd);
    return n.bind_group;
}

void clear_state_to_rgba(const P_ClearColor& p, ClearState& out) {
    out.has = true;
    out.mask = p.mask;
    out.kind = static_cast<int>(p.kind);
    out.from_texture_op = false;
    if (p.kind == 0) {
        std::memcpy(out.color, p.value, sizeof out.color);
    } else if (p.kind == 1) {
        for (int i = 0; i < 4; ++i) {
            int32_t iv = 0;
            std::memcpy(&iv, &p.value[i], sizeof iv);
            out.color[i] = static_cast<float>(iv);
        }
    } else {
        for (int i = 0; i < 4; ++i) out.color[i] = static_cast<float>(p.value[i]);
    }
}

void clear_state_from_texture(const P_ClearTexture& p, ClearState& out) {
    out.has = true;
    out.mask = p.mask;
    out.kind = static_cast<int>(p.kind);
    out.from_texture_op = true;
    if (p.kind == 0) {
        std::memcpy(out.color, p.value, sizeof out.color);
    } else if (p.kind == 1) {
        for (int i = 0; i < 4; ++i) {
            int32_t iv = 0;
            std::memcpy(&iv, &p.value[i], sizeof iv);
            out.color[i] = static_cast<float>(iv);
        }
    } else {
        for (int i = 0; i < 4; ++i) out.color[i] = static_cast<float>(p.value[i]);
    }
}

void note_clear(GpuState& g, Texture* t, ClearState cs, const char* why) {
    if (!t) return;
    g.clears.fetch_add(1, std::memory_order_relaxed);
    cs.serial = g.serial.load(std::memory_order_relaxed);
    auto it = g.clear_by_texture.find(t);
    if (it == g.clear_by_texture.end()) {
        // Keep the texture alive while its clear record is tracked; the map is diagnostic/state for this slice.
        g.clear_by_texture.emplace(t, cs);
        it = g.clear_by_texture.find(t);
    } else {
        it->second = cs;
    }
    static std::atomic<uint32_t> logged{0};
    const uint32_t n = logged.fetch_add(1, std::memory_order_relaxed);
    if (n < 24) {
        const char* fn = t->fmt && t->fmt->name ? t->fmt->name : "?";
        NXLOG_I(kTag, "%s: clear %s (id %u, %dx%d, fmt %s[%d], flags 0x%x%s) -> rgba(%.4f, %.4f, %.4f, %.4f) mask 0x%x kind %d",
                why, t->is_display ? "display texture" : "texture", t->id, t->b.width, t->b.height, fn, t->b.format,
                static_cast<unsigned>(t->b.flags), (t->b.flags & NVN_TEXTURE_FLAGS_DISPLAY) ? " DISPLAY" : "",
                cs.color[0], cs.color[1], cs.color[2], cs.color[3], cs.mask, cs.kind);
    }
}

void walk_list(GpuState& g, const CmdList& list, int depth);

void walk_blob_handles(GpuState& g, const uint8_t* blob, uint32_t count, int depth) {
    if (!blob) return;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t h = 0;
        std::memcpy(&h, blob + i * 8, sizeof h);
        Ref<CmdList> sub = handle_lookup(h);
        if (sub) walk_list(g, *sub, depth + 1);
    }
}

void walk_list(GpuState& g, const CmdList& list, int depth) {
    if (depth > 8) return;
    for (RecordReader r(list); r.next();) {
        const Op op = r.op();
        g.ops.fetch_add(1, std::memory_order_relaxed);
        switch (op) {
        case Op::SetRenderTargets: {
            const auto& p = r.payload<P_RenderTargets>();
            g.color_targets = p.count < 8 ? p.count : 8;
            for (uint32_t i = 0; i < 8; ++i) {
                if (i < g.color_targets) {
                    g.color_target[i] = Ref<Texture>::share(p.color[i].tex);
                } else {
                    g.color_target[i] = Ref<Texture>();
                }
            }
            g.depth_target = Ref<Texture>::share(p.depth.tex);
            static std::atomic<uint32_t> logged{0};
            if (logged.fetch_add(1, std::memory_order_relaxed) < 8) {
                NXLOG_I(kTag, "SetRenderTargets count=%u first=%s depth=%s", p.count,
                        p.count && p.color[0].tex ? "texture" : "null", p.depth.tex ? "texture" : "null");
            }
            break;
        }
        case Op::ClearColor: {
            const auto& p = r.payload<P_ClearColor>();
            if (p.mask == 0) break;
            Texture* t = (p.target < g.color_targets) ? g.color_target[p.target].get() : nullptr;
            if (!t) break;
            ClearState cs;
            clear_state_to_rgba(p, cs);
            note_clear(g, t, cs, "ClearColor");
            if (t->is_display && p.kind == 0) {
                PendingClear pc;
                pc.tex = Ref<Texture>::share(t);
                std::memcpy(pc.color, cs.color, sizeof pc.color);
                g.pending_clears.push_back(std::move(pc));
            }
            break;
        }
        case Op::ClearDepthStencil: {
            // Depth/stencil clears are tracked once depth image formats are wired; keep the clear count.
            g.clears.fetch_add(1, std::memory_order_relaxed);
            break;
        }
        case Op::ClearTexture: {
            const auto& p = r.payload<P_ClearTexture>();
            if (p.mask == 0) break;
            ClearState cs;
            clear_state_from_texture(p, cs);
            note_clear(g, p.tex, cs, "ClearTexture");
            if (p.tex && p.tex->is_display && p.kind == 0) {
                PendingClear pc;
                pc.tex = Ref<Texture>::share(p.tex);
                std::memcpy(pc.color, cs.color, sizeof pc.color);
                g.pending_clears.push_back(std::move(pc));
            }
            break;
        }
        case Op::CallCommands: {
            const auto& p = r.payload<P_CallCommands>();
            walk_blob_handles(g, r.blob<P_CallCommands>(), p.count, depth);
            break;
        }
        default:
            break;
        }
    }
}

void configure_surface(GpuState& g, int w, int h) {
    if (w <= 0 || h <= 0) { w = 1920; h = 1080; }
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = g.device;
    cfg.format = g.surface_format;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    cfg.width = static_cast<uint32_t>(w);
    cfg.height = static_cast<uint32_t>(h);
    cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
    cfg.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(g.surface, &cfg);
    g.surface_w = w;
    g.surface_h = h;
    NXLOG_I(kTag, "surface configured %dx%d format=%d", w, h, static_cast<int>(g.surface_format));
}

void present_surface(GpuState& g, const float rgba[4], TexGpuNode* src) {
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(g.surface, &st);
    if ((st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
         st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) || !st.texture) {
        static std::atomic<uint32_t> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
            NXLOG_W(kTag, "present: getCurrentTexture status=%d (%dx%d)", static_cast<int>(st.status), g.surface_w, g.surface_h);
        if (st.texture) wgpuTextureRelease(st.texture);
        return;
    }
    WGPUTextureViewDescriptor tv = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    WGPUTextureView view = wgpuTextureCreateView(st.texture, &tv);
    WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g.device, &ced);
    WGPURenderPassColorAttachment att = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    att.view = view;
    att.loadOp = WGPULoadOp_Clear;
    att.storeOp = WGPUStoreOp_Store;
    att.clearValue.r = rgba[0];
    att.clearValue.g = rgba[1];
    att.clearValue.b = rgba[2];
    att.clearValue.a = rgba[3];
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &att;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    bool blitted = false;
    if (pass && src && init_blit_locked(g)) {
        WGPUBindGroup bg = ensure_bind_group_locked(g, *src);
        if (bg) {
            wgpuRenderPassEncoderSetPipeline(pass, g.blit.pipeline);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, bg, 0, nullptr);
            wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
            blitted = true;
        }
    }
    if (pass) {
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }
    WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
    wgpuQueueSubmit(g.queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(st.texture);
    static std::atomic<uint32_t> blit_logs{0};
    if (blitted && blit_logs.fetch_add(1, std::memory_order_relaxed) < 4)
        NXLOG_I(kTag, "present blit: fullscreen WGSL pass sampling source texture (%dx%d fmt %d) -> surface (%dx%d fmt %d)",
                src->width, src->height, static_cast<int>(src->format), g.surface_w, g.surface_h, static_cast<int>(g.surface_format));
}

}  // namespace

// ---- boundary implementation -------------------------------------------------------------------------------------------
bool active() { return true; }
bool debug_labels() { return false; }

uint64_t submit(const std::vector<Ref<CmdList>>& lists) {
    GpuState& g = S();
    std::lock_guard<std::mutex> lk(g.mu);
    const uint64_t serial = g.serial.fetch_add(1) + 1;
    g.submits.fetch_add(1, std::memory_order_relaxed);
    ensure_device_locked();
    g.pending_clears.clear();
    for (const Ref<CmdList>& l : lists) {
        if (l) walk_list(g, *l, 0);
    }
    if (g.ready && !g.pending_clears.empty()) {
        for (const PendingClear& pc : g.pending_clears) {
            if (!pc.tex) continue;
            TexGpuNode* n = ensure_gpu_texture_locked(g, pc.tex.get());
            if (n) {
                clear_gpu_texture_locked(g, *n, pc.color);
                static std::atomic<uint32_t> logged{0};
                if (logged.fetch_add(1, std::memory_order_relaxed) < 6)
                    NXLOG_I(kTag, "replayed ClearColor into WebGPU texture %u (%ux%u fmt %d) via render pass", pc.tex->id, n->width, n->height,
                            static_cast<int>(n->format));
            }
        }
    }
    g.pending_clears.clear();
    static std::atomic<uint32_t> logged{0};
    const uint32_t n = logged.fetch_add(1, std::memory_order_relaxed);
    if (n < 4) {
        NXLOG_I(kTag, "submit #%u serial=%llu: %zu list(s), %u color target(s), %llu clears so far, %zu GPU texture(s)",
                n + 1, static_cast<unsigned long long>(serial), lists.size(), g.color_targets,
                static_cast<unsigned long long>(g.clears.load()), g.textures.size());
    }
    return serial;
}

uint64_t flush() { return last_serial(); }
void finish() {}

#if !defined(NX_GUEST_PAGED)
// movie_absent_posix.cpp in the web runtime also defines these two fence queries.
uint64_t last_serial() { return S().serial.load(std::memory_order_acquire); }
bool serial_done(uint64_t serial) {
    return serial <= S().serial.load(std::memory_order_acquire);
}
#endif

bool wait_serial(uint64_t serial, uint64_t) {
    return serial <= S().serial.load(std::memory_order_acquire);
}

void present(Window* window, int index) {
    GpuState& g = S();
    Ref<Texture> tex;
    if (window) {
        std::lock_guard<std::mutex> lk(window->lock);
        if (index >= 0 && index < static_cast<int>(window->textures.size())) tex = window->textures[index];
    }
    float rgba[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    bool have_clear = false;
    uint32_t tw = 0, th = 0;
    int fmt_nvn = 0;
    uint32_t txid = 0;
    bool display = false;
    bool used_webgpu = false;
    bool blitted = false;
    bool presented = false;
    const uint64_t pn = g.presents.fetch_add(1, std::memory_order_relaxed) + 1;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        if (tex) {
            tw = static_cast<uint32_t>(tex->b.width > 0 ? tex->b.width : 0);
            th = static_cast<uint32_t>(tex->b.height > 0 ? tex->b.height : 0);
            fmt_nvn = tex->b.format;
            txid = tex->id;
            display = tex->is_display;
            auto it = g.clear_by_texture.find(tex.get());
            if (it != g.clear_by_texture.end() && it->second.has) {
                std::memcpy(rgba, it->second.color, sizeof rgba);
                have_clear = true;
            }
        }
        if (ensure_device_locked()) {
            if (tw > 0 && th > 0 && (static_cast<int>(tw) != g.surface_w || static_cast<int>(th) != g.surface_h))
                configure_surface(g, static_cast<int>(tw), static_cast<int>(th));
            else if (!g.surface_w)
                configure_surface(g, 1920, 1080);
            TexGpuNode* src = tex ? ensure_gpu_texture_locked(g, tex.get()) : nullptr;
            if (src && !src->initialized) clear_gpu_texture_locked(g, *src, rgba);
            present_surface(g, rgba, src);
            used_webgpu = true;
            blitted = src != nullptr && g.blit.pipeline != nullptr;
        } else if (g.presenter_mode) {
            nx_wgpu_presenter_frame(tw > 0 ? static_cast<int>(tw) : 1920, th > 0 ? static_cast<int>(th) : 1080,
                                    rgba[0], rgba[1], rgba[2], rgba[3]);
            presented = true;
        }
    }
    if (pn <= 12 || pn % 60 == 0) {
        NXLOG_I(kTag, "present #%llu window=%p index=%d texture=%p id=%u display=%d %ux%u fmt=%d clear=%s rgba(%.4f, %.4f, %.4f, %.4f) webgpu=%d blit=%d presenter=%d",
                static_cast<unsigned long long>(pn), static_cast<void*>(window), index, static_cast<void*>(tex.get()), txid,
                display ? 1 : 0, tw, th, fmt_nvn, have_clear ? "yes" : "no", rgba[0], rgba[1], rgba[2], rgba[3],
                used_webgpu ? 1 : 0, blitted ? 1 : 0, presented ? 1 : 0);
    }
}

void destroy_texture_gpu(TexGpu* t) {
    // TexGpu wrappers are not created by this slice; when they are, release them on the GPU thread.
    if (!t) return;
    delete t;
}

void destroy_pool_gpu(PoolGpu*) {}

void release_texture_gpu(Texture*) {}

void prefetch_pool(MemoryPool*) {}

void prewarm_program_shaders(const ShaderInfo* const*) {}

void program_bound(const ShaderInfo* const*) {}

void mark_texture_cpu_dirty(Texture*) {}

void texture_bound(Texture*) {}

void texture_registered(Texture*) {}

bool download_texture(Texture*) { return false; }

void cpu_will_read(uint64_t, uint64_t) {}

void set_window_modes(int origin_mode, int depth_mode) {
    GpuState& g = S();
    g.window_origin = origin_mode;
    g.depth_mode = depth_mode;
}

uint64_t timestamp_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

double game_frame_gpu_ms() { return 0.0; }

}  // namespace nxrt::nvn::be::gpu

namespace nxrt::nvn {
double game_frame_gpu_ms() { return 0.0; }
}  // namespace nxrt::nvn

namespace nxrt::nvn::be {
bool astc_bc1_active() { return false; }
}  // namespace nxrt::nvn::be
