#pragma once

#include <Arduino.h>

// Single-page live dashboard served at "/". Fully self-contained (no CDN):
// in AP mode the browser has no internet access.
//
// Data path: polls /samples?since=<seq> every ~100 ms; rows carry the
// device's sequence number and microsecond timestamp, so the plot's time
// axis is the device clock (network jitter does not distort the signal) and
// missing samples show as breaks in the line, never as interpolated segments.
static const char kLivePage[] PROGMEM = R"HTML(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>SmartCane Live IMU</title>
<style>
:root{
  color-scheme:light;
  --page:#f9f9f9;--surface:#ffffff;--ink:#191919;--ink2:#666666;
  --grid:#e7e7e7;--axis:#c2c2c2;--border:rgba(11,11,11,.10);--hover:rgba(11,11,11,.05);
  --s1:#257de0;--s2:#f47230;--s3:#00b894;--s7:#6a4ce2;
  --good:#0aac23;--warn:#fbb315;--crit:#dc3c3d;--rec:#dc3c3d;
}
@media (prefers-color-scheme:dark){
  :root:not([data-theme="light"]){
    color-scheme:dark;
    --page:#0b0b0b;--surface:#191919;--ink:#efefef;--ink2:#9c9c9c;
    --grid:#303030;--axis:#474747;--border:rgba(255,255,255,.10);--hover:rgba(255,255,255,.06);
    --s1:#338ced;--s2:#e76624;--s3:#00a888;--s7:#9887ef;
  }
}
:root[data-theme="dark"]{
  color-scheme:dark;
  --page:#0b0b0b;--surface:#191919;--ink:#efefef;--ink2:#9c9c9c;
  --grid:#303030;--axis:#474747;--border:rgba(255,255,255,.10);--hover:rgba(255,255,255,.06);
  --s1:#338ced;--s2:#e76624;--s3:#00a888;--s7:#9887ef;
}
*{box-sizing:border-box}
body{margin:0;background:var(--page);color:var(--ink);
  font:14px/1.4 system-ui,-apple-system,"Segoe UI",sans-serif}
.num{font-variant-numeric:tabular-nums}
header{display:flex;flex-wrap:wrap;align-items:center;gap:12px 20px;padding:14px 20px;
  border-bottom:1px solid var(--border);background:var(--surface)}
header h1{font-size:16px;font-weight:600;margin:0}
header h1 span{color:var(--ink2);font-weight:400}
.pill{display:inline-flex;align-items:center;gap:6px;font-size:13px;color:var(--ink2)}
.dot{width:8px;height:8px;border-radius:50%;background:var(--ink2)}
.controls{display:flex;flex-wrap:wrap;gap:8px;margin-left:auto}
.seg{display:inline-flex;border:1px solid var(--border);border-radius:8px;overflow:hidden}
button{font:inherit;color:var(--ink);background:var(--surface);border:0;padding:5px 11px;cursor:pointer}
button:hover{background:var(--hover)}
.seg button+button{border-left:1px solid var(--border)}
.seg button[aria-pressed="true"]{background:var(--ink);color:var(--surface)}
.btn{border:1px solid var(--border);border-radius:8px}
.btn:disabled{opacity:.4;cursor:default}
main{display:grid;grid-template-columns:minmax(0,1fr) 300px;gap:16px;padding:16px 20px;max-width:1500px;margin:0 auto}
@media (max-width:900px){main{grid-template-columns:minmax(0,1fr);padding:12px 16px}header{padding:12px 16px}}
.card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:12px 14px}
.charts{display:flex;flex-direction:column;gap:12px}
.phead{display:flex;flex-wrap:wrap;align-items:baseline;gap:4px 16px;margin-bottom:4px}
.phead h2{font-size:13px;font-weight:600;margin:0}
.phead h2 span{color:var(--ink2);font-weight:400}
.legend{display:flex;gap:14px;font-size:12px;color:var(--ink2)}
.key{display:inline-flex;align-items:center;gap:5px}
.key i{display:inline-block;width:10px;height:3px;border-radius:2px}
.key b{color:var(--ink);font-weight:500;min-width:58px;display:inline-block;text-align:right}
canvas{display:block;width:100%;height:170px;touch-action:none}
canvas.short{height:120px}
aside{display:flex;flex-direction:column;gap:12px}
aside h3{font-size:12px;font-weight:600;margin:0 0 8px;color:var(--ink2);text-transform:uppercase;letter-spacing:.04em}
dl{display:grid;grid-template-columns:auto 1fr;gap:4px 12px;margin:0;font-size:13px}
dt{color:var(--ink2)}dd{margin:0;text-align:right}
table{width:100%;border-collapse:collapse;font-size:12px}
th{font-weight:500;color:var(--ink2);text-align:right;padding:2px 0 4px}
th:first-child,td:first-child{text-align:left}
td{text-align:right;padding:2px 0;border-top:1px solid var(--grid)}
.cap{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:8px}
.rec{color:var(--rec)}
.note{font-size:12px;color:var(--ink2);margin:6px 0 0}
footer{padding:0 20px 20px;font-size:12px;color:var(--ink2);max-width:1500px;margin:0 auto}
</style>
</head>
<body>
<header>
  <h1>SmartCane <span>· live IMU</span></h1>
  <span class="pill" id="conn"><span class="dot" id="connDot"></span><span id="connText">Connecting…</span></span>
  <div class="controls">
    <div class="seg" id="win" role="group" aria-label="Time window">
      <button data-w="5">5 s</button><button data-w="10" aria-pressed="true">10 s</button><button data-w="30">30 s</button>
    </div>
    <div class="seg" id="scale" role="group" aria-label="Y scale">
      <button data-s="auto" aria-pressed="true">Auto</button><button data-s="full">Full scale</button>
    </div>
    <button class="btn" id="pause" title="Space">Pause</button>
  </div>
