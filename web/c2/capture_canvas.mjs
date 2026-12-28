#!/usr/bin/env node
// C2 capture: open the NVN boot page in headless Chrome, wait until the page output matches a marker regex,
// then capture the canvas element and save it as PNG for visual inspection.
// Usage: node web/c2/capture_canvas.mjs <url> <out.png> [chrome] [timeout-ms] [wait-regex]
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync, openSync, closeSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const url = process.argv[2];
const outPath = process.argv[3] ?? 'work/web-c1/capture.png';
const chromePath = process.argv[4] ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const timeoutMs = Number(process.argv[5] ?? 45000);
const waitRegex = new RegExp(process.argv[6] ?? 'C2 PRESENTER: present #\\d+');
const port = 9900 + Math.floor(Math.random() * 90);
const profile = mkdtempSync(join(tmpdir(), 'ew-c2-capture-'));
const extraArgs = (process.env.CHROME_ARGS || '').split(/\s+/).filter(Boolean);
const errFile = process.env.CHROME_STDERR ? openSync(process.env.CHROME_STDERR, 'w') : null;
const chrome = spawn(chromePath, [
  '--headless=new', '--enable-unsafe-webgpu', '--no-first-run', '--no-default-browser-check',
  '--force-device-scale-factor=1', '--window-size=1400,900',
  ...extraArgs,
  `--remote-debugging-port=${port}`, `--user-data-dir=${profile}`, url,
], { stdio: ['ignore', 'ignore', errFile ?? 'ignore'] });
if (errFile !== null) { try { closeSync(errFile); } catch {} }
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

