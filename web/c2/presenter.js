// C2 page-side WebGPU presenter for the NVN backend.
//
// The lifted game runs synchronously in Emscripten's main pthread worker (wasm main() never
// returns to the worker JS event loop), and Chrome only commits a WebGPU canvas frame during the
// worker's rendering-update steps. So the swapchain lives here on the page (normal rAF event loop):
// the wasm backend records NVN clear/present state and posts frames on BroadcastChannel
// 'nxrt-nvn-webgpu'; this page renders a WebGPU source texture (cleared with the game's ClearColor)
// and blits it to the visible canvas with a WGSL pipeline.
(function () {
  const CHANNEL = 'nxrt-nvn-webgpu';
  const canvas = document.getElementById('canvas');
  const out = document.getElementById('output');
  const log = (s) => {
    if (out) out.textContent += s + '\n';
    console.log(s);
  };
  let device = null, ctx = null, format = null, shader = null, pipeline = null, sampler = null;
  let sourceTex = null, sourceView = null, bindGroup = null, sourceW = 0, sourceH = 0;
  let state = null, dirty = false, received = 0, rendered = 0;
  const wgsl = `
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
}`;
  window.__nxPresenter = { ready: false, received: 0, rendered: 0 };

  function ensureSource(w, h) {
    if (sourceTex && sourceW === w && sourceH === h) return;
    if (sourceTex) sourceTex.destroy();
    sourceW = w; sourceH = h;
    sourceTex = device.createTexture({
      label: 'nvn presentation source',
      size: [w, h],
      format: 'rgba8unorm',
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING,
    });
    sourceView = sourceTex.createView();
    bindGroup = device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: [
        { binding: 0, resource: sourceView },
        { binding: 1, resource: sampler },
      ],
    });
  }

  function renderFrame() {
    if (!device || !state || !dirty) return;
    dirty = false;
    const w = Math.max(1, Math.min(3840, state.w | 0)), h = Math.max(1, Math.min(2160, state.h | 0));
    ensureSource(w, h);
    const enc = device.createCommandEncoder();
    const sp = enc.beginRenderPass({
      colorAttachments: [{
        view: sourceView,
        clearValue: { r: state.r, g: state.g, b: state.b, a: state.a },
        loadOp: 'clear',
        storeOp: 'store',
      }],
    });
    sp.end();
    const tex = ctx.getCurrentTexture();
    const view = tex.createView();
    const bp = enc.beginRenderPass({
      colorAttachments: [{
        view,
        clearValue: { r: 0, g: 0, b: 0, a: 1 },
        loadOp: 'clear',
        storeOp: 'store',
      }],
    });
    bp.setPipeline(pipeline);
    bp.setBindGroup(0, bindGroup);
    bp.draw(3, 1, 0, 0);
    bp.end();
    device.queue.submit([enc.finish()]);
    rendered++;
    window.__nxPresenter.rendered = rendered;
    if (rendered === 1) {
      log(`C2 PRESENTER: first frame rendered (game frame ${state.w}x${state.h}, rgba ${state.r},${state.g},${state.b},${state.a})`);
    }
  }

  async function init() {
    if (!navigator.gpu) {
      log('C2 PRESENTER: navigator.gpu unavailable');
      return;
    }
    const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
    if (!adapter) { log('C2 PRESENTER: no WebGPU adapter'); return; }
    device = await adapter.requestDevice({ label: 'nxrt-presenter' });
    device.addEventListener('uncapturederror', (e) => {
      log('C2 PRESENTER: WebGPU error: ' + ((e.error && e.error.message) || e.error));
    });
    device.lost.then((info) => log('C2 PRESENTER: device lost: ' + (info && info.message)));
    format = navigator.gpu.getPreferredCanvasFormat();
    // Keep the visible canvas at 1280x720; the source texture may be 4K and is scaled by the blit.
    canvas.width = 1280;
    canvas.height = 720;
    ctx = canvas.getContext('webgpu');
    ctx.configure({ device, format, alphaMode: 'opaque' });
    shader = device.createShaderModule({ label: 'nxrt presenter blit', code: wgsl });
    pipeline = device.createRenderPipeline({
      label: 'nxrt presenter blit pipeline',
      layout: 'auto',
      vertex: { module: shader, entryPoint: 'vs' },
      fragment: { module: shader, entryPoint: 'fs', targets: [{ format }] },
      primitive: { topology: 'triangle-list' },
    });
    sampler = device.createSampler({
      label: 'nxrt presenter blit sampler',
      magFilter: 'linear', minFilter: 'linear',
      addressModeU: 'clamp-to-edge', addressModeV: 'clamp-to-edge',
    });
    window.__nxPresenter.ready = true;
    log(`C2 PRESENTER: WebGPU ready (canvas 1280x720, format ${format})`);
    const loop = () => { renderFrame(); requestAnimationFrame(loop); };
    requestAnimationFrame(loop);
  }

  try {
    const bc = new BroadcastChannel(CHANNEL);
    bc.onmessage = (ev) => {
      const d = ev.data;
      if (!d || d.type !== 'frame') return;
      state = {
        w: d.w | 0, h: d.h | 0,
        r: +d.r || 0, g: +d.g || 0, b: +d.b || 0, a: d.a === undefined ? 1 : +d.a,
      };
      dirty = true;
      received++;
      window.__nxPresenter.received = received;
      if (received === 1) log(`C2 PRESENTER: first frame received from wasm backend (${state.w}x${state.h})`);
    };
    window.__nxPresenter.channel = bc;
  } catch (e) {
    log('C2 PRESENTER: BroadcastChannel unavailable: ' + e);
  }
  init().catch((e) => log('C2 PRESENTER: init failed: ' + (e && e.stack || e)));
})();