</header>
<main>
  <div class="charts" id="charts"></div>
  <aside>
    <div class="card">
      <h3>Link</h3>
      <dl class="num">
        <dt>Sample rate</dt><dd id="mFs">–</dd>
        <dt>Δt jitter (SD)</dt><dd id="mJit">–</dd>
        <dt>Round trip</dt><dd id="mRtt">–</dd>
        <dt>Lost samples</dt><dd id="mLost">–</dd>
        <dt>Signal</dt><dd id="mRssi">–</dd>
        <dt>Sampler overruns</dt><dd id="mOver">–</dd>
      </dl>
    </div>
    <div class="card">
      <h3>Window statistics</h3>
      <table class="num"><thead><tr><th>Channel</th><th>Mean</th><th>SD</th><th>Min</th><th>Max</th></tr></thead>
      <tbody id="stats"></tbody></table>
      <p class="note">Over the visible window. Acc in g, gyro in °/s, distance in mm.</p>
    </div>
    <div class="card">
      <h3>Capture</h3>
      <div class="cap">
        <button class="btn" id="rec">● Record</button>
        <button class="btn" id="mark" disabled title="M">Mark event</button>
        <button class="btn" id="save" disabled>Save CSV</button>
      </div>
      <div class="num" id="capInfo">Not recording</div>
      <p class="note">Saved in the recorder's CSV format (raw mg / mdps / mm, t_ms from capture start).</p>
    </div>
  </aside>
