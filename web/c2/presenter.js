// C2 page-side WebGPU renderer for the NVN WebGPU back end (nvn_gpu_webgpu.cpp).
//
// The wasm game runs in a pthread worker whose main() never yields, so the worker never touches WebGPU.
// Instead it streams resolved commands over BroadcastChannel 'nxrt-nvn-webgpu':
//   {type:'batch', cmds:[...metadata...], bin:ArrayBuffer}   (textures, uploads, clears, pipelines, draws)
//   {type:'present', id}                                      (blit game window texture `id` to the canvas)
// This page keeps the WebGPU device, executes the commands in order on its own event loop and presents.
(function () {
  'use strict';
  const CHANNEL = 'nxrt-nvn-webgpu';
  const canvas = document.getElementById('canvas');
  const out = document.getElementById('output');
  const stats = window.__nxPresenter = {
    ready: false, batches: 0, cmds: 0, uploads: 0, uploadBytes: 0, shaders: 0,
    pipes: 0, pipeErrors: 0, draws: 0, drawsSkipped: 0, presents: 0, presentsDrawn: 0,
    errors: 0, lastError: '', lastDrawError: '',
    byTarget: {}, byPipe: {}, byPipeTarget: {}, tableTex: 0, tableSmp: 0, tableErr: 0, tableRecycles: 0, mirrors: 0,
  };
  function log(s) {
    if (window.__nxLog) window.__nxLog(s + '\n');
    else if (out) out.textContent += s + '\n';
  }
  let device = null, ctx = null, canvasFormat = null;
  let blitPipeline = null, blitSampler = null, blitRectBuf = null;
  let zeroUniform = null, zeroStorage = null, supportBuf = null, driverBuf = null, dummyVBuf = null;
  const textures = new Map();      // id -> {tex,w,h,layers,mips,fmt,dim}
  const views = new Map();         // key -> GPUTextureView
  const shaderCode = new Map();    // hash -> WGSL string
  const modules = new Map();       // hash -> GPUShaderModule | null
  const pipelines = new Map();     // id -> rec | null
  const samplers = new Map();      // key -> GPUSampler
  const fallbackViews = new Map(); // key -> GPUTextureView
  const pendingClears = new Map(); // viewKey -> {kind:'c'|'d', ...}
  let resourceTable = null;
  const tableSlotKeys = new Map();   // slot -> key of the resource currently placed there
  const mirrors = new Map();         // texture id -> sample-only mirror for full-usage textures in the table
  const gbufs = new Map();           // guest storage buffer key -> { buf, cap } persistent GPU buffer
  const storageMirrors = new Map();  // texture id -> storage-capable mirror texture for compute storage image writes
  const depthMirrors = new Map();    // depth texture id -> r32float color mirror refreshed after depth render passes
  let passDepth = null;              // { id, mip, layer } of the open render pass depth attachment
  let depthRectBuf = null;
  const mirrorBlitPipes = new Map();
  let texGen = 0;
  let enc = null, pass = null, passKey = '', passViewKeys = new Set();
  let encBuffers = [];             // buffers used by the open encoder, destroyed once submitted work finishes
  let chain = Promise.resolve();

  // ---- web input: page keyboard/gamepad -> shared wasm memory (g_web_input_state) polled by the HID service ----
  let inputAddr = 0;
  const inputDown = new Set();
  let inputHooked = false;
  let autoAPeriod = 0, autoANext = 0, autoARelease = 0, autoAStopMovie = false, movieActive = false, skipMovie = false;
  try { autoAPeriod = Number(new URLSearchParams(location.search).get('autoa') || 0); } catch (_) {}
  try { autoAStopMovie = new URLSearchParams(location.search).has('autoa_stop_movie'); } catch (_) {}
  try { skipMovie = new URLSearchParams(location.search).has('skipmovie'); } catch (_) {}
  const KEY_BITS = {
    Enter: 0, NumpadEnter: 0, Space: 0, KeyZ: 0,
    KeyX: 1, Backspace: 1, Escape: 1,
    KeyC: 2, KeyV: 3,
    KeyL: 4, KeyP: 5, KeyQ: 6, KeyE: 7, KeyR: 8, KeyF: 9,
    Minus: 11, Equal: 10, NumpadAdd: 10, NumpadSubtract: 11,
    ArrowLeft: 12, ArrowUp: 13, ArrowRight: 14, ArrowDown: 15,
  };
  function writeInputState() {
    if (!inputAddr) return;
    const wm = window.__nxWasmMemory;
    const inputMem = wm && wm.buffer;
    if (!inputMem) return;
    let bits = 0;
    for (const c of inputDown) { if (KEY_BITS[c] !== undefined) bits |= (1 << KEY_BITS[c]); }
    const keyBit = (c) => (inputDown.has(c) ? 1 : 0);
    let lx = (keyBit('KeyD') - keyBit('KeyA') + keyBit('ArrowRight') - keyBit('ArrowLeft')) * 30000;
    let ly = (keyBit('KeyW') - keyBit('KeyS') + keyBit('ArrowUp') - keyBit('ArrowDown')) * 30000;
    let rx = 0, ry = 0;
    if (autoAPeriod > 0 && !(autoAStopMovie && movieActive)) {
      const now = performance.now();
      if (autoANext === 0) autoANext = now + 1200;
      if (now >= autoANext) { autoARelease = now + 140; autoANext = now + autoAPeriod * 1000; }
      if (now < autoARelease) bits |= 1;
    }
    if (skipMovie && movieActive) {
      // taps Plus (+) while the movie plays: Fire Emblem movies are skipped with Start/Plus
      const now = performance.now();
      if (autoANext === 0) autoANext = now + 600;
      if (now >= autoANext) { autoARelease = now + 120; autoANext = now + 1000; }
      if (now < autoARelease) bits |= (1 << 10);
    }
    try {
      if (navigator.getGamepads) {
        const gp = Array.from(navigator.getGamepads()).find(g => g && g.connected);
        if (gp) {
          const bmap = [0, 1, 2, 3, 8, 9, 11, 10, 6, 7, 13, 15, 12, 14];
          for (let i = 0; i < bmap.length; i++) if (gp.buttons[i] && gp.buttons[i].pressed) bits |= (1 << bmap[i]);
          const dz = (v) => Math.abs(v) < 0.18 ? 0 : v;
          lx = Math.round(dz(gp.axes[0] || 0) * 32767); ly = -Math.round(dz(gp.axes[1] || 0) * 32767);
          rx = Math.round(dz(gp.axes[2] || 0) * 32767); ry = -Math.round(dz(gp.axes[3] || 0) * 32767);
          if (ly < -16000) bits |= (1 << 13); if (ly > 16000) bits |= (1 << 15);
          if (lx < -16000) bits |= (1 << 12); if (lx > 16000) bits |= (1 << 14);
        }
      }
    } catch (_) {}
    try {
      const v = new Int32Array(inputMem, inputAddr, 8);
      Atomics.store(v, 0, bits | 0); Atomics.store(v, 1, 0);
      Atomics.store(v, 2, lx | 0); Atomics.store(v, 3, ly | 0);
      Atomics.store(v, 4, rx | 0); Atomics.store(v, 5, ry | 0);
    } catch (_) {}
  }
  function attachInputSab(addr) {
    if (!addr) return;
    if (inputAddr === addr) return;
    inputAddr = addr;
    if (inputHooked) return;
    inputHooked = true;
    const codes = new Set(Object.keys(KEY_BITS).concat(['KeyA', 'KeyD', 'KeyW', 'KeyS']));
    window.addEventListener('keydown', (e) => {
      if (!codes.has(e.code)) return;
      if (!e.repeat) inputDown.add(e.code);
      e.preventDefault(); writeInputState();
    });
    window.addEventListener('keyup', (e) => {
      if (!codes.has(e.code)) return;
      inputDown.delete(e.code); writeInputState(); e.preventDefault();
    });
    window.addEventListener('blur', () => { inputDown.clear(); writeInputState(); });
    setInterval(writeInputState, 16);
    writeInputState();
    const wm = window.__nxWasmMemory;
    log('C2 PRESENTER: input bridge attached at 0x' + Number(addr).toString(16) + ' wasmMem=' + (wm ? wm.buffer.byteLength : 'missing') + (autoAPeriod > 0 ? ' [autoa ' + autoAPeriod + 's]' : ''));
  }

  // ---- movies: WebCodecs AV1 decoder driven by the wasm movie::VideoDecoder worker through shared wasm memory ----------------
  const WM = { slots: 6, slotWords: 8, slotBase: 64, slotStride: 6 << 20, cfgMax: 4096, pktMax: 4 << 20 };
  let movieAddr = null;            // {ctrl,cfg,pkt,slots}
  let movieWorker = null;          // dedicated Worker running movie_worker.js (off the page main thread)
  let movieLastSeq = 0;
  const movieDecoders = new Map(); // id -> {dec, configured, pending, pumping, flushWait, errorLogged}
  let movieFrameSeq = 0;
  let movieAttached = false;
  function movieView() {
    const wm = window.__nxWasmMemory;
    const mem = wm && wm.buffer;
    if (!mem || !movieAddr) return null;
    return mem;
  }
  function movieCtrlView() {
    const mem = movieView();
    return mem ? new Int32Array(mem, movieAddr.ctrl, 64) : null;
  }
  function movieNotifyCpp() {
    const mem = movieView(); if (!mem) return;
    const cv = new Int32Array(mem, movieAddr.ctrl, 64);
    try { Atomics.add(cv, 8, 1); Atomics.notify(cv, 8); } catch (_) {}
  }
  function movieDoneFlush(st, seq) {
    const mem = movieView(); if (!mem) return;
    const cv = new Int32Array(mem, movieAddr.ctrl, 64);
    try { Atomics.store(cv, 7, seq | 0); } catch (_) {}
    movieNotifyCpp();
  }
  function slotOff(i) { return movieAddr.slots + i * WM.slotStride; }
  function slotView(mem, i) { return new Int32Array(mem, movieAddr.ctrl + (WM.slotBase + i * WM.slotWords) * 4, WM.slotWords); }
  function freeMovieSlot(mem) {
    for (let i = 0; i < WM.slots; i++) {
      const sv = slotView(mem, i);
      if (Atomics.load(sv, 0) === 0) return i;
    }
    return -1;
  }
  function movieFrameTs(v) { return v; }
  async function pumpMovieStore(st) {
    if (st.pumping) return;
    st.pumping = true;
    try {
      while (st.pending.length) {
        const mem = movieView(); if (!mem) break;
        const slot = freeMovieSlot(mem);
        if (slot < 0) break;   // C++ worker drains ready slots; poll loop retries
        const f = st.pending[0];
        const sv = slotView(mem, slot);
        Atomics.store(sv, 0, 1);
        const fw = f.displayWidth || f.codedWidth, fh = f.displayHeight || f.codedHeight;
        const need = fw * fh * 3 / 2;
        if (need > WM.slotStride) {
          reportError('movie frame ' + fw + 'x' + fh + ' exceeds slot buffer');
          f.close(); st.pending.shift(); Atomics.store(sv, 0, 0); continue;
        }
        try {
          // copyTo cannot convert to non-RGB formats explicitly; copy in the decoded frame's own pixel format (NV12 or I420).
          const fpf = f.format || '';
          if (fpf !== 'NV12' && fpf !== 'I420') throw new Error('unsupported decoded pixel format ' + fpf);
          const dst = new Uint8Array(mem, slotOff(slot), need);
          await f.copyTo(dst);
          const ts = Math.max(0, Number(f.timestamp || 0));
          const lo = Math.floor(ts % 4294967296);
          const hi = Math.floor(ts / 4294967296);
          Atomics.store(sv, 1, fw | 0); Atomics.store(sv, 2, fh | 0);
          Atomics.store(sv, 3, lo | 0); Atomics.store(sv, 4, hi | 0);
          Atomics.store(sv, 5, st.id | 0);
          Atomics.store(sv, 6, ++movieFrameSeq);
          Atomics.store(sv, 7, fpf === 'NV12' ? 1 : 0);
          Atomics.store(sv, 0, 2);
          movieNotifyCpp();
        } catch (e) {
          Atomics.store(sv, 0, 0);
          if (!st.errorLogged) { st.errorLogged = true; reportError('movie frame copyTo failed: ' + e); }
        }
        try { f.close(); } catch (_) {}
        st.pending.shift();
        const cv = new Int32Array(mem, movieAddr.ctrl, 64);
        try { Atomics.store(cv, 9, movieFrameSeq | 0); } catch (_) {}
      }
    } finally {
      st.pumping = false;
    }
    if (!st.pending.length && st.flushWait) {
      const seq = st.flushWait; st.flushWait = 0; movieDoneFlush(st, seq);
    }
  }
  function parseAv1CodecInfo(cfg) {
    // Returns {profile, level, tier, bitDepth, hasAv1C, obus}
    if (cfg.length >= 4 && cfg[0] === 0x81) {
      const b1 = cfg[1], b2 = cfg[2];
      const profile = (b1 >> 5) & 7, level = b1 & 31, tier = (b2 >> 7) & 1;
      const hbd = (b2 >> 6) & 1, twelve = (b2 >> 5) & 1;
      return { profile, level, tier, bitDepth: hbd ? (twelve ? 12 : 10) : 8, hasAv1C: true, obus: cfg.subarray(4) };
    }
    // Bare OBUs: find the sequence header OBU (type 1) and read seq_profile (first 3 bits of its payload).
    let profile = 0, p = 0, obus = cfg;
    while (p + 2 <= cfg.length) {
      const hdr = cfg[p++];
      if ((hdr & 0x80) !== 0) break;
      const type = (hdr >> 3) & 15;
      if (hdr & 0x04) p++;
      let len = 0, shift = 0;
      if (hdr & 0x02) {
        while (p < cfg.length) { const b = cfg[p++]; len |= (b & 0x7f) << shift; shift += 7; if (!(b & 0x80)) break; }
      } else len = cfg.length - p;
      if (type === 1 && p < cfg.length) { profile = (cfg[p] >> 5) & 7; break; }
      p += Math.max(0, len);
    }
    return { profile, level: 8, tier: 0, bitDepth: 8, hasAv1C: false, obus };
  }
  function makeAv1C(info, level, bitDepth, tier) {
    const hbd = bitDepth > 8 ? 1 : 0, twelve = bitDepth > 10 ? 1 : 0;
    const b1 = ((info.profile & 7) << 5) | (level & 31);
    const b2 = ((tier & 1) << 7) | (hbd << 6) | (twelve << 5) | 0x0c;
    const out = new Uint8Array(4 + info.obus.length);
    out[0] = 0x81; out[1] = b1; out[2] = b2; out[3] = 0x00; out.set(info.obus, 4);
    return out;
  }
  async function handleMovieOpen(st, size, w, h) {
    const mem = movieView(); if (!mem) return;
    const cfg = new Uint8Array(mem, movieAddr.cfg, Math.min(size, WM.cfgMax)).slice();
    const info = parseAv1CodecInfo(cfg);
    const levels = [info.level, 8, 4, 5, 9, 13, 16, 12, 7, 15, 19, 0, 1, 2, 3, 6, 10, 11, 14, 17, 18, 20, 23, 31];
    const bds = [info.bitDepth, 8, 10];
    let chosen = null;
    const descBase = info.hasAv1C ? cfg : null;
    outer:
    for (const bd of Array.from(new Set(bds))) {
      for (const lv of Array.from(new Set(levels))) {
        const tier = info.tier || 0;
        const codec = 'av01.' + info.profile + '.' + String(lv).padStart(2, '0') + (tier ? 'H' : 'M') + '.' + (bd === 10 ? '10' : bd === 12 ? '12' : '08');
        const variants = [];
        if (descBase) variants.push({ codec, codedWidth: w, codedHeight: h, description: descBase, optimizeForLatency: true, hardwareAcceleration: 'prefer-hardware' });
        else variants.push({ codec, codedWidth: w, codedHeight: h, description: makeAv1C(info, lv, bd, tier), optimizeForLatency: true, hardwareAcceleration: 'prefer-hardware' });
        variants.push({ codec, codedWidth: w, codedHeight: h, optimizeForLatency: true, hardwareAcceleration: 'prefer-hardware' });
        if (descBase) variants.push({ codec, codedWidth: w, codedHeight: h, description: descBase, optimizeForLatency: true });
        else variants.push({ codec, codedWidth: w, codedHeight: h, description: makeAv1C(info, lv, bd, tier), optimizeForLatency: true });
        variants.push({ codec, codedWidth: w, codedHeight: h, optimizeForLatency: true });
        for (const config of variants) {
          try {
            const sup = await VideoDecoder.isConfigSupported(config);
            if (sup && sup.supported) { chosen = sup.config || config; break outer; }
          } catch (e) { /* try next */ }
        }
      }
    }
    if (!chosen) {
      reportError('movie: no supported AV1 decoder config for ' + w + 'x' + h + ' cfg=' + cfg.length + ' profile=' + info.profile + ' level=' + info.level + ' bitDepth=' + info.bitDepth);
      return;
    }
    if (!stats.movieHwLogged) {
      stats.movieHwLogged = true;
      for (const ha of ['prefer-hardware', 'no-preference', 'prefer-software']) {
        try {
          const s = await VideoDecoder.isConfigSupported(Object.assign({}, chosen, { hardwareAcceleration: ha }));
          log('C2 PRESENTER: AV1 support ha=' + ha + ' supported=' + !!(s && s.supported));
        } catch (e) { log('C2 PRESENTER: AV1 support ha=' + ha + ' threw ' + e); }
      }
    }
    try {
      if (st.dec.state !== 'closed') st.dec.close();
    } catch (_) {}
    let outCount = 0;
    st.dec = new VideoDecoder({
      output: (frame) => {
        st.pending.push(frame);
        if (outCount === 0) log('C2 SELECT: movie first decoded frame ' + frame.codedWidth + 'x' + frame.codedHeight + ' fmt=' + frame.format + ' ts=' + frame.timestamp);
        outCount++;
        stats.movieOut = (stats.movieOut || 0) + 1;
        if (st.submitTimes && st.submitTimes.has(frame.timestamp)) {
          const lat = Math.round(performance.now() - st.submitTimes.get(frame.timestamp));
          st.submitTimes.delete(frame.timestamp);
          stats.movieLat = (stats.movieLat || 0) + lat;
          stats.movieLatN = (stats.movieLatN || 0) + 1;
        }
        if (stats.movieOut % 30 === 0) log('C2 MOVIE: out=' + stats.movieOut + ' t=' + Math.round(performance.now()) + ' q=' + st.dec.decodeQueueSize + ' pending=' + st.pending.length + ' avgLat=' + (stats.movieLatN ? Math.round(stats.movieLat / stats.movieLatN) : -1) + ' packets=' + (stats.moviePkts || 0));
        pumpMovieStore(st);
      },
      error: (e) => {
        movieErrors(e);
        st.errorLogged = true;
        try { const cv = movieCtrlView(); if (cv) Atomics.add(cv, 10, 1); } catch (_) {}
      },
    });
    try {
      st.dec.configure(chosen);
      st.configured = true;
      const cv = movieCtrlView(); if (cv) Atomics.store(cv, 11, st.id | 0);
      log('C2 PRESENTER: movie decoder ' + st.id + ' configured codec=' + chosen.codec + ' ' + w + 'x' + h + ' desc=' + (chosen.description ? chosen.description.length : 0) + ' cfg=' + cfg.length + ' ha=' + (chosen.hardwareAcceleration || 'default') + ' (profile ' + info.profile + ' level ' + info.level + ' bitDepth ' + info.bitDepth + ')');
    } catch (e) {
      movieErrors(e);
      try { const cv = movieCtrlView(); if (cv) Atomics.add(cv, 10, 1); } catch (_) {}
    }
  }
  function movieErrors(e) {
    const msg = (e && e.message) || String(e);
    stats.movieErrors = (stats.movieErrors || 0) + 1;
    if (stats.movieErrors <= 8) log('C2 PRESENTER: movie error: ' + msg.slice(0, 300));
  }
  function handleMoviePacket(st, size, lo, hi) {
    if (!st.configured || st.dec.state !== 'configured') {
      movieErrors('packet for unconfigured decoder ' + st.id + ' state=' + st.dec.state);
      return;
    }
    const mem = movieView(); if (!mem) return;
    if (size > WM.pktMax) { movieErrors('packet too large ' + size); return; }
    const bytes = new Uint8Array(mem, movieAddr.pkt, size).slice();
    const ts = (lo >>> 0) + (hi >>> 0) * 4294967296;
    try {
      const chunk = new EncodedVideoChunk({ type: 'key', timestamp: ts, data: bytes });
      if (!st.submitTimes) st.submitTimes = new Map();
      st.submitTimes.set(ts, performance.now());
      stats.moviePkts = (stats.moviePkts || 0) + 1;
      st.dec.decode(chunk);
    } catch (e) {
      movieErrors(e);
    }
  }
  function handleMovieFlush(st, seq) {
    if (!st || !st.configured || st.dec.state !== 'configured') { if (st) movieDoneFlush(st, seq); return; }
    st.flushWait = seq | 0;
    try {
      st.dec.flush().then(() => {
        // all outputs have been delivered to output(); pumpMovieStore completes the flush once they are in slots
        pumpMovieStore(st).then(() => {
          if (st.flushWait) { const s2 = st.flushWait; st.flushWait = 0; movieDoneFlush(st, s2); }
        });
      }, (e) => {
        movieErrors(e);
        st.flushWait = 0; movieDoneFlush(st, seq);
      });
    } catch (e) { movieErrors(e); st.flushWait = 0; movieDoneFlush(st, seq); }
    if (st.flushWait && st.pending.length === 0 && !st.pumping) {
      // flush resolved synchronously before .then ran? handled by .then above; leave flushWait for pump/then.
    }
  }
  function handleMovieClose(st) {
    if (!st) return;
    for (const f of st.pending) { try { f.close(); } catch (_) {} }
    st.pending.length = 0;
    try { if (st.dec.state !== 'closed') st.dec.close(); } catch (_) {}
    movieDecoders.delete(st.id);
    const mem = movieView();
    if (mem && movieAddr) {
      for (let i = 0; i < WM.slots; i++) {
        const sv = slotView(mem, i);
        if (Atomics.load(sv, 5) === (st.id | 0) && Atomics.load(sv, 0) !== 0) {
          Atomics.store(sv, 0, 0); Atomics.store(sv, 5, 0);
        }
      }
    }
  }
  let moviePolling = false;
  function moviePoll() {
    if (movieWorker || !movieAddr || moviePolling) return;
    const mem = movieView(); if (!mem) return;
    moviePolling = true;
    try {
      const cv = new Int32Array(mem, movieAddr.ctrl, 64);
      const seq = Atomics.load(cv, 0);
      if (seq !== movieLastSeq) {
        movieLastSeq = seq;
        const type = Atomics.load(cv, 2), id = Atomics.load(cv, 3) | 0, size = Atomics.load(cv, 4) >>> 0;
        const lo = Atomics.load(cv, 5), hi = Atomics.load(cv, 6);
        let st = movieDecoders.get(id);
        if (type === 1) {
          if (!st) { st = { id, dec: null, configured: false, pending: [], pumping: false, flushWait: 0, errorLogged: false, submitTimes: new Map() }; st.dec = new VideoDecoder({ output: () => {}, error: () => {} }); movieDecoders.set(id, st); }
          // handleMovieOpen is async (isConfigSupported); it acks the command itself after configuring.
          handleMovieOpen(st, size, lo >>> 0, hi >>> 0).then(() => {
            const m2 = movieView(); if (!m2) return;
            const c2 = new Int32Array(m2, movieAddr.ctrl, 64);
            Atomics.store(c2, 1, seq | 0); Atomics.notify(c2, 1);
          });
          return;
        } else if (type === 2) {
          if (st) handleMoviePacket(st, size, lo, hi);
        } else if (type === 3) {
          if (st) handleMovieFlush(st, seq); else { const c3 = new Int32Array(mem, movieAddr.ctrl, 64); Atomics.store(c3, 7, seq | 0); }
        } else if (type === 4) {
          if (st) handleMovieClose(st);
        }
        stats.moviePollCmds = (stats.moviePollCmds || 0) + 1;
        const nowMs = performance.now();
        if (!stats.movieLastCmdT) stats.movieLastCmdT = nowMs;
        if (stats.moviePollCmds <= 4 || stats.moviePollCmds % 25 === 0) log('C2 MOVIE cmd=' + stats.moviePollCmds + ' type=' + type + ' t=' + Math.round(nowMs) + ' dt=' + Math.round(nowMs - stats.movieLastCmdT) + ' busyTasks=' + (stats.taskN || 0) + ' busyMs=' + Math.round(stats.taskBusy || 0) + ' maxTask=' + Math.round(stats.taskMax || 0) + '(' + (stats.taskMaxLabel || '') + ') polls=' + (stats.pollCalls || 0) + ' slow=' + (stats.slowTasks || 0)); stats.taskN = 0; stats.taskBusy = 0; stats.taskMax = 0; stats.pollCalls = 0; stats.slowTasks = 0;
        stats.movieLastCmdT = nowMs;
        Atomics.store(cv, 1, seq | 0); Atomics.notify(cv, 1);
      }
      // Retry storing pending frames whenever slots freed up (the worker may consume a slot without a new command).
      for (const st of movieDecoders.values()) if (st.pending.length || st.flushWait) pumpMovieStore(st);
    } catch (e) {
      movieErrors(e);
    } finally {
      moviePolling = false;
    }
  }
  function attachMovieBridge(ctrl, cfg, pkt, slots) {
    if (!ctrl) return;
    if (movieAddr && movieAddr.ctrl === ctrl) return;
    movieAddr = { ctrl: Number(ctrl), cfg: Number(cfg), pkt: Number(pkt), slots: Number(slots) };
    if (movieWorker) return;
    try {
      const wm = window.__nxWasmMemory;
      if (!wm) { reportError('movie: wasm memory not captured'); return; }
      movieWorker = new Worker('movie_worker.js');
      movieWorker.onmessage = (ev) => {
        const m = ev.data; if (!m) return;
        if (m.type === 'log') log(m.text);
        else if (m.type === 'movieActive') movieActive = true;
        else if (m.type === 'movieEnded') movieActive = false;
      };
      movieWorker.onerror = (e) => reportError('movie worker error: ' + ((e && e.message) || e));
      movieWorker.postMessage({ type: 'init', mem: wm.buffer, ctrl: movieAddr.ctrl, cfg: movieAddr.cfg, pkt: movieAddr.pkt, slots: movieAddr.slots });
      log('C2 PRESENTER: movie bridge attached ctrl=0x' + movieAddr.ctrl.toString(16) + ' WebCodecs=' + (typeof VideoDecoder !== 'undefined') + ' worker=1');
    } catch (e) { reportError('movie worker create: ' + ((e && e.stack) || e)); }
  }

  function enqueue(label, fn) {
    chain = chain.then(async () => {
      const s0 = performance.now();
      try { await fn(); } finally {
        const d = performance.now() - s0;
        stats.taskBusy = (stats.taskBusy || 0) + d;
        stats.taskN = (stats.taskN || 0) + 1;
        if (d > (stats.taskMax || 0)) { stats.taskMax = d; stats.taskMaxLabel = label; }
        if (d > 40) { stats.slowTasks = (stats.slowTasks || 0) + 1; log('C2 SLOWTASK ' + label + ' ' + Math.round(d) + 'ms @t=' + Math.round(performance.now())); }
      }
    }).then(() => {
      // Keep the movie command bridge responsive while batches/presents keep the task queue busy.
      try { if (movieAddr) { stats.pollCalls = (stats.pollCalls || 0) + 1; moviePoll(); } } catch (_) {}
    }).catch((e) => {
      reportError((label || 'task') + ': ' + ((e && e.stack) || e));
    });
    return chain;
  }

  // ---- WGSL constants -------------------------------------------------------------------------------------
  const BLIT_WGSL = `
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
@group(0) @binding(2) var<uniform> blit_rect: vec4f;
@fragment fn fs(in: VsOut) -> @location(0) vec4f {
  let uv = mix(blit_rect.xy, blit_rect.zw, in.uv);
  return textureSample(src_tex, src_sampler, uv);
}`;

  const COPY_BLIT_WGSL = BLIT_WGSL;
  const DEPTH_COPY_WGSL = (linear) => `
struct VsOut { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs(@builtin(vertex_index) vi: u32) -> VsOut {
  var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
  var o: VsOut;
  o.pos = vec4f(p[vi], 0.0, 1.0);
  o.uv = vec2f((p[vi].x + 1.0) * 0.5, 1.0 - (p[vi].y + 1.0) * 0.5);
  return o;
}
@group(0) @binding(0) var src_d: texture_depth_2d;
@group(0) @binding(1) var<uniform> rect: vec4f;
@fragment fn fs(in: VsOut) -> @location(0) vec4f {
  let uv = mix(rect.xy, rect.zw, in.uv);
  let dims = vec2<i32>(textureDimensions(src_d, 0));
  let maxc = dims - vec2<i32>(1, 1);
  var v: f32;
  ${linear ? `let p = uv * vec2<f32>(dims) - vec2<f32>(0.5, 0.5);
  let fl = floor(p); let f = p - fl; let i0 = vec2<i32>(fl);
  let a = textureLoad(src_d, clamp(i0, vec2<i32>(0, 0), maxc), 0);
  let b = textureLoad(src_d, clamp(i0 + vec2<i32>(1, 0), vec2<i32>(0, 0), maxc), 0);
  let c = textureLoad(src_d, clamp(i0 + vec2<i32>(0, 1), vec2<i32>(0, 0), maxc), 0);
  let d = textureLoad(src_d, clamp(i0 + vec2<i32>(1, 1), vec2<i32>(0, 0), maxc), 0);
  v = mix(mix(a, b, f.x), mix(c, d, f.x), f.y);` : `let q = clamp(vec2<i32>(floor(uv * vec2<f32>(dims))), vec2<i32>(0, 0), maxc);
  v = textureLoad(src_d, q, 0);`}
  return vec4<f32>(v, 0.0, 0.0, 1.0);
}`;
  const STORAGE_FORMATS = new Set([
    'rgba8unorm', 'rgba8snorm', 'rgba8uint', 'rgba8sint', 'rgba16uint', 'rgba16sint', 'rgba16float',
    'r32uint', 'r32sint', 'r32float', 'rg32uint', 'rg32sint', 'rg32float',
    'rgba32uint', 'rgba32sint', 'rgba32float',
  ]);
  const BLOCK_COMPRESSED = /^(bc\d|etc2|astc)/;
  function hasStencil(fmt) { return /stencil/.test(fmt || ''); }
  function makeDepthAttachment(view, recFmt, dLoad, dc, sLoad, sc) {
    const a = { view, depthLoadOp: dLoad, depthStoreOp: 'store', depthClearValue: dc };
    if (hasStencil(recFmt)) { a.stencilLoadOp = sLoad; a.stencilStoreOp = 'store'; a.stencilClearValue = sc; }
    return a;
  }

  // NVN blend func -> WebGPU blend factor. Raw NVN enum values (0 means default).
  function blendFactor(v, isSrc) {
    switch (v) {
      case 1: return 'zero';
      case 2: return 'one';
      case 3: return 'src';
      case 4: return 'one-minus-src';
      case 5: return 'src-alpha';
      case 6: return 'one-minus-src-alpha';
      case 7: return 'dst-alpha';
      case 8: return 'one-minus-dst-alpha';
      case 9: return 'dst';
      case 0xA: return 'one-minus-dst';
      case 0xB: return 'src-alpha-saturated';
      case 0x61: return 'constant';
      case 0x62: return 'one-minus-constant';
      case 0x63: return 'constant';
      case 0x64: return 'one-minus-constant';
      default: return isSrc ? 'one' : 'zero';
    }
  }
  function blendOp(v) {
    switch (v) {
      case 1: return 'add';
      case 2: return 'subtract';
      case 3: return 'reverse-subtract';
      case 4: return 'min';
      case 5: return 'max';
      default: return 'add';
    }
  }
  function makeBlend(raw) {
    // [srcRgb, dstRgb, srcA, dstA, eqRgb, eqA]
    return {
      color: { srcFactor: blendFactor(raw[0], true), dstFactor: blendFactor(raw[1], false), operation: blendOp(raw[4]) },
      alpha: { srcFactor: blendFactor(raw[2], true), dstFactor: blendFactor(raw[3], false), operation: blendOp(raw[5]) },
    };
  }

  // ---- views ---------------------------------------------------------------------------------------------
  function vkey(id, mip, mips, layer, layers, dim, fmt) {
    return id + '|' + mip + '|' + mips + '|' + layer + '|' + layers + '|' + dim + '|' + (fmt || '');
  }
  function getView(id, mip, mips, layer, layers, dim, fmt) {
    const key = vkey(id, mip, mips, layer, layers, dim, fmt);
    let v = views.get(key);
    if (v) return v;
    const rec = textures.get(id);
    if (!rec) return null;
    const baseMip = Math.max(0, Math.min(rec.mips - 1, mip | 0));
    const mipCount = Math.max(1, Math.min(rec.mips - baseMip, mips | 0));
    const baseLayer = Math.max(0, Math.min(rec.layers - 1, layer | 0));
    let layerCount = Math.max(1, Math.min(rec.layers - baseLayer, layers | 0));
    if (dim === '2d' || dim === '3d') { layerCount = 1; }
    // Texture view dimension must be compatible with the underlying texture, otherwise device.createView returns an
    // invalid object (not a JS exception) and later bind groups fail.  The caller then uses getFallbackView().
    if (dim === '3d') { if (rec.dim !== '3d') return null; }
    else if (rec.dim === '3d') return null;
    if (dim === 'cube' || dim === 'cube-array') {
      if (rec.w !== rec.h || rec.layers < 6 || baseLayer % 6 !== 0 || layerCount < 6 || (layerCount % 6) !== 0) return null;
    }
    const desc = {
      dimension: dim, baseMipLevel: baseMip, mipLevelCount: mipCount,
      baseArrayLayer: dim === '3d' ? 0 : baseLayer, arrayLayerCount: dim === '3d' ? 1 : layerCount,
    };
    if (fmt) desc.format = fmt;
    try {
      v = rec.tex.createView(desc);
    } catch (e) {
      reportError('createView(' + key + ', dim=' + dim + ', layers=' + layerCount + '): ' + e);
      return null;
    }
    views.set(key, v);
    return v;
  }

  function getFallbackView(layoutEntry) {
    let key, fmt, dim, layers, storage = false;
    if (layoutEntry.k === 'stx') {
      key = 'x|' + layoutEntry.fmt + '|' + layoutEntry.dim;
      fmt = layoutEntry.fmt;
      dim = layoutEntry.dim;
      storage = true;
    } else {
      const st = layoutEntry.st;
      key = 't|' + st + '|' + layoutEntry.dim;
      fmt = st === 'float' ? 'rgba8unorm' : st === 'unfilterable-float' ? 'rgba32float'
        : st === 'sint' ? 'rgba8sint' : st === 'uint' ? 'rgba8uint' : 'depth32float';
      dim = layoutEntry.dim;
    }
    let v = fallbackViews.get(key);
    if (v) return v;
    layers = dim === 'cube' ? 6 : dim === 'cube-array' ? 6 : dim === '2d-array' ? 2 : 1;
    const depth = dim === '3d' ? 1 : layers;
    let usage = GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST;
    if (storage) usage = GPUTextureUsage.STORAGE_BINDING | GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST;
    try {
      const tex = device.createTexture({
        size: { width: dim === '3d' ? 1 : 4, height: dim === '3d' ? 1 : 4, depthOrArrayLayers: depth },
        format: fmt, mipLevelCount: 1, sampleCount: 1, dimension: dim === '3d' ? '3d' : '2d', usage,
      });
      const vd = { dimension: dim, baseMipLevel: 0, mipLevelCount: 1, baseArrayLayer: 0, arrayLayerCount: dim === '3d' ? 1 : layers };
      v = tex.createView(vd);
      fallbackViews.set(key, v);
      return v;
    } catch (e) {
      reportError('fallback view ' + key + ': ' + e);
      return null;
    }
  }

  // ---- samplers ------------------------------------------------------------------------------------------
  function getSampler(sm) {
    const key = sm.join('|');
    let s = samplers.get(key);
    if (s) return s;
    let lodMin = Math.max(0, +sm[6] || 0), lodMax = Math.max(0, +sm[7] || 32);
    if (lodMax < lodMin) lodMax = lodMin;
    const d = {
      magFilter: sm[1], minFilter: sm[0], mipmapFilter: sm[2],
      addressModeU: sm[3], addressModeV: sm[4], addressModeW: sm[5],
      lodMinClamp: lodMin, lodMaxClamp: lodMax,
      maxAnisotropy: Math.max(1, Math.min(16, Math.round(+sm[8] || 1))),
    };
    if (sm[9] && sm[9] !== 'none') d.compare = sm[9];
    try { s = device.createSampler(d); } catch (e) { reportError('createSampler: ' + e); return null; }
    samplers.set(key, s);
    return s;
  }

  // ---- shared buffers ------------------------------------------------------------------------------------
  function initShared() {
    zeroUniform = device.createBuffer({ label: 'zero uniform', size: 65536, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    zeroStorage = device.createBuffer({ label: 'zero storage', size: 65536, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
    dummyVBuf = device.createBuffer({ label: 'dummy vertex', size: 4096, usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST });
    device.queue.writeBuffer(zeroUniform, 0, new Uint8Array(65536));
    device.queue.writeBuffer(zeroStorage, 0, new Uint8Array(65536));
    device.queue.writeBuffer(dummyVBuf, 0, new Uint8Array(4096));
    // SupportBuffer: zeroed, render_scale[i][0] = 1.0 for all 73 slots (offsets 0xc0 + 16*i)
    supportBuf = device.createBuffer({ label: 'support buffer', size: 65536, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    {
      const b = new Uint8Array(65536);
      const dv = new DataView(b.buffer);
      for (let i = 0; i < 73; i++) dv.setFloat32(0xc0 + i * 16, 1.0, true);
      device.queue.writeBuffer(supportBuf, 0, b);
    }
    // Driver constants: 64 KiB zero with c[0]+0x610 = 64.0f (max point size)
    driverBuf = device.createBuffer({ label: 'driver constants', size: 65536, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    {
      const b = new Uint8Array(65536);
      new DataView(b.buffer).setFloat32(0x610, 64.0, true);
      device.queue.writeBuffer(driverBuf, 0, b);
    }
  }

  // ---- encoders, passes, clears -------------------------------------------------------------------------
  function endPass() {
    if (pass) {
      const dr = passDepth;
      passDepth = null;
      try { pass.end(); } catch (e) { reportError('pass.end: ' + e); }
      pass = null;
      passKey = '';
      passViewKeys = new Set();
      if (dr && enc) encodeDepthResolve(enc, dr.id, dr.mip, dr.layer);
    }
  }
  function submitEnc() {
    endPass();
    if (!enc) return;
    let cb;
    try { cb = enc.finish(); } catch (e) { reportError('enc.finish: ' + e); enc = null; encBuffers = []; return; }
    enc = null;
    const bufs = encBuffers;
    encBuffers = [];
    try { device.queue.submit([cb]); } catch (e) { reportError('queue.submit: ' + e); }
    if (bufs.length) {
      device.queue.onSubmittedWorkDone().then(() => {
        for (const b of bufs) { try { b.destroy(); } catch (_) {} }
      }, () => {});
    }
  }
  function ensureEnc() { if (!enc) enc = device.createCommandEncoder(); }

  function flushPendingClears(filterId) {
    if (!pendingClears.size) return;
    const todo = [];
    for (const [key, pc] of pendingClears) {
      if (filterId !== undefined && !key.startsWith(filterId + '|')) continue;
      todo.push([key, pc]);
    }
    if (!todo.length) return;
    submitEnc(); // keep ordering: earlier draws finish before the clear passes
    const e = device.createCommandEncoder();
    for (const [key, pc] of todo) {
      pendingClears.delete(key);
      const [idStr, mipStr, mipsStr, layerStr, layersStr, dimStr] = key.split('|');
      const id = +idStr, mip = +mipStr, layer = +layerStr;
      const rec = textures.get(id);
      if (!rec) continue;
      const view = getView(id, mip, 1, layer, 1, '2d');
      if (!view) continue;
      try {
        if (pc.kind === 'c') {
          const p = e.beginRenderPass({
            colorAttachments: [{ view, loadOp: 'clear', storeOp: 'store', clearValue: { r: pc.r, g: pc.g, b: pc.b, a: pc.a } }],
          });
          p.end();
        } else {
          const p = e.beginRenderPass({
            colorAttachments: [],
            depthStencilAttachment: makeDepthAttachment(view, rec.fmt, pc.hd ? 'clear' : 'load', pc.depth, pc.hs ? 'clear' : 'load', pc.stencil),
          });
          p.end();
          encodeDepthResolve(e, id, mip, layer);
        }
      } catch (err) { reportError('clear pass ' + key + ': ' + err); }
    }
    try { device.queue.submit([e.finish()]); } catch (err) { reportError('clear submit: ' + err); }
  }

  // ---- pipeline building --------------------------------------------------------------------------------
  // Some Naga-translated shaders in the cache call subgroup builtins / textureSample in non-uniform control flow
  // without the WGSL directives that are required for them.
  function ensureShaderEnables(code) {
    const needSub = /\b(?:subgroup[A-Z]\w*)\s*\(/.test(code) && !/^\s*enable\s+subgroups\s*;/m.test(code);
    const needDeriv = /\btextureSample\w*\s*\(/.test(code) && !/^\s*diagnostic\s*\(\s*off\s*,\s*derivative_uniformity\s*\)\s*;/m.test(code);
    if (!needSub && !needDeriv) return code;
    const lines = code.split('\n');
    let h = 0;
    while (h < lines.length && (/^\s*\/\//.test(lines[h]) || lines[h].trim() === '')) h++;
    let e = h;
    while (e < lines.length && /^\s*enable\b[^;]*;\s*$/.test(lines[e])) e++;
    let d = e;
    while (d < lines.length && /^\s*diagnostic\b[^;]*;\s*$/.test(lines[d])) d++;
    const enables = [], diags = [];
    if (needSub) enables.push('enable subgroups;');
    if (needSub && !/subgroup_uniformity/.test(code)) diags.push('diagnostic(off, subgroup_uniformity);');
    if (needDeriv) diags.push('diagnostic(off, derivative_uniformity);');
    lines.splice(d, 0, ...diags);
    lines.splice(e, 0, ...enables);
    return lines.join('\n');
  }

  // Locate `@<kind> ... fn main(...)` and return the balanced parameter text and the index just after ')'.
  function scanShaderFn(code, kind) {
    const re = new RegExp('@' + kind + '\\b', 'g');
    let m;
    while ((m = re.exec(code))) {
      const rest = code.slice(m.index + m[0].length);
      if (!/^\s*(?:\/\/[^\n]*\n\s*|\/\*[\s\S]*?\*\/\s*)*fn\s+main\s*\(/.test(rest)) continue;
      const fm = /fn\s+main\s*\(/.exec(rest);
      let a = m.index + m[0].length + fm.index + fm[0].length, depth = 1, k = a;
      for (; k < code.length && depth > 0; k++) {
        if (code[k] === '(') depth++;
        else if (code[k] === ')') depth--;
      }
      if (depth === 0) return { params: code.slice(a, k - 1), after: k };
    }
    return null;
  }
  function zeroLiteralFor(type) {
    const t = type.replace(/\s+/g, '');
    const m = /^vec(\d)<(f32|i32|u32)>$/.exec(t);
    if (m) return t + (m[2] === 'f32' ? '(0.0)' : '(0)');
    if (t === 'f32') return '0.0';
    if (t === 'i32' || t === 'u32') return '0';
    if (t === 'bool') return 'false';
    return null;
  }
  // WebGPU requires every fragment input location to have a matching vertex output, while NVN/D3D reads zero /
  // undefined for unmatched inputs.  Add zero-valued outputs to the vertex WGSL for the missing fragment inputs.
  function patchVertexInterface(vsCode, fsCode) {
    if (!vsCode || !fsCode) return null;
    const f = scanShaderFn(fsCode, 'fragment');
    const v = scanShaderFn(vsCode, 'vertex');
    if (!f || !v) return null;
    const fin = {};
    const re = /@location\((\d+)u?\)\s*[A-Za-z_]\w*\s*:\s*([A-Za-z_]\w*(?:<[^>]*>)?)/g;
    let m;
    while ((m = re.exec(f.params))) fin[+m[1]] = m[2].trim();
    const rm = /^\s*->\s*([A-Za-z_]\w*)/.exec(vsCode.slice(v.after));
    if (!rm) return null;
    const sname = rm[1];
    const sm = new RegExp('struct\\s+' + sname + '\\s*\\{').exec(vsCode);
    if (!sm) return null;
    const b0 = sm.index + sm[0].length - 1;
    let d = 0, b1 = b0;
    for (; b1 < vsCode.length; b1++) {
      if (vsCode[b1] === '{') d++;
      else if (vsCode[b1] === '}') { d--; if (d === 0) break; }
    }
    if (d !== 0) return null;
    const sbody = vsCode.slice(b0 + 1, b1);
    const vout = new Set();
    const rv = /@location\((\d+)u?\)/g;
    while ((m = rv.exec(sbody))) vout.add(+m[1]);
    const missing = Object.keys(fin).map(Number).filter((n) => !vout.has(n)).sort((a, b) => a - b);
    if (!missing.length) return null;
    let addMembers = '';
    const addArgs = [];
    for (const loc of missing) {
      const type = fin[loc];
      const z = zeroLiteralFor(type);
      if (!z) return null;
      addMembers += '\n  @location(' + loc + 'u) nxrt_zero_' + loc + ' : ' + type + ',';
      addArgs.push(z);
    }
    let nb = sbody.replace(/\s+$/, '');
    if (!nb.endsWith(',')) nb += ',';
    let out = vsCode.slice(0, b0 + 1) + nb + addMembers + '\n' + vsCode.slice(b1);
    const retRe = new RegExp('return\\s+' + sname + '\\s*\\(', 'g');
    const rets = [];
    while ((m = retRe.exec(out))) rets.push(m);
    if (!rets.length) return null;
    const rr = rets[rets.length - 1];
    let p0 = rr.index + rr[0].length - 1, dd = 0, p1 = p0;
    for (; p1 < out.length; p1++) {
      if (out[p1] === '(') dd++;
      else if (out[p1] === ')') { dd--; if (dd === 0) break; }
    }
    if (dd !== 0) return null;
    return out.slice(0, p1) + ', ' + addArgs.join(', ') + out.slice(p1);
  }
  const patchedVsModules = new Map();

  function getModule(hash) {
    if (modules.has(hash)) return modules.get(hash);
    const rawCode = shaderCode.get(hash);
    if (!rawCode) { modules.set(hash, null); return null; }
    const code = ensureShaderEnables(rawCode);
    let m = null;
    try {
      m = device.createShaderModule({ label: 'nvn shader ' + hash, code });
      if (!window.__nxShaderErrSeen) window.__nxShaderErrSeen = new Set();
      if (m.getCompilationInfo) {
        m.getCompilationInfo().then((info) => {
          for (const msg of (info.messages || [])) {
            if (msg.type !== 'error') continue;
            const k = hash + ':' + msg.lineNum + ':' + msg.message.slice(0, 60);
            if (window.__nxShaderErrSeen.has(k)) continue;
            if (window.__nxShaderErrSeen.size >= 40) continue;
            window.__nxShaderErrSeen.add(k);
            stats.errors++;
            let snippet = '';
            try {
              const cl = code.split('\n');
              const parts = [];
              for (let li = Math.max(0, msg.lineNum - 3); li < Math.min(cl.length, msg.lineNum + 1); li++) parts.push((li + 1) + ':[' + String(cl[li] || '').trim().slice(0, 120) + ']');
              snippet = ' | ' + parts.join(' ');
            } catch (_) {}
            log('C2 PRESENTER: shader error ' + hash.slice(0, 28) + ' L' + msg.lineNum + ':' + msg.linePos + ' ' + String(msg.message).slice(0, 160) + snippet);
          }
        }).catch(() => {});
      }
    }
    catch (e) { reportError('createShaderModule ' + hash + ': ' + e); }
    modules.set(hash, m);
    return m;
  }

  function layoutEntriesForGroup(layout, g) {
    const entries = [];
    for (const e of layout) {
      if (e.g !== g) continue;
      let visibility = 0;
      if (e.vis & 1) visibility |= GPUShaderStage.VERTEX;
      if (e.vis & 2) visibility |= GPUShaderStage.FRAGMENT;
      if (e.vis & 4) visibility |= GPUShaderStage.COMPUTE;
      if (!visibility) visibility = GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT;
      if (e.k === 'u') entries.push({ binding: e.b, visibility, buffer: { type: 'uniform' } });
      else if (e.k === 's') entries.push({ binding: e.b, visibility, buffer: { type: e.ro ? 'read-only-storage' : 'storage' } });
      else if (e.k === 't') entries.push({ binding: e.b, visibility, texture: { sampleType: e.st, viewDimension: e.dim } });
      else if (e.k === 'sm') entries.push({ binding: e.b, visibility, sampler: { type: e.cmp ? 'comparison' : e.nf ? 'non-filtering' : 'filtering' } });
      else if (e.k === 'stx') {
        const acc = e.acc === 'write' ? 'write-only' : e.acc === 'read' ? 'read-only' : e.acc === 'read_write' ? 'read-write' : e.acc;
        entries.push({ binding: e.b, visibility, storageTexture: { access: acc, format: e.fmt, viewDimension: e.dim } });
      }
    }
    return entries;
  }

  async function buildPipeline(c) {
    if (pipelines.has(c.id)) { stats.pipeDup = (stats.pipeDup || 0) + 1; return; }
    stats.pipes++;
    if (c.kind === 'compute') {
      const csMod = getModule(c.cs);
      if (!csMod) {
        stats.pipeErrors++;
        reportError('compute pipeline ' + c.id + ': missing shader module (' + c.cs + ')');
        pipelines.set(c.id, null);
        return;
      }
      let maxGroup = 0;
      for (const e of c.layout) if (e.g > maxGroup) maxGroup = e.g;
      const layouts = [];
      try {
        for (let g = 0; g <= maxGroup; g++) {
          layouts.push(device.createBindGroupLayout({ label: 'nvn compute bgl ' + c.id + ' g' + g, entries: layoutEntriesForGroup(c.layout, g) }));
        }
      } catch (e) {
        stats.pipeErrors++;
        reportError('compute pipeline ' + c.id + ' bind group layout: ' + e);
        pipelines.set(c.id, null);
        return;
      }
      let pipe = null;
      device.pushErrorScope('validation');
      try {
        const pl = device.createPipelineLayout({ label: 'nvn compute layout ' + c.id, bindGroupLayouts: layouts, usesResourceTable: !!c.rt });
        pipe = device.createComputePipeline({ label: 'nvn compute ' + c.id + ' ' + c.cs, layout: pl, compute: { module: csMod, entryPoint: c.ce || 'main' } });
      } catch (e) {
        reportError('compute pipeline ' + c.id + ' createComputePipeline threw: ' + e);
      }
      const err = await device.popErrorScope();
      if (err || !pipe) {
        stats.pipeErrors++;
        if (stats.pipeErrors <= 16)
          log('C2 PRESENTER: cpipe ' + c.id + ' failed (' + c.cs + ', layout=' + JSON.stringify(c.layout) + '): ' + (err ? err.message : 'no pipe'));
        pipelines.set(c.id, null);
        return;
      }
      pipelines.set(c.id, { id: c.id, pipe, layouts, layout: c.layout, compute: true, rt: !!c.rt, cs: c.cs });
      if (stats.pipes <= 12 || stats.pipes % 25 === 0)
        log('C2 PRESENTER: built cpipe ' + c.id + ' ' + c.cs.slice(0, 12) + ' layout=' + JSON.stringify(c.layout.map(e => e.k + ':' + e.g + ':' + e.b + (e.st ? ':' + e.st : '') + (e.fmt ? ':' + e.fmt + ':' + e.acc : ''))));
      return;
    }
    const vsMod = getModule(c.vs), fsMod = getModule(c.fs);
    if (!vsMod || !fsMod) {
      stats.pipeErrors++;
      reportError('pipeline ' + c.id + ': missing shader module (' + c.vs + '/' + c.fs + ')');
      pipelines.set(c.id, null);
      return;
    }
    let useVsMod = vsMod;
    try {
      const patched = patchVertexInterface(shaderCode.get(c.vs), shaderCode.get(c.fs));
      if (patched) {
        const pk = c.vs + '|' + c.fs;
        let pm = patchedVsModules.get(pk);
        if (!pm) {
          pm = device.createShaderModule({ label: 'nvn vs interface ' + c.vs, code: patched });
          patchedVsModules.set(pk, pm);
        }
        useVsMod = pm;
      }
    } catch (_) {}
    let maxGroup = 0;
    for (const e of c.layout) if (e.g > maxGroup) maxGroup = e.g;
    const layouts = [];
    try {
      for (let g = 0; g <= maxGroup; g++) {
        layouts.push(device.createBindGroupLayout({
          label: 'nvn pipeline ' + c.id + ' group ' + g,
          entries: layoutEntriesForGroup(c.layout, g),
        }));
      }
    } catch (e) {
      stats.pipeErrors++;
      reportError('pipeline ' + c.id + ' bind group layout: ' + e);
      pipelines.set(c.id, null);
      return;
    }
    let pipelineLayout, pipe = null;
    const vbs = c.vbs.map((v, slot) => ({
      arrayStride: v.stride, stepMode: v.step,
      attributes: c.attrs.filter((a) => a.slot === slot).map((a) => ({ shaderLocation: a.loc, offset: a.off, format: a.fmt })),
    }));
    const targets = c.targets.map((t) => {
      if (!t) return null;
      const st = { format: t.fmt, writeMask: t.wm };
      if (t.blend) st.blend = makeBlend(t.blend);
      return st;
    });
    device.pushErrorScope('validation');
    try {
      pipelineLayout = device.createPipelineLayout({ label: 'nvn pipeline layout ' + c.id, bindGroupLayouts: layouts, usesResourceTable: !!c.rt });
      const desc = {
        label: 'nvn pipeline ' + c.id + ' ' + c.vs + '/' + c.fs,
        layout: pipelineLayout,
        vertex: { module: useVsMod, entryPoint: c.ve || 'main', buffers: vbs },
        fragment: { module: fsMod, entryPoint: c.fe || 'main', targets },
        primitive: { topology: c.topo, cullMode: c.cull, frontFace: c.front },
        multisample: { count: 1 },
      };
      if (c.strip) desc.primitive.stripIndexFormat = c.strip;
      if (c.depth) {
        const d = c.depth;
        desc.depthStencil = {
          format: d.fmt,
          depthWriteEnabled: !!d.dw,
          depthCompare: d.dc,
          stencilFront: { compare: d.fc, failOp: d.ff, passOp: d.fp, depthFailOp: d.fd },
          stencilBack: { compare: d.bc, failOp: d.bf, passOp: d.bp, depthFailOp: d.bd },
          stencilReadMask: d.rm, stencilWriteMask: d.wm, stencilReference: d.ref,
          depthBias: d.bias, depthBiasSlopeScale: d.slope, depthBiasClamp: d.clamp,
        };
      }
      pipe = device.createRenderPipeline(desc);
    } catch (e) {
      reportError('pipeline ' + c.id + ' createRenderPipeline threw: ' + e);
    }
    const err = await device.popErrorScope();
    if (err || !pipe) {
      stats.pipeErrors++;
      if (stats.pipeErrors <= 24)
        log('C2 PRESENTER: pipeline ' + c.id + ' failed (' + c.vs + ' + ' + c.fs + ', topo=' + c.topo + ', targets=' +
          JSON.stringify(c.targets) + ', depth=' + JSON.stringify(c.depth || null) + ', layout=' + JSON.stringify(c.layout) + '): ' + (err ? err.message : 'no pipe'));
      pipelines.set(c.id, null);
      return;
    }
    pipelines.set(c.id, {
      id: c.id, pipe, layouts, layout: c.layout, dummy: c.dummy, vbs, targets,
      vs: c.vs, fs: c.fs, rt: !!c.rt, emptyGroups: new Map(),
    });
    if (stats.pipes <= 200) log('C2 PRESENTER: built pipe ' + c.id + ' ' + c.vs.slice(0, 6) + '/' + c.fs.slice(0, 6) + ' topo=' + c.topo + ' cull=' + c.cull +
        ' front=' + c.front + ' targets=' + JSON.stringify(c.targets) + ' depth=' + (c.depth ? (c.depth.fmt + ' dw=' + c.depth.dw + ' dc=' + c.depth.dc) : 'none') +
        ' vbs=' + JSON.stringify(c.vbs) + ' attrs=' + JSON.stringify(c.attrs) + ' layout=' + JSON.stringify(c.layout.map(e => e.k + ':' + e.g + ':' + e.b + (e.st ? ':' + e.st + ':' + e.dim : ''))));
  }

  // ---- command handlers ---------------------------------------------------------------------------------
  function handleShader(c) {
    shaderCode.set(c.hash, c.code);
    stats.shaders++;
  }

  function handleTex(c) {
    const old = textures.get(c.id);
    if (old) {
      log('C2 PRESENTER: RECREATE tex ' + c.id + ' old=' + old.w + 'x' + old.h + 'x' + old.layers + ' m' + old.mips + ' ' + old.fmt + ' full=' + old.full + ' new=' + c.w + 'x' + c.h + 'x' + (c.dim === '3d' ? c.d : c.layers) + ' m' + c.mips + ' ' + c.fmt + ' full=' + !!c.full + ' at present ' + stats.presents);
      if (pass) endPass();
      submitEnc();            // flush any recorded commands that may still reference the old texture
      flushPendingClears(c.id);
      for (const k of Array.from(views.keys())) if (k.startsWith(c.id + '|')) views.delete(k);
      for (const k of Array.from(pendingClears.keys())) if (k.startsWith(c.id + '|')) pendingClears.delete(k);
      {
        const dm = depthMirrors.get(c.id);
        if (dm) {
          depthMirrors.delete(c.id);
          const oldDm = dm.tex;
          if (oldDm) device.queue.onSubmittedWorkDone().then(() => { try { oldDm.destroy(); } catch (_) {} }, () => {});
        }
      }
      for (const k of Array.from(readSnapshots.keys())) if (k.startsWith(c.id + '|')) {
        const s = readSnapshots.get(k);
        readSnapshots.delete(k);
        if (s) device.queue.onSubmittedWorkDone().then(() => { try { s.tex.destroy(); } catch (_) {} }, () => {});
      }
      // A resource-table slot may still reference the old view: keep it alive until the slot is updated.
      if (!tableSlotKeys.has(c.id)) {
        const oldTex = old.tex;
        device.queue.onSubmittedWorkDone().then(() => { try { oldTex.destroy(); } catch (_) {} }, () => {});
      }
      textures.delete(c.id);
    }
    let usage;
    if (BLOCK_COMPRESSED.test(c.fmt)) usage = GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST;
    else if (c.full) {
      usage = GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC;
      if (STORAGE_FORMATS.has(c.fmt)) usage |= GPUTextureUsage.STORAGE_BINDING;
    } else {
      usage = GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.COPY_SRC;
    }
    const depthOrLayers = c.dim === '3d' ? c.d : c.layers;
    let tex;
    try {
      const desc = {
        label: 'nvn tex ' + c.id + ' ' + c.fmt,
        size: { width: c.w, height: c.h, depthOrArrayLayers: Math.max(1, depthOrLayers) },
        format: c.fmt, mipLevelCount: c.mips, sampleCount: 1, dimension: c.dim, usage,
      };
      if (/-srgb$/.test(c.fmt) && !/^bc/.test(c.fmt)) desc.viewFormats = [c.fmt.replace(/-srgb$/, '')];
      tex = device.createTexture(desc);
    } catch (e) {
      reportError('createTexture ' + c.id + ' ' + c.w + 'x' + c.h + 'x' + depthOrLayers + ' ' + c.fmt + ' mips=' + c.mips + ' dim=' + c.dim + ' full=' + !!c.full + ': ' + e);
      return;
    }
    textures.set(c.id, { tex, w: c.w, h: c.h, d: c.d || 1, layers: c.layers, mips: c.mips, fmt: c.fmt, dim: c.dim, full: !!c.full && !BLOCK_COMPRESSED.test(c.fmt), gen: ++texGen });
  }

  // A GPUResourceTable slot becomes reusable only after the commands that referenced its previous content have
  // completed (Dawn marks a slot busy on update and clears that only via remove + queue completion). The game
  // recycles NVN texture/sampler ids, so a slot may need to be replaced many times: flush prior recorded work,
  // remove the old binding, wait for completion, then update.
  async function tableSet(slot, resource, key, kind) {
    if (!resourceTable) return false;
    if (tableSlotKeys.get(slot) === key) return true;
    for (let attempt = 0; attempt < 5; attempt++) {
      if (attempt > 0) {
        submitEnc();
        try { resourceTable.remove(slot); } catch (e) { /* slot may already be vacant */ }
        try { await device.queue.onSubmittedWorkDone(); } catch (e) {
          reportError('table wait for slot ' + slot + ': ' + e);
          return false;
        }
      }
      try {
        resourceTable.update(slot, resource);
        tableSlotKeys.set(slot, key);
        if (kind === 't') stats.tableTex++; else stats.tableSmp++;
        if (attempt > 0 && stats.tableRecycles !== undefined && stats.tableRecycles < 8) {
          stats.tableRecycles++;
          log('C2 PRESENTER: table slot ' + slot + ' recycled in ' + attempt + ' wait(s) key=' + key);
        }
        return true;
      } catch (e) {
        stats.tableErr++;
        if (stats.tableErr <= 10 || attempt === 4) log('C2 PRESENTER: resourceTable.update(' + slot + ') failed: ' + String(e).slice(0, 120) + ' attempt=' + attempt + ' key=' + key);
      }
    }
    reportError('table slot ' + slot + ' could not be updated key=' + key);
    return false;
  }

  async function handleTableTex(c) {
    if (!resourceTable) return;
    const rec = textures.get(c.id);
    if (!rec) return;
    syncStorageMirror(c.id | 0);
    if (c.id >= 61440) { reportError('table texture id ' + c.id + ' collides with sampler slots'); return; }
    const dim = c.dim || '2d';
    if (!rec.full) {
      let layers = 1;
      if (dim === 'cube') { if (rec.layers < 6) return; layers = 6; }
      const view = getView(c.id, 0, rec.mips, 0, layers, dim);
      if (!view) return;
      await tableSet(c.id, view, 't:' + c.id + ':' + rec.gen, 't');
      return;
    }
    // full-usage texture (render target): mirror it into a sample-only texture for the resource table
    const mkey = c.id + '|' + rec.w + '|' + rec.h + '|' + rec.d + '|' + rec.layers + '|' + rec.mips + '|' + rec.fmt;
    let m = mirrors.get(c.id);
    if (!m || m.key !== mkey) {
      const size = rec.dim === '3d' ? { width: rec.w, height: rec.h, depthOrArrayLayers: rec.d }
                                     : { width: rec.w, height: rec.h, depthOrArrayLayers: Math.max(1, rec.layers) };
      let texM;
      try {
        const descM = {
          label: 'nvn table mirror ' + c.id, size, format: rec.fmt, mipLevelCount: rec.mips, sampleCount: 1,
          dimension: rec.dim === '3d' ? '3d' : '2d', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
        };
        if (/-srgb$/.test(rec.fmt) && !/^bc/.test(rec.fmt)) descM.viewFormats = [rec.fmt.replace(/-srgb$/, '')];
        texM = device.createTexture(descM);
      } catch (e) { reportError('mirror create ' + c.id + ' ' + rec.fmt + ': ' + e); return; }
      let v;
      try {
        const layerCount = dim === 'cube' ? 6 : dim === '3d' ? 1 : 1;
        v = texM.createView({ dimension: dim, baseMipLevel: 0, mipLevelCount: rec.mips, baseArrayLayer: 0, arrayLayerCount: layerCount });
      } catch (e) { reportError('mirror view ' + c.id + ' dim=' + dim + ': ' + e); return; }
      m = { key: mkey, tex: texM, view: v };
      mirrors.set(c.id, m);
      stats.mirrors++;
      const ok = await tableSet(c.id, v, 'm:' + c.id + ':' + mkey, 't');
      if (!ok) return;
    }
    // refresh the mirror content from the full texture (queued before the draw that needs it)
    if (pass) endPass();
    ensureEnc();
    try {
      const layers = Math.max(1, rec.layers), mips = Math.max(1, rec.mips);
      for (let mip = 0; mip < mips; mip++) {
        const mw = Math.max(1, rec.w >> mip), mh = Math.max(1, rec.h >> mip);
        if (rec.dim === '3d') {
          const md = Math.max(1, rec.d >> mip);
          enc.copyTextureToTexture({ texture: rec.tex, mipLevel: mip, origin: { x: 0, y: 0, z: 0 } },
            { texture: m.tex, mipLevel: mip, origin: { x: 0, y: 0, z: 0 } }, { width: mw, height: mh, depthOrArrayLayers: md });
        } else {
          for (let layer = 0; layer < layers; layer++)
            enc.copyTextureToTexture({ texture: rec.tex, mipLevel: mip, origin: { x: 0, y: 0, z: layer } },
              { texture: m.tex, mipLevel: mip, origin: { x: 0, y: 0, z: layer } }, { width: mw, height: mh, depthOrArrayLayers: 1 });
        }
      }
    } catch (e) { reportError('mirror copy ' + c.id + ': ' + e); }
  }

  async function handleTableSmp(c) {
    if (!resourceTable) return;
    const smp = getSampler(c.smp || []);
    if (!smp) return;
    await tableSet(c.slot | 0, smp, 's:' + (c.smp || []).join('|'), 'sm');
  }

  function handleUpload(c, bin) {
    const rec = textures.get(c.id);
    if (!rec) { reportError('upload to missing texture ' + c.id); return; }
    if (BLOCK_COMPRESSED.test(rec.fmt) && c.mip !== 0) { stats.uploads++; return; }
    flushPendingClears(c.id);
    if (c.off + c.len > bin.byteLength) { reportError('upload out of bounds for texture ' + c.id); return; }
    const data = new Uint8Array(bin, c.off, c.len);
    const depthOrArrayLayers = Math.max(1, c.d * c.layers);
    const layout = { offset: 0, bytesPerRow: c.bpr, rowsPerImage: c.rpi };
    let cw = c.w, ch = c.h;
    if (BLOCK_COMPRESSED.test(rec.fmt)) { cw = rec.w; ch = rec.h; }
    if (!BLOCK_COMPRESSED.test(rec.fmt) && c.layers === 1 && c.d === 1) { /* still fine to pass rpi */ }
    try {
      device.queue.writeTexture(
        { texture: rec.tex, mipLevel: c.mip, origin: { x: 0, y: 0, z: 0 } }, data, layout,
        { width: cw, height: ch, depthOrArrayLayers });
      stats.uploads++;
      stats.uploadBytes += c.len;
      if (stats.uploads <= 4) log('C2 PRESENTER: upload tex ' + c.id + ' mip ' + c.mip + ' ' + c.w + 'x' + c.h + ' layers=' + c.layers + ' d=' + c.d + ' fmt=' + rec.fmt + ' bytes=' + c.len + ' bpr=' + c.bpr + ' rpi=' + c.rpi);
    } catch (e) {
      reportError('writeTexture ' + c.id + ' mip ' + c.mip + ': ' + e);
    }
  }

  function handleWriteTex(c, bin) {
    const rec = textures.get(c.id);
    if (!rec) { reportError('writetex missing texture ' + c.id); return; }
    if (c.off + c.len > bin.byteLength) { reportError('writetex out of bounds tex ' + c.id); return; }
    const key = vkey(c.id, c.mip, 1, c.z, 1, '2d');
    if (pass && passViewKeys.has(key)) { endPass(); submitEnc(); }
    const data = new Uint8Array(bin, c.off, c.len);
    try {
      device.queue.writeTexture(
        { texture: rec.tex, mipLevel: c.mip, origin: { x: c.x | 0, y: c.y | 0, z: c.z | 0 } }, data,
        { offset: 0, bytesPerRow: c.bpr, rowsPerImage: c.rpi },
        { width: c.w, height: c.h, depthOrArrayLayers: c.layers });
      stats.writetex = (stats.writetex || 0) + 1;
      if (!stats.writetexLogged) { stats.writetexLogged = true; log('C2 PRESENTER: writetex first tex ' + c.id + ' mip ' + c.mip + ' origin ' + c.x + ',' + c.y + ',' + c.z + ' ' + c.w + 'x' + c.h + ' bpr=' + c.bpr + ' rpi=' + c.rpi + ' bytes=' + c.len); }
    } catch (e) {
      stats.writetexErr = (stats.writetexErr || 0) + 1;
      if (stats.writetexErr <= 4) reportError('writeTexture(region) ' + c.id + ': ' + e);
    }
  }

  function handleCopyTex(c) {
    const srec = textures.get(c.src), drec = textures.get(c.dst);
    if (!srec || !drec) return;
    flushPendingClears(c.src);
    flushPendingClears(c.dst);
    if (pass) endPass();
    ensureEnc();
    try {
      const s3d = srec.dim === '3d', d3d = drec.dim === '3d';
      const layers = d3d ? Math.max(1, c.d | 0) : Math.max(1, c.layers | 0);
      const so = { x: c.sx, y: c.sy, z: s3d ? c.sz : (srec.layers > 1 ? c.slayer : 0) };
      const dorig = { x: c.dx, y: c.dy, z: d3d ? c.dz : (drec.layers > 1 ? c.dlayer : 0) };
      enc.copyTextureToTexture({ texture: srec.tex, mipLevel: c.smip, origin: so }, { texture: drec.tex, mipLevel: c.dmip, origin: dorig },
        { width: c.w, height: c.h, depthOrArrayLayers: layers });
      stats.copies = (stats.copies || 0) + 1;
      if (!stats.copySeen) stats.copySeen = new Set();
      const ck = c.src + '->' + c.dst + ' ' + c.w + 'x' + c.h + ' mip' + c.smip + '->' + c.dmip;
      if (!stats.copySeen.has(ck) && stats.copySeen.size < 30) { stats.copySeen.add(ck); log('C2 PRESENTER: copytex ' + ck); }
    } catch (e) {
      stats.copyErr = (stats.copyErr || 0) + 1;
      if (stats.copyErr <= 4) reportError('copyTextureToTexture ' + c.src + '->' + c.dst + ': ' + e);
    }
  }

  function handleCopyTexRs(c) {
    const srec = textures.get(c.src), drec = textures.get(c.dst);
    if (!srec || !drec) { reportError('copytexrs missing texture ' + c.src + '->' + c.dst); return; }
    if (pass) endPass();
    ensureEnc();
    const sampler = getSampler(c.linear ? ['linear', 'linear', 'nearest', 'clamp-to-edge', 'clamp-to-edge', 'clamp-to-edge', 0, 32, 1, 'none']
                                        : ['nearest', 'nearest', 'nearest', 'clamp-to-edge', 'clamp-to-edge', 'clamp-to-edge', 0, 32, 1, 'none']);
    const layers = Math.max(1, c.layers | 0);
    const smw = Math.max(1, srec.w >> (c.smip | 0)), smh = Math.max(1, srec.h >> (c.smip | 0));
    let u0 = c.sx / smw, v0 = c.sy / smh, u1 = (c.sx + c.sw) / smw, v1 = (c.sy + c.sh) / smh;
    if (c.mx) { const t = u0; u0 = u1; u1 = t; }
    if (c.my) { const t = v0; v0 = v1; v1 = t; }
    const rectBuf = makeBuffer(new Float32Array([u0, v0, u1, v1]), GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 16);
    const depthSrc = !!c.sdepth || /^depth/.test(srec.fmt || '');
    const depthDst = /^depth/.test(drec.fmt || '');
    for (let layer = 0; layer < layers; layer++) {
      const sv = getView(c.src, c.smip, 1, (c.slayer | 0) + layer, 1, '2d');
      const dv = depthSrc && depthDst ? getDepthMirrorView(c.dst, c.dmip, 1, (c.dlayer | 0) + layer, 1, '2d', true)
                                      : getView(c.dst, c.dmip, 1, (c.dlayer | 0) + layer, 1, '2d');
      if (!sv || !dv) { reportError('copytexrs views ' + c.src + '->' + c.dst); continue; }
      let pipe, entries;
      if (depthSrc) {
        pipe = getDepthCopyPipeline(depthDst ? 'r32float' : drec.fmt, !!c.linear);
        if (!pipe) continue;
        entries = [{ binding: 0, resource: sv }, { binding: 1, resource: { buffer: rectBuf } }];
      } else {
        pipe = getCopyBlitPipeline(drec.fmt);
        if (!pipe) continue;
        entries = [{ binding: 0, resource: sv }, { binding: 1, resource: sampler }, { binding: 2, resource: { buffer: rectBuf } }];
      }
      try {
        const bg = device.createBindGroup({ layout: pipe.getBindGroupLayout(0), entries });
        const rp = enc.beginRenderPass({ colorAttachments: [{ view: dv, loadOp: 'load', storeOp: 'store' }] });
        rp.setViewport(c.dx, c.dy, c.dw, c.dh, 0, 1);
        rp.setScissorRect(c.dx, c.dy, c.dw, c.dh);
        rp.setPipeline(pipe); rp.setBindGroup(0, bg); rp.draw(3, 1, 0, 0); rp.end();
      } catch (e) { reportError('copytexrs pass ' + c.src + '->' + c.dst + ': ' + e); }
    }
    stats.copyResize = (stats.copyResize || 0) + 1;
    const ck = 'rs ' + c.src + '->' + c.dst + ' ' + c.sw + 'x' + c.sh + '->' + c.dw + 'x' + c.dh + ' sdepth=' + depthSrc + ' lin=' + !!c.linear + ' dstfmt=' + drec.fmt;
    if (!stats.copyRsSeen) stats.copyRsSeen = new Set();
    if (!stats.copyRsSeen.has(ck) && stats.copyRsSeen.size < 16) { stats.copyRsSeen.add(ck); log('C2 PRESENTER: copytexrs ' + ck); }
  }

  function handleColClear(c) {
    const layers = Math.max(1, c.layers | 0);
    for (let i = 0; i < layers; i++) {
      const key = vkey(c.id, c.mip, 1, c.layer + i, 1, '2d');
      if (pass && passViewKeys.has(key)) { endPass(); submitEnc(); }
      pendingClears.set(key, { kind: 'c', r: c.r, g: c.g, b: c.b, a: c.a });
    }
  }
  function handleDepthClear(c) {
    const key = vkey(c.id, c.mip, 1, c.layer, 1, '2d');
    if (pass && passViewKeys.has(key)) { endPass(); submitEnc(); }
    pendingClears.set(key, { kind: 'd', depth: c.depth, stencil: c.stencil, hd: !!c.hd, hs: !!c.hs });
  }

  function makeBuffer(data, usage, size) {
    const sz = Math.max(16, size);
    const buf = device.createBuffer({ size: sz, usage });
    encBuffers.push(buf);
    if (data && data.length) device.queue.writeBuffer(buf, 0, data);
    return buf;
  }

  function getStorageBuffer(key, size, bin, off, len) {
    size = Math.max(16, Math.ceil((size | 0) / 4) * 4);
    let rec = gbufs.get(key);
    if (rec && rec.cap < size) {
      if (pass) endPass();
      ensureEnc();
      const newCap = Math.max(size, rec.cap * 2, 65536);
      const nb = device.createBuffer({ label: 'nvn ssbo grow ' + key, size: newCap, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC });
      try { enc.copyBufferToBuffer(rec.buf, 0, nb, 0, rec.cap); } catch (e) { reportError('ssbo grow copy ' + key + ': ' + e); }
      encBuffers.push(rec.buf);
      rec = { buf: nb, cap: newCap };
      gbufs.set(key, rec);
    }
    if (!rec) {
      const cap = Math.max(size, 65536);
      const buf = device.createBuffer({ label: 'nvn ssbo ' + key, size: cap, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC });
      rec = { buf, cap };
      gbufs.set(key, rec);
      stats.gbufs = (stats.gbufs || 0) + 1;
    }
    if (off !== undefined && len > 0) {
      if (off + len > bin.byteLength) { stats.drawsSkipped++; stats.lastDrawError = 'persistent storage upload oob'; return null; }
      try { device.queue.writeBuffer(rec.buf, 0, new Uint8Array(bin, off, len)); } catch (e) { reportError('ssbo upload ' + key + ': ' + e); return null; }
    }
    return rec;
  }

  const MIRROR_BLIT_WGSL = `
struct VsOut { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs(@builtin(vertex_index) vi: u32) -> VsOut {
  var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
  var o: VsOut;
  o.pos = vec4f(p[vi], 0.0, 1.0);
  o.uv = vec2f((p[vi].x + 1.0) * 0.5, 1.0 - (p[vi].y + 1.0) * 0.5);
  return o;
}
@group(0) @binding(0) var src_tex: texture_2d<f32>;
@group(0) @binding(1) var src_smp: sampler;
@fragment fn fs(in: VsOut) -> @location(0) vec4f {
  return textureSample(src_tex, src_smp, in.uv);
}`;
  function getDepthRectBuf() {
    if (!depthRectBuf) {
      depthRectBuf = device.createBuffer({ label: 'nvn depth resolve rect', size: 16, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
      device.queue.writeBuffer(depthRectBuf, 0, new Float32Array([0, 0, 1, 1]));
    }
    return depthRectBuf;
  }
  function ensureDepthMirror(id) {
    const trec = textures.get(id);
    if (!trec) return null;
    let m = depthMirrors.get(id);
    const mkey = trec.w + 'x' + trec.h + 'x' + trec.d + 'x' + trec.layers + 'x' + trec.mips + '|' + trec.dim;
    if (m && m.key === mkey) return m;
    if (m) { const old = m.tex; m.tex = null; device.queue.onSubmittedWorkDone().then(() => { try { old.destroy(); } catch (_) {} }, () => {}); }
    const layers = Math.max(1, trec.dim === '3d' ? (trec.d || 1) : (trec.layers || 1));
    let tex;
    try {
      tex = device.createTexture({
        label: 'nvn depth mirror ' + id, size: { width: trec.w, height: trec.h, depthOrArrayLayers: layers },
        format: 'r32float', mipLevelCount: Math.max(1, trec.mips || 1), sampleCount: 1,
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST,
      });
    } catch (e) { reportError('depth mirror create ' + id + ': ' + e); return null; }
    m = { key: mkey, tex, w: trec.w, h: trec.h, layers, mips: Math.max(1, trec.mips || 1), views: new Map() };
    depthMirrors.set(id, m);
    stats.depthMirrors = (stats.depthMirrors || 0) + 1;
    if (stats.depthMirrors <= 30) log('C2 PRESENTER: depth mirror tex ' + id + ' ' + trec.w + 'x' + trec.h + 'x' + layers + ' mips=' + Math.max(1, trec.mips || 1));
    return m;
  }
  function getDepthMirrorView(id, mip, mips, layer, layers, dim, single) {
    const m = ensureDepthMirror(id);
    if (!m) return null;
    const baseMip = Math.max(0, Math.min(m.mips - 1, mip | 0));
    const mipCount = single ? 1 : Math.max(1, Math.min(m.mips - baseMip, (mips | 0) || (m.mips - baseMip)));
    const baseLayer = Math.max(0, Math.min(m.layers - 1, layer | 0));
    let layerCount = Math.max(1, Math.min(m.layers - baseLayer, (layers | 0) || 1));
    if (dim === '2d' || dim === '3d') layerCount = 1;
    const key = baseMip + '|' + mipCount + '|' + baseLayer + '|' + layerCount + '|' + dim;
    let v = m.views.get(key);
    if (!v) {
      try {
        v = m.tex.createView({ dimension: dim, baseMipLevel: baseMip, mipLevelCount: mipCount, baseArrayLayer: dim === '3d' ? 0 : baseLayer, arrayLayerCount: dim === '3d' ? 1 : layerCount });
      } catch (e) { reportError('depth mirror view ' + id + ' ' + key + ': ' + e); return null; }
      m.views.set(key, v);
    }
    return v;
  }
  function encodeDepthResolve(e, id, mip, layer) {
    if (!depthMirrors.has(id)) return false;
    const trec = textures.get(id);
    if (!trec) return false;
    const sv = getView(id, mip, 1, layer, 1, '2d');
    const dv = getDepthMirrorView(id, mip, 1, layer, 1, '2d', true);
    if (!sv || !dv) return false;
    const pipe = getDepthCopyPipeline('r32float', false);
    if (!pipe) return false;
    try {
      const bg = device.createBindGroup({ layout: pipe.getBindGroupLayout(0), entries: [{ binding: 0, resource: sv }, { binding: 1, resource: { buffer: getDepthRectBuf() } }] });
      const rp = e.beginRenderPass({ colorAttachments: [{ view: dv, loadOp: 'clear', storeOp: 'store', clearValue: { r: 0, g: 0, b: 0, a: 0 } }] });
      rp.setPipeline(pipe); rp.setBindGroup(0, bg); rp.draw(3, 1, 0, 0); rp.end();
    } catch (err) { reportError('depth resolve ' + id + ': ' + err); return false; }
    stats.depthResolves = (stats.depthResolves || 0) + 1;
    return true;
  }

  function getCopyBlitPipeline(dstFmt) {
    const key = 'c|' + dstFmt;
    let p = mirrorBlitPipes.get(key);
    if (p !== undefined) return p;
    try {
      const mod = device.createShaderModule({ label: 'nvn copy blit ' + dstFmt, code: COPY_BLIT_WGSL });
      p = device.createRenderPipeline({
        label: 'nvn copy blit ' + dstFmt, layout: 'auto',
        vertex: { module: mod, entryPoint: 'vs' },
        fragment: { module: mod, entryPoint: 'fs', targets: [{ format: dstFmt }] },
        primitive: { topology: 'triangle-list' },
      });
    } catch (e) { reportError('copy blit pipeline ' + dstFmt + ': ' + e); p = null; }
    mirrorBlitPipes.set(key, p);
    return p;
  }
  function getDepthCopyPipeline(dstFmt, linear) {
    const key = 'd|' + dstFmt + '|' + (linear ? 1 : 0);
    let p = mirrorBlitPipes.get(key);
    if (p !== undefined) return p;
    try {
      const mod = device.createShaderModule({ label: 'nvn depth copy ' + key, code: DEPTH_COPY_WGSL(linear) });
      p = device.createRenderPipeline({
        label: 'nvn depth copy ' + key, layout: 'auto',
        vertex: { module: mod, entryPoint: 'vs' },
        fragment: { module: mod, entryPoint: 'fs', targets: [{ format: dstFmt }] },
        primitive: { topology: 'triangle-list' },
      });
    } catch (e) { reportError('depth copy pipeline ' + key + ': ' + e); p = null; }
    mirrorBlitPipes.set(key, p);
    return p;
  }

  function getMirrorBlitPipeline(dstFmt) {
    let p = mirrorBlitPipes.get(dstFmt);
    if (p) return p;
    try {
      const mod = device.createShaderModule({ label: 'nvn mirror blit ' + dstFmt, code: MIRROR_BLIT_WGSL });
      p = device.createRenderPipeline({
        label: 'nvn mirror blit ' + dstFmt,
        layout: 'auto',
        vertex: { module: mod, entryPoint: 'vs' },
        fragment: { module: mod, entryPoint: 'fs', targets: [{ format: dstFmt }] },
        primitive: { topology: 'triangle-list' },
      });
    } catch (e) { reportError('mirror blit pipeline ' + dstFmt + ': ' + e); p = null; }
    mirrorBlitPipes.set(dstFmt, p);
    return p;
  }

  function getStorageMirror(id, mirrorFmt, mip, layer, dim) {
    const trec = textures.get(id);
    if (!trec) return null;
    let m = storageMirrors.get(id);
    const mkey = mirrorFmt + '|' + trec.w + 'x' + trec.h + 'x' + trec.d + 'x' + trec.layers + 'x' + trec.mips + '|' + trec.dim;
    if (!m || m.key !== mkey) {
      if (pass) endPass();
      if (m) { try { m.tex.destroy(); } catch (_) {} }
      const layers = Math.max(1, trec.dim === '3d' ? (trec.d || 1) : (trec.layers || 1));
      let tex;
      try {
        tex = device.createTexture({
          label: 'nvn storage mirror ' + id + ' ' + mirrorFmt,
          size: { width: trec.w, height: trec.h, depthOrArrayLayers: layers },
          format: mirrorFmt, mipLevelCount: Math.max(1, Math.min(trec.mips || 1, 16)), sampleCount: 1,
          dimension: trec.dim === '3d' ? '3d' : '2d',
          usage: GPUTextureUsage.STORAGE_BINDING | GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST,
        });
      } catch (e) { reportError('storage mirror create ' + id + ' ' + mirrorFmt + ': ' + e); return null; }
      m = { key: mkey, tex, fmt: mirrorFmt, w: trec.w, h: trec.h, layers, mips: Math.max(1, Math.min(trec.mips || 1, 16)), dim: trec.dim, views: new Map(), dirty: false, dirtyMips: new Set() };
      storageMirrors.set(id, m);
      stats.storageMirrors = (stats.storageMirrors || 0) + 1;
      log('C2 PRESENTER: storage mirror tex ' + id + ' actual=' + trec.fmt + ' mirror=' + mirrorFmt + ' ' + trec.w + 'x' + trec.h + 'x' + layers);
    }
    const vk = mip + '|' + layer + '|' + dim;
    let v = m.views.get(vk);
    if (!v) {
      try {
        const d = { dimension: dim, baseMipLevel: Math.max(0, Math.min(m.mips - 1, mip | 0)), mipLevelCount: 1, baseArrayLayer: 0, arrayLayerCount: 1 };
        if (dim !== '3d') { d.baseArrayLayer = Math.max(0, Math.min(m.layers - 1, layer | 0)); }
        if (dim === 'cube') d.arrayLayerCount = 6;
        else if (dim === '2d-array' || dim === 'cube-array') d.arrayLayerCount = Math.max(1, m.layers - d.baseArrayLayer);
        v = m.tex.createView(d);
      } catch (e) { reportError('storage mirror view ' + id + ' ' + vk + ': ' + e); return null; }
      m.views.set(vk, v);
    }
    return v;
  }

  function syncStorageMirror(id) {
    const m = storageMirrors.get(id);
    if (!m || !m.dirty || !m.dirtyMips || !m.dirtyMips.size) return;
    const mips = Array.from(m.dirtyMips);
    m.dirty = false;
    m.dirtyMips.clear();
    const trec = textures.get(id);
    if (!trec) return;
    if (pass) endPass();
    ensureEnc();
    const pipe = getMirrorBlitPipeline(trec.fmt);
    if (!pipe) return;
    const layers = Math.max(1, Math.min(trec.dim === '3d' ? (trec.d || 1) : (trec.layers || 1), m.layers));
    for (const mip of mips) {
      if (mip < 0 || mip >= m.mips || mip >= (trec.mips || 1)) continue;
      for (let layer = 0; layer < layers; layer++) {
        let sv, dv;
        try {
          sv = m.tex.createView({ dimension: '2d', baseMipLevel: mip, mipLevelCount: 1, baseArrayLayer: layer, arrayLayerCount: 1 });
          dv = trec.tex.createView({ dimension: '2d', baseMipLevel: mip, mipLevelCount: 1, baseArrayLayer: layer, arrayLayerCount: 1 });
        } catch (e) { reportError('storage mirror blit views ' + id + ' mip ' + mip + ' layer ' + layer + ': ' + e); continue; }
        let bg;
        try {
          bg = device.createBindGroup({ layout: pipe.getBindGroupLayout(0), entries: [{ binding: 0, resource: sv }, { binding: 1, resource: blitSampler }] });
        } catch (e) { reportError('storage mirror blit bg ' + id + ': ' + e); continue; }
        try {
          const rp = enc.beginRenderPass({ colorAttachments: [{ view: dv, loadOp: 'clear', storeOp: 'store', clearValue: { r: 0, g: 0, b: 0, a: 0 } }] });
          rp.setPipeline(pipe);
          rp.setBindGroup(0, bg);
          rp.draw(3, 1, 0, 0);
          rp.end();
        } catch (e) { reportError('storage mirror blit pass ' + id + ': ' + e); continue; }
      }
    }
    stats.mirrorSyncs = (stats.mirrorSyncs || 0) + 1;
  }

  // Read+write storage textures are split by the runtime into a write-only storage binding plus a sampled binding at
  // another binding number.  WebGPU forbids binding the same texture subresource as both sampled and writable in one
  // compute pass, so the sampled side reads a snapshot copied from the source texture just before the dispatch.
  const readSnapshots = new Map(); // "id|mip|layer" -> { tex, view, w, h, fmt }
  function getReadSnapshotView(bd) {
    const id = bd.id | 0, mip = bd.mip | 0, layer = bd.layer | 0;
    const s = readSnapshots.get(id + '|' + mip + '|' + layer);
    return s ? s.view : null;
  }
  function prepareReadSnapshots(binds) {
    for (const bd of (binds || [])) {
      if (!bd || !bd.rd || bd.id === undefined) continue;
      const id = bd.id | 0, mip = bd.mip | 0, layer = bd.layer | 0;
      const rec = textures.get(id);
      if (!rec) continue;
      if (rec.dim !== '2d' || /depth|stencil|^bc|^etc2|^astc|uint|sint/.test(rec.fmt)) continue;
      if (/^(rgba32|rg32|r32)/.test(rec.fmt)) continue;   // not filterable: layout sampleType "float" would reject the view
      const mw = Math.max(1, rec.w >> mip), mh = Math.max(1, rec.h >> mip);
      const k = id + '|' + mip + '|' + layer;
      let s = readSnapshots.get(k);
      if (!s || s.w !== mw || s.h !== mh || s.fmt !== rec.fmt) {
        if (s) { try { s.tex.destroy(); } catch (_) {} }
        let tex;
        try {
          tex = device.createTexture({
            label: 'nvn read snapshot ' + k, size: { width: mw, height: mh, depthOrArrayLayers: 1 },
            format: rec.fmt, mipLevelCount: 1, sampleCount: 1, dimension: '2d',
            usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST,
          });
          s = { tex, view: tex.createView({ dimension: '2d', baseMipLevel: 0, mipLevelCount: 1, baseArrayLayer: 0, arrayLayerCount: 1 }), w: mw, h: mh, fmt: rec.fmt };
        } catch (e) { reportError('read snapshot create ' + k + ' ' + rec.fmt + ': ' + e); continue; }
        readSnapshots.set(k, s);
        if ((stats.readSnapshots || 0) < 4) { stats.readSnapshots = (stats.readSnapshots || 0) + 1; log('C2 PRESENTER: read snapshot tex ' + k + ' ' + rec.fmt + ' ' + mw + 'x' + mh); }
      }
      if (pass) endPass();
      ensureEnc();
      try {
        enc.copyTextureToTexture({ texture: rec.tex, mipLevel: mip, origin: { x: 0, y: 0, z: layer } },
                                 { texture: s.tex, mipLevel: 0, origin: { x: 0, y: 0, z: 0 } }, { width: mw, height: mh, depthOrArrayLayers: 1 });
        stats.readSnapshotCopies = (stats.readSnapshotCopies || 0) + 1;
      } catch (e) {
        if ((stats.snapErr || 0) < 4) { stats.snapErr = (stats.snapErr || 0) + 1; reportError('read snapshot copy ' + k + ': ' + e); }
      }
    }
  }

  // Render passes need at least one attachment.  NVN draws whose fragment shader writes only storage images/buffers have
  // no render target at all; they run against a throwaway rgba8unorm attachment sized to the draw's viewport/scissor.
  const dummyTargets = new Map();
  function getDummyTargetView(w, h) {
    const W = Math.max(1, Math.min(8192, Math.ceil(w))), H = Math.max(1, Math.min(8192, Math.ceil(h)));
    const key = W + 'x' + H;
    let d = dummyTargets.get(key);
    if (!d) {
      try {
        const tex = device.createTexture({
          label: 'nvn zero-target attachment ' + key, size: { width: W, height: H, depthOrArrayLayers: 1 },
          format: 'rgba8unorm', mipLevelCount: 1, sampleCount: 1, usage: GPUTextureUsage.RENDER_ATTACHMENT,
        });
        d = { tex, view: tex.createView() };
      } catch (e) { reportError('zero-target attachment ' + key + ': ' + e); return null; }
      dummyTargets.set(key, d);
    }
    return d.view;
  }

  function describeBinds(binds) {
    return (binds || []).map(b => b.g + ':' + b.b + '=' + (b.id !== undefined ? ('t' + b.id) : (b.z ? 'z' : (b.sup ? 'sup' : (b.drv ? ('drv' + (b.off !== undefined ? ('+' + b.off + '/' + b.len) : '')) : (b.sm ? 'sm' : (b.addr ? ('buf' + b.addr) : ('off' + b.off + '/' + b.len)))))))).join(' ');
  }

  function computeBindGroups(rec, binds, bin) {
    const groupsNeeded = rec.layouts.length;
    const bindsByGroup = new Map();
    for (const bd of (binds || [])) {
      if (!bindsByGroup.has(bd.g)) bindsByGroup.set(bd.g, []);
      bindsByGroup.get(bd.g).push(bd);
    }
    const bindGroups = [];
    for (let g = 0; g < groupsNeeded; g++) {
      const entries = [];
      const list = bindsByGroup.get(g) || [];
      for (const bd of list) {
        const le = rec.layout.find((e) => e.g === g && e.b === bd.b);
        if (!le) continue;
        let resource = null;
        if (le.k === 'u') {
          if (bd.sup) resource = { buffer: supportBuf, offset: 0, size: 65536 };
          else if (bd.drv) {
            if (bd.off !== undefined && bd.len > 0) {
              if (bd.off + bd.len > bin.byteLength) return { err: 'drv c0 oob' };
              const data = new Uint8Array(bin, bd.off, bd.len);
              const buf = makeBuffer(data, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 65536);
              resource = { buffer: buf, offset: 0, size: 65536 };
            } else resource = { buffer: driverBuf, offset: 0, size: 65536 };
          } else if (bd.z || bd.off === undefined) resource = { buffer: zeroUniform, offset: 0, size: 65536 };
          else {
            const len = Math.min(bd.len, 65536);
            if (bd.off + len > bin.byteLength) return { err: 'uniform oob' };
            const data = new Uint8Array(bin, bd.off, len);
            const buf = makeBuffer(data, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 65536);
            resource = { buffer: buf, offset: 0, size: 65536 };
          }
        } else if (le.k === 's') {
          if (bd.z || (bd.addr === undefined && bd.off === undefined)) resource = { buffer: zeroStorage, offset: 0, size: 65536 };
          else if (bd.addr !== undefined) {
            const size = Math.max(16, Math.ceil((bd.size | 0) / 4) * 4);
            const rec2 = getStorageBuffer(bd.addr, size, bin, bd.off, bd.len);
            if (!rec2) return { err: 'storage upload failed' };
            resource = { buffer: rec2.buf, offset: 0, size };
          } else {
            const len = bd.len;
            if (bd.off + len > bin.byteLength) return { err: 'storage oob' };
            const data = new Uint8Array(bin, bd.off, len);
            const size = bd.sread ? 65536 : Math.max(16, Math.ceil(len / 4) * 4);
            const buf = makeBuffer(data, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST, size);
            resource = { buffer: buf, offset: 0, size };
          }
        } else if (le.k === 'sm') {
          resource = getSampler(bd.sm || []);
          if (!resource) return { err: 'sampler' };
        } else if (le.k === 't') {
          let v = null;
          if (bd.rd) {
            v = getReadSnapshotView(bd);
          } else if (bd.id) {
            if (bd.dm) v = getDepthMirrorView(bd.id | 0, bd.mip, bd.mips, bd.layer, bd.layers, bd.dim, false);
            else if (bd.mir) v = getStorageMirror(bd.id | 0, bd.mfmt, bd.mip | 0, bd.layer | 0, bd.dim);
            else { syncStorageMirror(bd.id | 0); v = getView(bd.id, bd.mip, bd.mips, bd.layer, bd.layers, bd.dim); }
          }
          if (!v) v = getFallbackView(le);
          resource = v;
        } else if (le.k === 'stx') {
          let v = null;
          if (bd.id) {
            if (bd.mir) v = getStorageMirror(bd.id | 0, le.fmt, bd.mip, bd.layer, bd.dim);
            else v = getView(bd.id, bd.mip, 1, bd.layer, 1, bd.dim, le.fmt);
          }
          if (!v) v = getFallbackView(le);
          resource = v;
        }
        if (!resource) return { err: 'no resource for binding ' + g + ':' + bd.b };
        entries.push({ binding: bd.b, resource });
      }
      if (entries.length !== rec.layout.filter((e) => e.g === g).length) return { err: 'bind count mismatch g=' + g };
      try {
        const bg = device.createBindGroup({ label: 'nvn compute group ' + g, layout: rec.layouts[g], entries });
        bindGroups.push(bg);
      } catch (e) {
        return { err: 'createBindGroup g' + g + ': ' + String(e).slice(0, 160) };
      }
    }
    return { groups: bindGroups };
  }

  function handleDispatch(c, bin) {
    const rec = pipelines.get(c.pipe);
    if (!rec || !rec.compute) { stats.dispSkipped = (stats.dispSkipped || 0) + 1; return; }
    for (const bd of (c.binds || [])) if (bd && bd.id !== undefined) flushPendingClears(bd.id | 0);
    if (pass) endPass();
    ensureEnc();
    prepareReadSnapshots(c.binds);
    const br = computeBindGroups(rec, c.binds, bin);
    if (!br.err) {
      for (const bd of (c.binds || [])) if (bd && bd.mir && bd.wr && bd.id !== undefined) {
        const m = storageMirrors.get(bd.id | 0); if (m) { m.dirty = true; m.dirtyMips.add(bd.mip | 0); }
      }
    }
    if (br.err) {
      stats.dispSkipped = (stats.dispSkipped || 0) + 1;
      stats.lastDrawError = 'dispatch: ' + br.err;
      if ((stats.dispSkipped || 0) <= 6) reportError('dispatch pipe ' + c.pipe + ': ' + br.err);
      return;
    }
    try {
      let cp;
      try { cp = enc.beginComputePass(rec.rt && resourceTable ? { resourceTable } : {}); }
      catch (e) { cp = enc.beginComputePass({}); }
      cp.setPipeline(rec.pipe);
      for (let g = 0; g < br.groups.length; g++) cp.setBindGroup(g, br.groups[g]);
      cp.dispatchWorkgroups(Math.max(1, c.g[0] | 0), Math.max(1, c.g[1] | 0), Math.max(1, c.g[2] | 0));
      cp.end();
      stats.dispatches = (stats.dispatches || 0) + 1;
      stats.dispatchDrawn = (stats.dispatchDrawn || 0) + 1;
      if (stats.dispatches <= 6)
        log('C2 PRESENTER: dispatch #' + stats.dispatches + ' pipe ' + c.pipe + ' g=' + JSON.stringify(c.g) + ' cs=' + String(rec.cs).slice(0, 12) + ' binds=[' + describeBinds(c.binds) + ']');
    } catch (e) {
      stats.dispSkipped = (stats.dispSkipped || 0) + 1;
      stats.lastDrawError = 'dispatch: ' + e;
      if ((stats.dispSkipped || 0) <= 6) reportError('dispatch pipe ' + c.pipe + ' threw: ' + e);
    }
  }

  function handleDraw(d, bin) {
    const prec = pipelines.get(d.pipe);
    if (!prec) {
      stats.drawsSkipped++;
      if (!stats.missPipe) stats.missPipe = new Map();
      stats.missPipe.set(d.pipe, (stats.missPipe.get(d.pipe) || 0) + 1);
      return;
    }
    if (prec.compute) {
      stats.drawsSkipped++;
      stats.computeDrawMismatch = (stats.computeDrawMismatch || 0) + 1;
      return;
    }
    stats.draws++;
    // render target list: trim trailing nulls
    let rt = (d.rt || []).slice();
    while (rt.length && rt[rt.length - 1] === null) rt.pop();
    if (!stats.firstDraw) stats.firstDraw = {};
    if (!stats.firstDraw[d.pipe]) {
      stats.firstDraw[d.pipe] = 1;
      const bsum = (d.binds || []).map(b => b.g + ':' + b.b + '=' + (b.id !== undefined ? ('t' + b.id) : (b.z ? 'z' : (b.sup ? 'sup' : ((b.sm ? 'sm' : 'off' + b.off + '/' + b.len)))))).join(' ');
      log('C2 PRESENTER: firstdraw pipe ' + d.pipe + ' rt=' + JSON.stringify(rt) + ' dp=' + JSON.stringify(d.dp || null) + ' vp=' + JSON.stringify(d.vp) + ' sc=' + JSON.stringify(d.sc) + ' dr=' + JSON.stringify(d.dr) + ' vb=' + JSON.stringify((d.vb || []).map(v => v.slot + ':' + v.len)) + ' binds=[' + bsum + ']');
    }


    // bind groups
    const groupsNeeded = prec.layouts.length;
    const bindsByGroup = new Map();
    for (const bd of (d.binds || [])) {
      if (!bindsByGroup.has(bd.g)) bindsByGroup.set(bd.g, []);
      bindsByGroup.get(bd.g).push(bd);
    }
    const bindGroups = [];
    const drawBufs = [];
    for (let g = 0; g < groupsNeeded; g++) {
      const entries = [];
      const list = bindsByGroup.get(g) || [];
      for (const bd of list) {
        // find layout entry kind
        const le = prec.layout.find((e) => e.g === g && e.b === bd.b);
        if (!le) continue;
        let resource = null;
        if (le.k === 'u') {
          if (bd.sup) resource = { buffer: supportBuf, offset: 0, size: 65536 };
          else if (bd.drv) {
            if (bd.off !== undefined && bd.len > 0 && bd.off + bd.len <= bin.byteLength) {
              const buf = makeBuffer(new Uint8Array(bin, bd.off, bd.len), GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 65536);
              drawBufs.push(buf);
              resource = { buffer: buf, offset: 0, size: 65536 };
            } else resource = { buffer: driverBuf, offset: 0, size: 65536 };
          }
          else if (bd.z || bd.off === undefined) resource = { buffer: zeroUniform, offset: 0, size: 65536 };
          else {
            const len = Math.min(bd.len, 65536);
            if (bd.off + len > bin.byteLength) { stats.drawsSkipped++; stats.lastDrawError = 'uniform oob'; return; }
            const data = new Uint8Array(bin, bd.off, len);
            const buf = makeBuffer(data, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST, 65536);
            drawBufs.push(buf);
            resource = { buffer: buf, offset: 0, size: 65536 };
          }
        } else if (le.k === 's') {
          if (bd.z || (bd.addr === undefined && bd.off === undefined)) resource = { buffer: zeroStorage, offset: 0, size: 65536 };
          else if (bd.addr !== undefined) {
            const size = Math.max(16, Math.ceil((bd.size | 0) / 4) * 4);
            const recS = getStorageBuffer(bd.addr, size, bin, bd.off, bd.len);
            if (!recS) { stats.drawsSkipped++; stats.lastDrawError = 'persistent storage'; return; }
            resource = { buffer: recS.buf, offset: 0, size };
          } else {
            const len = bd.len;
            if (bd.off + len > bin.byteLength) { stats.drawsSkipped++; stats.lastDrawError = 'storage oob'; return; }
            const data = new Uint8Array(bin, bd.off, len);
            const size = bd.sread ? 65536 : Math.max(16, Math.ceil(len / 4) * 4);
            const buf = makeBuffer(data, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST, size);
            drawBufs.push(buf);
            resource = { buffer: buf, offset: 0, size };
          }
        } else if (le.k === 'sm') {
          resource = getSampler(bd.sm || []);
          if (!resource) { stats.drawsSkipped++; return; }
        } else if (le.k === 't') {
          let v = null;
          if (bd.id) {
            if (bd.dm) v = getDepthMirrorView(bd.id | 0, bd.mip, bd.mips, bd.layer, bd.layers, bd.dim, false);
            else { syncStorageMirror(bd.id | 0); v = getView(bd.id, bd.mip, bd.mips, bd.layer, bd.layers, bd.dim); }
          }
          if (!v) v = getFallbackView(le);
          resource = v;
        } else if (le.k === 'stx') {
          let v = null;
          if (bd.id) {
            if (bd.mir) v = getStorageMirror(bd.id | 0, le.fmt, bd.mip | 0, bd.layer | 0, bd.dim);
            else { syncStorageMirror(bd.id | 0); v = getView(bd.id, bd.mip, 1, bd.layer, 1, bd.dim, le.fmt); }
          }
          if (!v) v = getFallbackView(le);
          resource = v;
        }
        if (!resource) { stats.drawsSkipped++; return; }
        entries.push({ binding: bd.b, resource });
      }
      // Bind group must contain exactly the layout's bindings. Missing ones (should not happen) -> fill fallback.
      if (entries.length !== prec.layout.filter((e) => e.g === g).length) {
        stats.drawsSkipped++;
        stats.lastDrawError = 'bind count mismatch g=' + g;
        return;
      }
      let bg;
      try { bg = device.createBindGroup({ label: 'nvn draw group ' + g, layout: prec.layouts[g], entries }); }
      catch (e) { stats.drawsSkipped++; stats.lastDrawError = 'createBindGroup: ' + e; if (stats.drawsSkipped <= 6) reportError('createBindGroup pipe ' + d.pipe + ' g' + g + ': ' + e); return; }
      bindGroups.push(bg);
    }

    // vertex buffers
    const vbBufs = new Map();
    for (const vb of (d.vb || [])) {
      if (vb.off + vb.len > bin.byteLength) { stats.drawsSkipped++; stats.lastDrawError = 'vb oob'; return; }
      const data = new Uint8Array(bin, vb.off, vb.len);
      const buf = makeBuffer(data, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST, vb.len);
      vbBufs.set(vb.slot, { buf, size: vb.len });
    }
    let ibuf = null;
    if (d.ib) {
      if (d.ib.off + d.ib.len > bin.byteLength) { stats.drawsSkipped++; stats.lastDrawError = 'ib oob'; return; }
      const data = new Uint8Array(bin, d.ib.off, d.ib.len);
      ibuf = makeBuffer(data, GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST, d.ib.len);
    }

    // open/reuse render pass
    // Zero-target draws (storage-only fragment shaders) get their own render pass: one draw's storage output is often
    // sampled by the next draw, and WebGPU forbids a subresource being writable and read in the same pass scope.
    if (rt.length === 0 && !d.dp && pass) endPass();
    if (pass) {
      const sigKeys = [];
      for (let i = 0; i < rt.length; i++) sigKeys.push(rt[i] ? vkey(rt[i].id, rt[i].mip, 1, rt[i].layer, 1, '2d') : '-');
      if (rt.length === 0 && !d.dp) sigKeys.push('dummy');
      const dk = d.dp ? vkey(d.dp.id, d.dp.mip, 1, d.dp.layer, 1, '2d') : '-';
      const sig = sigKeys.join(',') + '|' + dk + '|' + (prec.rt ? 'R' : 'N');
      if (sig !== passKey) endPass();
    }
    if (!pass) {
      ensureEnc();
      const colorAttachments = [];
      const keys = [];
      if (rt.length === 0 && !d.dp) {
        const vp0 = d.vp, sc0 = d.sc;
        const dw = Math.max(vp0[0] + vp0[2], vp0[2], sc0[0] + sc0[2], sc0[2], 1);
        const dh = Math.max(vp0[1] + vp0[3], vp0[3], sc0[1] + sc0[3], sc0[3], 1);
        const dv = getDummyTargetView(dw, dh);
        if (!dv) { stats.drawsSkipped++; stats.lastDrawError = 'no dummy target'; return; }
        colorAttachments.push({ view: dv, loadOp: 'clear', storeOp: 'store', clearValue: { r: 0, g: 0, b: 0, a: 0 } });
        keys.push('dummy');
      }
      for (let i = 0; i < rt.length; i++) {
        const t = rt[i];
        if (!t) { colorAttachments.push(null); continue; }
        const key = vkey(t.id, t.mip, 1, t.layer, 1, '2d');
        const view = getView(t.id, t.mip, 1, t.layer, 1, '2d');
        if (!view) { stats.drawsSkipped++; stats.lastDrawError = 'no rt view'; return; }
        const pc = pendingClears.get(key);
        let loadOp = 'load', clearValue = { r: 0, g: 0, b: 0, a: 0 };
        if (pc && pc.kind === 'c') {
          pendingClears.delete(key);
          loadOp = 'clear';
          clearValue = { r: pc.r, g: pc.g, b: pc.b, a: pc.a };
        }
        colorAttachments.push({ view, loadOp, storeOp: 'store', clearValue });
        keys.push(key);
      }
      let depthStencilAttachment;
      let depthKey = '';
      if (d.dp) {
        depthKey = vkey(d.dp.id, d.dp.mip, 1, d.dp.layer, 1, '2d');
        const dview = getView(d.dp.id, d.dp.mip, 1, d.dp.layer, 1, '2d');
        if (!dview) { stats.drawsSkipped++; stats.lastDrawError = 'no depth view'; return; }
        const pc = pendingClears.get(depthKey);
        let dLoad = 'load', sLoad = 'load', dc = 1, sc = 0;
        if (pc && pc.kind === 'd') {
          pendingClears.delete(depthKey);
          if (pc.hd) { dLoad = 'clear'; dc = pc.depth; }
          if (pc.hs) { sLoad = 'clear'; sc = pc.stencil; }
        }
        const drec = textures.get(d.dp.id);
        depthStencilAttachment = makeDepthAttachment(dview, drec && drec.fmt, dLoad, dc, sLoad, sc);
      }
      const rpDesc = { colorAttachments };
      if (depthStencilAttachment) rpDesc.depthStencilAttachment = depthStencilAttachment;
      if (prec.rt && resourceTable) rpDesc.resourceTable = resourceTable;
      try {
        pass = enc.beginRenderPass(rpDesc);
      } catch (e) {
        reportError('beginRenderPass: ' + e);
        pass = null;
        stats.drawsSkipped++;
        return;
      }
      passKey = keys.join(',') + '|' + (depthKey || '-') + '|' + (prec.rt ? 'R' : 'N');
      passViewKeys = new Set(keys);
      if (depthKey) passViewKeys.add(depthKey);
      passDepth = d.dp ? { id: d.dp.id | 0, mip: d.dp.mip | 0, layer: d.dp.layer | 0 } : null;
    }
    const vp = d.vp, sc = d.sc;
    try {
      pass.setViewport(vp[0], vp[1], vp[2], vp[3], vp[4], vp[5]);
      pass.setScissorRect(sc[0], sc[1], sc[2], sc[3]);
      pass.setPipeline(prec.pipe);
      for (let g = 0; g < bindGroups.length; g++) pass.setBindGroup(g, bindGroups[g]);
      for (let slot = 0; slot < prec.vbs.length; slot++) {
        if (slot === prec.dummy) { pass.setVertexBuffer(slot, dummyVBuf); continue; }
        const vb = vbBufs.get(slot);
        if (!vb) { stats.drawsSkipped++; stats.lastDrawError = 'missing vb slot ' + slot; if (stats.drawsSkipped <= 6) reportError('draw pipe ' + d.pipe + ': missing vertex buffer slot ' + slot + ' (vbs=' + JSON.stringify(prec.vbs.map(v => v.stride)) + ')'); return; }
        pass.setVertexBuffer(slot, vb.buf);
      }
      if (d.ib && ibuf) {
        pass.setIndexBuffer(ibuf, d.ib.fmt);
        pass.drawIndexed(d.dr.count, d.dr.inst, 0, d.dr.baseV, d.dr.firstInst);
      } else {
        pass.draw(d.dr.count, d.dr.inst, d.dr.first, d.dr.firstInst);
      }
      stats.drawsDrawn = (stats.drawsDrawn || 0) + 1;
      for (const bd of (d.binds || [])) if (bd && bd.mir && bd.wr && bd.id !== undefined) {
        const m = storageMirrors.get(bd.id | 0); if (m) { m.dirty = true; m.dirtyMips.add(bd.mip | 0); }
      }
      { const tk = rt[0] ? ('t' + rt[0].id) : (d.dp ? 'depth' : 'dummy'); stats.byTarget[tk] = (stats.byTarget[tk] || 0) + 1; stats.byPipe[d.pipe] = (stats.byPipe[d.pipe] || 0) + 1;
        const pk = 'p' + d.pipe + '>' + tk; stats.byPipeTarget[pk] = (stats.byPipeTarget[pk] || 0) + 1; }
      if (stats.drawsDrawn === 1) log('C2 PRESENTER: first draw submitted (pipe ' + d.pipe + ', ' + (d.ib ? 'indexed ' : '') + d.dr.count + ' x' + d.dr.inst + ', target ' + (rt[0] ? rt[0].id : 'depth') + ')');
      if (stats.drawsDrawn <= 3) log('C2 PRESENTER: draw ' + stats.drawsDrawn + ' pipe ' + d.pipe + ' rt=' + JSON.stringify(rt) + ' vp=' + JSON.stringify(d.vp) + ' sc=' + JSON.stringify(d.sc));
    } catch (e) {
      stats.drawsSkipped++;
      stats.lastDrawError = 'draw: ' + e;
      if (stats.drawsSkipped <= 6) reportError('draw pipe ' + d.pipe + ' threw: ' + e);
    }
  }

  async function processBatch(msg) {
    stats.batches++;
    const cmds = msg.cmds || [];
    const bin = msg.bin || new ArrayBuffer(0);
    for (const c of cmds) {
      stats.cmds++;
      try {
        switch (c.op) {
          case 'shader': handleShader(c); break;
          case 'tex': handleTex(c); break;
          case 'upload': handleUpload(c, bin); break;
          case 'clearc': handleColClear(c); break;
          case 'cleard': handleDepthClear(c); break;
          case 'copytex': handleCopyTex(c); break;
          case 'copytexrs': handleCopyTexRs(c); break;
          case 'writetex': handleWriteTex(c, bin); break;
          case 'tableTex': await handleTableTex(c); break;
          case 'tableSmp': await handleTableSmp(c); break;
          case 'pipe': stats.pipeCmds = (stats.pipeCmds || 0) + 1; if (!stats.pipeCmdIds) stats.pipeCmdIds = []; if (stats.pipeCmdIds.length < 60) stats.pipeCmdIds.push(c.id + (c.kind === 'compute' ? 'c' : 'g')); await buildPipeline(c); break;
          case 'draw': handleDraw(c, bin); break;
          case 'dispatch': handleDispatch(c, bin); break;
          default: reportError('unknown cmd ' + c.op); break;
        }
      } catch (e) {
        reportError('cmd ' + c.op + ' threw: ' + ((e && e.stack) || e));
      }
    }
  }

  // ---- present / blit -----------------------------------------------------------------------------------
  function getPresentView(id) {
    const rec = textures.get(id);
    if (!rec) return null;
    const key = id + '|present';
    let v = views.get(key);
    if (v) return v;
    const d = { dimension: '2d', baseMipLevel: 0, mipLevelCount: 1, baseArrayLayer: 0, arrayLayerCount: 1 };
    if (/-srgb$/.test(rec.fmt)) d.format = rec.fmt.replace(/-srgb$/, '');
    try { v = rec.tex.createView(d); } catch (e) { reportError('present view ' + id + ': ' + e); return null; }
    views.set(key, v);
    return v;
  }

  async function present(msg) {
    stats.presents++;
    submitEnc();
    flushPendingClears();
    let texView = null;
    if (msg.id) texView = getPresentView(msg.id);
    const view = ctx.getCurrentTexture().createView();
    const e = device.createCommandEncoder();
    const p = e.beginRenderPass({
      colorAttachments: [{ view, loadOp: 'clear', storeOp: 'store', clearValue: { r: 0, g: 0, b: 0, a: 1 } }],
    });
    if (texView) {
      let u0 = 0, v0 = 0, u1 = 1, v1 = 1;
      if (msg.cw > 0 && msg.ch > 0) {
        const tw = msg.w || textures.get(msg.id)?.w || 1, th = msg.h || textures.get(msg.id)?.h || 1;
        u0 = Math.max(0, Math.min(1, (msg.cx || 0) / tw)); v0 = Math.max(0, Math.min(1, (msg.cy || 0) / th));
        u1 = Math.max(0, Math.min(1, ((msg.cx || 0) + msg.cw) / tw)); v1 = Math.max(0, Math.min(1, ((msg.cy || 0) + msg.ch) / th));
      }
      device.queue.writeBuffer(blitRectBuf, 0, new Float32Array([u0, v0, u1, v1]));
      if (!stats.blitLogged) { stats.blitLogged = true; log('C2 PRESENTER: blit rect ' + [u0, v0, u1, v1].map(v => v.toFixed(4)).join(',') + ' tex=' + msg.id + ' ' + msg.w + 'x' + msg.h + ' crop=' + [msg.cx, msg.cy, msg.cw, msg.ch].join(',')); }
      const bg = device.createBindGroup({
        layout: blitPipeline.getBindGroupLayout(0),
        entries: [{ binding: 0, resource: texView }, { binding: 1, resource: blitSampler }, { binding: 2, resource: { buffer: blitRectBuf } }],
      });
      p.setPipeline(blitPipeline);
      p.setBindGroup(0, bg);
      p.draw(3, 1, 0, 0);
      stats.presentsDrawn++;
      if (stats.presentsDrawn === 1) log('C2 PRESENTER: first game texture blitted to canvas (texture ' + msg.id + ', presents=' + stats.presents + ', drawsDrawn=' + (stats.drawsDrawn || 0) + ', uploads=' + stats.uploads + ')');
    }
    p.end();
    device.queue.submit([e.finish()]);
    if (stats.presents === 1 || stats.presents === 2) {
      if (texView) log('C2 PRESENTER: first frame presented (texture ' + msg.id + ', ' + msg.w + 'x' + msg.h + ')');
      else log('C2 PRESENTER: first frame presented (no game texture; black)');
    }
    if (stats.presents <= 12 || stats.presents % 30 === 0) {
      const topPipes = Object.entries(stats.byPipe).sort((a, b) => b[1] - a[1]).slice(0, 8).map(([id, n]) => {
        const pr = pipelines.get(+id);
        return id + ':' + n + (pr && pr.vs ? ('(' + pr.vs.slice(0, 4) + '/' + pr.fs.slice(0, 4) + ')') : '');
      }).join(' ');
      const missTop = stats.missPipe ? Object.fromEntries(Array.from(stats.missPipe.entries()).sort((a, b) => b[1] - a[1]).slice(0, 6)) : null;
      log('C2 PRESENTER: present #' + stats.presents + ' t=' + Math.round(performance.now()) + ' tex=' + msg.id + ' draws=' + (stats.drawsDrawn | 0) + '/' + stats.draws +
          ' miss=' + JSON.stringify(missTop) + ' cdmis=' + (stats.computeDrawMismatch || 0) + ' pdup=' + (stats.pipeDup || 0) + ' pcmd=' + (stats.pipeCmds || 0) + '=' + (stats.pipeCmdIds || []).join(',') + ' have=' + Array.from(pipelines.keys()).filter(k => pipelines.get(k)).length + ' null=' + Array.from(pipelines.keys()).filter(k => !pipelines.get(k)).join(',') +
          ' disp=' + (stats.dispatchDrawn | 0) + '/' + (stats.dispatchDrawn || 0) + '/' + (stats.dispSkipped || 0) +
          ' skipped=' + stats.drawsSkipped + ' pipes=' + stats.pipes + ' pipeErr=' + stats.pipeErrors +
          ' uploads=' + stats.uploads + ' (' + (stats.uploadBytes >> 20) + 'MB) errors=' + stats.errors +
          ' targets=' + JSON.stringify(stats.byTarget) + ' top=' + topPipes + ' lastErr=' + stats.lastDrawError.slice(0, 100));
    }
    window.__nxPresenter.presents = stats.presents;
  }

  // ---- WebGPU init --------------------------------------------------------------------------------------
  async function init() {
    if (!navigator.gpu) { log('C2 PRESENTER: navigator.gpu unavailable'); return; }
    const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
    if (!adapter) { log('C2 PRESENTER: no WebGPU adapter'); return; }
    log('C2 PRESENTER: adapter features: ' + Array.from(adapter.features).sort().join(','));
    const wantFeatures = ['texture-compression-bc', 'texture-compression-bc-sliced-3d', 'float32-filterable', 'depth32float-stencil8', 'rg11b10ufloat-renderable', 'bgra8unorm-storage', 'chromium-experimental-sampling-resource-table', 'subgroups', 'primitive-index'];
    const requiredFeatures = wantFeatures.filter((f) => adapter.features.has(f));
    const limNames = ['maxTextureDimension2D', 'maxTextureArrayLayers', 'maxBindGroups', 'maxBindingsPerBindGroup',
      'maxUniformBuffersPerShaderStage', 'maxUniformBufferBindingSize', 'maxStorageBuffersPerShaderStage', 'maxStorageBufferBindingSize',
      'maxSampledTexturesPerShaderStage', 'maxSamplerTexturesPerShaderStage', 'maxSamplersPerShaderStage', 'maxStorageTexturesPerShaderStage',
      'maxColorAttachments', 'maxColorAttachmentBytesPerSample', 'maxVertexBuffers', 'maxVertexAttributes', 'maxBufferSize',
      'maxComputeWorkgroupStorageSize', 'maxComputeInvocationsPerWorkgroup', 'maxComputeWorkgroupSizeX', 'maxComputeWorkgroupSizeY',
      'maxComputeWorkgroupSizeZ', 'maxComputeWorkgroupsPerDimension'];
    const requiredLimits = {};
    for (const n of limNames) if (adapter.limits[n] !== undefined) requiredLimits[n] = adapter.limits[n];
    device = await adapter.requestDevice({ label: 'nxrt-presenter', requiredFeatures, requiredLimits });
    device.addEventListener('uncapturederror', (e) => {
      const msg = (e.error && e.error.message) || String(e.error);
      stats.errors++;
      stats.lastError = msg;
      if (stats.errors <= 16) log('C2 PRESENTER: WebGPU uncaptured: ' + msg);
    });
    device.lost.then((info) => log('C2 PRESENTER: device lost: ' + (info && info.message)));
    canvasFormat = navigator.gpu.getPreferredCanvasFormat();
    canvas.width = 1280;
    canvas.height = 720;
    ctx = canvas.getContext('webgpu');
    ctx.configure({ device, format: canvasFormat, alphaMode: 'opaque' });
    const blitModule = device.createShaderModule({ label: 'nxrt blit', code: BLIT_WGSL });
    blitPipeline = device.createRenderPipeline({
      label: 'nxrt blit pipeline',
      layout: 'auto',
      vertex: { module: blitModule, entryPoint: 'vs' },
      fragment: { module: blitModule, entryPoint: 'fs', targets: [{ format: canvasFormat }] },
      primitive: { topology: 'triangle-list' },
    });
    blitSampler = device.createSampler({ label: 'nxrt blit sampler', magFilter: 'linear', minFilter: 'linear', addressModeU: 'clamp-to-edge', addressModeV: 'clamp-to-edge' });
    blitRectBuf = device.createBuffer({ label: 'nxrt blit rect', size: 16, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    device.queue.writeBuffer(blitRectBuf, 0, new Float32Array([0, 0, 1, 1]));
    initShared();
    if (requiredFeatures.includes('chromium-experimental-sampling-resource-table')) {
      try { resourceTable = device.createResourceTable({ size: 65536, label: 'nvn pools' }); } catch (e) { log('C2 PRESENTER: createResourceTable failed: ' + e); }
    }
    stats.ready = true;
    log(`C2 PRESENTER: WebGPU ready (canvas 1280x720, format ${canvasFormat}, features=${requiredFeatures.join(',')}, uniformBufs=${device.limits.maxUniformBuffersPerShaderStage}, storageBufs=${device.limits.maxStorageBuffersPerShaderStage}, sampledTex=${device.limits.maxSampledTexturesPerShaderStage})`);
  }

  init().then(() => {
    try {
      const bc = new BroadcastChannel(CHANNEL);
      bc.onmessage = (ev) => {
        const d = ev.data;
        if (!d) return;
        if (d.inputAddr) attachInputSab(d.inputAddr);
        if (d.movieCtrl) attachMovieBridge(d.movieCtrl, d.movieCfg, d.moviePkt, d.movieSlots);
        if (d.type === 'batch') enqueue('batch', async () => {
          try {
            await processBatch(d);
            submitEnc();
            // Wait for the GPU to finish this batch before letting the game post the next one.  A JavaScript-side ack
            // alone let dozens of rendered frames queue up in Dawn, growing renderer/GPU-process memory to gigabytes.
            if (device && device.queue && device.queue.onSubmittedWorkDone) await device.queue.onSubmittedWorkDone();
          } catch (_) {}
          finally {
            if (d.seq && d.ackAddr) {
              try {
                const wm = window.__nxWasmMemory;
                if (wm && wm.buffer && d.ackAddr < wm.buffer.byteLength) {
                  const av = new Int32Array(wm.buffer, d.ackAddr, 1);
                  Atomics.store(av, 0, d.seq | 0);
                  Atomics.notify(av, 0, 1);
                }
              } catch (_) {}
            }
          }
        });
        else if (d.type === 'present') enqueue('present', () => present(d));
        else if (d.type === 'movie') {
          if (movieWorker) { try { movieWorker.postMessage({ type: 'poke' }); } catch (_) {} }
          else moviePoll();
        }
      };
      window.__nxPresenter.channel = bc;
    } catch (e) { log('C2 PRESENTER: BroadcastChannel unavailable: ' + e); }
  }).catch((e) => log('C2 PRESENTER: init failed: ' + ((e && e.stack) || e)));
})();