let ws;
try {
  let target = null;
  const end = Date.now() + 15000;
  while (Date.now() < end && !target) {
    try {
      const res = await fetch(`http://127.0.0.1:${port}/json/list`);
      const list = await res.json();
      target = list.find((t) => t.type === 'page' && t.webSocketDebuggerUrl);
    } catch {}
    if (!target) await sleep(100);
  }
  if (!target) throw new Error('DevTools endpoint did not come up');
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => {
    ws.addEventListener('open', resolve, { once: true });
    ws.addEventListener('error', reject, { once: true });
  });
  let nextId = 1;
  const pending = new Map();
  ws.addEventListener('message', (ev) => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); }
  });
  const send = (method, params = {}, timeout = 8000) => new Promise((resolve) => {
    const id = nextId++;
    const timer = setTimeout(() => { pending.delete(id); resolve({ timeout: true, method }); }, timeout);
    pending.set(id, (msg) => { clearTimeout(timer); resolve(msg); });
    ws.send(JSON.stringify({ id, method, params }));
  });
  await send('Runtime.enable');
  await send('Page.enable');
  const evaluate = async (expression) => {
    const r = await send('Runtime.evaluate', { expression, returnByValue: true });
    return r.result?.result?.value;
  };
  const deadline = Date.now() + timeoutMs;
  let output = '';
  let matched = false;
  while (Date.now() < deadline) {
    output = (await evaluate("document.getElementById('output')?.textContent || ''")) || '';
    if (waitRegex.test(output)) { matched = true; break; }
    if (output.includes('NXRT PROCESS EXIT')) break;
    await sleep(150);
  }
  // Optional: after the text marker matches (e.g. the last scene's pipelines were built), wait until the WebGPU canvas
  // actually shows a non-black frame.  Some scenes take several more presents/seconds to reach the screen.
  if (process.env.CAPTURE_WAIT_NONBLACK && matched && !/unmapped guest|ERR WORKERERR|RuntimeError|memory access out of bounds/.test(output)) {
    const nbEnd = Date.now() + Math.max(10000, Math.min(90000, timeoutMs));
    while (Date.now() < nbEnd) {
      const nb = await evaluate(`(() => { try {
        const src = document.getElementById('canvas');
        const c = document.createElement('canvas'); c.width = 160; c.height = 90;
        const g = c.getContext('2d'); g.drawImage(src, 0, 0, 160, 90);
        const d = g.getImageData(0, 0, 160, 90).data; let n = 0;
        for (let i = 0; i < d.length; i += 4) if (d[i] || d[i+1] || d[i+2]) n++;
        return n;
      } catch (e) { return 0; } })()`);
      if ((nb | 0) > 20) break;
      await sleep(500);
    }
  }
  if (matched && process.env.CAPTURE_POST_DELAY_MS && !/unmapped guest|ERR WORKERERR|RuntimeError|memory access out of bounds/.test(output)) {
    const extra = Math.max(0, Math.min(90000, Number(process.env.CAPTURE_POST_DELAY_MS) | 0));
    if (extra > 0) await sleep(extra);
    output = (await evaluate("document.getElementById('output')?.textContent || ''")) || '';
  }
  writeFileSync(outPath + '.log', output);
  console.log('capture: matched=' + matched + ' output_len=' + output.length);
  console.log(output.split('\n').filter((l) => /C2 PRESENTER|STATS\[timer t=/.test(l)).slice(-14).join('\n'));
  const rect = JSON.parse((await evaluate("JSON.stringify(document.getElementById('canvas').getBoundingClientRect())")) || 'null');
  if (!rect) throw new Error('no canvas rect');
  // sample inside the page via 2D canvas (drawImage works for WebGPU canvas after presentation)
  const summary = await evaluate(`(() => {
    try {
      const src = document.getElementById('canvas');
      const c = document.createElement('canvas'); c.width = 160; c.height = 90;
      const g = c.getContext('2d'); g.drawImage(src, 0, 0, 160, 90);
      const d = g.getImageData(0, 0, 160, 90).data;
      let nz = 0, sum = [0,0,0]; const grid = [];
      for (let i = 0; i < d.length; i += 4) { if (d[i] || d[i+1] || d[i+2]) nz++; sum[0]+=d[i]; sum[1]+=d[i+1]; sum[2]+=d[i+2]; }
      for (let y = 0; y < 9; y++) { let row = []; for (let x = 0; x < 16; x++) { const p = ((y*10+5)*160 + (x*10+5))*4; row.push(d[p]+','+d[p+1]+','+d[p+2]); } grid.push(row.join(' ')); }
      return JSON.stringify({ nonblack: nz, total: 160*90, avg: sum.map(v => Math.round(v/(160*90))), grid });
    } catch (e) { return 'ERR ' + e; }
  })()`);
  console.log('summary=' + String(summary).slice(0, 2000));
  let pngB64 = null;
  const shot = await send('Page.captureScreenshot', { format: 'png', clip: { x: rect.x, y: rect.y, width: rect.width, height: rect.height, scale: 1 } }, 20000);
  if (shot.result?.data) pngB64 = shot.result.data;
  else {
    // Headless CDP screenshots can time out while WebGPU is rendering a heavy frame. The canvas can still be copied
    // through a 2D canvas inside the page (the pixel summary above uses the same path).
    const r = await send('Runtime.evaluate', {
      returnByValue: true,
      expression: `(() => { try {
        const src = document.getElementById('canvas');
        const c = document.createElement('canvas'); c.width = src.width; c.height = src.height;
        c.getContext('2d').drawImage(src, 0, 0);
        return c.toDataURL('image/png');
      } catch (e) { return 'ERR ' + e; } })()`,
    }, 30000);
    const url = r.result?.result?.value;
    if (typeof url === 'string' && url.startsWith('data:image/png;base64,')) pngB64 = url.slice('data:image/png;base64,'.length);
  }
  if (!pngB64) throw new Error('captureScreenshot failed: ' + JSON.stringify(shot).slice(0, 300));
  writeFileSync(outPath, Buffer.from(pngB64, 'base64'));
  console.log('saved ' + outPath);
} catch (e) {
  console.error('C2 CAPTURE ERROR ' + (e?.stack ?? e));
  process.exitCode = 1;
} finally {
  try { ws?.close(); } catch {}
  chrome.kill();
  await sleep(200);
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
}