</main>
<footer id="info">–</footer>
<script>
(() => {
'use strict';
const POLL_MS = 100, TIMEOUT_MS = 2500, BUF_CAP = 6000, STALE_MS = 5000;
const NCH = 7; // ax ay az gx gy gz dist

// ---- sample ring buffer (device time axis) ----
const R = {seq:new Float64Array(BUF_CAP), t:new Float64Array(BUF_CAP), gap:new Uint8Array(BUF_CAP),
  v:Array.from({length:NCH}, () => new Float32Array(BUF_CAP)), start:0, len:0};
const at = i => (R.start + i) % BUF_CAP;
function push(seq, t, vals, gap) {
  let k;
  if (R.len < BUF_CAP) { k = at(R.len); R.len++; } else { k = R.start; R.start = (R.start + 1) % BUF_CAP; }
  R.seq[k] = seq; R.t[k] = t; R.gap[k] = gap;
  for (let c = 0; c < NCH; c++) R.v[c][k] = vals[c];
}
function lowerBound(x) { // first i with t >= x
  let lo = 0, hi = R.len;
  while (lo < hi) { const m = (lo + hi) >> 1; if (R.t[at(m)] < x) lo = m + 1; else hi = m; }
  return lo;
}

const S = {boot:null, since:null, lastSeq:null, t0:null, received:0, lost:0, rtt:null, rssi:null,
  overruns:0, distOk:true, lastOk:0, failures:0, paused:false, frozenEnd:0, win:10, full:false,
  hover:null, dirty:true};
const CAP = {on:false, rows:[], lostAt:0, mark:false};

// ---- network ----
function ingest(text) {
  const nl = text.indexOf('\n');
  const head = nl < 0 ? text : text.slice(0, nl);
  if (head[0] !== '#') throw new Error('bad response');
  const m = {};
  for (const kv of head.slice(1).split(',')) { const e = kv.indexOf('='); m[kv.slice(0, e)] = kv.slice(e + 1); }
  if (m.boot !== S.boot) { // first contact, or the device rebooted: sequence restarts
    R.start = R.len = 0; S.lastSeq = null; S.t0 = null; S.lost = 0; S.received = 0; S.boot = m.boot;
  }
  S.rssi = +m.rssi; S.overruns = +m.overruns; S.distOk = m.dist === '1';
  const vals = new Array(NCH);
  const lines = nl < 0 ? [] : text.slice(nl + 1).split('\n');
  for (const line of lines) {
    if (!line) continue;
    const f = line.split(',');
    if (f.length !== 9) continue;
    const seq = +f[0];
    if (S.lastSeq !== null && seq <= S.lastSeq) continue;
    let gap = 0;
    if (S.lastSeq !== null && seq > S.lastSeq + 1) { S.lost += seq - S.lastSeq - 1; gap = 1; }
    S.lastSeq = seq; S.received++;
    const tUs = +f[1];
    if (S.t0 === null) S.t0 = tUs;
    const d = +f[8];
    vals[0] = f[2] / 1000; vals[1] = f[3] / 1000; vals[2] = f[4] / 1000;  // mg -> g
    vals[3] = f[5] / 1000; vals[4] = f[6] / 1000; vals[5] = f[7] / 1000;  // mdps -> dps
    vals[6] = d < 0 ? NaN : d;
    push(seq, (tUs - S.t0) / 1e6, vals, gap);
    if (CAP.on) {
      CAP.rows.push([tUs, +f[2], +f[3], +f[4], +f[5], +f[6], +f[7], d, CAP.mark ? 1 : 0]);
      CAP.mark = false;
    }
  }
  S.since = +m.next;
}

async function poll() {
  const t0 = performance.now();
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), TIMEOUT_MS);
  try {
    const r = await fetch(S.since === null ? 'samples' : 'samples?since=' + S.since, {cache:'no-store', signal:ctl.signal});
    if (!r.ok) throw new Error('HTTP ' + r.status);
    const txt = await r.text();
    const rtt = performance.now() - t0;
    S.rtt = S.rtt === null ? rtt : 0.8 * S.rtt + 0.2 * rtt;
    ingest(txt);
    S.failures = 0; S.lastOk = performance.now(); S.dirty = true;
  } catch (e) {
    S.failures++;
  } finally {
    clearTimeout(timer);
  }
  updateConn();
  // No overlapping requests; exponential backoff while the link is down.
  const delay = S.failures ? Math.min(1000, 150 * 2 ** Math.min(S.failures - 1, 3))
                           : Math.max(0, POLL_MS - (performance.now() - t0));
  setTimeout(poll, delay);
}

async function loadInfo() {
  try {
    const i = await (await fetch('info', {cache:'no-store'})).json();
    $('info').textContent = `ISM330DLC · ODR ${i.odr_hz} Hz · ±${i.acc_fs_g} g · ±${i.gyro_fs_dps} °/s · ` +
      `sampled every ${i.period_us / 1000} ms · device buffer ${(i.capacity * i.period_us / 1e6).toFixed(1)} s · ` +
      `distance sensor ${i.distance ? 'on' : 'off'} · ${i.mode === 'ap' ? 'access point' : 'WiFi'} ${i.ip} · boot ${i.boot}`;
  } catch (e) { setTimeout(loadInfo, 2000); }
}

