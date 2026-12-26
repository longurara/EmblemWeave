// C2 diagnostic: does a WebGPU clear/present issued from the main pthread worker present if the
// worker never returns to its JS event loop (as when the lifted guest main() loops forever)?
#include <webgpu/webgpu.h>
#include <emscripten.h>
#include <cstdio>
#include <cstring>

EM_JS(WGPUDevice, nx_wgpu_import_device, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgImportDevice) ? Module.__nxWgImportDevice() : 0n;
});
EM_JS(WGPUQueue, nx_wgpu_import_queue, (), {
    return (typeof Module !== 'undefined' && Module.__nxWgQueuePtr) ? Module.__nxWgQueuePtr : 0n;
});

static WGPUStringView sv(const char* s) {
    WGPUStringView v{};
    v.data = s;
    v.length = s ? std::strlen(s) : 0;
    return v;
}

int main() {
    std::printf("C2 BLOCK probe start\n");
    std::fflush(stdout);
    WGPUDevice device = nx_wgpu_import_device();
    if (!device) { std::printf("C2 BLOCK: no device\n"); std::fflush(stdout); for (;;) {} }
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    WGPUInstance inst = wgpuCreateInstance(nullptr);
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector sel = WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    sel.selector = sv("#canvas");
    sd.nextInChain = &sel.chain;
    WGPUSurface surf = wgpuInstanceCreateSurface(inst, &sd);
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = device;
    cfg.format = WGPUTextureFormat_BGRA8Unorm;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    cfg.width = 320;
    cfg.height = 240;
    cfg.alphaMode = WGPUCompositeAlphaMode_Auto;
    cfg.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(surf, &cfg);
    WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(surf, &st);
    if (!st.texture) { std::printf("C2 BLOCK: no texture status=%d\n", (int)st.status); std::fflush(stdout); for (;;) {} }
    WGPUTextureViewDescriptor tv = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
    WGPUTextureView view = wgpuTextureCreateView(st.texture, &tv);
    WGPUCommandEncoderDescriptor ced = WGPU_COMMAND_ENCODER_DESCRIPTOR_INIT;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(device, &ced);
    WGPURenderPassColorAttachment att = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    att.view = view;
    att.loadOp = WGPULoadOp_Clear;
    att.storeOp = WGPUStoreOp_Store;
    att.clearValue = {0.10f, 0.55f, 0.25f, 1.0f};
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &att;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    wgpuRenderPassEncoderEnd(pass);
    WGPUCommandBufferDescriptor cbd = WGPU_COMMAND_BUFFER_DESCRIPTOR_INIT;
    WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(enc, &cbd);
    wgpuQueueSubmit(queue, 1, &cmd);
    std::printf("C2 BLOCK FRAME SUBMITTED (then busy loop; no JS event loop)\n");
    std::fflush(stdout);
    for (;;) { volatile int x = 1; x = x + 1; }
}
