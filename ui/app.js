"use strict";
const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
const backend = () => window.__JUCE__ && window.__JUCE__.backend;
const send = (type, data = {}) => backend() && backend().emitEvent("cmd", { type, ...data });
const win = (type) => backend() && backend().emitEvent("win", { type });
const edSend = (data) => backend() && backend().emitEvent("ed", data);
const on = (id, fn) => backend() && backend().addEventListener(id, fn);
const esc = (s) => String(s ?? "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));
const mmss = (s) => `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, "0")}`;
const dbText = (db) => (db <= -59.9 ? "-∞" : `${db > 0 ? "+" : ""}${db.toFixed(1)}`);

let S = null;                 // last engine state
let curTrack = 0;             // track shown in Efectos / target of imports
let viewName = "tracks";
const shots = new Set();      // Rummage artwork keys available on disk
const keyCache = new Map();   // plugin name -> artwork key
const trackById = (id) => S?.tracks.find((t) => t.id === id);
const ordered = () => [...(S?.tracks || []).filter((t) => t.type !== "return"), ...(S?.tracks || []).filter((t) => t.type === "return")];  // returns at the bottom, like Ableton
const rate = () => S?.transport.rate || 48000;

// ---------- artwork: same key Rummage uses (sha1 of the normalised product name) ----------
const pkey = (n) => n.toLowerCase().replace(/\.(vst3|dll|clap|bundle|fst)$/, "")
  .replace(/\((x64|vst3?|clap|64.?bit)\)|[_ -]x64$|\s(mono|stereo|mono[-/]stereo|m\/s)$/g, "").replace(/[^a-z0-9]/g, "");
async function shotKey(name) {
  if (keyCache.has(name)) return keyCache.get(name);
  let k = null;
  try {
    const buf = await crypto.subtle.digest("SHA-1", new TextEncoder().encode(pkey(name)));
    k = "p" + [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("").slice(0, 12);
  } catch { /* no subtle crypto: fall back to placeholder art */ }
  keyCache.set(name, k);
  return k;
}
const hue = (s) => [...String(s)].reduce((h, c) => (h * 31 + c.charCodeAt(0)) % 360, 7);
const initials = (n) => String(n).replace(/[^A-Za-z0-9 ]/g, " ").trim().split(/\s+/).slice(0, 2).map((w) => w[0]).join("").toUpperCase();
function placeholder(el, name, vendor) {
  const h = hue(vendor || name);
  el.style.backgroundImage = `radial-gradient(120% 120% at 20% 0%, hsl(${h} 70% 42%) 0%, hsl(${(h + 40) % 360} 60% 18%) 70%)`;
  el.innerHTML = `<span class="ini">${esc(initials(name))}</span>`;
}
async function paintArt(el, name, vendor) {
  const k = await shotKey(name);
  if (k && shots.has(k)) { el.style.backgroundImage = `url(shots/${k}.jpg)`; el.innerHTML = ""; }
  else placeholder(el, name, vendor);
}

// ---------- icons ----------
const svg = (d) => `<svg viewBox="0 0 24 24">${d}</svg>`;
const I = {
  power: svg('<path d="M12 3v8"/><path d="M6.4 7.4a8 8 0 1 0 11.2 0"/>'),
  open: svg('<rect x="4" y="4" width="16" height="16" rx="3"/><path d="M9 15l6-6M10 9h5v5"/>'),
  x: svg('<path d="M6 6l12 12M18 6L6 18"/>'),
  in: svg('<rect x="9" y="3" width="6" height="11" rx="3"/><path d="M5 11a7 7 0 0 0 14 0M12 18v3"/>'),
  ret: svg('<path d="M9 14l-5-5 5-5"/><path d="M4 9h10a6 6 0 0 1 0 12h-3"/>'),
  out: svg('<path d="M4 10v4h4l5 4V6L8 10z"/><path d="M16 9a4 4 0 0 1 0 6M18.5 6.5a8 8 0 0 1 0 11"/>'),
  gain: svg('<path d="M4 18h16"/><path d="M7 14V9M12 14V5M17 14v-3"/>'),
  music: svg('<path d="M9 18V5l11-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="17" cy="16" r="3"/>'),
  folder: svg('<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>'),
  duck: svg('<path d="M3 12h4l3-7 4 14 3-7h4"/>'),
  more: svg('<circle cx="5" cy="12" r="1.6"/><circle cx="12" cy="12" r="1.6"/><circle cx="19" cy="12" r="1.6"/>'),
  phones: svg('<path d="M4 15v-3a8 8 0 0 1 16 0v3"/><rect x="3" y="14" width="4" height="7" rx="1.5"/><rect x="17" y="14" width="4" height="7" rx="1.5"/>'),
  fx: svg('<path d="M4 7h10M18 7h2M4 17h2M10 17h10"/><circle cx="16" cy="7" r="2"/><circle cx="8" cy="17" r="2"/>'),
  play: '<svg viewBox="0 0 24 24"><path d="M7 4.5v15l13-7.5z"/></svg>',
  pause: '<svg viewBox="0 0 24 24"><rect x="6" y="4.5" width="4.5" height="15" rx="1.2"/><rect x="13.5" y="4.5" width="4.5" height="15" rx="1.2"/></svg>',
};

// =====================================================================================
// Views
// =====================================================================================
function setView(v) {
  if (floats[v]) { raise(floats[v].win); return; }   // floating: just bring its window forward
  viewName = v;
  $$("#viewSeg button").forEach((b) => b.classList.toggle("on", b.dataset.view === v));
  moveSegThumb();
  $("#viewTracks").classList.toggle("on", v === "tracks");
  $("#viewMix").classList.toggle("on", v === "mix");
  $("#canvas").classList.toggle("on", v === "fx");
  $("#viewAn").classList.toggle("on", v === "an");
  send("analysis", { on: v === "an" });   // the engine only measures while you look
  $("#libHint").textContent = v === "fx" ? "Arrastra al lienzo. Suéltalo sobre un cable para meterlo en medio." : "Arrastra un plugin a una pista para ponerlo al final de su cadena.";
  try { localStorage.setItem("vl.viewName", v); } catch {}
  if (v === "tracks") requestAnimationFrame(layoutArr);
  if (v === "fx" && S) { renderNodes(); }
}
function moveSegThumb() {
  const b = $("#viewSeg button.on"), t = $("#viewSeg .seg-thumb");
  if (!b) return;
  t.style.width = `${b.offsetWidth}px`; t.style.transform = `translateX(${b.offsetLeft - 3}px)`;
}
$$("#viewSeg button").forEach((b) => (b.onclick = () => setView(b.dataset.view)));
function openTrackFx(id) { curTrack = id; setView("fx"); renderFxBar(); renderNodes(); fitSoon = true; }

// =====================================================================================
// Transport
// =====================================================================================
let playClock = { pos: 0, t: performance.now(), playing: false };   // interpolated between 30 Hz engine updates
const posNow = () => playClock.playing ? playClock.pos + ((performance.now() - playClock.t) / 1000) * rate() : playClock.pos;
function fmtTime(samples) {
  const s = samples / rate();
  return `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, "0")}.${Math.floor((s * 10) % 10)}`;
}
function fmtBars(samples) {
  const beats = (samples / rate()) * ((S?.transport.bpm || 120) / 60);
  return `${Math.floor(beats / 4) + 1}.${Math.floor(beats % 4) + 1}`;
}
$("#tpPlay").onclick = () => send("play");
$("#tpStop").onclick = () => send("stop");
$("#tpRec").onclick = () => send("rec");
$("#tpLoop").onclick = () => toggleLoop();
$("#tpMetro").onclick = () => send("metronome", { value: !S?.transport.metronome });
$("#bpmInput").addEventListener("change", (e) => send("bpm", { value: clamp(+e.target.value || 120, 30, 300) }));
function toggleLoop() {
  const t = S?.transport; if (!t) return;
  if (!t.looping && t.loopEnd <= t.loopStart) {   // no loop yet: 4 bars from the cursor
    const bar = (60 / t.bpm) * 4 * rate(), start = Math.floor(posNow() / bar) * bar;
    send("loop", { start, end: start + bar * 4, on: true });
  } else send("loop", { on: !t.looping });
}
function renderTransport() {
  const t = S.transport;
  $("#tpPlay").innerHTML = t.playing && !t.recording ? I.pause : I.play;
  $("#tpPlay").classList.toggle("on", t.playing);
  $("#tpRec").classList.toggle("on", t.recording);
  $("#tpLoop").classList.toggle("on", t.looping);
  $("#tpMetro").classList.toggle("on", t.metronome);
  if (document.activeElement !== $("#bpmInput")) $("#bpmInput").value = Math.round(t.bpm);
  $("#projName").textContent = S.project.name || "Proyecto";
}

// =====================================================================================
// Arrangement (Pistas)
// =====================================================================================
const ROW_H = 104, RULER_H = 32;
const arr = $("#arr"), lanes = $("#lanes"), lanesInner = $("#lanesInner"), heads = $("#heads"), ruler = $("#ruler");
let pxPerSec = 40, snap = true, selClip = null;   // selClip: { track, clip }
try { pxPerSec = +localStorage.getItem("vl.pps") || 40; } catch {}
$("#zoomRange").value = Math.round((Math.log(pxPerSec / 4) / Math.log(100)) * 100);
const sToX = (samples) => (samples / rate()) * pxPerSec;
const xToS = (x) => (x / pxPerSec) * rate();
const beatSamples = () => (60 / (S?.transport.bpm || 120)) * rate();
const snapS = (s, alt) => (snap && !alt ? Math.round(s / beatSamples()) * beatSamples() : s);
function timelineSamples() {
  let end = 0;
  for (const t of S?.tracks || []) for (const c of t.clips) end = Math.max(end, c.start + c.length);
  end = Math.max(end, posNow(), S?.transport.loopEnd || 0);
  return end + rate() * 90;   // room to keep going
}
const peaks = new Map();      // file -> Uint8Array (one byte per 256 samples)
const peaksAsked = new Set();
function askPeaks(file) {
  if (peaks.has(file) || peaksAsked.has(file)) return;
  peaksAsked.add(file); send("getPeaks", { file });
  setTimeout(() => { if (!peaks.has(file)) { peaksAsked.delete(file); renderArrangement(); } }, 4000);   // ask again if it never arrived
}

function trackHeadHTML(t) {
  const ins = S.inputChannels || [];
  const inputSel = t.type === "return" ? `<span class="th-sub">Retorno · reverb / delay</span>`
    : `<select data-tctl="input" title="Entrada">${[`<option value="-1">Sin entrada</option>`, ...ins.map((c, i) => `<option value="${i}">${esc(c)}</option>`)].join("")}</select>`;
  return `
    <i class="th-colour" style="background:${t.colour}"></i>
    <div class="th-top">
      <input class="th-name" value="${esc(t.name)}" spellcheck="false" maxlength="40" title="Doble clic para renombrar" readonly>
      <button class="icon" data-tact="menu" title="Más">${I.more}</button>
    </div>
    <div class="th-mid">${autoView[t.id] ? `<select data-tctl="lane" title="Parámetro automatizado">${t.autos.map((l) => `<option value="${l.id}">${esc(l.name)}</option>`).join("")}<option value="add">+ Añadir parámetro…</option><option value="del">Quitar este carril</option></select>` : inputSel}<input class="th-vol" type="range" min="-60" max="6" step="0.5" data-tctl="volume" title="Volumen"></div>
    <div class="th-bot">
      <button class="tbtn" data-tact="mute" title="Silenciar (M)">M</button>
      <button class="tbtn solo" data-tact="solo" title="Solo (S)">S</button>
      ${t.type === "return" ? "" : `<button class="tbtn arm" data-tact="arm" title="Armar para grabar">●</button>
      <button class="tbtn icon-t" data-tact="monitor" title="Escuchar la entrada en directo">${I.phones}</button>`}
      <button class="tbtn icon-t" data-tact="fx" title="Efectos de esta pista">${I.fx}</button>
      <button class="tbtn" data-tact="auto" title="Automatización: dibuja cómo cambia un parámetro">A</button>
      <div class="th-meter vmeter h" data-lv="t${t.id}out"><i></i><i></i></div>
    </div>`;
}

function renderArrangement() {
  if (!S) return;
  // heads
  const seenH = new Set(), firstRet = ordered().find((t) => t.type === "return")?.id;
  ordered().forEach((t, i) => {
    seenH.add(t.id);
    let h = heads.querySelector(`.th[data-id="${t.id}"]`);
    const sig = `${t.type}|${t.colour}|${(S.inputChannels || []).join(",")}|${autoView[t.id] || 0}|${t.autos.map((l) => l.id + l.name).join(",")}`;
    if (!h || h.dataset.sig !== sig) {
      if (!h) { h = document.createElement("div"); h.className = "th"; h.dataset.id = t.id; heads.appendChild(h); }
      h.dataset.sig = sig; h.innerHTML = trackHeadHTML(t);
    }
    h.style.order = i;
    h.classList.toggle("cur", t.id === curTrack);
    const nm = $(".th-name", h); if (document.activeElement !== nm) nm.value = t.name;
    $('[data-tact="mute"]', h).classList.toggle("on", t.mute);
    $('[data-tact="solo"]', h).classList.toggle("on", t.solo);
    $('[data-tact="arm"]', h)?.classList.toggle("on", t.arm);
    $('[data-tact="monitor"]', h)?.classList.toggle("on", t.monitor);
    const sel = $('[data-tctl="input"]', h); if (sel) sel.value = t.input;
    const lsel = $('[data-tctl="lane"]', h); if (lsel) lsel.value = autoView[t.id];
    $('[data-tact="auto"]', h).classList.toggle("on", !!autoView[t.id]);
    const vol = $('[data-tctl="volume"]', h); if (document.activeElement !== vol) vol.value = t.volumeDb;
    vol.title = `Volumen ${dbText(t.volumeDb)} dB`;
  });
  $$(".th", heads).forEach((h) => { if (!seenH.has(+h.dataset.id)) h.remove(); });
  placeReturnsBlock();
  // lanes
  const seenL = new Set();
  ordered().forEach((t, i) => {
    seenL.add(t.id);
    let lane = lanesInner.querySelector(`.lane[data-id="${t.id}"]`);
    if (!lane) { lane = document.createElement("div"); lane.className = "lane"; lane.dataset.id = t.id; lanesInner.appendChild(lane); }
    lane.style.order = i;
    lane.classList.toggle("cur", t.id === curTrack);
    lane.style.setProperty("--tc", t.colour);
    const seenC = new Set();
    for (const c of t.clips) {
      seenC.add(String(c.id));
      let el = lane.querySelector(`.rclip[data-clip="${c.id}"]`);
      if (!el) {
        el = document.createElement("div"); el.className = "rclip"; el.dataset.clip = c.id; el.dataset.track = t.id;
        el.innerHTML = `<canvas class="wave"></canvas><svg class="fades" preserveAspectRatio="none"><path class="fi"/><path class="fo"/></svg>
          <div class="clip-label"><span class="cn"></span><span class="cg" title="Ganancia del clip · arrastra arriba/abajo">0.0 dB</span></div>
          <i class="fh in" title="Fundido de entrada"></i><i class="fh out" title="Fundido de salida"></i>
          <i class="edge l"></i><i class="edge r"></i>`;
        lane.appendChild(el);
      }
      if (el.classList.contains("dragging")) continue;
      layoutClip(el, c);
    }
    $$(".rclip", lane).forEach((el) => { if (!seenC.has(el.dataset.clip)) el.remove(); });
    drawAutoLane(lane, t);
  });
  $$(".lane", lanesInner).forEach((l) => { if (!seenL.has(+l.dataset.id)) l.remove(); });
  placeReturnsBlock();
  layoutArr();
  bindMeters();
}

// Ableton-style: returns live in a block pinned to the bottom of the arrangement.
function placeReturnsBlock() {
  const list = ordered(), rets = list.filter((t) => t.type === "return"), firstIdx = list.findIndex((t) => t.type === "return");
  for (const box of [heads, lanesInner]) {
    let grow = box.querySelector(":scope > .ret-grow"), sep = box.querySelector(":scope > .ret-sep");
    if (!grow) { grow = document.createElement("div"); grow.className = "ret-grow"; box.appendChild(grow); }
    if (!sep) { sep = document.createElement("div"); sep.className = "ret-sep"; if (box === heads) sep.innerHTML = "<span>Retornos</span>"; box.appendChild(sep); }
    const at = firstIdx < 0 ? 9998 : firstIdx;
    grow.style.order = at; sep.style.order = at;
    sep.hidden = !rets.length;
    sep.style.bottom = `${rets.length * ROW_H}px`;
    rets.forEach((t, k) => {
      const row = box.querySelector(`:scope > [data-id="${t.id}"]`);
      if (row) { row.style.order = at + 1 + k; row.classList.add("ret"); row.style.bottom = `${(rets.length - 1 - k) * ROW_H}px`; }
    });
    for (const row of box.querySelectorAll(":scope > [data-id]")) if (!rets.some((t) => t.id === +row.dataset.id)) { row.classList.remove("ret"); row.style.bottom = ""; }
  }
}

function layoutClip(el, c) {
  const x = sToX(c.start), w = Math.max(4, sToX(c.length));
  el.style.transform = `translateX(${x}px)`;
  el.style.width = `${w}px`;
  el.classList.toggle("sel", selClip && selClip.clip === c.id);
  $(".cn", el).textContent = c.file.replace(/\.wav$/i, "");
  $(".cg", el).textContent = `${dbText(c.gainDb)} dB`;
  el.classList.toggle("narrow", w < 70);
  // fades: handle positions and the shaded curves
  const fi = sToX(c.fadeIn), fo = sToX(c.fadeOut), h = ROW_H - 10;
  $(".fh.in", el).style.left = `${clamp(fi, 0, w) - 5}px`;
  $(".fh.out", el).style.left = `${clamp(w - fo, 0, w) - 5}px`;
  const fades = $(".fades", el);
  fades.setAttribute("viewBox", `0 0 ${w} ${h}`);
  $(".fi", fades).setAttribute("d", fi > 0 ? fadePath(0, fi, h, c.curveIn, false) : "");
  $(".fo", fades).setAttribute("d", fo > 0 ? fadePath(w - fo, w, h, c.curveOut, true) : "");
  drawWave(el, c, w, h);
}
const shape = (x, curve) => (curve === 0 ? x : curve === 2 ? x * x : x * x * (3 - 2 * x));
function fadePath(x0, x1, h, curve, out) {   // shade the part the fade removes
  let d = `M${x0},0`;
  for (let i = 0; i <= 24; i++) {
    const u = i / 24, g = shape(out ? 1 - u : u, curve);
    d += ` L${x0 + (x1 - x0) * u},${h - g * h}`;
  }
  return d + ` L${x1},0 Z`;
}
function drawWave(el, c, w, h) {
  const cv = $(".wave", el), data = peaks.get(c.file);
  if (!data) { askPeaks(c.file); return; }
  const cw = Math.min(Math.ceil(w), 8192), dpr = devicePixelRatio || 1;   // canvas cap; CSS stretches beyond it
  const key = `${cw}|${c.offset}|${c.length}|${h}`;
  if (cv.dataset.key === key) return;
  cv.dataset.key = key;
  cv.width = cw * dpr; cv.height = h * dpr;
  const g = cv.getContext("2d");
  g.scale(dpr, dpr);
  g.fillStyle = "rgba(255,255,255,.78)";
  const spp = c.length / cw, mid = h / 2;
  for (let x = 0; x < cw; x++) {
    const a = Math.floor((c.offset + x * spp) / 256), b = Math.max(a + 1, Math.floor((c.offset + (x + 1) * spp) / 256));
    let pk = 0;
    for (let i = a; i < b && i < data.length; i++) pk = Math.max(pk, data[i]);
    const v = (pk / 255) * (mid - 3);
    g.fillRect(x, mid - v, 1, v * 2 || 1);
  }
}

function layoutArr() {
  if (!S || viewName !== "tracks") return;
  const total = sToX(timelineSamples());
  lanesInner.style.width = `${total}px`;
  const bar = (60 / S.transport.bpm) * 4 * pxPerSec;
  lanesInner.style.setProperty("--bar", `${bar}px`);
  lanesInner.style.setProperty("--beat", `${bar / 4}px`);
  drawRuler();
  drawLoop();
}

function drawRuler() {
  const cv = $("#rulerCanvas"), w = ruler.clientWidth, h = RULER_H, dpr = devicePixelRatio || 1;
  if (!w) return;
  if (cv.width !== w * dpr) { cv.width = w * dpr; cv.height = h * dpr; cv.style.width = `${w}px`; cv.style.height = `${h}px`; }
  const g = cv.getContext("2d");
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.clearRect(0, 0, w, h);
  const scroll = lanes.scrollLeft, beatPx = (60 / S.transport.bpm) * pxPerSec, barPx = beatPx * 4;
  const every = barPx < 28 ? Math.ceil(28 / barPx) * 4 : 1;   // label spacing when zoomed out
  g.font = "10.5px 'Segoe UI Variable Text', system-ui"; g.textBaseline = "middle";
  const first = Math.floor(scroll / beatPx);
  for (let b = first; b * beatPx - scroll < w; b++) {
    const x = Math.round(b * beatPx - scroll) + 0.5;
    const isBar = b % 4 === 0;
    if (!isBar && beatPx < 9) continue;
    g.strokeStyle = isBar ? "rgba(255,255,255,.28)" : "rgba(255,255,255,.1)";
    g.beginPath(); g.moveTo(x, isBar ? 10 : 20); g.lineTo(x, h); g.stroke();
    if (isBar && (b / 4) % every === 0) { g.fillStyle = "rgba(255,255,255,.55)"; g.fillText(String(b / 4 + 1), x + 4, 10); }
  }
}
function drawLoop() {
  const t = S.transport, band = $("#loopBand");
  const show = t.loopEnd > t.loopStart;
  band.hidden = !show;
  if (!show) return;
  band.style.transform = `translateX(${sToX(t.loopStart) - lanes.scrollLeft}px)`;
  band.style.width = `${sToX(t.loopEnd - t.loopStart)}px`;
  band.classList.toggle("on", t.looping);
}
function placePlayhead() {
  if (!S || viewName !== "tracks") return;
  const x = sToX(posNow()), ph = $("#playhead");
  ph.style.transform = `translateX(${x}px)`;   // lives inside the scrolling lanes
  ph.style.height = `${Math.max(lanesInner.offsetHeight, lanes.clientHeight)}px`;
  // follow while playing
  if (playClock.playing && !arrGesture) {
    const vw = lanes.clientWidth;
    if (x > lanes.scrollLeft + vw - 60) lanes.scrollLeft = x - 80;
    else if (x < lanes.scrollLeft) lanes.scrollLeft = Math.max(0, x - 80);
  }
}
lanes.addEventListener("scroll", () => { heads.scrollTop = lanes.scrollTop; drawRuler(); drawLoop(); }, { passive: true });
heads.addEventListener("wheel", (e) => { lanes.scrollTop += e.deltaY; e.preventDefault(); }, { passive: false });
function setZoom(pps, anchorClientX) {
  const r = lanes.getBoundingClientRect(), ax = anchorClientX != null ? anchorClientX - r.left : lanes.clientWidth / 2;
  const sAt = xToS(lanes.scrollLeft + ax);
  pxPerSec = clamp(pps, 4, 400);
  try { localStorage.setItem("vl.pps", pxPerSec); } catch {}
  $("#zoomRange").value = Math.round((Math.log(pxPerSec / 4) / Math.log(100)) * 100);
  renderArrangement();
  lanes.scrollLeft = Math.max(0, sToX(sAt) - ax);
}
$("#zoomRange").addEventListener("input", (e) => setZoom(4 * Math.pow(100, +e.target.value / 100)));
lanes.addEventListener("wheel", (e) => {
  if (e.ctrlKey) { e.preventDefault(); setZoom(pxPerSec * Math.exp(-e.deltaY * 0.0018), e.clientX); }
  else if (e.shiftKey) { e.preventDefault(); lanes.scrollLeft += e.deltaY; }
}, { passive: false });
$("#snapBtn").onclick = () => { snap = !snap; $("#snapBtn").classList.toggle("on", snap); };
$("#importBtn").onclick = () => {
  const t = trackById(curTrack) || S?.tracks.find((x) => x.type === "audio");
  if (t) send("importAudio", { track: t.id, at: Math.round(posNow()) });
};
$$("[data-add]").forEach((b) => (b.onclick = () => send("addTrack", { kind: b.dataset.add })));

// ruler: click/drag = move the playhead · drag the loop band = move it · its edges = resize · Shift+drag = draw a new loop
ruler.addEventListener("pointerdown", (e) => {
  if (e.button !== 0) return;
  const r = ruler.getBoundingClientRect(), t = S.transport;
  const sAt = (ev) => xToS(ev.clientX - r.left + lanes.scrollLeft);
  const band = e.target.closest(".loopband"), edge = e.target.closest(".lb-edge");
  const mode = edge ? (edge.classList.contains("l") ? "loopL" : "loopR") : band && !e.shiftKey ? "loopMove" : e.shiftKey ? "loopNew" : "seek";
  const s0 = sAt(e), ls = t.loopStart, le = t.loopEnd, minLen = beatSamples();
  ruler.setPointerCapture(e.pointerId);
  arrGesture = { mode: "ruler" };
  const apply = (ev) => {
    const s1 = sAt(ev), d = snapS(s1, ev.altKey) - snapS(s0, ev.altKey);
    if (mode === "seek") { seek(Math.max(0, snapS(s1, true))); return; }
    if (mode === "loopMove") { const len = le - ls, ns = Math.max(0, ls + d); t.loopStart = ns; t.loopEnd = ns + len; }
    if (mode === "loopL") t.loopStart = clamp(snapS(ls + (s1 - s0), ev.altKey), 0, le - minLen);
    if (mode === "loopR") t.loopEnd = Math.max(t.loopStart + minLen, snapS(le + (s1 - s0), ev.altKey));
    if (mode === "loopNew") { const a = snapS(s0, ev.altKey), b = snapS(s1, ev.altKey); t.loopStart = Math.min(a, b); t.loopEnd = Math.max(a, b, Math.min(a, b) + minLen); t.looping = true; }
    drawLoop();
  };
  apply(e);
  const up = () => {
    ruler.removeEventListener("pointermove", apply); ruler.removeEventListener("pointerup", up);
    arrGesture = null;
    if (mode !== "seek") send("loop", { start: Math.round(t.loopStart), end: Math.round(t.loopEnd), ...(mode === "loopNew" ? { on: true } : {}) });
  };
  ruler.addEventListener("pointermove", apply); ruler.addEventListener("pointerup", up);
});
function seek(s) { s = Math.max(0, Math.round(s)); playClock.pos = s; playClock.t = performance.now(); send("seek", { pos: s }); placePlayhead(); }

// heads: buttons, inputs, rename, menu
heads.addEventListener("click", (e) => {
  const h = e.target.closest(".th"); if (!h) return;
  const id = +h.dataset.id, t = trackById(id), b = e.target.closest("[data-tact]");
  selectTrack(id);
  if (!b) return;
  const a = b.dataset.tact;
  if (a === "fx") openTrackFx(id);
  else if (a === "menu") trackMenu(t, b);
  else if (["mute", "solo", "arm", "monitor"].includes(a)) send("setTrack", { track: id, key: a, value: !t[a] });
  else if (a === "auto") {
    if (autoView[id]) { delete autoView[id]; renderArrangement(); }
    else if (t.autos.length) { autoView[id] = t.autos[0].id; renderArrangement(); }
    else addParamMenu(t, b);
  }
});
heads.addEventListener("dblclick", (e) => {
  const nm = e.target.closest(".th-name"); if (!nm) return;
  nm.readOnly = false; nm.focus(); nm.select();
});
heads.addEventListener("keydown", (e) => {
  const nm = e.target.closest(".th-name");
  if (nm && e.key === "Enter") nm.blur();
  if (nm && e.key === "Escape") { nm.value = trackById(+nm.closest(".th").dataset.id)?.name || nm.value; nm.blur(); }
});
heads.addEventListener("focusout", (e) => {
  const nm = e.target.closest(".th-name"); if (!nm || nm.readOnly) return;
  nm.readOnly = true;
  const id = +nm.closest(".th").dataset.id;
  if (nm.value.trim() && nm.value !== trackById(id)?.name) send("setTrack", { track: id, key: "name", value: nm.value.trim() });
});
heads.addEventListener("input", (e) => {
  const c = e.target.dataset.tctl; if (c !== "volume") return;
  send("setTrack", { track: +e.target.closest(".th").dataset.id, key: "volume", value: +e.target.value });
  e.target.title = `Volumen ${dbText(+e.target.value)} dB`;
});
heads.addEventListener("change", (e) => {
  if (e.target.dataset.tctl === "input") send("setTrack", { track: +e.target.closest(".th").dataset.id, key: "input", value: +e.target.value });
  if (e.target.dataset.tctl === "lane") {
    const id = +e.target.closest(".th").dataset.id, t = trackById(id), v = e.target.value;
    if (v === "add") { e.target.value = autoView[id]; addParamMenu(t, e.target); }
    else if (v === "del") { send("autoRemove", { track: id, lane: autoView[id] }); delete autoView[id]; }
    else { autoView[id] = +v; renderArrangement(); }
  }
});
heads.addEventListener("contextmenu", (e) => { const h = e.target.closest(".th"); if (h) { e.preventDefault(); trackMenu(trackById(+h.dataset.id), { x: e.clientX, y: e.clientY }); } });
function selectTrack(id) {
  if (curTrack === id) return;
  curTrack = id;
  $$(".th", heads).forEach((h) => h.classList.toggle("cur", +h.dataset.id === id));
  $$(".lane", lanesInner).forEach((l) => l.classList.toggle("cur", +l.dataset.id === id));
  $$(".strip").forEach((s) => s.classList.toggle("cur", +s.dataset.id === id));
}
function trackMenu(t, at) {
  const list = ordered(), idx = list.indexOf(t);
  const items = [
    { label: "Efectos de la pista", act: () => openTrackFx(t.id) },
    t.type === "audio" && { label: "Importar audio aquí", act: () => send("importAudio", { track: t.id, at: Math.round(posNow()) }) },
    { sep: true },
    { label: "Renombrar", act: () => { const nm = $(`.th[data-id="${t.id}"] .th-name`); nm.readOnly = false; nm.focus(); nm.select(); } },
    t.type === "audio" && { label: "Entrada en estéreo", check: t.stereo, act: () => send("setTrack", { track: t.id, key: "stereo", value: !t.stereo }) },
    t.type === "audio" && { label: "Grabar con efectos", check: t.recordWet, act: () => send("setTrack", { track: t.id, key: "recordWet", value: !t.recordWet }) },
    { label: "Color", sub: ["#ff6a3d", "#64d2ff", "#30d158", "#bf5af2", "#ffd60a", "#ff375f", "#5e5ce6", "#ac8e68"].map((c) => ({ swatch: c, act: () => send("setTrack", { track: t.id, key: "colour", value: c }) })) },
    { sep: true },
    idx > 0 && list[idx - 1].type === t.type && { label: "Subir", act: () => send("moveTrack", { track: t.id, index: S.tracks.indexOf(list[idx - 1]) }) },
    idx < list.length - 1 && list[idx + 1].type === t.type && { label: "Bajar", act: () => send("moveTrack", { track: t.id, index: S.tracks.indexOf(list[idx + 1]) }) },
    { label: "Eliminar pista", danger: true, act: () => send("removeTrack", { track: t.id }) },
  ];
  popMenu(items, at);
}

// lanes: clips (move / trim / fades / gain), click empty = seek + select track
let arrGesture = null;
lanesInner.addEventListener("pointerdown", (e) => {
  if (e.button !== 0) return;
  const lane = e.target.closest(".lane"); if (!lane) return;
  const tid = +lane.dataset.id, t = trackById(tid);
  selectTrack(tid);
  const el = e.target.closest(".rclip");
  const r = lanesInner.getBoundingClientRect();
  const sAt = xToS(e.clientX - r.left);
  if (!el) { selClip = null; $$(".rclip.sel").forEach((c) => c.classList.remove("sel")); seek(snapS(sAt, e.altKey)); return; }
  const c = t.clips.find((k) => k.id === +el.dataset.clip); if (!c) return;
  selClip = { track: tid, clip: c.id };
  $$(".rclip.sel").forEach((k) => k.classList.remove("sel")); el.classList.add("sel");
  const mode = e.target.classList.contains("fh") ? (e.target.classList.contains("in") ? "fadeIn" : "fadeOut")
    : e.target.classList.contains("edge") ? (e.target.classList.contains("l") ? "trimL" : "trimR")
    : e.target.classList.contains("cg") ? "gain" : "move";
  arrGesture = { mode, el, c: { ...c }, orig: c, sx: e.clientX, sy: e.clientY, moved: false, tid };
  el.setPointerCapture(e.pointerId);
  e.preventDefault();
});
lanesInner.addEventListener("pointermove", (e) => {
  const g = arrGesture; if (!g) return;
  const dxs = xToS(e.clientX - g.sx);
  if (!g.moved && Math.abs(e.clientX - g.sx) < 3 && Math.abs(e.clientY - g.sy) < 3) return;
  g.moved = true; g.el.classList.add("dragging");
  const o = g.orig, c = g.c, total = Infinity;
  if (g.mode === "move") {
    c.start = Math.max(0, snapS(o.start + dxs, e.altKey));
    // vertical: follow the pointer to another audio track
    const lane = $$(".lane", lanesInner).find((l) => { const r = l.getBoundingClientRect(); return e.clientY >= r.top && e.clientY < r.bottom; });   // by height: the dragged clip itself must not count
    const to = lane && trackById(+lane.dataset.id);
    g.to = to && to.type === "audio" ? to.id : g.tid;
    const from = lanesInner.querySelector(`.lane[data-id="${g.tid}"]`), dest = lanesInner.querySelector(`.lane[data-id="${g.to}"]`);
    g.dy = from && dest ? dest.offsetTop - from.offsetTop : 0;
    $$(".lane.drop-lane").forEach((x) => x.classList.remove("drop-lane"));
    if (g.to !== g.tid) dest?.classList.add("drop-lane");
  }
  if (g.mode === "trimL") {
    const ns = clamp(snapS(o.start + dxs, e.altKey), o.start - o.offset, o.start + o.length - rate() * 0.02);
    c.start = Math.max(0, ns); c.offset = o.offset + (c.start - o.start); c.length = o.length - (c.start - o.start);
  }
  if (g.mode === "trimR") c.length = clamp(snapS(o.start + o.length + dxs, e.altKey) - o.start, rate() * 0.02, total);
  if (g.mode === "fadeIn") c.fadeIn = clamp(o.fadeIn + dxs, 0, o.length - o.fadeOut);
  if (g.mode === "fadeOut") c.fadeOut = clamp(o.fadeOut - dxs, 0, o.length - o.fadeIn);
  if (g.mode === "gain") c.gainDb = clamp(o.gainDb - (e.clientY - g.sy) * 0.15, -60, 12);
  layoutClip(g.el, c);
  if (g.mode === "move" && g.dy) g.el.style.transform += ` translateY(${g.dy}px)`;
});
lanesInner.addEventListener("pointerup", () => {
  const g = arrGesture; arrGesture = null; if (!g) return;
  g.el.classList.remove("dragging");
  if (!g.moved) return;
  const o = g.orig, c = g.c, base = { track: g.tid, clip: o.id };
  $$(".lane.drop-lane").forEach((x) => x.classList.remove("drop-lane"));
  if (g.mode === "move" && (c.start !== o.start || (g.to && g.to !== g.tid))) {
    send("moveClip", { ...base, start: Math.round(c.start), ...(g.to && g.to !== g.tid ? { toTrack: g.to } : {}) });
    if (g.to && g.to !== g.tid) { g.el.remove(); selClip = { track: g.to, clip: o.id }; selectTrack(g.to); }
  }
  if (g.mode.startsWith("trim")) send("trimClip", { ...base, start: Math.round(c.start), offset: Math.round(c.offset), length: Math.round(c.length) });
  if (g.mode === "fadeIn") send("clipFade", { ...base, fadeIn: Math.round(c.fadeIn) });
  if (g.mode === "fadeOut") send("clipFade", { ...base, fadeOut: Math.round(c.fadeOut) });
  if (g.mode === "gain") send("clipGain", { ...base, db: Math.round(c.gainDb * 2) / 2 });
});
lanesInner.addEventListener("dblclick", (e) => {
  const cg = e.target.closest(".cg");
  if (cg) { const el = cg.closest(".rclip"); send("clipGain", { track: +el.dataset.track, clip: +el.dataset.clip, db: 0 }); }
});
lanesInner.addEventListener("contextmenu", (e) => {
  const el = e.target.closest(".rclip"); if (!el) return;
  e.preventDefault();
  const tid = +el.dataset.track, t = trackById(tid), c = t.clips.find((k) => k.id === +el.dataset.clip); if (!c) return;
  selClip = { track: tid, clip: c.id }; renderArrangement();
  const base = { track: tid, clip: c.id };
  const at = xToS(e.clientX - lanesInner.getBoundingClientRect().left);
  const curves = ["Lineal", "Suave (ease in-out)", "Exponencial"];
  const fadeLen = Math.min(rate() * 0.5, c.length / 3);
  popMenu([
    { label: "Dividir aquí", act: () => send("splitClip", { ...base, at: Math.round(snapS(at, e.altKey)) }) },
    { label: "Dividir en el cursor", act: () => send("splitClip", { ...base, at: Math.round(posNow()) }) },
    { sep: true },
    { label: "Fundido de entrada", sub: [
      { label: c.fadeIn > 0 ? "Quitar" : "Añadir (0,5 s)", act: () => send("clipFade", { ...base, fadeIn: c.fadeIn > 0 ? 0 : Math.round(fadeLen) }) },
      { sep: true }, ...curves.map((n, i) => ({ label: n, check: c.curveIn === i, act: () => send("clipFade", { ...base, curveIn: i }) })) ] },
    { label: "Fundido de salida", sub: [
      { label: c.fadeOut > 0 ? "Quitar" : "Añadir (0,5 s)", act: () => send("clipFade", { ...base, fadeOut: c.fadeOut > 0 ? 0 : Math.round(fadeLen) }) },
      { sep: true }, ...curves.map((n, i) => ({ label: n, check: c.curveOut === i, act: () => send("clipFade", { ...base, curveOut: i }) })) ] },
    { label: "Ganancia", sub: [-6, -3, 0, 3, 6].map((db) => ({ label: `${db > 0 ? "+" : ""}${db} dB`, check: Math.abs(c.gainDb - db) < 0.25, act: () => send("clipGain", { ...base, db }) })) },
    { sep: true },
    { label: "Eliminar clip", danger: true, act: () => send("removeClip", base) },
  ], { x: e.clientX, y: e.clientY });
});

// =====================================================================================
// Mixer (Mezcla)
// =====================================================================================
const strips = $("#strips");
// Custom controls: .knob (pan, sends) and .fader (volume, master). Value lives in data-v.
const panText = (p) => (Math.abs(p) < 0.005 ? "C" : `${p < 0 ? "L" : "R"} ${Math.round(Math.abs(p) * 100)}`);
const arcPath = (a, b, r = 15) => {
  if (b - a < 0.5) return "";
  const p = (d) => `${(20 + r * Math.sin((d * Math.PI) / 180)).toFixed(2)} ${(20 - r * Math.cos((d * Math.PI) / 180)).toFixed(2)}`;
  return `M${p(a)}A${r} ${r} 0 ${b - a > 180 ? 1 : 0} 1 ${p(b)}`;
};
function knobHTML(k, label, attrs, min, max, def, title) {
  return `<div class="knob" data-k="${k}" ${attrs} data-min="${min}" data-max="${max}" data-def="${def}" data-v="${def}" title="${esc(title)}" tabindex="0">
    <svg viewBox="0 0 40 40"><path class="kn-track" d="${arcPath(-135, 135)}"/><path class="kn-arc"/><line class="kn-ptr" x1="20" y1="13" x2="20" y2="7"/></svg>
    <span class="kn-label" >${esc(label)}</span><output class="kn-val mono"></output></div>`;
}
const FADER_TICKS = [12, 6, 0, -6, -12, -24, -36, -48];
function faderHTML(k, min, max, lv, title) {
  const y = (db) => (((max - db) / (max - min)) * 100).toFixed(2);
  const ticks = FADER_TICKS.filter((d) => d <= max && d > min)
    .map((d) => `<span style="top:${y(d)}%"${d === 0 ? ' class="zero"' : ""}>${d > 0 ? "+" + d : d}</span>`).join("");
  return `<div class="fader-wrap">
    <div class="fd-scale">${ticks}<span style="top:100%">-∞</span></div>
    <div class="fader" data-k="${k}" data-min="${min}" data-max="${max}" data-def="0" data-v="0" title="${esc(title)}" tabindex="0">
      <i class="fd-rail"></i><i class="fd-fill"></i><i class="fd-zero" style="top:${y(0)}%"></i><b class="fd-cap"></b>
    </div>
    <div class="fd-mcol" title="Nivel de salida (0 dBFS arriba)"><div class="vmeter v" data-lv="${lv}" style="top:${y(0)}%"><i></i><i></i></div></div>
  </div>`;
}
function setCtl(el, v) {
  const min = +el.dataset.min, max = +el.dataset.max;
  v = clamp(+v, min, max); el.dataset.v = v;
  const f = (v - min) / (max - min);
  if (el.classList.contains("fader")) {
    el.style.setProperty("--f", f);
    const out = el.closest(".strip")?.querySelector(".st-db");
    if (out) { out.textContent = `${dbText(v)} dB`; out.classList.toggle("hot", v > 0.05); }
    return;
  }
  if (el.classList.contains("hs")) {
    el.style.setProperty("--f", f);
    $(".hs-val", el).textContent = v <= -59.9 ? "Apagado" : `${dbText(v)} dB`;
    el.classList.toggle("off", v <= -59.9);
    return;
  }
  const a = -135 + 270 * f, from = el.dataset.k === "pan" ? 0 : -135;
  $(".kn-arc", el).setAttribute("d", arcPath(Math.min(from, a), Math.max(from, a)));
  $(".kn-ptr", el).setAttribute("transform", `rotate(${a.toFixed(1)} 20 20)`);
  $(".kn-val", el).textContent = el.dataset.k === "pan" ? panText(v) : `${dbText(v)} dB`;
  el.classList.toggle("off", el.dataset.k === "send" && v <= -59.9);
}
function applyCtl(el, v) {
  setCtl(el, v); v = +el.dataset.v;
  const k = el.dataset.k, id = +el.closest(".strip").dataset.id;
  if (k === "master") send("outputGain", { db: v });
  else if (k === "volume" || k === "pan") send("setTrack", { track: id, key: k, value: v });
  else if (k === "send") send("setSend", { track: id, ret: +el.dataset.ret, db: v });
}
function stripHTML(t) {
  const ret = t.type === "return";
  const sends = ret ? "" : S.tracks.filter((r) => r.type === "return").map((r) => `
    <div class="hs" data-k="send" data-ret="${r.id}" data-min="-60" data-max="6" data-def="-60" data-v="-60" tabindex="0"
      title="Envío a ${esc(r.name)}. Arrastra a los lados, rueda (Mayús = fino); doble clic lo apaga">
      <span class="hs-name">${esc(r.name)}</span><output class="hs-val mono"></output><i class="hs-bar"><i></i></i></div>`).join("");
  const fx = t.chain.slice(0, 4).map((n, i) => `<li><b>${i + 1}</b><span>${esc(n)}</span></li>`).join("")
    + (t.chain.length > 4 ? `<li class="more">+${t.chain.length - 4} más</li>` : "");
  return `
    <i class="st-colour"></i>
    <header class="st-head"><div class="st-name" title="${esc(t.name)}">${esc(t.name)}</div><span class="st-type">${ret ? "Retorno" : "Audio"}</span></header>
    <button class="st-fx" data-sact="fx" title="Abrir los efectos de esta pista">
      <span class="st-cap">Efectos${t.chain.length ? `<em>${t.chain.length}</em>` : ""}</span>
      ${t.chain.length ? `<ol>${fx}</ol>` : '<span class="st-empty">+ Añadir efectos</span>'}
    </button>
    <div class="st-pan">${knobHTML("pan", "Panorama", "", -1, 1, 0, "Panorama. Doble clic lo centra")}</div>
    <span class="st-cap">Volumen</span>
    ${faderHTML("volume", -60, 6, `t${t.id}out`, "Volumen. Arrastra, haz clic en el carril o usa la rueda (Mayús = fino); doble clic = 0 dB")}
    <output class="st-db mono"></output>
    <div class="st-btns">
      <button class="tbtn" data-sact="mute" title="Silenciar">M</button><button class="tbtn solo" data-sact="solo" title="Solo">S</button>
      ${ret ? "" : '<button class="tbtn arm" data-sact="arm" title="Armar para grabar">●</button>'}
    </div>
    ${sends ? `<div class="st-sends2"><span class="st-cap">Envíos a retornos</span>${sends}</div>` : ""}
    <div class="st-port" data-port="${t.id}" title="Sidechain: arrastra este punto hasta otra pista para que «${esc(t.name)}» la controle"></div>`;
}
function masterHTML() {
  return `
    <i class="st-colour" style="background:linear-gradient(90deg,#ff9a52,#d92d4a)"></i>
    <header class="st-head"><div class="st-name">Máster</div><span class="st-type">Salida</span></header>
    <div class="st-master-info"><span><span class="dot" id="mDiscordDot"></span>Salida virtual</span><span class="st-note">Cascos, salida virtual y grabación</span></div>
    <label class="toggle"><input type="checkbox" id="mMonitor"><span></span>Escucharme</label>
    <button class="rec" id="recBtn" title="Grabar la mezcla entera (lo que sale por la salida virtual)"><i></i><span id="recText">Grabar mezcla</span></button>
    <span class="st-cap">Volumen</span>
    ${faderHTML("master", -60, 12, "master", "Volumen del máster. Doble clic = 0 dB")}
    <output class="st-db mono" id="mDb"></output>`;
}
let ctlDrag = null, portDrag = null;
const busy = (el) => ctlDrag?.el === el || el.dataset.editing;
function renderMixer() {
  if (!S) return;
  const seen = new Set(), firstRet = ordered().find((t) => t.type === "return")?.id;
  ordered().forEach((t, i) => {
    seen.add(t.id);
    let el = strips.querySelector(`.strip[data-id="${t.id}"]`);
    const sig = `${t.type}|${t.colour}|${t.name}|${t.chain.join(",")}|${S.tracks.filter((r) => r.type === "return").map((r) => r.id + r.name).join(",")}`;
    if (!el || el.dataset.sig !== sig) {
      if (!el) { el = document.createElement("div"); el.className = "strip"; el.dataset.id = t.id; strips.appendChild(el); }
      el.dataset.sig = sig; el.innerHTML = stripHTML(t); el.style.setProperty("--c", t.colour);
    }
    el.style.order = i;
    el.classList.toggle("first-ret", t.id === firstRet);
    el.classList.toggle("cur", t.id === curTrack);
    el.classList.toggle("muted", t.mute);
    for (const c of $$(".knob, .fader, .hs", el)) {
      if (busy(c)) continue;
      const k = c.dataset.k;
      setCtl(c, k === "volume" ? t.volumeDb : k === "pan" ? t.pan : t.sends.find((x) => x.ret === +c.dataset.ret)?.db ?? -60);
    }
    $('[data-sact="mute"]', el).classList.toggle("on", t.mute);
    $('[data-sact="solo"]', el).classList.toggle("on", t.solo);
    $('[data-sact="arm"]', el)?.classList.toggle("on", t.arm);
  });
  $$(".strip[data-id]", strips).forEach((el) => { if (!seen.has(+el.dataset.id)) el.remove(); });
  let m = $(".strip.master", strips);
  if (!m) {
    m = document.createElement("div"); m.className = "strip master"; m.innerHTML = masterHTML(); strips.appendChild(m);
    $("#mMonitor").onchange = (e) => send("monitor", { value: e.target.checked });
    $("#recBtn").onclick = () => send("recordMix", { value: !recordingMix });
  }
  m.style.order = 9999;
  const mf = $(".fader", m);
  if (!busy(mf)) setCtl(mf, S.outputGainDb);
  $("#mMonitor").checked = S.monitor;
  bindMeters();
  drawScLane();
}
strips.addEventListener("pointerdown", (e) => {
  if (e.button !== 0) return;
  const port = e.target.closest(".st-port");
  if (port) { e.preventDefault(); port.setPointerCapture(e.pointerId); portDrag = { src: +port.dataset.port, port }; strips.classList.add("sc-dragging"); return; }
  if (e.target.closest(".kn-val, .hs-val, .val-edit")) return;   // the numbers are for double-click editing
  const el = e.target.closest(".knob, .fader, .hs"); if (!el) return;
  e.preventDefault(); el.setPointerCapture(e.pointerId); el.focus({ preventScroll: true });
  const min = +el.dataset.min, max = +el.dataset.max, fader = el.classList.contains("fader");
  const h = el.classList.contains("hs");
  // A click on a bar or the fader rail jumps there, except with Shift (fine adjust from where it is).
  if (!e.shiftKey && h) {
    const r = $(".hs-bar", el).getBoundingClientRect();
    applyCtl(el, Math.round((min + clamp((e.clientX - r.left) / r.width, 0, 1) * (max - min)) * 10) / 10);
  } else if (!e.shiftKey && fader && !e.target.closest(".fd-cap")) {
    const r = el.getBoundingClientRect();
    applyCtl(el, Math.round((max - ((e.clientY - r.top) / r.height) * (max - min)) * 10) / 10);
  }
  ctlDrag = { el, h, x: e.clientX, y: e.clientY, v: +el.dataset.v,
    px: h ? $(".hs-bar", el).clientWidth : fader ? el.clientHeight : 180 };
  el.classList.add("drag");
});
strips.addEventListener("pointermove", (e) => {
  if (portDrag) { drawScLane(e); return; }
  if (!ctlDrag) return;
  // Incremental, so pressing or releasing Shift mid-drag never makes the value jump.
  const d = ctlDrag, el = d.el, min = +el.dataset.min, max = +el.dataset.max, q = el.dataset.k === "pan" ? 100 : 10;
  const delta = d.h ? e.clientX - d.x : d.y - e.clientY;
  d.x = e.clientX; d.y = e.clientY;
  d.v = clamp(d.v + (delta / d.px) * (max - min) * (e.shiftKey ? 0.1 : 1), min, max);
  applyCtl(el, Math.round(d.v * q) / q);
});
const endCtl = (e) => {
  if (portDrag) {
    const { src } = portDrag; portDrag = null; strips.classList.remove("sc-dragging");
    const dst = stripAtX(e.clientX);
    drawScLane();
    if (dst && dst !== src && e.type === "pointerup") offerSidechain(src, dst, e);
  }
  ctlDrag?.el.classList.remove("drag"); ctlDrag = null;
};
strips.addEventListener("pointerup", endCtl);
strips.addEventListener("pointercancel", endCtl);
strips.addEventListener("wheel", (e) => {
  const el = e.target.closest(".knob, .fader, .hs"); if (!el) return;
  e.preventDefault();
  const step = el.dataset.k === "pan" ? (e.shiftKey ? 0.01 : 0.05) : e.shiftKey ? 0.1 : 0.5;
  applyCtl(el, +el.dataset.v + (e.deltaY < 0 ? step : -step));
}, { passive: false });
strips.addEventListener("keydown", (e) => {
  const el = e.target.closest(".knob, .fader, .hs"); if (!el || !["ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight"].includes(e.key)) return;
  e.preventDefault(); e.stopPropagation();
  const step = el.dataset.k === "pan" ? 0.05 : 0.5;
  applyCtl(el, +el.dataset.v + (e.key === "ArrowUp" || e.key === "ArrowRight" ? step : -step));
});
strips.addEventListener("dblclick", (e) => {   // double-click a number = type it; a control = its default
  if (e.target.closest(".val-edit")) return;
  const out = e.target.closest(".st-db, .kn-val, .hs-val");
  if (out) { const ctl = out.matches(".st-db") ? $(".fader", out.closest(".strip")) : out.closest(".knob, .hs"); if (ctl) editValue(out, ctl); return; }
  const el = e.target.closest(".knob, .fader, .hs"); if (el) applyCtl(el, +el.dataset.def);
});
function parseVal(s, pan) {
  s = s.trim().toUpperCase().replace(",", ".").replace(/\s*DB$/, "").trim();
  if (pan) {
    if (s === "C" || s === "") return 0;
    const m = s.match(/^([LR])?\s*(-?\d+(?:\.\d+)?)$/); if (!m) return null;
    const n = +m[2] / 100;
    return m[1] === "L" ? -Math.abs(n) : m[1] === "R" ? Math.abs(n) : n;
  }
  if (/^-?(INF|∞|OFF|APAGADO)$/.test(s)) return -60;
  const n = parseFloat(s);
  return Number.isFinite(n) ? n : null;
}
console.assert(parseVal("L 35", true) === -0.35 && parseVal("r20", true) === 0.2 && parseVal("-3,5 dB") === -3.5 && parseVal("-inf") === -60 && parseVal("x") === null);
function editValue(out, ctl) {
  const pan = ctl.dataset.k === "pan", v = +ctl.dataset.v;
  ctl.dataset.editing = 1;
  const inp = document.createElement("input");
  inp.className = "val-edit mono";
  inp.value = pan ? panText(v) : v <= -59.9 ? "-inf" : v.toFixed(1);
  inp.title = pan ? "Escribe C, L 30 o R 30 y pulsa Intro" : "Escribe los dB (p. ej. -6) y pulsa Intro; Esc cancela";
  out.textContent = ""; out.appendChild(inp); inp.focus(); inp.select();
  let done = false;
  const finish = (ok) => {
    if (done) return; done = true; delete ctl.dataset.editing;
    const n = ok ? parseVal(inp.value, pan) : null;
    if (n != null) applyCtl(ctl, n); else setCtl(ctl, v);
  };
  inp.onkeydown = (e) => { e.stopPropagation(); if (e.key === "Enter") finish(true); else if (e.key === "Escape") finish(false); };
  inp.onblur = () => finish(true);
  inp.onpointerdown = (e) => e.stopPropagation();
}
strips.addEventListener("click", (e) => {
  const link = e.target.closest(".sc-link");
  if (link) { scLinkMenu(+link.dataset.node, e); return; }
  const el = e.target.closest(".strip[data-id]"); if (!el) return;
  const id = +el.dataset.id, t = trackById(id), b = e.target.closest("[data-sact]");
  selectTrack(id);
  if (!b) return;
  if (b.dataset.sact === "fx") openTrackFx(id);
  else send("setTrack", { track: id, key: b.dataset.sact, value: !t[b.dataset.sact] });
});

// ---------- Sidechain lane: cables under the strips, like FL's routing ----------
const scSvg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
scSvg.classList.add("sc-lane"); strips.appendChild(scSvg);
new ResizeObserver(() => drawScLane()).observe(strips);
const stripCx = (id) => { const s = strips.querySelector(`.strip[data-id="${id}"]`); return s ? s.offsetLeft + s.offsetWidth / 2 : null; };
function stripAtX(clientX) {
  const x = clientX - strips.getBoundingClientRect().left + strips.scrollLeft;
  const s = $$(".strip[data-id]", strips).find((el) => x >= el.offsetLeft - 7 && x <= el.offsetLeft + el.offsetWidth + 7);
  return s ? +s.dataset.id : null;
}
function drawScLane(drag) {
  if (!S) return;
  const list = $$(".strip", strips); if (!list.length) return;
  const top = Math.max(...list.map((s) => s.offsetTop + s.offsetHeight)), H = 92;
  Object.assign(scSvg.style, { top: `${top}px`, width: `${strips.scrollWidth}px`, height: `${H}px` });
  const links = S.nodes.filter((n) => n.scTrack && stripCx(n.scTrack) != null && stripCx(n.track) != null);
  let html = "";
  links.forEach((n, i) => {
    const a = stripCx(n.scTrack), b = stripCx(n.track), depth = 26 + (i % 4) * 14, src = trackById(n.scTrack);
    const d = a === b ? `M${a - 6} 0C${a - 34} ${depth * 1.3} ${a + 34} ${depth * 1.3} ${a + 6} 0` : `M${a} 0C${a} ${depth * 1.33} ${b} ${depth * 1.33} ${b} 0`;
    html += `<g class="sc-link" data-node="${n.id}" style="--c:${src?.colour || "#ff6a3d"}">
      <path class="sc-hit" d="${d}"/><path class="sc-wire" d="${d}"/><circle class="sc-end" cx="${b}" cy="3" r="3.5"/>
      <text x="${(a + b) / 2}" y="${depth + 13}"><title>Clic para quitar o abrir</title>${esc(src?.name)} → ${esc(n.name)}</text></g>`;
  });
  if (drag && portDrag) {
    const r = strips.getBoundingClientRect(), a = stripCx(portDrag.src);
    const x = drag.clientX - r.left + strips.scrollLeft, y = drag.clientY - r.top + strips.scrollTop - top;
    html += `<path class="sc-temp" d="M${a} 0C${a} ${Math.max(40, y)} ${x} ${Math.max(40, y)} ${x} ${y}"/>`;
    const over = stripAtX(drag.clientX);
    $$(".strip[data-id]", strips).forEach((s) => s.classList.toggle("sc-over", +s.dataset.id === over && over !== portDrag.src));
  } else $$(".strip.sc-over", strips).forEach((s) => s.classList.remove("sc-over"));
  if (!links.length && !portDrag) html += `<text class="sc-hint" x="24" y="40">Sidechain: arrastra el punto de debajo de una pista hasta otra para que la controle (p. ej. tu voz bajando la música).</text>`;
  scSvg.innerHTML = html;
}
function offerSidechain(src, dst, e) {
  const s = trackById(src), d = trackById(dst), cands = S.nodes.filter((n) => n.track === dst && n.sc);
  const own = S.nodes.filter((n) => n.track === dst && n.kind !== "in" && n.kind !== "out");
  const addDuck = () => send("addNode", { track: dst, kind: "duck", append: true, sc: src,
    x: own.length ? Math.max(...own.map((n) => n.x)) + 40 : 320, y: own.length ? Math.max(...own.map((n) => n.y)) + 60 : 200 });
  if (!cands.length) { addDuck(); toast(`Ducker añadido en «${d.name}»: «${s.name}» la bajará cuando suene`); return; }
  popMenu([
    ...cands.map((n) => ({ label: `${n.scTrack === src ? "✓ " : ""}${n.name} ← ${s.name}`, act: () => send("setSc", { node: n.id, track: src }) })),
    { sep: true },
    { label: "Nuevo Ducker", act: addDuck },
  ], { x: e.clientX, y: e.clientY });
}
function scLinkMenu(id, e) {
  const n = S.nodes.find((x) => x.id === id); if (!n) return;
  popMenu([
    { label: `Abrir efectos de «${trackById(n.track)?.name}»`, act: () => openTrackFx(n.track) },
    { sep: true },
    { label: "Quitar sidechain", danger: true, act: () => send("setSc", { node: n.id, track: 0 }) },
  ], { x: e.clientX, y: e.clientY });
}

// =====================================================================================
// Effects (Efectos): the patcher of one track
// =====================================================================================
const canvas = $("#canvas"), world = $("#world"), wiresSvg = $("#wires"), nodesEl = $("#nodes");
const views = {};             // per-track pan/zoom
try { Object.assign(views, JSON.parse(localStorage.getItem("vl.views") || "{}")); } catch {}
let view = { x: 40, y: 70, z: 1 }, fitSoon = false;
function useTrackView() { view = { x: 40, y: 70, z: 1, ...(views[curTrack] || {}) }; applyView(); }
function applyView() {
  world.style.transform = `translate(${view.x}px, ${view.y}px) scale(${view.z})`;
  canvas.style.setProperty("--grid", `${24 * view.z}px`);
  canvas.style.setProperty("--gx", `${view.x}px`);
  canvas.style.setProperty("--gy", `${view.y}px`);
  $("#zoomLabel").textContent = `${Math.round(view.z * 100)}%`;
  views[curTrack] = view;
  try { localStorage.setItem("vl.views", JSON.stringify(views)); } catch {}
}
const toWorld = (cx, cy) => { const r = canvas.getBoundingClientRect(); return { x: (cx - r.left - view.x) / view.z, y: (cy - r.top - view.y) / view.z }; };
let lastWheel = 0, zoomSettle = 0;
canvas.addEventListener("wheel", (e) => {
  if (e.target.closest(".fx-bar")) return;
  e.preventDefault();
  lastWheel = performance.now();
  const r = canvas.getBoundingClientRect(), px = e.clientX - r.left, py = e.clientY - r.top;
  const z = clamp(view.z * Math.exp(-e.deltaY * 0.0015), 0.25, 3);
  view.x = px - ((px - view.x) * z) / view.z; view.y = py - ((py - view.y) * z) / view.z; view.z = z;
  applyView();
  world.style.willChange = "transform";   // cheap while zooming: the browser just scales the last picture
  clearTimeout(zoomSettle);
  zoomSettle = setTimeout(() => { if (view.z <= 1.5) world.style.willChange = "auto"; }, 220);   // shortcut: above 150% it stays at the last sharp picture
}, { passive: false });
const fxNodes = () => (S?.nodes || []).filter((n) => n.track === curTrack);
const fxIds = () => new Set(fxNodes().map((n) => n.id));
const fxLinks = () => { const ids = fxIds(); return (S?.links || []).filter((l) => ids.has(l.src) && ids.has(l.dst)); };
function fitView() {
  const ns = fxNodes(); if (!ns.length) return;
  const xs = ns.map((n) => pos(n).x), ys = ns.map((n) => pos(n).y);
  const minX = Math.min(...xs) - 40, maxX = Math.max(...xs) + 250, minY = Math.min(...ys) - 40, maxY = Math.max(...ys) + 260;
  const r = canvas.getBoundingClientRect(), top = 56;
  view.z = clamp(Math.min(r.width / (maxX - minX), (r.height - top) / (maxY - minY)), 0.35, 1.2);
  view.x = (r.width - (maxX - minX) * view.z) / 2 - minX * view.z;
  view.y = top + (r.height - top - (maxY - minY) * view.z) / 2 - minY * view.z;
  world.style.transition = "transform .5s var(--ease)";
  applyView();
  setTimeout(() => (world.style.transition = ""), 520);
}
function renderFxBar() {
  if (!S) return;
  const sel = $("#fxTrack");
  sel.innerHTML = S.tracks.map((t) => `<option value="${t.id}">${esc(t.name)}</option>`).join("");
  sel.value = curTrack;
  const pre = $("#presetSelect"), cur = pre.value;
  pre.innerHTML = '<option value="">Cargar cadena…</option>' + S.presets.map((p) => `<option ${p === cur ? "selected" : ""}>${esc(p)}</option>`).join("");
}
$("#fxTrack").onchange = (e) => { curTrack = +e.target.value; closeEditor(); useTrackView(); renderNodes(); renderArrangement(); renderMixer(); };
$("#presetSelect").onchange = (e) => { if (e.target.value) send("loadPreset", { track: curTrack, name: e.target.value }); e.target.value = ""; };
$("#savePreset").onclick = () => askName("Guardar cadena", trackById(curTrack)?.name ? `Cadena ${trackById(curTrack).name}` : "Mi cadena", "Guardar",
  (name) => send("savePreset", { track: curTrack, name }));

const local = new Map();   // id -> {x,y} while dragging/after drop, until state confirms
const pos = (n) => local.get(n.id) || { x: n.x, y: n.y };
const nodeEls = new Map(); // id -> element
let selected = null;       // { kind: "node"|"wire", id }

function nodeHTML(n) {
  const t = trackById(n.track) || {};
  const fixed = n.kind === "in" || n.kind === "out";
  const sub = n.vendor ? esc(n.vendor) : n.kind === "in" ? (t.type === "return" ? "Lo que mandan los envíos" : "Entrada de la pista") : n.kind === "out" ? "Volumen de la pista → máster" : "";
  const head = `
    <div class="nhead">
      ${n.kind === "plugin" ? "" : `<div class="badge">${(n.kind === "in" && t.type === "return" ? I.ret : I[n.kind]) || I.gain}</div>`}
      <div class="ntitle"><div class="n">${esc(n.name)}</div>${sub ? `<div class="v">${sub}</div>` : ""}</div>
      ${n.kind === "plugin" ? `<button class="icon ${n.bypass ? "" : "on"}" data-act="bypass" title="Activar / bypass">${I.power}</button>` : ""}
      ${n.hasEditor ? `<button class="icon" data-act="${openEd?.id === n.id ? "closeEd" : "open"}" title="${openEd?.id === n.id ? "Cerrar plugin" : "Abrir plugin"}">${openEd?.id === n.id ? I.x : I.open}</button>` : ""}
      ${fixed ? "" : `<button class="icon" data-act="remove" title="Quitar">${I.x}</button>`}
    </div>`;
  const hmeter = (lv, two) => `<div class="mrow"><div class="hmeter" data-lv="${lv}">${'<div class="hm"><div class="hm-fill"></div><div class="hm-mask"></div><div class="hm-peak"></div></div>'.repeat(two ? 2 : 1)}</div><i class="clip" data-clip="${lv}"></i></div>
    <div class="scale-db"><span>-60</span><span>-24</span><span>-12</span><span>-6</span><span>0</span></div>`;
  let body = "";
  if (n.kind === "in") body = (t.type === "return" ? "" : `<select data-ctl="trackInput"></select>`) + hmeter(`t${n.track}in`, false)
    + (t.type === "return" ? "" : `<label class="slider">Gan.<input type="range" data-ctl="inGain" min="-24" max="24" step="0.5"><output></output></label>`);
  if (n.kind === "out") body = hmeter(`t${n.track}out`, true) + `<label class="slider">Vol.<input type="range" data-ctl="trackVol" min="-60" max="6" step="0.5"><output></output></label>`;
  if (n.kind === "gain") body = `<label class="slider">Nivel<input type="range" data-ctl="nodeGain" min="-60" max="12" step="0.5"><output></output></label>`;
  if (n.kind === "music") body = `
    <div class="music">
      <button class="play" data-act="play" title="Reproducir / pausa" ${n.file ? "" : "disabled"}>${I.play}</button>
      <div class="mtx"><div class="mfile ${n.file ? "" : "none"}">${esc(n.file || "Sin canción")}</div><div class="mtime">0:00</div></div>
      <button class="icon" data-act="pick" title="Elegir canción">${I.folder}</button>
    </div>
    <div class="seek" data-act="seek"><div><i></i></div></div>
    <label class="slider">Vol.<input type="range" data-ctl="nodeGain" min="-60" max="12" step="0.5"><output></output></label>
    <label class="toggle"><input type="checkbox" data-ctl="loop"><span></span>Repetir</label>`;
  if (n.kind === "duck") body = `
    <label class="slider">Bajar<input type="range" data-duck="amount" min="0" max="36" step="0.5"><output></output></label>
    <label class="slider">Umbral<input type="range" data-duck="threshold" min="-60" max="0" step="0.5"><output></output></label>
    <label class="slider">Suelta<input type="range" data-duck="release" min="30" max="1500" step="10"><output></output></label>
    <div class="gr">Baja<div><i></i></div><output>0.0 dB</output></div>`;
  if (n.sc) body += `<label class="sc-from" title="Sidechain desde otra pista (p. ej. que tu voz baje la música)">SC desde<select data-ctl="scTrack"></select></label>`;
  const isOpen = openEd?.id === n.id;
  if (isOpen) body = `<div class="slot" title="Toca para usar el plugin"></div>`;
  const meter = fixed ? "" : `<div class="nmeter" data-lv="n${n.id}"><i></i></div>`;
  const thumb = n.kind !== "plugin" || isOpen ? "" : n.snap ? `<div class="thumb snap"><img src="${esc(n.snap)}" alt=""></div>` : '<div class="thumb"></div>';
  return `<div class="scale">
    ${thumb}
    ${head}
    ${isOpen ? body : body ? `<div class="nbody">${body}</div>` : '<div style="height:10px"></div>'}
    ${meter}
    ${n.kind !== "in" && n.kind !== "music" ? '<div class="port in" data-port="in" title="Entrada"></div>' : ""}
    ${n.sc ? '<div class="port sc" data-port="sc" title="Sidechain: conecta aquí lo que manda (p. ej. tu voz)"></div>' : ""}
    ${n.kind !== "out" ? '<div class="port out" data-port="out" title="Salida"></div>' : ""}
  </div>`;
}

function setRange(el, db) {
  const input = $("input", el), out = $("output", el);
  if (document.activeElement !== input && db !== undefined) input.value = Math.round(db * 2) / 2;
  out.textContent = `${dbText(+input.value)} dB`;
}

function renderNodes() {
  if (!S) return;
  const seen = new Set();
  for (const n of fxNodes()) {
    seen.add(n.id);
    const t = trackById(n.track);
    let el = nodeEls.get(n.id);
    const sig = `${n.kind}|${n.name}|${n.bypass}|${n.hasEditor}|${n.file || ""}|${n.sc}|${openEd?.id === n.id ? "" : n.snap || ""}|${openEd?.id === n.id}|${t?.type}`;
    if (!el || el.dataset.sig !== sig) {
      const fresh = !el;
      if (!el) { el = document.createElement("div"); el.className = "node"; el.dataset.id = n.id; nodesEl.appendChild(el); nodeEls.set(n.id, el); }
      el.dataset.sig = sig; el.dataset.kind = n.kind;
      el.innerHTML = nodeHTML(n);
      if (!fresh) el.style.animation = "none";
      if (n.kind === "plugin" && !n.snap && $(".thumb", el)) paintArt($(".thumb", el), n.name, n.vendor);
      el.classList.toggle("has-sc", !!n.sc);
      el.classList.toggle("open", openEd?.id === n.id);
      el.style.width = "";
    }
    const slot = openEd?.id === n.id && $(".slot", el);
    if (slot && n.snap && slot.dataset.snap !== n.snap) {   // shown whenever the live plugin is hidden
      const url = n.snap, pre = new Image();
      pre.onload = () => { slot.style.backgroundImage = `url("${url}")`; slot.dataset.snap = url; };
      pre.src = url;
    }
    el.classList.toggle("off", n.bypass);
    el.classList.toggle("sel", selected?.kind === "node" && selected.id === n.id);
    const p = pos(n);
    if (!el.classList.contains("lift")) el.style.transform = `translate(${p.x}px, ${p.y}px)`;
    // controls
    if (n.kind === "in" && t && t.type !== "return") {
      const sel = $('[data-ctl="trackInput"]', el), chans = S.inputChannels || [];
      if (sel && sel.options.length !== chans.length + 1) sel.innerHTML = [`<option value="-1">Sin entrada</option>`, ...chans.map((c, i) => `<option value="${i}">${esc(c)}</option>`)].join("");
      if (sel) sel.value = t.input;
      setRange($(".slider", el), t.inGainDb);
    }
    if (n.kind === "out" && t) setRange($(".slider", el), t.volumeDb);
    if (n.kind === "gain") setRange($(".slider", el), n.gainDb);
    if (n.kind === "music") {
      setRange($(".slider", el), n.gainDb);
      $('[data-ctl="loop"]', el).checked = n.loop;
      $(".play", el).innerHTML = n.playing ? I.pause : I.play;
    }
    if (n.kind === "duck" && n.duck) for (const k of ["amount", "threshold", "release"]) {
      const r = $(`[data-duck="${k}"]`, el); if (document.activeElement !== r) r.value = n.duck[k];
      duckLabel(r);
    }
    const sc = $('[data-ctl="scTrack"]', el);
    if (sc) {
      const opts = [`<option value="0">— nada —</option>`, ...S.tracks.filter((x) => x.id !== n.track).map((x) => `<option value="${x.id}">${esc(x.name)}</option>`)].join("");
      if (sc.dataset.opts !== opts) { sc.innerHTML = opts; sc.dataset.opts = opts; }
      sc.value = n.scTrack || 0;
    }
  }
  for (const [id, el] of nodeEls) if (!seen.has(id)) { el.remove(); nodeEls.delete(id); local.delete(id); }
  bindMeters();
  drawWires();
  if (fitSoon && viewName === "fx") { fitSoon = false; requestAnimationFrame(fitView); }
}

// ---------- wires ----------
function portXY(id, which) {
  const el = nodeEls.get(id), n = S?.nodes.find((m) => m.id === id);
  if (!el || !n) return null;
  const p = local.get(id) || { x: n.x, y: n.y };
  const h = el.offsetHeight;
  if (which === "out") return { x: p.x + el.offsetWidth, y: p.y + h / 2 };
  if (which === "sc") return { x: p.x, y: p.y + h * 0.72 };
  return { x: p.x, y: p.y + h * (n.sc ? 0.36 : 0.5) };
}
const curve = (a, b) => { const dx = Math.max(60, Math.abs(b.x - a.x) * 0.5); return `M${a.x},${a.y} C${a.x + dx},${a.y} ${b.x - dx},${b.y} ${b.x},${b.y}`; };
function drawWires() {
  if (!S) return;
  const keep = new Set();
  for (const l of fxLinks()) {
    const k = `${l.src}-${l.dst}-${l.port || 0}`; keep.add(k);
    let g = wiresSvg.querySelector(`[data-k="${k}"]`);
    if (!g) {
      g = document.createElementNS("http://www.w3.org/2000/svg", "g");
      g.dataset.k = k; g.dataset.src = l.src; g.dataset.dst = l.dst; g.dataset.port = l.port || 0;
      g.innerHTML = '<path class="wire-hit"/><path class="wire flow"/><g class="wire-x"><circle r="9"/><path d="M-3.5,-3.5L3.5,3.5M3.5,-3.5L-3.5,3.5"/></g>';
      wiresSvg.insertBefore(g, $("#tempWire"));
    }
    const a = portXY(l.src, "out"), b = portXY(l.dst, l.port ? "sc" : "in");
    g.children[1].classList.toggle("sc", !!l.port);
    if (!a || !b) continue;
    const d = curve(a, b);
    g.children[0].setAttribute("d", d); g.children[1].setAttribute("d", d);
    const dx = Math.max(60, Math.abs(b.x - a.x) * 0.5);   // bezier midpoint: (P0 + 3P1 + 3P2 + P3) / 8
    g.children[2].setAttribute("transform", `translate(${(a.x + 3 * (a.x + dx) + 3 * (b.x - dx) + b.x) / 8},${(a.y + b.y) / 2})`);
    g.classList.toggle("sel", selected?.kind === "wire" && selected.id === k);
    g.children[1].classList.toggle("sel", selected?.kind === "wire" && selected.id === k);
  }
  for (const g of $$("g[data-k]", wiresSvg)) if (!keep.has(g.dataset.k)) g.remove();
}
const unlinkWire = (g) => send("unlink", { src: +g.dataset.src, dst: +g.dataset.dst, port: +g.dataset.port });
wiresSvg.addEventListener("contextmenu", (e) => { const g = e.target.closest("g[data-k]"); if (g) { e.preventDefault(); unlinkWire(g); } });
wiresSvg.addEventListener("pointerdown", (e) => {
  const g = e.target.closest("g[data-k]"); if (!g) return;
  if (e.target.closest(".wire-x")) { e.stopPropagation(); unlinkWire(g); return; }
  e.stopPropagation(); selected = { kind: "wire", id: g.dataset.k }; renderNodes();
});
wiresSvg.addEventListener("dblclick", (e) => { const g = e.target.closest("g[data-k]"); if (g) unlinkWire(g); });

// ---------- pointer interactions on the canvas ----------
let gesture = null;
canvas.addEventListener("pointerdown", (e) => {
  if (e.button !== 0 && e.button !== 1) return;
  if (e.target.closest(".canvas-tools, .slot, .fx-bar")) return;   // toolbars and the live plugin get their own clicks
  const nodeEl = e.target.closest(".node");
  const port = e.target.closest(".port");
  if (port && port.dataset.port === "out") {        // start a cable
    e.preventDefault();
    gesture = { type: "wire", src: +nodeEl.dataset.id };
    canvas.setPointerCapture(e.pointerId);
    return;
  }
  if (port && (port.dataset.port === "in" || port.dataset.port === "sc")) {   // pull an existing cable off this input
    const dst = +nodeEl.dataset.id, p = port.dataset.port === "sc" ? 1 : 0;
    const l = [...fxLinks()].reverse().find((x) => x.dst === dst && (x.port || 0) === p);
    if (!l) return;
    e.preventDefault();
    send("unlink", { src: l.src, dst, port: p });
    gesture = { type: "wire", src: l.src };
    const a = portXY(l.src, "out"), w = toWorld(e.clientX, e.clientY);
    $("#tempWire").setAttribute("d", curve(a, w));
    canvas.setPointerCapture(e.pointerId);
    return;
  }
  if (nodeEl && (e.target.closest("button, select, input, label, .seek") || port)) return;
  if (nodeEl) {                                      // drag a node, keeping the grab offset
    const id = +nodeEl.dataset.id, n = S.nodes.find((m) => m.id === id), p = pos(n), w = toWorld(e.clientX, e.clientY);
    gesture = { type: "node", id, el: nodeEl, ox: w.x - p.x, oy: w.y - p.y, moved: false, sx: e.clientX, sy: e.clientY };
    selected = { kind: "node", id }; nodeEls.forEach((el, k) => el.classList.toggle("sel", k === id));
    drawWires();
    canvas.setPointerCapture(e.pointerId);
    return;
  }
  gesture = { type: "pan", sx: e.clientX, sy: e.clientY, vx: view.x, vy: view.y };   // empty space: pan
  if (selected) { selected = null; renderNodes(); }
  canvas.classList.add("panning");
  canvas.setPointerCapture(e.pointerId);
});
canvas.addEventListener("pointermove", (e) => {
  if (!gesture) return;
  if (gesture.type === "pan") { view.x = gesture.vx + e.clientX - gesture.sx; view.y = gesture.vy + e.clientY - gesture.sy; applyView(); }
  if (gesture.type === "node") {
    if (!gesture.moved && Math.hypot(e.clientX - gesture.sx, e.clientY - gesture.sy) < 3) return; // tiny hysteresis
    gesture.moved = true; gesture.el.classList.add("lift");
    const w = toWorld(e.clientX, e.clientY), p = { x: w.x - gesture.ox, y: w.y - gesture.oy };
    local.set(gesture.id, p);
    gesture.el.style.transform = `translate(${p.x}px, ${p.y}px)`;
    drawWires();
  }
  if (gesture.type === "wire") {
    const a = portXY(gesture.src, "out"), w = toWorld(e.clientX, e.clientY);
    $("#tempWire").setAttribute("d", curve(a, w));
    const hit = document.elementFromPoint(e.clientX, e.clientY), t = hit?.closest(".node");
    const ok = (el) => el === t && el.dataset.kind !== "in" && el.dataset.kind !== "music" && +el.dataset.id !== gesture.src;
    const sc = !!hit?.closest(".port.sc");
    nodeEls.forEach((el) => { el.classList.toggle("target", ok(el) && !sc); el.classList.toggle("target-sc", ok(el) && sc); });
  }
});
canvas.addEventListener("pointerup", () => {
  if (!gesture) return;
  if (gesture.type === "pan") canvas.classList.remove("panning");
  if (gesture.type === "node") {
    gesture.el.classList.remove("lift");
    if (gesture.moved) { const p = local.get(gesture.id); send("moveNode", { node: gesture.id, x: Math.round(p.x), y: Math.round(p.y) }); }
  }
  if (gesture.type === "wire") {
    $("#tempWire").setAttribute("d", "");
    const t = $$(".node.target, .node.target-sc")[0];
    const port = t?.classList.contains("target-sc") ? 1 : 0;
    nodeEls.forEach((el) => el.classList.remove("target", "target-sc"));
    if (t) send("link", { src: gesture.src, dst: +t.dataset.id, port });
  }
  gesture = null;
});
nodesEl.addEventListener("dblclick", (e) => {
  const r = e.target.closest('input[type="range"]');
  if (r) {   // double-click a slider = back to its default
    r.value = r.dataset.duck ? ({ amount: 12, threshold: -35, release: 300 })[r.dataset.duck] : 0;
    r.dispatchEvent(new Event("input", { bubbles: true }));
    return;
  }
  const el = e.target.closest(".node");
  if (el && !e.target.closest("button, select, input, label") && el.dataset.kind === "plugin" && openEd?.id !== +el.dataset.id) send("openEditor", { node: +el.dataset.id });
});
nodesEl.addEventListener("click", (e) => {
  const b = e.target.closest("button[data-act]"); if (!b) return;
  const id = +b.closest(".node").dataset.id, n = S.nodes.find((m) => m.id === id);
  if (b.dataset.act === "bypass") send("bypass", { node: id, value: !n.bypass });
  if (b.dataset.act === "open") send("openEditor", { node: id });
  if (b.dataset.act === "closeEd") closeEditor();
  if (b.dataset.act === "remove") send("removeNode", { node: id });
  if (b.dataset.act === "play") send("musicPlay", { node: id, value: !n.playing });
  if (b.dataset.act === "pick") send("musicLoad", { node: id });
});
nodesEl.addEventListener("pointerdown", (e) => {  // click on the progress bar = seek
  const sk = e.target.closest(".seek"); if (!sk) return;
  const id = +sk.closest(".node").dataset.id, m = musicPos[id]; if (!m || !m[1]) return;
  const r = sk.getBoundingClientRect();
  send("musicSeek", { node: id, value: clamp((e.clientX - r.left) / r.width, 0, 1) * m[1] });
});
nodesEl.addEventListener("input", (e) => {
  const el = e.target.closest(".node"); if (!el) return;
  const c = e.target.dataset.ctl, n = S.nodes.find((m) => m.id === +el.dataset.id);
  if (e.target.dataset.duck) { send("duck", { node: +el.dataset.id, key: e.target.dataset.duck, value: +e.target.value }); duckLabel(e.target); return; }
  if (c === "inGain") send("setTrack", { track: n.track, key: "inGain", value: +e.target.value });
  if (c === "trackVol") send("setTrack", { track: n.track, key: "volume", value: +e.target.value });
  if (c === "nodeGain") send("nodeGain", { node: +el.dataset.id, db: +e.target.value });
  if (e.target.type === "range") setRange(e.target.closest(".slider"));
});
nodesEl.addEventListener("change", (e) => {
  const el = e.target.closest(".node"); if (!el) return;
  const c = e.target.dataset.ctl, n = S.nodes.find((m) => m.id === +el.dataset.id);
  if (c === "trackInput") send("setTrack", { track: n.track, key: "input", value: +e.target.value });
  if (c === "scTrack") send("setSc", { node: n.id, track: +e.target.value });
  if (c === "loop") send("musicLoop", { node: n.id, value: e.target.checked });
});

function addAtCenter(p, kind = p ? "plugin" : "gain") {
  const r = canvas.getBoundingClientRect(), w = toWorld(r.left + r.width / 2, r.top + r.height / 2);
  send("addNode", { track: curTrack, kind, id: p?.id, x: Math.round(w.x - 105), y: Math.round(w.y - 80) });
}
$("#addGain").onclick = () => addAtCenter(null);
$("#addMusic").onclick = () => addAtCenter(null, "music");
$("#addDuck").onclick = () => addAtCenter(null, "duck");
$("#fitView").onclick = fitView;

// ---------- docked plugin UI: the engine draws it natively over the node's slot ----------
const nodeLevel = {}, musicPos = {};
let openEd = null, lastRect = "", liveShown = false;
function closeEditor() { edSend({ type: "close" }); }
function duckLabel(r) {
  const o = $("output", r.closest(".slider")); const v = +r.value;
  o.textContent = r.dataset.duck === "release" ? `${v} ms` : `${v.toFixed(1)} dB`;
}
function syncEditor() {
  if (!openEd) return;
  const el = nodeEls.get(openEd.id), slot = el && $(".slot", el);
  if (!slot || !(viewName === "fx" || floats.fx)) {   // plugin of another view/track: keep it hidden
    if (lastRect !== "hidden") { lastRect = "hidden"; edSend({ type: "rect", node: openEd.id, x: 0, y: 0, visible: false }); }
    return;
  }
  const w = openEd.w, h = openEd.h;   // slot is the plugin's own size; at 100% zoom it matches pixel for pixel
  if (slot.style.width !== `${w}px` || slot.style.height !== `${h}px`) { slot.style.width = `${w}px`; slot.style.height = `${h}px`; el.style.width = `${w + 24}px`; drawWires(); }
  const r = slot.getBoundingClientRect(), c = canvas.getBoundingClientRect(), bar = $(".fx-bar").getBoundingClientRect();
  const moving = (gesture && gesture.type !== "wire") || performance.now() - lastWheel < 300 || world.style.transition;
  const covered = moving || Math.abs(view.z - 1) > 0.01 || $$(".sheet").some((x) => !x.hidden) || !$("#menu").hidden || !$("#pop").hidden || !$("#ghost").hidden;
  // The engine clips the plugin to the canvas (below the bar), so it may stick out; it only needs to be partly on view.
  const top = Math.max(c.top, bar.bottom);
  const clip = { cx: Math.round(c.left), cy: Math.round(top), cw: Math.round(c.width), ch: Math.round(c.bottom - top) };
  const onView = r.right > clip.cx + 40 && r.left < clip.cx + clip.cw - 40 && r.bottom > clip.cy + 40 && r.top < clip.cy + clip.ch - 40;
  liveShown = onView && !covered;
  const msg = { type: "rect", node: openEd.id, x: Math.round(r.left), y: Math.round(r.top), visible: liveShown, ...clip };
  const key = JSON.stringify(msg);
  if (key !== lastRect) { lastRect = key; edSend(msg); }
}
nodesEl.addEventListener("pointerdown", (e) => {   // touching the picture brings the real plugin back
  if (!e.target.closest(".slot") || liveShown) return;
  e.preventDefault(); e.stopPropagation();
  revealOpen();
});
function revealOpen() {
  const el = openEd && nodeEls.get(openEd.id); if (!el) return;
  const n = S.nodes.find((m) => m.id === openEd.id), p = pos(n);
  // Live plugins are drawn at their own size: only the zoom changes (to 100%, node's top-left stays put); no panning,
  // whatever sticks out of the canvas is clipped.
  if (Math.abs(view.z - 1) <= 0.01) return;
  const sx = view.x + p.x * view.z, sy = view.y + p.y * view.z;
  view.z = 1; view.x = sx - p.x; view.y = sy - p.y;
  world.style.transition = "transform .45s var(--ease)"; applyView();
  setTimeout(() => (world.style.transition = ""), 470);
}

// =====================================================================================
// Library: search, drag to the patcher (or to a track: appended to its chain)
// =====================================================================================
let filter = "fx", selIdx = 0, shown = [];
function score(p, q) {
  if (!q) return 1;
  const hay = `${p.name} ${p.vendor}`.toLowerCase();
  let s = 0;
  for (const w of q.split(/\s+/).filter(Boolean)) {
    const i = hay.indexOf(w);
    if (i < 0) return 0;
    s += i === 0 ? 3 : hay[i - 1] === " " ? 2 : 1;
  }
  return s;
}
const mark = (text, q) => {
  let out = esc(text);
  for (const w of q.split(/\s+/).filter(Boolean)) out = out.replace(new RegExp(`(${w.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")})`, "ig"), "<b>$1</b>");
  return out;
};
function renderLibrary() {
  const q = $("#search").value.trim().toLowerCase();
  const all = (S?.plugins || []).filter((p) => filter === "all" || !p.instrument);
  shown = all.map((p) => [score(p, q), p]).filter(([s]) => s > 0)
    .sort((a, b) => (q ? b[0] - a[0] : 0) || a[1].vendor.localeCompare(b[1].vendor) || a[1].name.localeCompare(b[1].name)).map(([, p]) => p);
  selIdx = clamp(selIdx, 0, Math.max(0, shown.length - 1));
  let html = "", lastVendor = null;
  shown.slice(0, 400).forEach((p, i) => {
    if (!q && p.vendor !== lastVendor) { html += `<li class="group">${esc(p.vendor || "Otros")}</li>`; lastVendor = p.vendor; }
    html += `<li class="${i === selIdx ? "sel" : ""}" data-i="${i}"><div class="ti"></div><div class="tx"><div class="n">${mark(p.name, q)}</div><div class="v">${mark(p.vendor, q)}</div></div></li>`;
  });
  $("#pluginList").innerHTML = html;
  $("#pluginCount").textContent = `${shown.length}`;
  $("#pluginEmpty").hidden = (S?.plugins || []).length > 0;
  $$("#pluginList .ti").forEach((t) => artObserver.observe(t));
}
const artObserver = new IntersectionObserver((entries) => entries.forEach((en) => {   // thumbnails only when visible
  if (!en.isIntersecting) return;
  const li = en.target.closest("li"), p = shown[+li.dataset.i];
  if (p) paintArt(en.target, p.name, p.vendor);
  artObserver.unobserve(en.target);
}), { root: $("#pluginList"), rootMargin: "200px" });
$("#search").addEventListener("input", () => { selIdx = 0; renderLibrary(); });
$("#search").addEventListener("keydown", (e) => {
  if (e.key === "ArrowDown" || e.key === "ArrowUp") {
    e.preventDefault(); selIdx = clamp(selIdx + (e.key === "ArrowDown" ? 1 : -1), 0, shown.length - 1); renderLibrary();
    $("#pluginList li.sel")?.scrollIntoView({ block: "nearest" });
  } else if (e.key === "Enter" && shown[selIdx]) addPlugin(shown[selIdx]);
});
$$(".chip").forEach((c) => (c.onclick = () => { $$(".chip").forEach((x) => x.classList.toggle("on", x === c)); filter = c.dataset.filter; renderLibrary(); }));
$("#scanNow").onclick = () => send("scan");
function addPlugin(p) {
  if (viewName === "fx") addAtCenter(p);
  else if (curTrack) { send("addNode", { track: curTrack, kind: "plugin", id: p.id, x: 520, y: 200, append: true }); toast(`${p.name} → ${trackById(curTrack)?.name}`); }
}
let libDrag = null;
$("#pluginList").addEventListener("pointerdown", (e) => {
  const li = e.target.closest("li[data-i]"); if (!li || e.button !== 0) return;
  libDrag = { p: shown[+li.dataset.i], sx: e.clientX, sy: e.clientY, on: false };
  selIdx = +li.dataset.i; $$("#pluginList li").forEach((x) => x.classList.toggle("sel", x === li));
  $("#pluginList").setPointerCapture(e.pointerId);
});
function dropTrackAt(x, y) {
  const hit = document.elementFromPoint(x, y);
  const t = hit?.closest?.(".th, .lane, .strip[data-id]");
  return t ? +t.dataset.id : 0;
}
$("#pluginList").addEventListener("pointermove", (e) => {
  if (!libDrag) return;
  if (!libDrag.on && Math.hypot(e.clientX - libDrag.sx, e.clientY - libDrag.sy) < 6) return;
  const g = $("#ghost");
  if (!libDrag.on) {
    libDrag.on = true; g.hidden = false;
    g.innerHTML = `<div class="ti"></div><div><div>${esc(libDrag.p.name)}</div><div style="color:var(--muted);font-size:11px">${esc(libDrag.p.vendor)}</div></div>`;
    paintArt($(".ti", g), libDrag.p.name, libDrag.p.vendor);
  }
  g.style.transform = `translate(${e.clientX + 12}px, ${e.clientY + 12}px)`;
  $$(".drop-target").forEach((x) => x.classList.remove("drop-target"));
  if (viewName === "fx") {
    const hit = document.elementFromPoint(e.clientX, e.clientY);
    $$(".wire.drop").forEach((w) => w.classList.remove("drop"));
    const wire = hit?.closest?.("g[data-k]");
    if (wire) wire.children[1].classList.add("drop");
    libDrag.wire = wire ? { src: +wire.dataset.src, dst: +wire.dataset.dst, port: +wire.dataset.port } : null;
  } else {
    const id = dropTrackAt(e.clientX, e.clientY);
    libDrag.track = id;
    if (id) $$(`.th[data-id="${id}"], .lane[data-id="${id}"], .strip[data-id="${id}"]`).forEach((x) => x.classList.add("drop-target"));
  }
});
$("#pluginList").addEventListener("pointerup", (e) => {
  if (!libDrag) return;
  const d = libDrag; libDrag = null;
  $("#ghost").hidden = true;
  $$(".wire.drop").forEach((w) => w.classList.remove("drop"));
  $$(".drop-target").forEach((x) => x.classList.remove("drop-target"));
  if (!d.on) return;
  if (viewName !== "fx") {
    if (d.track) { send("addNode", { track: d.track, kind: "plugin", id: d.p.id, x: 520, y: 200, append: true }); toast(`${d.p.name} → ${trackById(d.track)?.name}`); }
    return;
  }
  const r = canvas.getBoundingClientRect();
  if (e.clientX < r.left || e.clientX > r.right || e.clientY < r.top || e.clientY > r.bottom) return;
  const w = toWorld(e.clientX, e.clientY);
  send("addNode", { track: curTrack, kind: "plugin", id: d.p.id, x: Math.round(w.x - 105), y: Math.round(w.y - 40), ...(d.wire ? { splice: d.wire } : {}) });
});
$("#pluginList").addEventListener("dblclick", (e) => { const li = e.target.closest("li[data-i]"); if (li) addPlugin(shown[+li.dataset.i]); });

// =====================================================================================
// Meters: one registry, engine pushes peaks at 30 Hz, rAF animates with ballistics
// =====================================================================================
const levels = {};
let meterEls = [];
function bindMeters() { meterEls = $$("[data-lv]").map((el) => ({ el, lv: el.dataset.lv, bars: el.matches(".hmeter") ? $$(".hm", el).map((h) => ({ h, mask: $(".hm-mask", h), peak: $(".hm-peak", h) })) : $$("i", el) })); }
const toPos = (g) => clamp((20 * Math.log10(Math.max(g, 1e-6)) + 60) / 60, 0, 1); // -60..0 dBFS
const clipUntil = {};
let lastT = performance.now();
function frame(t) {
  const dt = Math.min(0.1, (t - lastT) / 1000); lastT = t;
  for (const m of meterEls) {
    if (!m.el.isConnected || !m.el.offsetParent) continue;
    const lv = levels[m.lv] || [0, 0];
    m.v = m.v || [0, 0]; m.p = m.p || [0, 0]; m.hold = m.hold || [0, 0];
    m.bars.forEach((b, i) => {
      const tgt = toPos(lv[i] ?? lv[0]);
      m.v[i] = tgt > m.v[i] ? tgt : Math.max(tgt, m.v[i] - dt * 0.4);   // instant attack, ~24 dB/s release
      if (m.v[i] >= m.p[i]) { m.p[i] = m.v[i]; m.hold[i] = 1; } else if ((m.hold[i] -= dt) < 0) m.p[i] = Math.max(m.v[i], m.p[i] - dt * 0.15);
      if (b.mask) { b.mask.style.transform = `scaleX(${1 - m.v[i]})`; b.peak.style.transform = `translateX(${m.p[i] * (b.h.clientWidth - 2)}px)`; }
      else b.style.transform = m.el.classList.contains("v") ? `scaleY(${m.v[i]})` : `scaleX(${m.v[i]})`;
    });
  }
  for (const [lv, until] of Object.entries(clipUntil)) $(`[data-clip="${lv}"]`)?.classList.toggle("on", t < until);
  placePlayhead();
  const p = posNow();
  $("#clockTime").textContent = fmtTime(p);
  $("#clockBars").textContent = fmtBars(p);
  syncEditor();
  requestAnimationFrame(frame);
}
requestAnimationFrame(frame);

// =====================================================================================
// Chrome: settings, sheets, toasts, menus
// =====================================================================================
const fill = (sel, items, current, label = (x) => x) => {
  sel.innerHTML = "";
  items.forEach((v) => { const o = new Option(label(v), v); if (String(v) === String(current)) o.selected = true; sel.add(o); });
};
let toastT;
const toast = (msg) => { const t = $("#toast"); t.textContent = msg; t.classList.add("show"); clearTimeout(toastT); toastT = setTimeout(() => t.classList.remove("show"), 3200); };

function renderChrome(s) {
  $("#deviceName").textContent = s.output ? s.output.replace(/ ASIO$/, "") : "Sin interfaz";
  $("#deviceDot").className = "dot " + (s.deviceError ? "bad" : s.rate ? "ok" : "warn");
  $("#latPill").textContent = s.latencyMs ? `${(s.rate / 1000).toFixed(0)}k · ${s.buffer} · ${s.latencyMs.toFixed(1)} ms` : "—";
  fill($("#deviceType"), s.types, s.deviceType);
  fill($("#deviceSel"), s.outputs, s.output);
  fill($("#rateSel"), s.rates, s.rate, (r) => `${(r / 1000).toFixed(1)} kHz`);
  fill($("#bufSel"), s.buffers, s.buffer, (b) => `${b} samples · ${s.rate ? ((b / s.rate) * 1000).toFixed(1) : "?"} ms`);
  $("#deviceError").textContent = s.deviceError || "";
  fill($("#discordSel"), ["", ...s.discordOutputs], s.discordDevice, (n) => n || "— Ninguno —");
  $("#blCount").textContent = s.blacklisted;
}

$("#titlebar").addEventListener("pointerdown", (e) => {
  if (e.button === 0 && !e.target.closest("button, select, input, label")) win("drag");
});
$("#titlebar").addEventListener("dblclick", (e) => { if (!e.target.closest("button, select, input, label")) win("maximise"); });
$$("[data-win]").forEach((b) => (b.onclick = () => win(b.dataset.win)));
const openSheet = (id) => { $(id).hidden = false; };
const closeSheets = () => $$(".sheet").forEach((s) => (s.hidden = true));
$("#devicePill").onclick = () => openSheet("#settings");
$("#discordPill").onclick = () => openSheet("#settings");
$("#deviceType").onchange = (e) => send("setDevice", { deviceType: e.target.value });
$("#deviceSel").onchange = (e) => send("setDevice", { output: e.target.value });
$("#rateSel").onchange = (e) => send("setDevice", { rate: +e.target.value });
$("#bufSel").onchange = (e) => send("setDevice", { buffer: +e.target.value });
$("#discordSel").onchange = (e) => send("setDiscord", { name: e.target.value });
$("#rescan").onclick = () => send("scan");
$("#unblacklist").onclick = () => send("unblacklist");
let nameCb = null;
function askName(title, value, ok, cb) {
  $("#nameTitle").textContent = title; $("#nameOk").textContent = ok; $("#nameInput").value = value; nameCb = cb;
  openSheet("#nameSheet");
  setTimeout(() => { $("#nameInput").focus(); $("#nameInput").select(); }, 30);
}
$("#nameForm").onsubmit = (e) => {
  e.preventDefault();
  const name = $("#nameInput").value.trim();
  if (!name) return;
  closeSheets(); nameCb && nameCb(name);
};
$$(".sheet").forEach((s) => s.addEventListener("mousedown", (e) => { if (e.target === s) closeSheets(); }));
$$("[data-close]").forEach((b) => (b.onclick = closeSheets));

// projects popover
$("#projBtn").onclick = () => {
  const items = [
    { label: "Nuevo proyecto", act: () => askName("Nuevo proyecto", "Proyecto nuevo", "Crear", (name) => send("newProject", { name })) },
    { label: "Renombrar…", act: () => askName("Renombrar proyecto", S.project.name, "Renombrar", (name) => send("renameProject", { name })) },
    { label: "Abrir carpeta del proyecto", act: () => send("revealProject") },
    { sep: true },
    ...(S?.projects || []).map((p) => ({ label: p, check: p === S.project.name, act: () => p !== S.project.name && send("openProject", { name: p }) })),
  ];
  popMenu(items, $("#projBtn"));
};

// ---------- generic popover menu (context menus, projects) ----------
const pop = $("#pop");
let popSubOf = null;
function popMenu(items, at, sub = false) {
  const list = items.filter(Boolean);
  const host = sub ? (popSubOf = document.createElement("div")) : pop;
  if (sub) { host.className = "menu pop sub"; document.body.appendChild(host); }
  host.innerHTML = list.map((it, i) => it.sep ? '<div class="msep"></div>'
    : it.swatch ? `<button class="swatch" data-i="${i}" style="background:${it.swatch}"></button>`
    : `<div class="opt ${it.check ? "cur" : ""} ${it.danger ? "danger" : ""} ${it.sub ? "has-sub" : ""}" data-i="${i}">${esc(it.label)}</div>`).join("");
  host.classList.toggle("swatches", list.every((it) => it.swatch));
  host.hidden = false;
  host.style.animation = "none"; void host.offsetWidth; host.style.animation = "";
  const r = at instanceof Element ? at.getBoundingClientRect() : { left: at.x, right: at.x, top: at.y, bottom: at.y };
  const w = host.offsetWidth, h = host.offsetHeight;
  host.style.left = `${clamp(sub ? r.right + 4 : r.left, 8, innerWidth - w - 8)}px`;
  host.style.top = `${clamp(sub ? r.top - 5 : r.bottom + 6, 8, innerHeight - h - 8)}px`;
  host.onclick = (e) => {
    const o = e.target.closest("[data-i]"); if (!o) return;
    const it = list[+o.dataset.i];
    if (it.sub) return;
    closePop(); it.act && it.act();
  };
  host.onmouseover = (e) => {
    const o = e.target.closest("[data-i]"); if (!o || sub) return;
    const it = list[+o.dataset.i];
    if (popSubOf) { popSubOf.remove(); popSubOf = null; }
    if (it.sub) popMenu(it.sub, o, true);
  };
}
function closePop() { pop.hidden = true; if (popSubOf) { popSubOf.remove(); popSubOf = null; } }
document.addEventListener("pointerdown", (e) => { if (!pop.hidden && !e.target.closest(".pop") && !e.target.closest("#projBtn")) closePop(); }, true);

// ---------- custom dropdowns: native <select> stays the source of truth, only its popup is ours ----------
const menu = $("#menu");
let menuFor = null, menuHot = -1;
function closeMenu() { if (!menuFor) return; menuFor.classList.remove("open"); menuFor = null; menu.hidden = true; }
function setHot(i) {
  const opts = $$(".opt", menu); if (!opts.length) return;
  menuHot = clamp(i, 0, opts.length - 1);
  opts.forEach((o, k) => o.classList.toggle("hot", k === menuHot));
  opts[menuHot].scrollIntoView({ block: "nearest" });
}
function pick(i) {
  const sel = menuFor; if (!sel || !sel.options[i]) return;
  closeMenu();
  if (sel.selectedIndex !== i) { sel.selectedIndex = i; sel.dispatchEvent(new Event("change", { bubbles: true })); }
  sel.focus();
}
function openMenu(sel) {
  if (menuFor === sel) return closeMenu();
  closeMenu();
  menuFor = sel; sel.classList.add("open");
  const opts = [...sel.options];
  menu.innerHTML = opts.length
    ? opts.map((o, i) => `<div class="opt ${i === sel.selectedIndex ? "cur" : ""} ${o.value === "" ? "ph" : ""}" data-i="${i}">${esc(o.text)}</div>`).join("")
    : '<div class="empty-opt">Nada que elegir</div>';
  menu.hidden = false; menu.classList.remove("up");
  const r = sel.getBoundingClientRect(), h = Math.min(menu.scrollHeight, 320), below = innerHeight - r.bottom - 8;
  menu.style.minWidth = `${r.width}px`;
  menu.style.left = `${clamp(r.left, 8, innerWidth - menu.offsetWidth - 8)}px`;
  if (below < h && r.top > below) { menu.classList.add("up"); menu.style.top = `${Math.max(8, r.top - h - 6)}px`; }
  else menu.style.top = `${r.bottom + 6}px`;
  menu.style.animation = "none"; void menu.offsetWidth; menu.style.animation = "";  // replay the open animation
  setHot(Math.max(0, sel.selectedIndex));
}
document.addEventListener("mousedown", (e) => {
  const sel = e.target.closest("select");
  if (sel && e.button === 0) { e.preventDefault(); e.stopPropagation(); openMenu(sel); return; }
  if (!e.target.closest("#menu")) closeMenu();
}, true);
menu.addEventListener("mousemove", (e) => { const o = e.target.closest(".opt"); if (o && +o.dataset.i !== menuHot) setHot(+o.dataset.i); });
menu.addEventListener("click", (e) => { const o = e.target.closest(".opt"); if (o) pick(+o.dataset.i); });
document.addEventListener("keydown", (e) => {
  if (menuFor) {
    if (e.key === "ArrowDown" || e.key === "ArrowUp") { e.preventDefault(); setHot(menuHot + (e.key === "ArrowDown" ? 1 : -1)); }
    else if (e.key === "Enter" || e.key === " ") { e.preventDefault(); pick(menuHot); }
    else if (e.key === "Escape" || e.key === "Tab") { e.preventDefault(); e.stopPropagation(); closeMenu(); }
    return;
  }
  const sel = e.target.closest?.("select");
  if (sel && (e.key === " " || e.key === "Enter" || (e.altKey && e.key === "ArrowDown"))) { e.preventDefault(); openMenu(sel); }
}, true);
addEventListener("resize", () => { closeMenu(); closePop(); moveSegThumb(); layoutArr(); });
addEventListener("blur", closeMenu);
document.addEventListener("wheel", (e) => { if (!e.target.closest("#menu")) closeMenu(); }, { capture: true, passive: true });

// ---------- keyboard ----------
document.addEventListener("keydown", (e) => {
  const typing = e.target.closest("input:not([type=range]):not([type=checkbox]), select, textarea") && !e.target.readOnly;
  const k = e.key.toLowerCase(), mod = e.ctrlKey || e.metaKey;
  if (e.key === "Escape") { if (!$$(".sheet").some((x) => !x.hidden) && openEd) closeEditor(); closeSheets(); closePop(); $("#search").blur(); }
  if (mod && k === "k") { e.preventDefault(); $("#search").focus(); $("#search").select(); }
  if (mod && k === "s") { e.preventDefault(); send("getState"); toast("Guardado · VOCAL LIVE guarda solo"); }
  if (typing) return;
  if (mod && (k === "z" || k === "y")) { e.preventDefault(); send(k === "y" || e.shiftKey ? "redo" : "undo"); return; }
  if (mod && ["c", "x", "v", "d"].includes(k)) { e.preventDefault(); clipboardKey(k); return; }
  if (mod) return;
  if (e.key === " ") { e.preventDefault(); send("play"); }
  else if (k === "r") send("rec");
  else if (k === "l") toggleLoop();
  else if (e.key === "Home") seek(0);
  else if (e.key === "1") setView("tracks");
  else if (e.key === "2") setView("mix");
  else if (e.key === "3") setView("fx");
  else if (e.key === "4") setView("an");
  else if (k === "s" && viewName === "tracks" && selClip) send("splitClip", { ...selClip, at: Math.round(posNow()) });
  else if (k === "m" && viewName !== "fx" && curTrack) send("setTrack", { track: curTrack, key: "mute", value: !trackById(curTrack)?.mute });
  else if ((e.key === "Delete" || e.key === "Backspace")) {
    if (viewName === "tracks" && selClip) { send("removeClip", selClip); selClip = null; }
    else if (viewName === "fx" && selected) {
      if (selected.kind === "node") send("removeNode", { node: selected.id });
      else { const [src, dst, port] = selected.id.split("-").map(Number); send("unlink", { src, dst, port }); }
      selected = null;
    }
  }
});
new ResizeObserver(drawWires).observe(nodesEl);
new ResizeObserver(() => layoutArr()).observe(lanes);

// =====================================================================================
// Engine events
// =====================================================================================
let firstState = true, recordingMix = false;
on("state", (s) => {
  S = s;
  s.shots.forEach((k) => shots.add(k));
  if (!trackById(curTrack)) curTrack = s.tracks[0]?.id || 0;
  resolvePendingLane();
  for (const id in autoView) { const t = trackById(+id); if (!t || !t.autos.some((l) => l.id === autoView[id])) delete autoView[id]; }
  for (const n of s.nodes) { const l = local.get(n.id); if (l && Math.abs(l.x - n.x) < 1 && Math.abs(l.y - n.y) < 1) local.delete(n.id); }
  playClock = { pos: s.transport.pos, t: performance.now(), playing: s.transport.playing };
  if (firstState) {
    firstState = false;
    let v = "tracks"; try { v = localStorage.getItem("vl.viewName") || "tracks"; } catch {}
    useTrackView();
    setView(v);
  }
  renderChrome(s);
  renderTransport();
  renderArrangement();
  renderMixer();
  renderFxBar();
  renderNodes();
  renderLibrary();
});
on("toast", toast);
on("peaks", (p) => {
  const bin = atob(p.data), arr8 = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) arr8[i] = bin.charCodeAt(i);
  peaks.set(p.file, arr8);
  $$(".rclip").forEach((el) => {
    const t = trackById(+el.dataset.track), c = t?.clips.find((k) => k.id === +el.dataset.clip);
    if (c && c.file === p.file) { $(".wave", el).dataset.key = ""; layoutClip(el, c); }
  });
});
on("editor", (e) => {
  const was = openEd?.id;
  openEd = e.node ? { id: e.node, w: e.w, h: e.h } : null;
  lastRect = "";
  if (openEd) {
    const n = S?.nodes.find((m) => m.id === openEd.id);
    if (n && n.track !== curTrack) { curTrack = n.track; useTrackView(); renderFxBar(); }
    if (viewName !== "fx") setView("fx");
  }
  if (S) renderNodes();
  if (openEd && openEd.id !== was) requestAnimationFrame(revealOpen);
});
on("meters", (m) => {
  levels.master = m.out;
  for (const id in m.tracks) { levels[`t${id}in`] = m.tracks[id].in; levels[`t${id}out`] = m.tracks[id].out; }
  for (const id in m.nodes) levels[`n${id}`] = m.nodes[id];
  const now = performance.now();
  for (const lv of ["master", ...Object.keys(m.tracks).flatMap((id) => [`t${id}in`, `t${id}out`])])
    if (levels[lv] && Math.max(...levels[lv]) >= 0.99) clipUntil[lv] = now + 1500;
  if (Math.abs(m.pos - posNow()) > rate() * 0.05 || m.playing !== playClock.playing) playClock = { pos: m.pos, t: now, playing: m.playing };
  if (S && (m.playing !== S.transport.playing || m.recording !== S.transport.recording)) {
    S.transport.playing = m.playing; S.transport.recording = m.recording; renderTransport();
  }
  $("#cpuPill").innerHTML = `CPU <b class="fixn" style="width:4ch">${Math.round(m.cpu * 100)}%</b> · RAM <b class="fixn" style="width:5ch">${m.ram}</b> MB`;  // fixed widths: no jitter when digits change
  for (const id in m.music) {
    const [p, len] = m.music[id], el = nodeEls.get(+id); musicPos[id] = m.music[id];
    if (!el) continue;
    const t = $(".mtime", el), f = $(".seek i", el);
    if (t) t.textContent = len ? `${mmss(p % len)} / ${mmss(len)}` : "0:00";
    if (f) f.style.transform = `scaleX(${len ? (p % len) / len : 0})`;
  }
  for (const id in m.ducks) {
    const el = nodeEls.get(+id); if (!el) continue;
    const db = m.ducks[id], f = $(".gr i", el), o = $(".gr output", el);
    if (f) f.style.transform = `scaleX(${clamp(-db / 24, 0, 1)})`;
    if (o) o.textContent = `${db.toFixed(1)} dB`;
  }
  recordingMix = m.rec >= 0;
  $("#recBtn")?.classList.toggle("on", recordingMix);
  if ($("#recText")) $("#recText").textContent = recordingMix ? mmss(m.rec) : "Grabar mezcla";
  const dot = "dot " + (!S?.discordDevice ? "" : !m.discordOn ? "bad" : m.discordFill > 0 ? "ok" : "warn");
  $("#discordDot").className = dot;
  if ($("#mDiscordDot")) $("#mDiscordDot").className = dot;
});
on("scan", (p) => {
  $("#scan").hidden = !p.running;
  $("#scanFill").style.transform = `scaleX(${p.total ? p.done / p.total : 0})`;
  $("#scanText").textContent = p.running ? `Escaneando ${p.done + 1}/${p.total} · ${p.current}` : "";
  if (!p.running && p.total) toast(`Escaneo terminado: ${p.total} archivos revisados`);
});
requestAnimationFrame(moveSegThumb);
send("getState");


// =====================================================================================
// Dockable windows: any panel can float over the workspace and dock back (FL Studio style)
// =====================================================================================
const floats = {};
const panels = { lib: { el: $(".library"), title: "Biblioteca" }, mix: { el: $("#viewMix"), title: "Mezcla" }, fx: { el: $("#canvas"), title: "Efectos" } };
const homes = { lib: [$(".app"), $(".stage")], mix: [$(".stage"), null], fx: [$(".stage"), null] };
let zTop = 30;
const raise = (w) => { w.style.zIndex = ++zTop; };
function saveFloats() {
  const o = {}; for (const k in floats) { const w = floats[k].win; o[k] = { x: w.offsetLeft, y: w.offsetTop, w: w.offsetWidth, h: w.offsetHeight }; }
  try { localStorage.setItem("vl.floats", JSON.stringify(o)); } catch {}
}
function fitGeo(g) {   // never let a window hang outside the app
  const w = clamp(g.w, 280, innerWidth - 24), h = clamp(g.h, 200, innerHeight - 70);
  return { w, h, x: clamp(g.x, 12, innerWidth - w - 12), y: clamp(g.y, 58, innerHeight - h - 12) };
}
function floatPanel(name, geo) {
  if (floats[name]) return;
  const p = panels[name];
  const def = name === "lib" ? { x: 80, y: 90, w: 320, h: 560 } : name === "mix" ? { x: 160, y: 110, w: 760, h: 560 } : { x: 220, y: 100, w: 860, h: 560 };
  const g = fitGeo({ ...def, ...(geo || {}) });
  const win = document.createElement("div");
  win.className = "fwin"; win.dataset.panel = name;
  win.innerHTML = `<div class="fwin-bar" title="Doble clic o suéltala sobre las pestañas para acoplarla">
      <div class="lights"><button class="light red" data-dock title="Acoplar"></button><button class="light green" data-max title="Maximizar"></button></div>
      <span>${p.title}</span></div>
    <div class="fwin-body"></div>
    ${["n", "s", "e", "w", "ne", "nw", "se", "sw"].map((d) => `<i class="rz rz-${d}" data-rz="${d}"></i>`).join("")}`;
  document.body.appendChild(win);
  Object.assign(win.style, { left: `${g.x}px`, top: `${g.y}px`, width: `${g.w}px`, height: `${g.h}px` });
  $(".fwin-body", win).appendChild(p.el);
  p.el.classList.add("floating");
  floats[name] = { win };
  raise(win);
  if (name === "lib") $(".app").classList.add("lib-out");
  if (viewName === name) setView("tracks");
  $(`#viewSeg [data-view="${name}"]`)?.classList.add("out");
  win.addEventListener("pointerdown", () => raise(win));
  $("[data-dock]", win).onclick = () => dockPanel(name);
  $("[data-max]", win).onclick = () => toggleMax(win);
  $(".fwin-bar", win).addEventListener("dblclick", (e) => { if (!e.target.closest("button")) dockPanel(name); });
  moveWin($(".fwin-bar", win), win, name);
  $$(".rz", win).forEach((h) => resizeWin(h, win));
  saveFloats();
  afterLayout();
}
function toggleMax(win) {
  if (win.dataset.prev) { Object.assign(win.style, JSON.parse(win.dataset.prev)); delete win.dataset.prev; }
  else {
    win.dataset.prev = JSON.stringify({ left: win.style.left, top: win.style.top, width: win.style.width, height: win.style.height });
    const r = $(".stage").getBoundingClientRect();
    Object.assign(win.style, { left: `${r.left + 8}px`, top: `${r.top + 8}px`, width: `${r.width - 16}px`, height: `${r.height - 16}px` });
  }
  saveFloats(); afterLayout();
}
function dockPanel(name) {
  const f = floats[name]; if (!f) return;
  const p = panels[name], [home, before] = homes[name];
  p.el.classList.remove("floating");
  home.insertBefore(p.el, before);
  f.win.classList.add("closing");
  setTimeout(() => f.win.remove(), 180);
  delete floats[name];
  if (name === "lib") $(".app").classList.remove("lib-out");
  $(`#viewSeg [data-view="${name}"]`)?.classList.remove("out");
  saveFloats();
  if (name !== "lib") setView(name);
  afterLayout();
}
function moveWin(bar, win, name) {
  bar.addEventListener("pointerdown", (e) => {
    if (e.target.closest("button") || e.button !== 0) return;
    e.preventDefault();
    const sx = e.clientX, sy = e.clientY, x = win.offsetLeft, y = win.offsetTop;
    bar.setPointerCapture(e.pointerId);
    win.classList.add("moving");
    const seg = $("#viewSeg");
    const overTabs = (ev) => { const r = seg.getBoundingClientRect(); return ev.clientX >= r.left - 12 && ev.clientX <= r.right + 12 && ev.clientY >= r.top - 10 && ev.clientY <= r.bottom + 14; };
    let zone = null;
    const move = (ev) => {
      delete win.dataset.prev;
      win.style.left = `${clamp(x + ev.clientX - sx, -win.offsetWidth + 140, innerWidth - 140)}px`;
      win.style.top = `${clamp(y + ev.clientY - sy, 52, innerHeight - 40)}px`;
      seg.classList.toggle("dock-hint", overTabs(ev));
      zone = overTabs(ev) ? null : snapZone(ev);
      showSnap(zone);
    };
    const up = (ev) => {
      bar.removeEventListener("pointermove", move); bar.removeEventListener("pointerup", up);
      win.classList.remove("moving"); seg.classList.remove("dock-hint"); showSnap(null);
      if (overTabs(ev)) dockPanel(name);
      else { if (zone) { win.classList.add("snapping"); Object.assign(win.style, zone.css); setTimeout(() => win.classList.remove("snapping"), 320); afterLayout(); } saveFloats(); }
    };
    bar.addEventListener("pointermove", move); bar.addEventListener("pointerup", up);
  });
}
function resizeWin(h, win) {
  h.addEventListener("pointerdown", (e) => {
    e.preventDefault(); e.stopPropagation();
    const d = h.dataset.rz, sx = e.clientX, sy = e.clientY, x = win.offsetLeft, y = win.offsetTop, w = win.offsetWidth, ht = win.offsetHeight;
    h.setPointerCapture(e.pointerId);
    win.classList.add("moving");
    const move = (ev) => {
      delete win.dataset.prev;
      const dx = ev.clientX - sx, dy = ev.clientY - sy;
      let nx = x, ny = y, nw = w, nh = ht;
      if (d.includes("e")) nw = w + dx;
      if (d.includes("s")) nh = ht + dy;
      if (d.includes("w")) { nw = w - dx; nx = x + dx; }
      if (d.includes("n")) { nh = ht - dy; ny = y + dy; }
      if (nw < 280) { if (d.includes("w")) nx -= 280 - nw; nw = 280; }
      if (nh < 200) { if (d.includes("n")) ny -= 200 - nh; nh = 200; }
      if (ny < 52) { nh -= 52 - ny; ny = 52; }
      Object.assign(win.style, { left: `${nx}px`, top: `${ny}px`, width: `${nw}px`, height: `${nh}px` });
      afterLayout();
    };
    const up = () => { h.removeEventListener("pointermove", move); h.removeEventListener("pointerup", up); win.classList.remove("moving"); saveFloats(); };
    h.addEventListener("pointermove", move); h.addEventListener("pointerup", up);
  });
}
addEventListener("resize", () => { for (const k in floats) { const w = floats[k].win, g = fitGeo({ x: w.offsetLeft, y: w.offsetTop, w: w.offsetWidth, h: w.offsetHeight }); Object.assign(w.style, { left: `${g.x}px`, top: `${g.y}px`, width: `${g.w}px`, height: `${g.h}px` }); } });
function afterLayout() { requestAnimationFrame(() => { layoutArr(); drawWires(); moveSegThumb(); }); }
// undock buttons on each panel
for (const name of Object.keys(panels)) {
  const b = document.createElement("button");
  b.className = "undock"; b.title = "Desacoplar en ventana"; b.textContent = "⧉";
  b.onclick = (e) => { e.stopPropagation(); floats[name] ? dockPanel(name) : floatPanel(name); };
  panels[name].el.appendChild(b);
}
$$("#viewSeg button").forEach((b) => b.addEventListener("dblclick", () => floatPanel(b.dataset.view)));
try { const o = JSON.parse(localStorage.getItem("vl.floats") || "{}"); for (const k in o) if (panels[k]) floatPanel(k, o[k]); } catch {}

// ---------- snap zones: drag a window to an edge or corner to fill that half / quarter ----------
const snapEl = document.createElement("div");
snapEl.className = "snap-preview"; snapEl.hidden = true; document.body.appendChild(snapEl);
function snapZone(ev) {
  const r = $(".stage").getBoundingClientRect(), m = 36, g = 8;
  const L = ev.clientX < r.left + m, R = ev.clientX > r.right - m, T = ev.clientY < r.top + m, B = ev.clientY > r.bottom - m;
  if (!(L || R || T || B)) return null;
  const hw = r.width / 2, hh = r.height / 2;
  let x = r.left, y = r.top, w = r.width, h = r.height;
  if (L || R) { w = hw; if (R) x = r.left + hw; }
  if (T || B) { h = (L || R) ? hh : hh; if (B) y = r.top + hh; if (!(L || R)) { w = r.width; } }
  const css = { left: `${x + g}px`, top: `${y + g}px`, width: `${w - g * 2}px`, height: `${h - g * 2}px` };
  return { css };
}
function showSnap(z) {
  if (!z) { snapEl.classList.remove("on"); setTimeout(() => { if (!snapEl.classList.contains("on")) snapEl.hidden = true; }, 200); return; }
  snapEl.hidden = false; Object.assign(snapEl.style, z.css);
  requestAnimationFrame(() => snapEl.classList.add("on"));
}


// =====================================================================================
// Análisis: spectrum, spectrogram, LUFS, levels, phase, stereo field
// =====================================================================================
const AN = { hold: [-90, -90], holdT: [0, 0], specSmooth: null };
$("#anReset").onclick = () => send("analysisReset");
function fitCanvas(cv) {
  const r = cv.getBoundingClientRect(), d = devicePixelRatio || 1;
  if (cv.width !== Math.round(r.width * d) || cv.height !== Math.round(r.height * d)) { cv.width = Math.round(r.width * d); cv.height = Math.round(r.height * d); return true; }
  return false;
}
const freqX = (f, w) => (Math.log(f / 20) / Math.log(1000)) * w;   // 20 Hz..20 kHz, log
const heat = (v) => {   // dB (-100..0) -> spectrogram colour: dark -> violet -> orange -> white
  const t = clamp((v + 96) / 96, 0, 1);
  const stops = [[11, 11, 14], [70, 30, 120], [220, 70, 60], [255, 170, 70], [255, 250, 230]];
  const p = t * (stops.length - 1), i = Math.min(stops.length - 2, Math.floor(p)), u = p - i, a = stops[i], b = stops[i + 1];
  return `rgb(${a[0] + (b[0] - a[0]) * u | 0},${a[1] + (b[1] - a[1]) * u | 0},${a[2] + (b[2] - a[2]) * u | 0})`;
};
function drawSpectrum(spec) {
  const cv = $("#anSpec"); fitCanvas(cv);
  const g = cv.getContext("2d"), w = cv.width, h = cv.height, d = devicePixelRatio || 1;
  if (!AN.specSmooth || AN.specSmooth.length !== spec.length) AN.specSmooth = spec.slice();
  const sm = AN.specSmooth;
  for (let i = 0; i < spec.length; i++) sm[i] = spec[i] > sm[i] ? spec[i] : sm[i] * 0.8 + spec[i] * 0.2;   // fast up, smooth down
  g.clearRect(0, 0, w, h);
  g.font = `${10 * d}px Segoe UI Variable Text, system-ui`; g.fillStyle = "rgba(255,255,255,.35)"; g.strokeStyle = "rgba(255,255,255,.06)"; g.lineWidth = 1;
  for (const f of [50, 100, 200, 500, 1000, 2000, 5000, 10000]) { const x = freqX(f, w); g.beginPath(); g.moveTo(x, 0); g.lineTo(x, h); g.stroke(); g.fillText(f >= 1000 ? `${f / 1000}k` : f, x + 3 * d, h - 5 * d); }
  for (const db of [-12, -24, -36, -48, -60, -72]) { const y = (-db / 96) * h; g.beginPath(); g.moveTo(0, y); g.lineTo(w, y); g.stroke(); g.fillText(db, 4 * d, y - 3 * d); }
  const pts = sm.map((v, i) => [(i / (sm.length - 1)) * w, clamp(-v / 96, 0, 1) * h]);
  const grad = g.createLinearGradient(0, 0, 0, h);
  grad.addColorStop(0, "rgba(255,106,61,.55)"); grad.addColorStop(1, "rgba(255,106,61,0)");
  g.beginPath(); g.moveTo(0, h); pts.forEach(([x, y]) => g.lineTo(x, y)); g.lineTo(w, h); g.closePath(); g.fillStyle = grad; g.fill();
  g.beginPath(); pts.forEach(([x, y], i) => (i ? g.lineTo(x, y) : g.moveTo(x, y))); g.strokeStyle = "#ffb08f"; g.lineWidth = 1.5 * d; g.stroke();
}
function drawSgram(spec) {
  const cv = $("#anSgram");
  if (fitCanvas(cv)) cv.getContext("2d").fillRect(0, 0, cv.width, cv.height);
  const g = cv.getContext("2d"), w = cv.width, h = cv.height, col = Math.max(1, Math.round(2 * (devicePixelRatio || 1)));
  g.drawImage(cv, col, 0, w - col, h, 0, 0, w - col, h);   // scroll left
  for (let i = 0; i < spec.length; i++) {
    const y0 = h - ((i + 1) / spec.length) * h, y1 = h - (i / spec.length) * h;
    g.fillStyle = heat(spec[i]); g.fillRect(w - col, y0, col, y1 - y0 + 1);
  }
}
function drawScope(pts, corr) {
  const cv = $("#anScope"); fitCanvas(cv);
  const g = cv.getContext("2d"), w = cv.width, h = cv.height, cx = w / 2, cy = h / 2, r = Math.min(w, h) * 0.45;
  g.fillStyle = "rgba(11,11,14,.35)"; g.fillRect(0, 0, w, h);   // persistence trail
  g.strokeStyle = "rgba(255,255,255,.08)"; g.lineWidth = 1;
  g.beginPath(); g.moveTo(cx - r, cy); g.lineTo(cx + r, cy); g.moveTo(cx, cy - r); g.lineTo(cx, cy + r);
  g.moveTo(cx - r * .7, cy - r * .7); g.lineTo(cx + r * .7, cy + r * .7); g.moveTo(cx + r * .7, cy - r * .7); g.lineTo(cx - r * .7, cy + r * .7); g.stroke();
  g.fillStyle = corr < 0 ? "rgba(255,69,58,.85)" : "rgba(100,210,255,.85)";
  for (let i = 0; i < pts.length; i += 2) g.fillRect(cx + clamp(pts[i], -1, 1) * r, cy - clamp(pts[i + 1], -1, 1) * r, 1.6, 1.6);
}
const lufsTxt = (v) => (v <= -89 ? "—" : v.toFixed(1));
on("analysis", (a) => {
  if (viewName !== "an") return;
  drawSpectrum(a.spec); drawSgram(a.spec); drawScope(a.scope, a.corr);
  $("#luM").textContent = lufsTxt(a.lufsM); $("#luS").textContent = lufsTxt(a.lufsS); $("#luI").textContent = lufsTxt(a.lufsI);
  const now = performance.now();
  $$(".lvl").forEach((row) => {
    const c = +row.dataset.ch, pk = a.peak[c], rms = a.rms[c], pos = (db) => clamp((db + 60) / 60, 0, 1);
    if (pk > AN.hold[c] || now - AN.holdT[c] > 1500) { AN.hold[c] = pk; AN.holdT[c] = now; }
    $(".rms", row).style.transform = `scaleX(${pos(rms)})`; $(".pk", row).style.transform = `scaleX(${pos(pk)})`;
    $(".hold", row).style.left = `calc(${pos(AN.hold[c]) * 100}% - 1px)`;
    $("output", row).textContent = `${pk <= -89 ? "-∞" : pk.toFixed(1)} · ${rms <= -89 ? "-∞" : rms.toFixed(1)}`;
    row.classList.toggle("hot", pk > -1);
  });
  $("#anClips").textContent = a.clips; $("#anClips").classList.toggle("bad", a.clips > 0);
  $("#corrNeedle").style.left = `${((a.corr + 1) / 2) * 100}%`;
  $("#corrNeedle").classList.toggle("bad", a.corr < 0);
  $("#corrVal").textContent = a.corr.toFixed(2) + (a.corr < 0 ? " · ¡fase invertida!" : a.corr > 0.95 ? " · casi mono" : "");
  $("#widthVal").textContent = `${Math.round(a.width * 200)} %`;
});


// =====================================================================================
// Automation (button A on a track): the curve is drawn over the lane, Ableton style
// =====================================================================================
const autoView = {};          // track id -> lane id shown
let pendingLane = null, paramsAt = null;
function addParamMenu(t, at) {
  paramsAt = at;
  const plugins = (S.nodes || []).filter((n) => n.track === t.id && n.kind === "plugin" && n.hasEditor);
  popMenu([
    { label: "Volumen", act: () => { pendingLane = { track: t.id, node: 0, param: -1 }; send("autoAdd", { track: t.id, node: 0, param: -1 }); } },
    { label: "Panorama", act: () => { pendingLane = { track: t.id, node: 0, param: -2 }; send("autoAdd", { track: t.id, node: 0, param: -2 }); } },
    plugins.length && { sep: true },
    ...plugins.map((n) => ({ label: `${n.name}…`, act: () => send("getParams", { node: n.id, track: t.id }) })),
  ], at);
}
on("params", (p) => {
  const n = S.nodes.find((m) => m.id === p.node); if (!n) return;
  if (!p.list.length) { toast("Este plugin no tiene parámetros automatizables"); return; }
  popMenu(p.list.map((q) => ({ label: q.name, act: () => { pendingLane = { track: n.track, node: n.id, param: q.i }; send("autoAdd", { track: n.track, node: n.id, param: q.i }); } })), paramsAt || { x: innerWidth / 2, y: 120 });
});
function resolvePendingLane() {
  if (!pendingLane) return;
  const t = trackById(pendingLane.track), l = t?.autos.find((x) => x.node === pendingLane.node && x.param === pendingLane.param);
  if (l) { autoView[t.id] = l.id; pendingLane = null; }
}
const laneY = (v) => 8 + (1 - v) * (ROW_H - 16);
const yToV = (y) => clamp(1 - (y - 8) / (ROW_H - 16), 0, 1);
function drawAutoLane(lane, t) {
  const lid = autoView[t.id], l = lid && t.autos.find((x) => x.id === lid);
  let ov = lane.querySelector(":scope > .auto-ov");
  lane.classList.toggle("auto", !!l);
  if (!l) { ov?.remove(); return; }
  if (!ov) {
    ov = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    ov.setAttribute("class", "auto-ov");
    ov.innerHTML = '<path class="af"/><path class="al"/><g class="ap"></g><text class="an" x="8" y="16"></text>';
    lane.appendChild(ov);
  }
  if (ov._drag) return;
  ov.dataset.track = t.id; ov.dataset.lane = l.id;
  renderAutoPts(ov, l.pts.map((p) => [p[0], p[1]]), l.name);
}
function renderAutoPts(ov, pts, name) {
  const w = lanesInner.offsetWidth, xs = pts.map((p) => sToX(p[0])), ys = pts.map((p) => laneY(p[1]));
  ov.setAttribute("viewBox", `0 0 ${w} ${ROW_H}`); ov.style.width = `${w}px`;
  let d = pts.length ? `M0,${ys[0]}` : "";
  pts.forEach((p, i) => (d += ` L${xs[i]},${ys[i]}`));
  if (pts.length) d += ` L${w},${ys[ys.length - 1]}`;
  $(".al", ov).setAttribute("d", d);
  $(".af", ov).setAttribute("d", d ? `${d} L${w},${ROW_H} L0,${ROW_H} Z` : "");
  $(".ap", ov).innerHTML = pts.map((p, i) => `<circle data-i="${i}" cx="${xs[i]}" cy="${ys[i]}" r="4.5"/>`).join("");
  if (name !== undefined) $(".an", ov).textContent = name;
  ov._pts = pts;
}
lanesInner.addEventListener("pointerdown", (e) => {
  const ov = e.target.closest(".auto-ov"); if (!ov || e.button !== 0) return;
  e.stopPropagation(); e.preventDefault();
  const r = ov.getBoundingClientRect(), pts = ov._pts.map((p) => p.slice());
  const at = (ev) => [Math.max(0, snapS(xToS(ev.clientX - r.left), ev.altKey)), yToV(ev.clientY - r.top)];
  let i = e.target.closest("circle") ? +e.target.dataset.i : -1;
  if (i < 0) { pts.push(at(e)); pts.sort((a, b) => a[0] - b[0]); i = pts.findIndex((p) => p[0] === at(e)[0]); }
  ov._drag = true; ov.setPointerCapture(e.pointerId);
  const move = (ev) => { pts[i] = at(ev); const p = pts[i]; pts.sort((a, b) => a[0] - b[0]); i = pts.indexOf(p); renderAutoPts(ov, pts); };
  renderAutoPts(ov, pts);
  const up = () => {
    ov.removeEventListener("pointermove", move); ov.removeEventListener("pointerup", up); ov._drag = false;
    send("autoSet", { track: +ov.dataset.track, lane: +ov.dataset.lane, pts: pts.map((p) => [Math.round(p[0]), Math.round(p[1] * 1000) / 1000]) });
  };
  ov.addEventListener("pointermove", move); ov.addEventListener("pointerup", up);
}, true);
lanesInner.addEventListener("dblclick", (e) => {
  const c = e.target.closest(".auto-ov circle"); if (!c) return;
  const ov = c.closest(".auto-ov"), pts = ov._pts.filter((_, k) => k !== +c.dataset.i);
  if (!pts.length) return;
  send("autoSet", { track: +ov.dataset.track, lane: +ov.dataset.lane, pts: pts.map((p) => [Math.round(p[0]), p[1]]) });
}, true);


// middle button held = grab and move the arrangement freely (both axes), like a hand tool
lanes.addEventListener("pointerdown", (e) => {
  if (e.button !== 1) return;
  e.preventDefault(); e.stopPropagation();
  const sx = e.clientX, sy = e.clientY, l0 = lanes.scrollLeft, t0 = lanes.scrollTop;
  lanes.setPointerCapture(e.pointerId);
  lanes.classList.add("grabbing");
  const move = (ev) => { lanes.scrollLeft = l0 - (ev.clientX - sx); lanes.scrollTop = t0 - (ev.clientY - sy); };
  const up = () => { lanes.removeEventListener("pointermove", move); lanes.removeEventListener("pointerup", up); lanes.classList.remove("grabbing"); };
  lanes.addEventListener("pointermove", move); lanes.addEventListener("pointerup", up);
}, true);
lanes.addEventListener("mousedown", (e) => { if (e.button === 1) e.preventDefault(); });   // no Windows autoscroll


// ---------- Ctrl+C / X / V / D: clips in Pistas, nodes in Efectos ----------
let clipBoard = null;
function selClipData() {
  if (!selClip) return null;
  const t = trackById(selClip.track), c = t?.clips.find((x) => x.id === selClip.clip);
  return c ? { t, c } : null;
}
function clipboardKey(k) {
  if (viewName === "fx") {
    const node = selected?.kind === "node" && S.nodes.find((n) => n.id === selected.id);
    if ((k === "c" || k === "x" || k === "d") && node && node.kind !== "in" && node.kind !== "out") {
      send("copyNode", { node: node.id }); clipBoard = { kind: "node" };
      if (k === "x") send("removeNode", { node: node.id });
      if (k === "d") send("pasteNode", { track: curTrack, x: node.x + 40, y: node.y + 40 });
      else toast(k === "x" ? "Nodo cortado" : "Nodo copiado");
    }
    if (k === "v" && clipBoard?.kind === "node") {
      const r = canvas.getBoundingClientRect(), w = toWorld(r.left + r.width / 2, r.top + r.height / 2);
      send("pasteNode", { track: curTrack, x: Math.round(w.x - 105), y: Math.round(w.y - 60) });
    }
    return;
  }
  const sel = selClipData();
  if ((k === "c" || k === "x" || k === "d") && sel) {
    clipBoard = { kind: "clip", c: { ...sel.c } };
    if (k === "x") { send("removeClip", selClip); selClip = null; toast("Clip cortado"); }
    else if (k === "d") send("addClip", { track: sel.t.id, ...sel.c, start: sel.c.start + sel.c.length });
    else toast("Clip copiado");
  }
  if (k === "v" && clipBoard?.kind === "clip") {
    const t = trackById(curTrack);
    if (!t || t.type !== "audio") { toast("Elige una pista de audio para pegar"); return; }
    send("addClip", { track: t.id, ...clipBoard.c, start: Math.round(posNow()) });
  }
}
