// C2 WebGPU C API probe using the preinitialized device path the game runtime needs:
// the tagged main pthread worker requests adapter/device before wasm main() runs (wg_pre.js +
// wg_post.js), C++ obtains it synchronously via emscripten_webgpu_get_device(), clears the
// transferred OffscreenCanvas in a WebGPU render pass and presents it.
#include <webgpu/webgpu.h>

#include <cstdio>
#include <cstring>
#include <emscripten.h>

namespace {
WGPUInstance g_instance = nullptr;
WGPUDevice g_device = nullptr;
WGPUQueue g_queue = nullptr;
WGPUSurface g_surface = nullptr;
WGPUTextureFormat g_format = WGPUTextureFormat_BGRA8Unorm;
int g_stage = 0;   // 0 get device, 1 clear, 2 wait frames, 4 failed, 5 done
int g_ticks = 0;

WGPUStringView sv(const char* s) {
    WGPUStringView v = {};
    v.data = s;
    v.length = s ? std::strlen(s) : 0;
    return v;
}

EM_JS(int, nx_wgpu_preferred_format, (), {
    var s = (typeof Module !== 'undefined' && Module.__nxWgCanvasFormat) || 'bgra8unorm';
    return s === 'rgba8unorm' ? 22 : 27;   // WGPUTextureFormat_RGBA8Unorm / BGRA8Unorm
});

EM_JS(WGPUDevice, nx_wgpu_import_device, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportDevice) ? Module.__nxWgImportDevice() : 0;
});

EM_JS(WGPUAdapter, nx_wgpu_import_adapter, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportAdapter) ? Module.__nxWgImportAdapter() : 0;
});

void clear_frame() {
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(g_surface, &st);
    if ((st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
         st.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) || !st.texture) {
        std::printf("C2 WEBGPU: getCurrentTexture status=%d\n", static_cast<int>(st.status));
        g_stage = 4;
        return;
    }
    WGPUTextureViewDescriptor tv = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    WGPUTextureView view = wgpuTextureCreateView(st.texture, &tv);
    WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g_device, &ced);
    WGPURenderPassColorAttachment att = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    att.view = view;
    att.loadOp = WGPULoadOp_Clear;
    att.storeOp = WGPUStoreOp_Store;
    att.clearValue = {0.10, 0.55, 0.25, 1.0};
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &att;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    wgpuRenderPassEncoderEnd(pass);
    WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
    wgpuQueueSubmit(g_queue, 1, &cmd);
    wgpuCommandBufferRelease(cmd);
    wgpuRenderPassEncoderRelease(pass);
    wgpuCommandEncoderRelease(enc);
    wgpuTextureViewRelease(view);
    wgpuTextureRelease(st.texture);
    std::printf("C2 WEBGPU: clear submitted (format %d)\n", static_cast<int>(g_format));
    g_stage = 2;
}

void tick() {
    wgpuInstanceProcessEvents(g_instance);
    if (g_stage == 0) {
        g_device = nx_wgpu_import_device();
        if (!g_device) {
            std::printf("C2 WEBGPU: no preinitialized device\n");
            g_stage = 4;
            return;
        }
        g_queue = wgpuDeviceGetQueue(g_device);
        g_format = static_cast<WGPUTextureFormat>(nx_wgpu_preferred_format());
        WGPUAdapter adapter = nx_wgpu_import_adapter();
        g_instance = wgpuCreateInstance(nullptr);
        WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
        WGPUEmscriptenSurfaceSourceCanvasHTMLSelector sel = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
        sel.selector = sv("#canvas");
        sd.nextInChain = &sel.chain;
        g_surface = wgpuInstanceCreateSurface(g_instance, &sd);
        if (!g_surface) {
            std::printf("C2 WEBGPU: no surface\n");
            g_stage = 4;
            return;
        }
        WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
        cfg.device = g_device;
        cfg.format = g_format;
        cfg.usage = WGPUTextureUsage_RenderAttachment;
        cfg.width = 320;
        cfg.height = 240;
        cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
        cfg.presentMode = WGPUPresentMode_Fifo;
        wgpuSurfaceConfigure(g_surface, &cfg);
        (void)adapter;
        std::printf("C2 WEBGPU: preinitialized device (adapter=%p)\n", static_cast<void*>(adapter));
        g_stage = 1;
    } else if (g_stage == 1) {
        clear_frame();
    } else if (g_stage == 2) {
        if (++g_ticks >= 12) {
            std::printf("C2 WEBGPU: frame presented\nC2 WEBGPU CLEAR: FRAME\n");
            std::fflush(stdout);
            g_stage = 5;
        }
    } else if (g_stage == 4) {
        std::printf("C2 WEBGPU CLEAR: DONE FAIL\n");
        std::fflush(stdout);
        g_stage = 5;
    }
}
}  // namespace

int main() {
    std::printf("C2 WEBGPU probe start\n");
    std::fflush(stdout);
    emscripten_set_main_loop(tick, 16, 1);
    return 0;
}