// ---- UI ----
const $ = id => document.getElementById(id);
const PANELS = [
  {title:'Accelerometer', unit:'g', ch:[0,1,2], names:['x','y','z'], colors:['--s1','--s2','--s3'], minSpan:0.05, full:[-2,2], dp:3},
  {title:'Gyroscope', unit:'°/s', ch:[3,4,5], names:['x','y','z'], colors:['--s1','--s2','--s3'], minSpan:5, full:[-2000,2000], dp:1},
  {title:'Distance', unit:'mm', ch:[6], names:['tip'], colors:['--s7'], minSpan:20, full:[0,1300], dp:0, short:true},
];
let css = {};
function readColors() {
  const cs = getComputedStyle(document.documentElement);
  for (const k of ['--surface','--ink','--ink2','--grid','--axis','--s1','--s2','--s3','--s7','--good','--warn','--crit'])
    css[k] = cs.getPropertyValue(k).trim();
  S.dirty = true;
}
function buildPanels() {
  const root = $('charts');
  for (const P of PANELS) {
    const sec = document.createElement('section'); sec.className = 'card';
    const head = document.createElement('div'); head.className = 'phead';
    head.innerHTML = `<h2>${P.title} <span>${P.unit}</span></h2>`;
    const leg = document.createElement('div'); leg.className = 'legend num';
    P.valEls = P.ch.map((c, j) => {
      const k = document.createElement('span'); k.className = 'key';
      k.innerHTML = `<i style="background:var(${P.colors[j]})"></i>${P.names[j]} <b>–</b>`;
      leg.appendChild(k); return k.querySelector('b');
    });
    if (P.ch.length > 1) head.appendChild(leg); else { head.appendChild(leg); leg.firstChild.querySelector('i').remove(); }
    const cv = document.createElement('canvas'); if (P.short) cv.className = 'short';
    cv.setAttribute('role', 'img'); cv.setAttribute('aria-label', `${P.title} live plot`);
    sec.append(head, cv); root.appendChild(sec); P.canvas = cv;
    const move = e => { const r = cv.getBoundingClientRect(); S.hover = {x:e.clientX - r.left, w:r.width}; S.dirty = true; };
    cv.addEventListener('pointermove', move);
    cv.addEventListener('pointerdown', move);
    cv.addEventListener('pointerleave', () => { S.hover = null; S.dirty = true; });
  }
}

const M = {l:46, r:8, t:6, b:18};
function niceStep(span, n) {
  const raw = span / n, p = 10 ** Math.floor(Math.log10(raw)), f = raw / p;
  return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * p;
}
const decimals = step => Math.max(0, -Math.floor(Math.log10(step) + 1e-9));

function viewRange() {
  const end = S.paused ? S.frozenEnd : (R.len ? R.t[at(R.len - 1)] : 0);
  return {t0:end - S.win, t1:end};
}

function hoverIndex(v, plotW) {
  if (!S.hover || !R.len) return -1;
  const t = v.t0 + (S.hover.x - M.l) / plotW * S.win;
  if (t < v.t0 || t > v.t1) return -1;
  let i = Math.min(lowerBound(t), R.len - 1);
  if (i > 0 && Math.abs(R.t[at(i - 1)] - t) < Math.abs(R.t[at(i)] - t)) i--;
  return i;
}

