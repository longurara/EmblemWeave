// C2 WebGPU C API probe: create instance/adapter/device/surface on the Emscripten main thread with
// --use-port=emdawnwebgpu, clear the canvas with a WebGPU render pass and report the frame.
#include <webgpu/webgpu.h>

#include <cstdio>
#include <cstring>
#include <emscripten.h>

namespace {
WGPUInstance g_instance = nullptr;
WGPUAdapter g_adapter = nullptr;
WGPUDevice g_device = nullptr;
WGPUQueue g_queue = nullptr;
WGPUSurface g_surface = nullptr;
WGPUTextureFormat g_format = WGPUTextureFormat_Undefined;
int g_stage = 0;   // 0 request adapter, 1 request device, 2 clear, 3 wait frames, 4 failed, 5 done
int g_ticks = 0;

WGPUStringView sv(const char* s) {
    WGPUStringView v = {};
    v.data = s;
    v.length = s ? std::strlen(s) : 0;
    return v;
}

void print_msg(const char* what, WGPUStringView m) {
    if (m.data && m.length)
        std::printf("%s: %.*s\n", what, static_cast<int>(m.length), m.data);
}

void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void*, void*) {
    if (status != WGPURequestDeviceStatus_Success || !device) {
        print_msg("C2 WEBGPU: requestDevice failed", message);
        g_stage = 4;
        return;
    }
    g_device = device;
    g_queue = wgpuDeviceGetQueue(device);
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g_surface, g_adapter, &caps) != WGPUStatus_Success || caps.formatCount == 0) {
        std::printf("C2 WEBGPU: surface capabilities failed\n");
        g_stage = 4;
        return;
    }
    g_format = caps.formats[0];
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = g_device;
    cfg.format = g_format;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    cfg.width = 320;
    cfg.height = 240;
    cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
    cfg.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(g_surface, &cfg);
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    g_stage = 2;
}

void on_adapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void*, void*) {
    if (status != WGPURequestAdapterStatus_Success || !adapter) {
        print_msg("C2 WEBGPU: requestAdapter failed", message);
        g_stage = 4;
        return;
    }
    g_adapter = adapter;
    WGPUDeviceDescriptor dd = WGPU_DEVICE_DESCRIPTOR_INIT;
    WGPURequestDeviceCallbackInfo ci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    ci.mode = WGPUCallbackMode_AllowProcessEvents;
    ci.callback = on_device;
    wgpuAdapterRequestDevice(adapter, &dd, ci);
    g_stage = 1;
}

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
    g_stage = 3;
    g_ticks = 0;
}

void tick() {
    wgpuInstanceProcessEvents(g_instance);
    if (g_stage == 2) {
        clear_frame();
    } else if (g_stage == 3) {
        if (++g_ticks >= 12) {
            std::printf("C2 WEBGPU: frame presented\nC2 WEBGPU CLEAR: FRAME\n");
            std::fflush(stdout);
            g_stage = 5;   // page JS samples the canvas and prints the DONE marker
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
    g_instance = wgpuCreateInstance(nullptr);
    if (!g_instance) {
        std::printf("C2 WEBGPU: no instance\n");
        return 1;
    }
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector sel = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    sel.selector = sv("#canvas");
    sd.nextInChain = &sel.chain;
    g_surface = wgpuInstanceCreateSurface(g_instance, &sd);
    if (!g_surface) {
        std::printf("C2 WEBGPU: no surface\n");
        return 1;
    }
    WGPURequestAdapterOptions rao = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    rao.powerPreference = WGPUPowerPreference_HighPerformance;
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowProcessEvents;
    aci.callback = on_adapter;
    wgpuInstanceRequestAdapter(g_instance, &rao, aci);
    emscripten_set_main_loop(tick, 16, 1);
    return 0;
}
