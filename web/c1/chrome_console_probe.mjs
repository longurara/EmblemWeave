#!/usr/bin/env node
// CDP probe with browser console/exception capture (C1 lifted boot diagnostics).
// Usage: node chrome_console_probe.mjs <url> [chrome.exe] [timeout-ms] [marker]
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const url = process.argv[2];
const chromePath = process.argv[3] ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const timeoutMs = Number(process.argv[4] ?? 60000);
const marker = process.argv[5] ?? 'NXRT PROCESS EXIT';
if (!url) { console.error('usage: ...'); process.exit(2); }
const port = 9400 + Math.floor(Math.random() * 500);
const profile = mkdtempSync(join(tmpdir(), 'ew-c1-console-'));
const chrome = spawn(chromePath, [
  '--headless=new', '--enable-unsafe-webgpu', '--no-first-run', '--no-default-browser-check',
  `--remote-debugging-port=${port}`, `--user-data-dir=${profile}`, url,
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
    } catch { /* not up */ }
    await sleep(200);
  }
  throw new Error('DevTools endpoint did not come up');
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
  const consoleLines = [];
  ws.addEventListener('message', (ev) => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); return; }
    if (msg.method === 'Runtime.consoleAPICalled') {
      const p = msg.params;
      const text = (p.args || []).map((a) => (a.value !== undefined ? String(a.value) : (a.description ?? a.type))).join(' ');
      consoleLines.push(`[console.${p.type}] ${text}`);
    } else if (msg.method === 'Runtime.exceptionThrown') {
      const d = msg.params.exceptionDetails;
      const ex = d.exception;
      consoleLines.push(`[exception] ${d.text || ''} ${ex?.description ?? ex?.value ?? ''} @${d.url ?? ''}:${d.lineNumber ?? 0}`);
    } else if (msg.method === 'Log.entryAdded') {
      const e = msg.params.entry;
      consoleLines.push(`[log.${e.level}] ${e.text} ${e.url ?? ''}`);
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
  await send('Runtime.enable');
  await send('Log.enable');
  const deadline = Date.now() + timeoutMs;
  let output = '', status = '';
  while (Date.now() < deadline) {
    output = (await evaluate("document.getElementById('output')?.value || document.getElementById('output')?.textContent || ''")) ?? '';
    status = (await evaluate("document.getElementById('status')?.textContent ?? ''")) ?? '';
    if (output.includes(marker)) break;
    await sleep(250);
  }
  console.log('crossOriginIsolated=' + await evaluate('globalThis.crossOriginIsolated === true'));
  console.log('marker_found=' + output.includes(marker));
  console.log('--- page output (tail 60 lines) ---');
  console.log(output.split('\n').slice(-60).join('\n'));
  if (status) console.log('--- page status ---\n' + status);
  if (consoleLines.length) {
    console.log(`--- browser console (${consoleLines.length} lines, tail 40) ---`);
    console.log(consoleLines.slice(-40).join('\n'));
  }
} catch (err) {
  console.error(err?.stack ?? String(err));
} finally {
  try { ws?.close(); } catch {}
  chrome.kill();
  await sleep(300);
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
}