let animating = false;
function drawPanel(P, v, i0, i1) {
  const cv = P.canvas, dpr = window.devicePixelRatio || 1;
  const W = cv.clientWidth, H = cv.clientHeight;
  if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, W, H);
  const pw = W - M.l - M.r, ph = H - M.t - M.b;

  // y range: autoscale on visible data (expand at once, shrink gently) or sensor full scale
  let lo = Infinity, hi = -Infinity;
  for (const c of P.ch) for (let i = i0; i < i1; i++) { const y = R.v[c][at(i)]; if (y === y) { if (y < lo) lo = y; if (y > hi) hi = y; } }
  let tl, th;
  const empty = lo > hi;
  if (S.full || empty) { [tl, th] = P.full; }
  else { const mid = (lo + hi) / 2, span = Math.max(hi - lo, P.minSpan) * 1.15; tl = mid - span / 2; th = mid + span / 2; }
  if (P.lo === undefined || S.full || empty) { P.lo = tl; P.hi = th; if (empty) P.fresh = true; }
  else if (P.fresh) { P.lo = tl; P.hi = th; P.fresh = false; }  // first data: snap, don't animate from full scale
  else {
    P.lo = tl < P.lo ? tl : P.lo + (tl - P.lo) * 0.15;
    P.hi = th > P.hi ? th : P.hi + (th - P.hi) * 0.15;
    if (Math.abs(P.lo - tl) + Math.abs(P.hi - th) > (th - tl) * 1e-3) animating = true;
  }
  const X = t => M.l + (t - v.t0) / S.win * pw;
  const Y = y => M.t + (P.hi - y) / (P.hi - P.lo) * ph;

  // grid + axes
  g.font = '11px system-ui,-apple-system,"Segoe UI",sans-serif';
  g.lineWidth = 1;
  const ys = niceStep(P.hi - P.lo, 4), yd = decimals(ys);
  g.fillStyle = css['--ink2']; g.textAlign = 'right'; g.textBaseline = 'middle';
  for (let y = Math.ceil(P.lo / ys) * ys; y <= P.hi + 1e-9; y += ys) {
    const py = Math.round(Y(y)) + 0.5;
    g.strokeStyle = Math.abs(y) < ys * 1e-6 ? css['--axis'] : css['--grid'];
    g.beginPath(); g.moveTo(M.l, py); g.lineTo(M.l + pw, py); g.stroke();
    g.fillText((Math.abs(y) < ys * 1e-6 ? 0 : y).toFixed(yd), M.l - 6, py);
  }
  const xs = S.win <= 5 ? 1 : S.win <= 10 ? 2 : 5;
  g.textAlign = 'center'; g.textBaseline = 'top';
  for (let s = 0; s <= S.win + 1e-9; s += xs) {
    const px = Math.round(M.l + pw - s / S.win * pw) + 0.5;
    g.strokeStyle = css['--grid']; g.beginPath(); g.moveTo(px, M.t); g.lineTo(px, M.t + ph); g.stroke();
    g.fillText(s === 0 ? '0 s' : '−' + s + ' s', Math.min(Math.max(px, M.l + 10), M.l + pw - 12), M.t + ph + 4);
  }

  // series: min/max decimation per pixel column when dense, so peaks are never dropped
  g.save(); g.beginPath(); g.rect(M.l, M.t, pw, ph); g.clip();
  g.lineWidth = 1.5; g.lineJoin = 'round'; g.lineCap = 'round';
  const dense = (i1 - i0) > pw * 1.5;
  P.ch.forEach((c, j) => {
    const arr = R.v[c];
    g.strokeStyle = css[P.colors[j]]; g.beginPath();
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
  g.restore();
  if (P.ch[0] === 6 && S.boot !== null && !S.distOk) {
    g.fillStyle = css['--ink2']; g.textAlign = 'center'; g.textBaseline = 'middle';
    g.fillText('Distance sensor not connected', M.l + pw / 2, M.t + ph / 2);
  }
  return {X, Y, ph};
}

function render() {
  const v = viewRange();
  const i0 = Math.max(0, lowerBound(v.t0) - 1), i1 = R.len ? lowerBound(v.t1 + 1e-9) : 0;
  animating = false;
  let hi = -1;
  PANELS.forEach((P, n) => {
    const geo = drawPanel(P, v, i0, i1);
    if (n === 0) hi = hoverIndex(v, P.canvas.clientWidth - M.l - M.r);
    const show = hi >= 0 ? hi : R.len - 1;
    P.ch.forEach((c, j) => { const y = show >= 0 ? R.v[c][at(show)] : NaN; P.valEls[j].textContent = y === y ? y.toFixed(P.dp) : '–'; });
    if (hi >= 0) { // crosshair, shared across panels
      const g = P.canvas.getContext('2d'), k = at(hi), px = Math.round(geo.X(R.t[k])) + 0.5;
      g.strokeStyle = css['--ink2']; g.lineWidth = 1; g.beginPath(); g.moveTo(px, M.t); g.lineTo(px, M.t + geo.ph); g.stroke();
      P.ch.forEach((c, j) => {
        const y = R.v[c][k]; if (y !== y) return;
        g.beginPath(); g.arc(px, geo.Y(y), 4, 0, 2 * Math.PI);
        g.fillStyle = css[P.colors[j]]; g.fill(); g.lineWidth = 2; g.strokeStyle = css['--surface']; g.stroke();
      });
      if (n === PANELS.length - 1) {
        const lbl = (R.t[k] - v.t1).toFixed(2) + ' s';
        g.font = '11px system-ui,sans-serif'; const tw = g.measureText(lbl).width + 8;
        const lx = Math.min(Math.max(px - tw / 2, M.l), M.l + P.canvas.clientWidth - M.l - M.r - tw);
        g.fillStyle = css['--ink']; g.fillRect(lx, M.t + geo.ph + 1, tw, 15);
        g.fillStyle = css['--surface']; g.textAlign = 'left'; g.textBaseline = 'top'; g.fillText(lbl, lx + 4, M.t + geo.ph + 3);
      }
    }
  });
  return {i0, i1};
}

// ---- side panels ----
const STATS = [['acc x',0,1,3],['acc y',1,1,3],['acc z',2,1,3],['|a|',-1,1,3],['gyro x',3,1,1],['gyro y',4,1,1],['gyro z',5,1,1],['dist',6,1,0]];
let lastStats = 0;
function updateStats(i0, i1) {
  const now = performance.now();
  if (now - lastStats < 250) return;
  lastStats = now;
  let html = '';
  for (const [name, c, , dp] of STATS) {
    let n = 0, sum = 0, sq = 0, mn = Infinity, mx = -Infinity;
    for (let i = Math.max(i0, 0); i < i1; i++) {
      const k = at(i);
      const y = c < 0 ? Math.hypot(R.v[0][k], R.v[1][k], R.v[2][k]) : R.v[c][k];
      if (y !== y) continue;
      n++; sum += y; sq += y * y; if (y < mn) mn = y; if (y > mx) mx = y;
    }
    const mean = sum / n, sd = n > 1 ? Math.sqrt(Math.max(0, (sq - n * mean * mean) / (n - 1))) : NaN;
    const fmt = x => (n && x === x) ? x.toFixed(dp) : '–';
    html += `<tr><td>${name}</td><td>${fmt(mean)}</td><td>${fmt(sd)}</td><td>${fmt(mn)}</td><td>${fmt(mx)}</td></tr>`;
  }
  $('stats').innerHTML = html;

  // device-side sampling quality over the last 2 s of device time (gaps excluded)
  if (R.len > 2) {
    const tEnd = R.t[at(R.len - 1)], j0 = lowerBound(tEnd - 2);
    let n = 0, s = 0, s2 = 0;
    for (let i = j0 + 1; i < R.len; i++) {
      const k = at(i); if (R.gap[k]) continue;
      const dt = (R.t[k] - R.t[at(i - 1)]) * 1000; n++; s += dt; s2 += dt * dt;
    }
    if (n > 1) {
      const m = s / n;
      $('mFs').textContent = (1000 / m).toFixed(1) + ' Hz';
      $('mJit').textContent = Math.sqrt(Math.max(0, (s2 - n * m * m) / (n - 1))).toFixed(3) + ' ms';
    }
  }
  $('mRtt').textContent = S.rtt === null ? '–' : S.rtt.toFixed(0) + ' ms';
  const tot = S.received + S.lost;
  $('mLost').textContent = tot ? `${S.lost} (${(100 * S.lost / tot).toFixed(2)} %)` : '–';
  $('mRssi').textContent = S.rssi === null ? '–' : S.rssi === 0 ? 'access point' : S.rssi + ' dBm';
  $('mOver').textContent = S.boot === null ? '–' : String(S.overruns);
  updateCapture();
}

function updateConn() {
  const age = performance.now() - S.lastOk;
  let state, color;
  if (S.lastOk && S.failures === 0 && age < 1000) { state = S.paused ? 'Live (view paused)' : 'Live'; color = '--good'; }
  else if (S.lastOk && age < STALE_MS) { state = 'Reconnecting…'; color = '--warn'; }
  else { state = S.lastOk ? 'Offline — retrying' : 'Connecting…'; color = S.lastOk ? '--crit' : '--ink2'; }
  $('connText').textContent = state;
  $('connDot').style.background = `var(${color})`;
}

// ---- capture to CSV (recorder format) ----
function updateCapture() {
  if (!CAP.rows.length && !CAP.on) { $('capInfo').textContent = 'Not recording'; return; }
  const r = CAP.rows, dur = r.length > 1 ? (r[r.length - 1][0] - r[0][0]) / 1e6 : 0;
  const lost = (CAP.on ? S.lost : CAP.lostEnd) - CAP.lostAt;
  $('capInfo').innerHTML = (CAP.on ? '<span class="rec">● Recording</span> · ' : 'Stopped · ') +
    `${dur.toFixed(1)} s · ${r.length} samples · ${lost} lost`;
}
$('rec').onclick = () => {
  if (!CAP.on) { CAP.rows = []; CAP.lostAt = S.lost; CAP.on = true; $('rec').textContent = '■ Stop'; $('save').disabled = true; $('mark').disabled = false; }
  else { CAP.on = false; CAP.lostEnd = S.lost; $('rec').textContent = '● Record'; $('save').disabled = !CAP.rows.length; $('mark').disabled = true; }
  lastStats = 0; updateStats(0, 0);
};
$('mark').onclick = () => { if (CAP.on) CAP.mark = true; };
$('save').onclick = () => {
  if (!CAP.rows.length) return;
  const t0 = CAP.rows[0][0];
  const out = ['t_ms,ax_mg,ay_mg,az_mg,gx_mdps,gy_mdps,gz_mdps,dist_mm,event'];
  for (const r of CAP.rows) out.push([Math.round((r[0] - t0) / 1000), ...r.slice(1)].join(','));
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([out.join('\n') + '\n'], {type:'text/csv'}));
  const d = new Date(), p = x => String(x).padStart(2, '0');
  a.download = `live_${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}_${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}.csv`;
  a.click(); setTimeout(() => URL.revokeObjectURL(a.href), 1000);
};

