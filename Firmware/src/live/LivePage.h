#pragma once

#include <Arduino.h>

// Single-page live dashboard served at "/". Fully self-contained (no CDN):
// in AP mode the browser has no internet access.
//
// Data path: one WebSocket to port 81 (see LiveSocket.h for the frame
// format). Raw sensor values are converted here with the driver's float
// arithmetic (Math.fround), so numbers match the recorder bit for bit. The
// time axis is the device clock; missing samples are drawn as breaks, never
// interpolated. Recording sessions (cane button or the Record button) arrive
// as events anchored to sample numbers; each one is captured from the stream
// and offered as a recorder-format CSV when it stops.
static const char kLivePage[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SmartCane</title>
<style>
:root{
  color-scheme:light;
  --bg:#ffffff;--ink:#1d1d1f;--muted:#6e6e73;--line:#ececec;--axis:#cfcfcf;
  --x:#f5402c;--y:#00a37a;--z:#3366ff;--d:#8e44ef;
  --rec:#ff3b30;--band:#ffb800;--ok:#00a37a;--warn:#ff9500;--bad:#f5402c;
}
*{box-sizing:border-box}
[hidden]{display:none!important}
body{margin:0;background:var(--bg);color:var(--ink);
  font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
header{position:sticky;top:0;z-index:1;background:var(--bg);display:flex;align-items:center;gap:16px;
  padding:14px 24px;border-bottom:1px solid var(--line)}
.brand{font-weight:700;font-size:18px;letter-spacing:-.01em}
.status{display:flex;align-items:center;gap:7px;color:var(--muted);font-size:14px;cursor:default}
.dot{width:9px;height:9px;border-radius:50%;background:var(--axis);flex:none}
.spacer{flex:1}
button{font:inherit;cursor:pointer;border-radius:999px;border:1px solid var(--line);background:#fff;color:var(--ink);padding:7px 16px}
button:hover{border-color:var(--axis)}
button:disabled{opacity:.4;cursor:default}
.record{background:var(--rec);border-color:var(--rec);color:#fff;font-weight:600;display:inline-flex;align-items:center;gap:8px}
.record:hover{border-color:var(--rec);filter:brightness(1.05)}
.record::before{content:"";width:10px;height:10px;border-radius:50%;background:#fff}
.record.on::before{border-radius:2px}
.num{font-variant-numeric:tabular-nums}
main{max-width:1200px;margin:0 auto;padding:8px 24px 32px}
.chart{padding:18px 0 4px}
.chart-head{display:flex;flex-wrap:wrap;align-items:baseline;justify-content:space-between;gap:4px 16px}
h2{font-size:16px;font-weight:600;margin:0}
h2 span{color:var(--muted);font-weight:400;font-size:14px}
.legend{display:flex;gap:18px;font-size:14px;color:var(--muted)}
.legend b{font-weight:600;display:inline-block;min-width:52px;text-align:right}
canvas{display:block;width:100%;height:220px;margin-top:6px;touch-action:none}
canvas.short{height:140px}
.toolbar{display:flex;flex-wrap:wrap;align-items:center;gap:10px;padding:14px 0;color:var(--muted);font-size:14px}
.toolbar button{padding:4px 12px;font-size:14px}
.toolbar button[aria-pressed="true"]{background:var(--ink);border-color:var(--ink);color:#fff}
.recordings{border-top:1px solid var(--line);margin-top:8px;padding-top:18px}
.recordings p{color:var(--muted);margin:4px 0 10px;font-size:14px}
.recordings ul{list-style:none;margin:0;padding:0}
.recordings li{display:flex;justify-content:space-between;gap:12px;padding:8px 0;border-bottom:1px solid var(--line)}
.recordings a{color:var(--z);text-decoration:none;font-weight:600}
.lost{color:var(--bad)}
.overlay{position:fixed;inset:0;z-index:10;background:rgba(0,0,0,.25);display:flex;align-items:center;justify-content:center;padding:16px}
.dialog{background:#fff;border-radius:18px;box-shadow:0 20px 50px rgba(0,0,0,.18);padding:22px;width:100%;max-width:360px}
.dialog h3{margin:0 0 2px;font-size:18px}
.dialog p{margin:0 0 16px;color:var(--muted);font-size:14px}
.dialog .choice{display:block;width:100%;text-align:left;margin-bottom:8px;padding:11px 16px;font-weight:500}
.dialog .choice:hover{border-color:var(--ink)}
.dialog .discard{border:0;background:none;color:var(--muted);padding:6px 0 0;font-size:14px}
.dialog .discard:hover{color:var(--bad)}
footer{max-width:1200px;margin:0 auto;padding:0 24px 24px;color:var(--muted);font-size:12px}
@media (max-width:640px){header{padding:12px 16px;gap:10px;flex-wrap:wrap}main{padding:4px 16px 24px}footer{padding:0 16px 16px}canvas{height:180px}}
</style>
</head>
<body>
<header>
  <div class="brand">SmartCane</div>
  <div class="status" id="status"><span class="dot" id="dot"></span><span id="statusText" class="num">Connecting…</span></div>
  <div class="spacer"></div>
  <button id="mark" hidden title="Shortcut: M">Mark</button>
  <button id="rec" class="record num" disabled>Record</button>
</header>
<main>
  <div id="charts"></div>
  <div class="toolbar">
    Show the last
    <button data-w="5">5 s</button><button data-w="10" aria-pressed="true">10 s</button><button data-w="30">30 s</button>
    <span style="width:8px"></span>
    <button id="pause" title="Shortcut: space">Pause</button>
    <button id="scale" aria-pressed="false">Fixed scale</button>
  </div>
  <section class="recordings">
    <h2>Recordings</h2>
    <p>On the cane: click to start or to mark a moment, long press to stop as normal walking, double-click to stop as abnormal. Each recording downloads as a CSV when it stops.</p>
    <ul id="caps"></ul>
  </section>
</main>
<footer id="info"></footer>
<div class="overlay" id="saveDlg" hidden role="dialog" aria-modal="true" aria-labelledby="saveTitle">
  <div class="dialog">
    <h3 id="saveTitle">Save this recording as</h3>
    <p id="saveInfo" class="num">Recording stopped.</p>
    <button class="choice" data-ann="0">Normal walking</button>
    <button class="choice" data-ann="1">Abnormal walking</button>
    <button class="choice" data-ann="-1">Normal, with marked moments</button>
    <button class="discard" data-ann="discard">Discard this recording</button>
  </div>
</div>
<script>
(() => {
'use strict';
const $ = id => document.getElementById(id);
const WS_PORT = 81, BUF_CAP = 6000, STALE_MS = 2000, OFFLINE_MS = 6000;
const NCH = 7; // ax ay az gx gy gz dist
const C = {ink:'#1d1d1f', muted:'#6e6e73', line:'#ececec', axis:'#cfcfcf', x:'#f5402c', y:'#00a37a',
  z:'#3366ff', d:'#8e44ef', band:'#ffb800', ok:'#00a37a', warn:'#ff9500', bad:'#f5402c'};

// Raw LSB -> mg / mdps exactly as the firmware computes it (single-precision
// multiply, truncation), so the CSV matches the SD recorder bit for bit.
const F_ACC = Math.fround(0.061), F_GYR = Math.fround(70);
const mg = r => Math.trunc(Math.fround(r * F_ACC));
const mdps = r => Math.trunc(Math.fround(r * F_GYR));

// ---- received samples (device time axis) ----
const R = {seq:new Float64Array(BUF_CAP), t:new Float64Array(BUF_CAP), gap:new Uint8Array(BUF_CAP),
  rec:new Uint8Array(BUF_CAP), v:Array.from({length:NCH}, () => new Float32Array(BUF_CAP)), start:0, len:0};
const at = i => (R.start + i) % BUF_CAP;
function push(seq, t, vals, gap, rec) {
  let k;
  if (R.len < BUF_CAP) { k = at(R.len); R.len++; } else { k = R.start; R.start = (R.start + 1) % BUF_CAP; }
  R.seq[k] = seq; R.t[k] = t; R.gap[k] = gap; R.rec[k] = rec;
  for (let c = 0; c < NCH; c++) R.v[c][k] = vals[c];
}
function lowerBound(x) { // first i with t >= x
  let lo = 0, hi = R.len;
  while (lo < hi) { const m = (lo + hi) >> 1; if (R.t[at(m)] < x) lo = m + 1; else hi = m; }
  return lo;
}
function indexOfSeq(q) {
  let lo = 0, hi = R.len;
  while (lo < hi) { const m = (lo + hi) >> 1; if (R.seq[at(m)] < q) lo = m + 1; else hi = m; }
  return lo < R.len && R.seq[at(lo)] === q ? lo : -1;
}

const S = {boot:null, lastSeq:null, t0:null, head:0, received:0, lost:0, rssi:null, overruns:0,
  distOk:false, lastMsg:0, paused:false, frozenEnd:0, win:10, full:false, hover:null, dirty:true};
const REC = {on:false, session:0, startSeq:0, ev:0, pending:0, pendingFrom:false};
const EVENTS = [];        // {id, seq, type: 1 start | 2 stop | 3 mark, session, ann, n}
const SESS = new Map();   // session -> capture state
const DONE = [];          // finished recordings, newest first
const ANN_ON_PAGE = -2;   // stopped from a page: the label is chosen here, after stopping
const PICKS = new Map();  // session -> label chosen in the dialog ('discard' too)
const ASK = [];           // sessions waiting for a label, oldest first

// ---- WebSocket stream ----
let ws = null, retry = 0;
function connect() {
  const host = location.hostname || '192.168.4.1';
  ws = new WebSocket(`ws://${host}:${WS_PORT}/`);
  ws.binaryType = 'arraybuffer';
  ws.onopen = () => {
    retry = 0;
    // Continue exactly where we stopped; the cane keeps the last 30 s.
    ws.send(`resume ${S.boot ?? '-'} ${S.lastSeq === null ? -1 : S.lastSeq + 1} ${REC.ev}`);
  };
  ws.onmessage = e => {
    if (typeof e.data === 'string') return;
    S.lastMsg = performance.now();
    onFrame(new DataView(e.data));
    S.dirty = true;
  };
  ws.onclose = () => { ws = null; setTimeout(connect, Math.min(2000, 250 * 2 ** retry++)); };
  ws.onerror = () => { try { ws.close(); } catch (e) {} };
}
function send(cmd) { if (ws && ws.readyState === 1) { ws.send(cmd); return true; } return false; }

function onFrame(d) {
  if (d.getUint8(0) !== 1) return;
  const state = d.getUint8(1), nEv = d.getUint8(3);
  const boot = d.getUint32(4, true).toString(16).padStart(8, '0');
  const first = d.getUint32(8, true), n = d.getUint16(12, true);
  if (boot !== S.boot) { // first contact, or the cane restarted: numbering starts over
    R.start = R.len = 0; S.lastSeq = null; S.t0 = null; S.lost = 0; S.received = 0;
    EVENTS.length = 0; SESS.clear(); REC.ev = 0; S.boot = boot;
  }
  const initial = S.lastSeq === null;
  REC.on = !!(state & 1); S.distOk = !!(state & 2);
  S.rssi = d.getInt8(2); S.overruns = d.getUint16(14, true);
  REC.session = d.getUint32(16, true); REC.startSeq = d.getUint32(20, true); S.head = d.getUint32(24, true);
  let tUs = Number(d.getBigInt64(32, true));
  let o = 40;
  for (let i = 0; i < nEv; i++, o += 14) {
    onEvent(d.getUint32(o, true), d.getUint32(o + 4, true), d.getUint8(o + 12), d.getUint32(o + 8, true), d.getInt8(o + 13), initial);
  }
  if (REC.on && !SESS.has(REC.session)) newSession(REC.session, REC.startSeq);
  const vals = new Array(NCH);
  for (let i = 0; i < n; i++, o += 17) {
    if (i) tUs += d.getUint16(o, true);
    const seq = first + i;
    if (S.lastSeq !== null && seq <= S.lastSeq) continue;
    let gap = 0;
    if (S.lastSeq !== null && seq > S.lastSeq + 1) { S.lost += seq - S.lastSeq - 1; gap = 1; }
    S.lastSeq = seq; S.received++;
    if (S.t0 === null) S.t0 = tUs;
    const gx = mdps(d.getInt16(o + 2, true)), gy = mdps(d.getInt16(o + 4, true)), gz = mdps(d.getInt16(o + 6, true));
    const ax = mg(d.getInt16(o + 8, true)), ay = mg(d.getInt16(o + 10, true)), az = mg(d.getInt16(o + 12, true));
    const dist = d.getInt16(o + 14, true), rec = d.getUint8(o + 16) & 1;
    vals[0] = ax / 1000; vals[1] = ay / 1000; vals[2] = az / 1000;
    vals[3] = gx / 1000; vals[4] = gy / 1000; vals[5] = gz / 1000;
    vals[6] = dist < 0 ? NaN : dist;
    push(seq, (tUs - S.t0) / 1e6, vals, gap, rec);
    if (rec) {
      for (const ss of SESS.values()) {
        if (ss.capture && !ss.done && seq >= ss.startSeq && (ss.stopSeq === null || seq < ss.stopSeq)) {
          ss.rows.push([seq, tUs, ax, ay, az, gx, gy, gz, dist]);
          break;
        }
      }
    }
  }
  if (REC.pending && (REC.on !== REC.pendingFrom || performance.now() > REC.pending)) REC.pending = 0;
  finishSessions();
}

// ---- recording sessions ----
function newSession(session, startSeq) {
  const ss = {session, startSeq, stopSeq:null, ann:null, rows:[], marks:new Set(), nMarks:0, capture:true, done:false};
  SESS.set(session, ss);
  return ss;
}
function onEvent(id, seq, type, session, ann, initial) {
  if (id <= REC.ev) return;
  REC.ev = id;
  let ss = SESS.get(session);
  if (type === 1) ss = newSession(session, seq);
  else if (!ss) { ss = newSession(session, seq); ss.capture = false; } // began before we were watching
  const e = {id, seq, type, session, ann, n:0};
  if (type === 2) { ss.stopSeq = seq; ss.ann = ann; if (initial) ss.capture = false; }
  else if (type === 3) { ss.marks.add(seq); e.n = ++ss.nMarks; }
  EVENTS.push(e);
  if (EVENTS.length > 1000) EVENTS.shift();
}
function finishSessions() {
  for (const ss of SESS.values()) {
    if (!ss.capture || ss.done || ss.stopSeq === null || S.lastSeq === null || S.lastSeq < ss.stopSeq - 1) continue;
    ss.done = true;
    ss.lost = (ss.stopSeq - ss.startSeq) - ss.rows.length;
    ss.partial = !ss.rows.length || ss.rows[0][0] > ss.startSeq;
    ss.dur = (ss.stopSeq - ss.startSeq) / 100;
    if (ss.ann !== ANN_ON_PAGE) publish(ss);          // labelled by the cane button
    else if (PICKS.has(ss.session)) applyPick(ss);  // labelled before the data finished arriving
    else { if (!ASK.includes(ss.session)) ASK.push(ss.session); showDialog(); }  // (re)show with duration
  }
}
function publish(ss) {
  DONE.unshift(ss);
  renderRecordings();
  if (ss.rows.length) download(ss);
}
function applyPick(ss) {
  const pick = PICKS.get(ss.session);
  if (pick === 'discard') return;
  ss.ann = pick;
  publish(ss);
}

// ---- "Save this recording as" ----
function showDialog() {
  const session = ASK[0];
  if (session === undefined) { $('saveDlg').hidden = true; return; }
  const ss = SESS.get(session);
  $('saveInfo').textContent = ss && ss.done
    ? `Recording ${session} — ${ss.dur.toFixed(1)} s, ${ss.nMarks} mark${ss.nMarks === 1 ? '' : 's'}`
    : `Recording ${session} stopped.`;
  $('saveDlg').hidden = false;
}
$('saveDlg').addEventListener('click', e => {
  const b = e.target.closest('button[data-ann]'); if (!b) return;
  const session = ASK.shift();
  PICKS.set(session, b.dataset.ann === 'discard' ? 'discard' : +b.dataset.ann);
  const ss = SESS.get(session);
  if (ss && ss.done) applyPick(ss);  // otherwise finishSessions() applies it when the data is in
  showDialog();                       // next one waiting, or close
});
function csvOf(ss) {
  const t0 = ss.rows[0][1];
  const out = ['t_ms,ax_mg,ay_mg,az_mg,gx_mdps,gy_mdps,gz_mdps,dist_mm,event'];
  for (const r of ss.rows)
    out.push([Math.round((r[1] - t0) / 1000), r[2], r[3], r[4], r[5], r[6], r[7], r[8], ss.marks.has(r[0]) ? 1 : 0].join(','));
  return out.join('\n') + '\n';
}
function download(ss) {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([csvOf(ss)], {type:'text/csv'}));
  const d = new Date(), p = x => String(x).padStart(2, '0');
  a.download = `live_s${ss.session}_ann${ss.ann}${ss.partial ? '_partial' : ''}_` +
    `${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}_${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}.csv`;
  document.body.appendChild(a); a.click(); a.remove();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
}
const annText = a => a === 1 ? 'abnormal' : a === 0 ? 'normal' : a === -1 ? 'normal with marked moments' : 'not labelled';
function renderRecordings() {
  $('caps').innerHTML = DONE.slice(0, 10).map((ss, i) =>
    `<li class="num"><span>Recording ${ss.session} — ${ss.dur.toFixed(1)} s, ${ss.nMarks} mark${ss.nMarks === 1 ? '' : 's'}, ${annText(ss.ann)}` +
    `${ss.lost ? ` <span class="lost">· ${(ss.lost / 100).toFixed(1)} s missing</span>` : ''}</span>` +
    `<a href="#" data-i="${i}">Download</a></li>`).join('');
}
$('caps').addEventListener('click', e => {
  const a = e.target.closest('a'); if (!a) return;
  e.preventDefault(); const ss = DONE[+a.dataset.i]; if (ss && ss.rows.length) download(ss);
});

// ---- charts ----
const PANELS = [
  {title:'Acceleration', unit:'g', ch:[0,1,2], names:['x','y','z'], colors:['x','y','z'], minSpan:0.05, full:[-2,2], dp:3},
  {title:'Rotation', unit:'°/s', ch:[3,4,5], names:['x','y','z'], colors:['x','y','z'], minSpan:5, full:[-2000,2000], dp:1},
  {title:'Distance to ground', unit:'mm', ch:[6], names:[''], colors:['d'], minSpan:20, full:[0,1300], dp:0, short:true, optional:true},
];
function buildPanels() {
  for (const P of PANELS) {
    const sec = document.createElement('section'); sec.className = 'chart';
    const head = document.createElement('div'); head.className = 'chart-head';
    head.innerHTML = `<h2>${P.title} <span>${P.unit}</span></h2>`;
    const leg = document.createElement('div'); leg.className = 'legend num';
    P.valEls = P.ch.map((c, j) => {
      const k = document.createElement('span');
      k.innerHTML = P.names[j] ? `<span style="color:${C[P.colors[j]]};font-weight:600">${P.names[j]}</span> <b>–</b>` : '<b>–</b>';
      leg.appendChild(k); return k.querySelector('b');
    });
    head.appendChild(leg);
    const cv = document.createElement('canvas'); if (P.short) cv.className = 'short';
    cv.setAttribute('role', 'img'); cv.setAttribute('aria-label', `${P.title}, live`);
    sec.append(head, cv); $('charts').appendChild(sec);
    P.sec = sec; P.canvas = cv;
    if (P.optional) sec.hidden = true;
    const move = e => { const r = cv.getBoundingClientRect(); S.hover = {x:e.clientX - r.left}; S.dirty = true; };
    cv.addEventListener('pointermove', move);
    cv.addEventListener('pointerdown', move);
    cv.addEventListener('pointerleave', () => { S.hover = null; S.dirty = true; });
  }
}

const M = {l:44, r:6, t:8, b:20};
function niceStep(span, n) {
  const raw = span / n, p = 10 ** Math.floor(Math.log10(raw)), f = raw / p;
  return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * p;
}
const decimals = step => Math.max(0, -Math.floor(Math.log10(step) + 1e-9));
function viewRange() {
  const end = S.paused ? S.frozenEnd : (R.len ? R.t[at(R.len - 1)] : 0);
  return {t0:end - S.win, t1:end};
}

let animating = false;
function drawPanel(P, v, i0, i1) {
  const cv = P.canvas, dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth, H = cv.clientHeight;
  if (!W) return null;
  if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  const pw = W - M.l - M.r, ph = H - M.t - M.b;

  // y range: follow the visible data (grow at once, shrink gently) or the sensor's full range
  let lo = Infinity, hi = -Infinity;
  for (const c of P.ch) for (let i = i0; i < i1; i++) { const y = R.v[c][at(i)]; if (y === y) { if (y < lo) lo = y; if (y > hi) hi = y; } }
  let tl, th;
  const empty = lo > hi;
  if (S.full || empty) { [tl, th] = P.full; }
  else { const mid = (lo + hi) / 2, span = Math.max(hi - lo, P.minSpan) * 1.2; tl = mid - span / 2; th = mid + span / 2; }
  if (P.lo === undefined || S.full || empty || P.fresh) { P.lo = tl; P.hi = th; P.fresh = empty; }
  else {
    P.lo = tl < P.lo ? tl : P.lo + (tl - P.lo) * 0.15;
    P.hi = th > P.hi ? th : P.hi + (th - P.hi) * 0.15;
    if (Math.abs(P.lo - tl) + Math.abs(P.hi - th) > (th - tl) * 1e-3) animating = true;
  }
  const X = t => M.l + (t - v.t0) / S.win * pw;
  const Y = y => M.t + (P.hi - y) / (P.hi - P.lo) * ph;

  g.font = '12px system-ui,-apple-system,"Segoe UI",sans-serif';
  g.lineWidth = 1;
  const ys = niceStep(P.hi - P.lo, 4), yd = decimals(ys);
  g.fillStyle = C.muted; g.textAlign = 'right'; g.textBaseline = 'middle';
  for (let y = Math.ceil(P.lo / ys) * ys; y <= P.hi + 1e-9; y += ys) {
    const zero = Math.abs(y) < ys * 1e-6, py = Math.round(Y(y)) + 0.5;
    g.strokeStyle = zero ? C.axis : C.line;
    g.beginPath(); g.moveTo(M.l, py); g.lineTo(M.l + pw, py); g.stroke();
    g.fillText((zero ? 0 : y).toFixed(yd), M.l - 8, py);
  }
  const xs = S.win <= 5 ? 1 : S.win <= 10 ? 2 : 5;
  g.textAlign = 'center'; g.textBaseline = 'top';
  for (let s = 0; s <= S.win + 1e-9; s += xs) {
    const px = M.l + pw - s / S.win * pw;
    g.fillText(s === 0 ? 'now' : `−${s} s`, Math.min(Math.max(px, M.l + 12), M.l + pw - 14), M.t + ph + 5);
  }

  g.save(); g.beginPath(); g.rect(M.l, M.t, pw, ph); g.clip();
  // recordings: amber bands from the per-sample flag
  g.fillStyle = C.band; g.globalAlpha = 0.16;
  let runStart = null;
  for (let i = i0; i <= i1; i++) {
    const on = i < i1 && R.rec[at(i)];
    if (on && runStart === null) runStart = R.t[at(i)];
    if (!on && runStart !== null) {
      const tEnd = i < R.len ? R.t[at(i)] : R.t[at(i - 1)] + 0.01;
      g.fillRect(X(runStart), M.t, X(tEnd) - X(runStart), ph); runStart = null;
    }
  }
  g.globalAlpha = 1;

  // lines; when there are more samples than pixels, draw each pixel column's
  // min..max so short peaks never disappear
  g.lineWidth = 1.75; g.lineJoin = 'round'; g.lineCap = 'round';
  const dense = (i1 - i0) > pw * 1.5;
  P.ch.forEach((c, j) => {
    const arr = R.v[c];
    g.strokeStyle = C[P.colors[j]]; g.beginPath();
    let pen = false, col = null, f = 0, mn = 0, mx = 0, la = 0;
    const flush = () => {
      if (col === null) return;
      if (pen) g.lineTo(col, Y(f)); else g.moveTo(col, Y(f));
      g.lineTo(col, Y(mn)); g.lineTo(col, Y(mx)); g.lineTo(col, Y(la)); pen = true; col = null;
    };
    for (let i = i0; i < i1; i++) {
      const k = at(i), y = arr[k];
      if (R.gap[k] || y !== y) { flush(); pen = false; if (y !== y) continue; }
      const px = X(R.t[k]);
      if (!dense) { if (pen) g.lineTo(px, Y(y)); else { g.moveTo(px, Y(y)); pen = true; } continue; }
      const cx = Math.floor(px);
      if (cx !== col) { flush(); col = cx; f = mn = mx = la = y; }
      else { if (y < mn) mn = y; if (y > mx) mx = y; la = y; }
    }
    flush(); g.stroke();
  });

  // marks (numbered, top chart labelled) and recording edges
  g.font = '600 11px system-ui,-apple-system,"Segoe UI",sans-serif'; g.textBaseline = 'top'; g.textAlign = 'left';
  for (const e of EVENTS) {
    const i = indexOfSeq(e.seq); if (i < 0) continue;
    const t = R.t[at(i)]; if (t < v.t0 || t > v.t1) continue;
    const px = Math.round(X(t)) + 0.5;
    if (e.type === 3) {
      g.strokeStyle = C.ink; g.lineWidth = 1.5;
      g.beginPath(); g.moveTo(px, M.t); g.lineTo(px, M.t + ph); g.stroke();
      if (P === PANELS[0]) {
        const lbl = `${e.n}`, tw = Math.max(16, g.measureText(lbl).width + 8);
        g.fillStyle = C.ink; g.beginPath(); g.roundRect(px - tw / 2, M.t + 1, tw, 16, 8); g.fill();
        g.fillStyle = '#fff'; g.textAlign = 'center'; g.fillText(lbl, px, M.t + 3); g.textAlign = 'left';
      }
    } else {
      g.strokeStyle = C.band; g.lineWidth = 2;
      g.beginPath(); g.moveTo(px, M.t); g.lineTo(px, M.t + ph); g.stroke();
    }
  }
  g.restore();
  return {X, Y, ph, pw};
}

function render() {
  const v = viewRange();
  const i0 = Math.max(0, lowerBound(v.t0) - 1), i1 = R.len ? lowerBound(v.t1 + 1e-9) : 0;
  animating = false;
  let hi = -1;
  for (const P of PANELS) {
    if (P.optional) P.sec.hidden = !S.distOk;
    if (P.sec.hidden) continue;
    const geo = drawPanel(P, v, i0, i1);
    if (!geo) continue;
    if (P === PANELS[0] && S.hover && R.len) {
      const t = v.t0 + (S.hover.x - M.l) / geo.pw * S.win;
      if (t >= v.t0 && t <= v.t1) {
        hi = Math.min(lowerBound(t), R.len - 1);
        if (hi > 0 && Math.abs(R.t[at(hi - 1)] - t) < Math.abs(R.t[at(hi)] - t)) hi--;
      }
    }
    const show = hi >= 0 ? hi : R.len - 1;
    P.ch.forEach((c, j) => { const y = show >= 0 ? R.v[c][at(show)] : NaN; P.valEls[j].textContent = y === y ? y.toFixed(P.dp) : '–'; });
    if (hi >= 0) { // crosshair across all charts
      const g = P.canvas.getContext('2d'), k = at(hi), px = Math.round(geo.X(R.t[k])) + 0.5;
      g.strokeStyle = C.muted; g.lineWidth = 1; g.setLineDash([3, 3]);
      g.beginPath(); g.moveTo(px, M.t); g.lineTo(px, M.t + geo.ph); g.stroke(); g.setLineDash([]);
      P.ch.forEach((c, j) => {
        const y = R.v[c][k]; if (y !== y) return;
        g.beginPath(); g.arc(px, geo.Y(y), 4, 0, 2 * Math.PI);
        g.fillStyle = C[P.colors[j]]; g.fill(); g.lineWidth = 2; g.strokeStyle = '#fff'; g.stroke();
      });
      const lbl = `${(R.t[k] - v.t1).toFixed(2)} s`;
      g.font = '12px system-ui,sans-serif'; const tw = g.measureText(lbl).width + 10;
      const lx = Math.min(Math.max(px - tw / 2, M.l), M.l + geo.pw - tw);
      g.fillStyle = C.ink; g.beginPath(); g.roundRect(lx, M.t + geo.ph + 2, tw, 17, 4); g.fill();
      g.fillStyle = '#fff'; g.textAlign = 'left'; g.textBaseline = 'top'; g.fillText(lbl, lx + 5, M.t + geo.ph + 4);
    }
  }
}

// ---- header: status line and record button ----
function sampleRate() {
  if (R.len < 3) return null;
  const tEnd = R.t[at(R.len - 1)], j0 = lowerBound(tEnd - 2);
  let n = 0, s = 0, s2 = 0;
  for (let i = j0 + 1; i < R.len; i++) {
    const k = at(i); if (R.gap[k]) continue;
    const dt = (R.t[k] - R.t[at(i - 1)]) * 1000; n++; s += dt; s2 += dt * dt;
  }
  if (n < 2) return null;
  const m = s / n;
  return {hz:1000 / m, jit:Math.sqrt(Math.max(0, (s2 - n * m * m) / (n - 1)))};
}
function updateHeader() {
  const age = performance.now() - S.lastMsg;
  const lostTxt = S.lost ? ` · ${(S.lost / 100).toFixed(1)} s of data missed` : '';
  let text, color;
  if (!S.lastMsg) { text = 'Connecting…'; color = C.axis; }
  else if (age < STALE_MS) {
    const behind = S.lastSeq === null ? 0 : S.head - S.lastSeq - 1;
    text = (behind > 50 ? 'Catching up…' : S.paused ? 'Live (paused)' : 'Live') + lostTxt;
    color = S.lost ? C.warn : C.ok;
  } else if (age < OFFLINE_MS) { text = 'Reconnecting… the cane keeps 30 s, nothing lost yet'; color = C.warn; }
  else { text = 'No connection — retrying'; color = C.bad; }
  $('statusText').textContent = text;
  $('dot').style.background = color;
  const r = sampleRate();
  $('status').title = [r ? `${r.hz.toFixed(1)} Hz, timing jitter ${r.jit.toFixed(2)} ms` : null,
    S.rssi === null ? null : S.rssi === 0 ? 'access point' : `WiFi signal ${S.rssi} dBm`,
    `${S.lost} samples missed`, `${S.overruns} sampler overruns`].filter(Boolean).join('\n');

  const live = S.lastMsg && age < STALE_MS;
  const btn = $('rec');
  btn.disabled = !live || REC.pending > 0;
  btn.classList.toggle('on', REC.on);
  if (REC.on) {
    const secs = S.lastSeq === null ? 0 : Math.max(0, S.lastSeq + 1 - REC.startSeq) / 100;
    btn.textContent = `Stop  ${Math.floor(secs / 60)}:${String(Math.floor(secs % 60)).padStart(2, '0')}`;
  } else btn.textContent = 'Record';
  $('mark').hidden = !REC.on;
  $('mark').disabled = !live;
}
function command(cmd) {
  // Block Record/Stop until the device reports the change (or 1.5 s pass).
  if (cmd !== 'mark') { REC.pending = performance.now() + 1500; REC.pendingFrom = REC.on; }
  if (!send(cmd)) REC.pending = 0;
  updateHeader();
}
$('rec').onclick = () => {
  if (!REC.on) { command('start'); return; }
  // Stop now, so the recording ends at the press; ask for the label right away.
  const session = REC.session;
  command('stop');
  if (!ASK.includes(session) && !PICKS.has(session)) ASK.push(session);
  showDialog();
};
$('mark').onclick = () => command('mark');

// ---- toolbar ----
document.querySelector('.toolbar').addEventListener('click', e => {
  const b = e.target.closest('button[data-w]'); if (!b) return;
  for (const x of document.querySelectorAll('button[data-w]')) x.setAttribute('aria-pressed', String(x === b));
  S.win = +b.dataset.w; S.dirty = true;
});
{ const w = new URLSearchParams(location.search).get('win'); const b = w && document.querySelector(`button[data-w="${w}"]`); if (b) b.click(); }
function togglePause() {
  S.paused = !S.paused;
  if (S.paused) S.frozenEnd = R.len ? R.t[at(R.len - 1)] : 0;
  $('pause').textContent = S.paused ? 'Resume' : 'Pause';
  S.dirty = true; updateHeader();
}
$('pause').onclick = togglePause;
$('scale').onclick = () => {
  S.full = !S.full; $('scale').setAttribute('aria-pressed', String(S.full));
  for (const P of PANELS) P.lo = undefined; S.dirty = true;
};
document.addEventListener('keydown', e => {
  if (e.target.closest && e.target.closest('button,input')) return;
  if (!$('saveDlg').hidden) return;
  if (e.code === 'Space') { e.preventDefault(); togglePause(); }
  else if ((e.key === 'm' || e.key === 'M') && REC.on) command('mark');
});

async function loadInfo() {
  try {
    const i = await (await fetch('info', {cache:'no-store'})).json();
    $('info').textContent = `ISM330DLC at ${1e6 / i.period_us} Hz, ±${i.acc_fs_g} g, ±${i.gyro_fs_dps} °/s · ${i.ip}`;
  } catch (e) { setTimeout(loadInfo, 3000); }
}

function frame() {
  if (S.dirty || animating) { S.dirty = false; render(); }
  requestAnimationFrame(frame);
}
buildPanels();
window.addEventListener('resize', () => { S.dirty = true; });
setInterval(() => {
  // A socket that stays open but silent is dead (e.g. WiFi dropped): reconnect.
  if (ws && ws.readyState === 1 && performance.now() - S.lastMsg > STALE_MS) ws.close();
  updateHeader();
}, 250);
loadInfo();
connect();
requestAnimationFrame(frame);
})();
</script>
</body>
</html>
)HTML";
