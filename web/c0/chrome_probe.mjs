#!/usr/bin/env node
// C0 Chrome probe: open a URL in headless Chrome, wait for the Emscripten shell's
// #output textarea to contain a marker, print it, and exit with 0 on PASS.
// Usage: node chrome_probe.mjs <url> [chrome.exe] [timeout-ms] [marker]
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const url = process.argv[2];
const chromePath = process.argv[3] ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const timeoutMs = Number(process.argv[4] ?? 45000);
const marker = process.argv[5] ?? 'C0 SPIKE:';
if (!url) {
  console.error('usage: node chrome_probe.mjs <url> [chrome.exe] [timeout-ms] [marker]');
  process.exit(2);
}
const port = 9300 + Math.floor(Math.random() * 500);
const profile = mkdtempSync(join(tmpdir(), 'ew-c0-chrome-'));
const chrome = spawn(chromePath, [
  '--headless=new',
  '--enable-unsafe-webgpu',
  '--no-first-run',
  '--no-default-browser-check',
  `--remote-debugging-port=${port}`,
  `--user-data-dir=${profile}`,
  url,
], { stdio: ['ignore', 'ignore', 'pipe'] });
let chromeErr = '';
chrome.stderr.on('data', (d) => { chromeErr += d.toString(); });

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function pageTarget() {
  const end = Date.now() + 15000;
  while (Date.now() < end) {
    try {
      const res = await fetch(`http://127.0.0.1:${port}/json/list`);
      const list = await res.json();
      const page = list.find((t) => t.type === 'page' && t.webSocketDebuggerUrl);
      if (page) return page;
    } catch { /* Chrome not listening yet */ }
    await sleep(200);
  }
  throw new Error('Chrome DevTools endpoint did not come up');
}

let ws;
try {
  const target = await pageTarget();
  ws = new WebSocket(target.webSocketDebuggerUrl);
  await new Promise((resolve, reject) => {
    ws.addEventListener('open', resolve, { once: true });
    ws.addEventListener('error', reject, { once: true });
  });
  let nextId = 1;
  const pending = new Map();
  ws.addEventListener('message', (ev) => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) {
      pending.get(msg.id)(msg);
      pending.delete(msg.id);
    }
  });
  const send = (method, params = {}) => new Promise((resolve) => {
    const id = nextId++;
    pending.set(id, resolve);
    ws.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression) => {
    const r = await send('Runtime.evaluate', { expression, returnByValue: true });
    return r.result?.result?.value;
  };
  const deadline = Date.now() + timeoutMs;
  let output = '';
  let status = '';
  while (Date.now() < deadline) {
    output = (await evaluate("document.getElementById('output')?.value || document.getElementById('output')?.textContent || ''")) ?? '';
    status = (await evaluate("document.getElementById('status')?.textContent ?? ''")) ?? '';
    if (output.includes(marker)) break;
    await sleep(250);
  }
  const crossOriginIsolated = await evaluate('globalThis.crossOriginIsolated === true');
  console.log(`crossOriginIsolated=${crossOriginIsolated}`);
  console.log('--- page output ---');
  console.log(output.trim() || '(empty)');
  if (status) console.log(`--- page status ---\n${status}`);
  if (!output.includes(marker)) {
    console.error(`probe timed out waiting for marker: ${marker}`);
    if (chromeErr) console.error(chromeErr.slice(-2000));
    process.exitCode = 1;
  } else if (marker === 'C0 SPIKE:') {
    process.exitCode = output.includes('C0 SPIKE: PASS') ? 0 : 1;
  } else {
    process.exitCode = 0;
  }
} catch (err) {
  console.error(err?.stack ?? String(err));
  if (chromeErr) console.error(chromeErr.slice(-2000));
  process.exitCode = 1;
} finally {
  try { ws?.close(); } catch { /* ignore */ }
  chrome.kill();
  await sleep(300);
  try { rmSync(profile, { recursive: true, force: true }); } catch { /* ignore */ }
}