// ---- controls ----
function seg(id, attr, onPick) {
  $(id).addEventListener('click', e => {
    const b = e.target.closest('button'); if (!b) return;
    for (const x of $(id).querySelectorAll('button')) x.setAttribute('aria-pressed', String(x === b));
    onPick(b.dataset[attr]); S.dirty = true; lastStats = 0;
  });
}
seg('win', 'w', w => { S.win = +w; });
{ // optional initial window, e.g. /?win=30
  const w = new URLSearchParams(location.search).get('win');
  const b = w && $('win').querySelector(`button[data-w="${w}"]`);
  if (b) b.click();
}
seg('scale', 's', s => { S.full = s === 'full'; for (const P of PANELS) P.lo = undefined; });
function togglePause() {
  S.paused = !S.paused;
  if (S.paused) S.frozenEnd = R.len ? R.t[at(R.len - 1)] : 0;
  $('pause').textContent = S.paused ? 'Resume' : 'Pause';
  S.dirty = true; updateConn();
}
$('pause').onclick = togglePause;
document.addEventListener('keydown', e => {
  if (e.target.closest && e.target.closest('button,input')) return;
  if (e.code === 'Space') { e.preventDefault(); togglePause(); }
  else if (e.key === 'm' || e.key === 'M') $('mark').click();
});

// ---- main loop ----
function frame() {
  if (S.dirty || animating) {
    S.dirty = false;
    const {i0, i1} = render();
    updateStats(i0, i1);
  }
  requestAnimationFrame(frame);
}
buildPanels();
readColors();
matchMedia('(prefers-color-scheme: dark)').addEventListener('change', readColors);
window.addEventListener('resize', () => { S.dirty = true; });
setInterval(() => { updateConn(); S.dirty = true; }, 500);
loadInfo();
poll();
requestAnimationFrame(frame);
})();
</script>
</body>
</html>
)HTML";
