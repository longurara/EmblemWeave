#!/usr/bin/env node
// C2 verify: open the WebGPU NVN boot page in headless Chrome, wait until the game has presented
// frames (nvn.webgpu present log), then take a 1x1 CDP screenshot of the page canvas centre and
// decode the PNG pixel. The boot shell paints the canvas CSS background magenta so a pixel that is
// not magenta proves the WebGPU swapchain presented an opaque frame.
// Usage: node web/c2/verify_canvas.mjs <url> [chrome.exe] [timeout-ms]
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { inflateSync } from 'node:zlib';

const url = process.argv[2];
const chromePath = process.argv[3] ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const timeoutMs = Number(process.argv[4] ?? 45000);
const waitRegex = new RegExp(process.argv[5] ?? 'nvn\\.webgpu: present #(60|120|180|240)\\b');
if (!url) {
  console.error('usage: node verify_canvas.mjs <url> [chrome.exe] [timeout-ms] [wait-regex]');
  process.exit(2);
}
const port = 9800 + Math.floor(Math.random() * 150);
const profile = mkdtempSync(join(tmpdir(), 'ew-c2-verify-'));
const chrome = spawn(chromePath, [
  '--headless=new', '--enable-unsafe-webgpu', '--no-first-run', '--no-default-browser-check',
  '--force-device-scale-factor=1', '--window-size=800,600',
  `--remote-debugging-port=${port}`, `--user-data-dir=${profile}`, url,
], { stdio: ['ignore', 'ignore', 'pipe'] });
let chromeErr = '';
chrome.stderr.on('data', (d) => { chromeErr += d.toString(); });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function decodePng(buf) {
  if (buf.length < 8 || buf[0] !== 0x89 || buf[1] !== 0x50) throw new Error('not PNG');
  let off = 8, width = 0, height = 0, bitDepth = 0, colorType = 0, interlace = 0;
  const idat = [];
  while (off + 8 <= buf.length) {
    const len = buf.readUInt32BE(off);
    const type = buf.toString('ascii', off + 4, off + 8);
    const data = buf.subarray(off + 8, off + 8 + len);
    if (type === 'IHDR') {
      width = data.readUInt32BE(0); height = data.readUInt32BE(4);
      bitDepth = data[8]; colorType = data[9]; interlace = data[12];
    } else if (type === 'IDAT') idat.push(data);
    else if (type === 'IEND') break;
    off += 12 + len;
  }
  if (bitDepth !== 8 || interlace !== 0) throw new Error(`unsupported PNG bitDepth=${bitDepth} interlace=${interlace}`);
  const bpp = colorType === 6 ? 4 : colorType === 2 ? 3 : colorType === 0 ? 1 : colorType === 4 ? 2 : 0;
  if (!bpp) throw new Error('unsupported PNG color type ' + colorType);
  const raw = inflateSync(Buffer.concat(idat));
  const stride = width * bpp;
  const out = Buffer.alloc(height * stride);
  let rp = 0;
  for (let y = 0; y < height; y++) {
    const filter = raw[rp++];
    for (let x = 0; x < stride; x++) {
      const cur = raw[rp++];
      const a = x >= bpp ? out[y * stride + x - bpp] : 0;
      const b = y > 0 ? out[(y - 1) * stride + x] : 0;
      const c = (x >= bpp && y > 0) ? out[(y - 1) * stride + x - bpp] : 0;
      let v;
      if (filter === 0) v = cur;
      else if (filter === 1) v = (cur + a) & 255;
      else if (filter === 2) v = (cur + b) & 255;
      else if (filter === 3) v = (cur + ((a + b) >> 1)) & 255;
      else if (filter === 4) {
        const p = a + b - c;
        const pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
        const pr = pa <= pb && pa <= pc ? a : (pb <= pc ? b : c);
        v = (cur + pr) & 255;
      } else throw new Error('bad PNG filter ' + filter);
      out[y * stride + x] = v;
    }
  }
  return { width, height, colorType, data: out };
}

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
  let presents = 0;
  while (Date.now() < deadline) {
    output = (await evaluate("document.getElementById('output')?.textContent || ''")) || '';
    presents = (output.match(/nvn\.webgpu: present #/g) || []).length;
    if (waitRegex.test(output)) break;
    if (output.includes('NXRT PROCESS EXIT')) break;
    await sleep(150);
  }
  const rect = JSON.parse((await evaluate("JSON.stringify(document.getElementById('canvas').getBoundingClientRect())")) || 'null');
  if (!rect) throw new Error('no canvas rect');
  const cx = Math.floor(rect.x + rect.width / 2), cy = Math.floor(rect.y + rect.height / 2);
  const shot = await send('Page.captureScreenshot', { format: 'png', clip: { x: cx, y: cy, width: 1, height: 1, scale: 1 } });
  if (!shot.result?.data) throw new Error('captureScreenshot failed: ' + JSON.stringify(shot).slice(0, 300));
  const png = Buffer.from(shot.result.data, 'base64');
  const img = decodePng(png);
  const p = Array.from(img.data.subarray(0, 4));
  console.log(`C2 CANVAS VERIFY: presents=${presents} rect=(${Math.round(rect.x)},${Math.round(rect.y)},${Math.round(rect.width)}x${Math.round(rect.height)}) center=(${cx},${cy}) png=${img.width}x${img.height} type=${img.colorType} pixel=[${p.join(',')}]`);
  writeFileSync('work/web-c1/c2_canvas_1px.png', png);
  const ok = !(p[0] === 255 && p[1] === 0 && p[2] === 255);   // not the CSS magenta => opaque WebGPU frame
  console.log(ok ? 'C2 CANVAS VERIFY: PASS (canvas centre is an opaque presented frame, not the magenta CSS background)' : 'C2 CANVAS VERIFY: FAIL (canvas centre still CSS magenta)');
  process.exitCode = ok ? 0 : 1;
} catch (e) {
  console.error('C2 CANVAS VERIFY: ERROR ' + (e?.stack ?? e));
  if (chromeErr) console.error(chromeErr.slice(-800));
  process.exitCode = 1;
} finally {
  try { ws?.close(); } catch {}
  chrome.kill();
  await sleep(200);
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
}
