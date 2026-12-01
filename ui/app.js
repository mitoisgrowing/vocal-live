"use strict";
const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => [...r.querySelectorAll(s)];
const backend = () => window.__JUCE__ && window.__JUCE__.backend;
const send = (type, data = {}) => backend() && backend().emitEvent("cmd", { type, ...data });
const win = (type) => backend() && backend().emitEvent("win", { type });
const on = (id, fn) => backend() && backend().addEventListener(id, fn);
const esc = (s) => String(s ?? "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
const clamp = (v, a, b) => Math.min(b, Math.max(a, v));

let S = null;                 // last engine state
const shots = new Set();      // Rummage artwork keys available on disk
const keyCache = new Map();   // plugin name -> artwork key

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
  mic: svg('<rect x="9" y="3" width="6" height="11" rx="3"/><path d="M5 11a7 7 0 0 0 14 0M12 18v3"/>'),
  out: svg('<path d="M4 10v4h4l5 4V6L8 10z"/><path d="M16 9a4 4 0 0 1 0 6M18.5 6.5a8 8 0 0 1 0 11"/>'),
  gain: svg('<path d="M4 18h16"/><path d="M7 14V9M12 14V5M17 14v-3"/>'),
  music: svg('<path d="M9 18V5l11-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="17" cy="16" r="3"/>'),
  folder: svg('<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>'),
  duck: svg('<path d="M3 12h4l3-7 4 14 3-7h4"/>'),
  play: '<svg viewBox="0 0 24 24"><path d="M7 4.5v15l13-7.5z"/></svg>',
  pause: '<svg viewBox="0 0 24 24"><rect x="6" y="4.5" width="4.5" height="15" rx="1.2"/><rect x="13.5" y="4.5" width="4.5" height="15" rx="1.2"/></svg>',
};
const mmss = (s) => `${Math.floor(s / 60)}:${String(Math.floor(s % 60)).padStart(2, "0")}`;

// ---------- view (pan / zoom) ----------
const canvas = $("#canvas"), world = $("#world"), wiresSvg = $("#wires"), nodesEl = $("#nodes");
let view = { x: 40, y: 40, z: 1 };
try { view = { ...view, ...JSON.parse(localStorage.getItem("vl.view") || "{}") }; } catch {}
function applyView() {
  world.style.transform = `translate(${view.x}px, ${view.y}px) scale(${view.z})`;
  canvas.style.setProperty("--grid", `${24 * view.z}px`);
  canvas.style.setProperty("--gx", `${view.x}px`);
  canvas.style.setProperty("--gy", `${view.y}px`);
  $("#zoomLabel").textContent = `${Math.round(view.z * 100)}%`;
  try { localStorage.setItem("vl.view", JSON.stringify(view)); } catch {}
}
const toWorld = (cx, cy) => { const r = canvas.getBoundingClientRect(); return { x: (cx - r.left - view.x) / view.z, y: (cy - r.top - view.y) / view.z }; };
let lastWheel = 0;
canvas.addEventListener("wheel", (e) => {
  e.preventDefault();
  lastWheel = performance.now();
  const r = canvas.getBoundingClientRect(), px = e.clientX - r.left, py = e.clientY - r.top;
  const z = clamp(view.z * Math.exp(-e.deltaY * 0.0015), 0.35, 1.8);
  view.x = px - ((px - view.x) * z) / view.z; view.y = py - ((py - view.y) * z) / view.z; view.z = z;
  applyView();
}, { passive: false });
function fitView() {
  if (!S || !S.nodes.length) return;
  const xs = S.nodes.map((n) => pos(n).x), ys = S.nodes.map((n) => pos(n).y);
  const minX = Math.min(...xs) - 40, maxX = Math.max(...xs) + 250, minY = Math.min(...ys) - 40, maxY = Math.max(...ys) + 260;
  const r = canvas.getBoundingClientRect();
  view.z = clamp(Math.min(r.width / (maxX - minX), r.height / (maxY - minY)), 0.35, 1.2);
  view.x = (r.width - (maxX - minX) * view.z) / 2 - minX * view.z;
  view.y = (r.height - (maxY - minY) * view.z) / 2 - minY * view.z;
  world.style.transition = "transform .5s var(--ease)";
  applyView();
  setTimeout(() => (world.style.transition = ""), 520);
}

// ---------- nodes ----------
const local = new Map();   // id -> {x,y} while dragging/after drop, until state confirms
const pos = (n) => local.get(n.id) || { x: n.x, y: n.y };
const nodeEls = new Map(); // id -> element
let selected = null;       // { kind: "node"|"wire", id }

function nodeHTML(n) {
  const fixed = n.kind === "mic" || n.kind === "out";
  const head = `
    <div class="nhead">
      ${n.kind === "plugin" ? "" : `<div class="badge">${I[n.kind] || I.gain}</div>`}
      <div class="ntitle"><div class="n">${esc(n.name)}</div>${n.vendor ? `<div class="v">${esc(n.vendor)}</div>` : n.kind === "mic" ? '<div class="v">Entrada</div>' : n.kind === "out" ? '<div class="v">Cascos + Discord</div>' : ""}</div>
      ${n.kind === "plugin" ? `<button class="icon ${n.bypass ? "" : "on"}" data-act="bypass" title="Activar / bypass">${I.power}</button>` : ""}
      ${n.hasEditor ? `<button class="icon" data-act="${openEd?.id === n.id ? "closeEd" : "open"}" title="${openEd?.id === n.id ? "Cerrar plugin" : "Abrir plugin"}">${openEd?.id === n.id ? I.x : I.open}</button>` : ""}
      ${fixed ? "" : `<button class="icon" data-act="remove" title="Quitar">${I.x}</button>`}
    </div>`;
  let body = "";
  if (n.kind === "mic") body = `
    <select data-ctl="channel"></select>
    <div class="mrow"><div class="hmeter" data-meter="in"><div class="hm"><div class="hm-fill"></div><div class="hm-mask"></div><div class="hm-peak"></div></div></div><i class="clip" data-clip="in"></i></div>
    <div class="scale-db"><span>-60</span><span>-24</span><span>-12</span><span>-6</span><span>0</span></div>
    <label class="slider">Gan.<input type="range" data-ctl="inGain" min="-24" max="24" step="0.5"><output></output></label>`;
  if (n.kind === "out") body = `
    <div class="mrow"><div class="hmeter" data-meter="out">
      <div class="hm"><div class="hm-fill"></div><div class="hm-mask"></div><div class="hm-peak"></div></div>
      <div class="hm"><div class="hm-fill"></div><div class="hm-mask"></div><div class="hm-peak"></div></div>
    </div><i class="clip" data-clip="out"></i></div>
    <div class="scale-db"><span>-60</span><span>-24</span><span>-12</span><span>-6</span><span>0</span></div>
    <label class="slider">Vol.<input type="range" data-ctl="outGain" min="-24" max="12" step="0.5"><output></output></label>
    <label class="toggle"><input type="checkbox" data-ctl="monitor"><span></span>Escucharme</label>`;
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
  const isOpen = openEd?.id === n.id;
  if (isOpen) body = `<div class="slot" title="Toca para usar el plugin"></div>`;
  const meter = n.kind === "mic" || n.kind === "out" ? "" : '<div class="nmeter"><i></i></div>';
  const thumb = n.kind !== "plugin" || isOpen ? "" : n.snap ? `<div class="thumb snap"><img src="${esc(n.snap)}" alt=""></div>` : '<div class="thumb"></div>';
  return `<div class="scale">
    ${thumb}
    ${head}
    ${isOpen ? body : body ? `<div class="nbody">${body}</div>` : '<div style="height:10px"></div>'}
    ${meter}
    ${n.kind !== "mic" && n.kind !== "music" ? '<div class="port in" data-port="in"></div>' : ""}
    ${n.sc ? '<div class="port sc" data-port="sc" title="Sidechain: conecta aquí lo que manda (p. ej. tu voz)"></div>' : ""}
    ${n.kind !== "out" ? '<div class="port out" data-port="out"></div>' : ""}
  </div>`;
}

function setRange(el, db) {
  const input = $("input", el), out = $("output", el);
  if (document.activeElement !== input && db !== undefined) input.value = Math.round(db * 2) / 2;
  out.textContent = `${(+input.value).toFixed(1)} dB`;
}

function renderNodes() {
  const seen = new Set();
  for (const n of S.nodes) {
    seen.add(n.id);
    let el = nodeEls.get(n.id);
    const sig = `${n.kind}|${n.name}|${n.bypass}|${n.hasEditor}|${n.file || ""}|${n.sc}|${openEd?.id === n.id ? "" : n.snap || ""}|${openEd?.id === n.id}`;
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
    if (n.kind === "mic") {
      const sel = $('[data-ctl="channel"]', el);
      if (sel.options.length !== S.inputChannels.length) sel.innerHTML = S.inputChannels.map((c, i) => `<option value="${i}">${esc(c)}</option>`).join("");
      sel.value = S.inputChannel;
      setRange($('.slider', el), S.inputGainDb);
    }
    if (n.kind === "out") { setRange($('.slider', el), S.outputGainDb); $('[data-ctl="monitor"]', el).checked = S.monitor; }
    if (n.kind === "gain") setRange($('.slider', el), n.gainDb);
    if (n.kind === "music") {
      setRange($('.slider', el), n.gainDb);
      $('[data-ctl="loop"]', el).checked = n.loop;
      $('.play', el).innerHTML = n.playing ? I.pause : I.play;
    }
    if (n.kind === "duck" && n.duck) for (const k of ["amount", "threshold", "release"]) {
      const r = $(`[data-duck="${k}"]`, el); if (document.activeElement !== r) r.value = n.duck[k];
      duckLabel(r);
    }
  }
  for (const [id, el] of nodeEls) if (!seen.has(id)) { el.remove(); nodeEls.delete(id); local.delete(id); }
  bindMeters();
  drawWires();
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
  for (const l of S.links) {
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
wiresSvg.addEventListener("dblclick", (e) => {
  const g = e.target.closest("g[data-k]"); if (g) send("unlink", { src: +g.dataset.src, dst: +g.dataset.dst, port: +g.dataset.port });
});

// ---------- pointer interactions on the canvas ----------
let gesture = null;
canvas.addEventListener("pointerdown", (e) => {
  if (e.button !== 0 && e.button !== 1) return;
  if (e.target.closest(".canvas-tools, .slot")) return;   // toolbar buttons and the live plugin get their own clicks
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
    const l = [...S.links].reverse().find((x) => x.dst === dst && (x.port || 0) === p);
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
  // empty space: pan
  gesture = { type: "pan", sx: e.clientX, sy: e.clientY, vx: view.x, vy: view.y };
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
    const ok = (el) => el === t && el.dataset.kind !== "mic" && el.dataset.kind !== "music" && +el.dataset.id !== gesture.src;
    const sc = !!hit?.closest(".port.sc");
    nodeEls.forEach((el) => { el.classList.toggle("target", ok(el) && !sc); el.classList.toggle("target-sc", ok(el) && sc); });
  }
});
canvas.addEventListener("pointerup", (e) => {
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
  const c = e.target.dataset.ctl, el = e.target.closest(".node"); if (!c) return;
  if (c === "inGain") send("inputGain", { db: +e.target.value });
  if (c === "outGain") send("outputGain", { db: +e.target.value });
  if (c === "nodeGain") send("nodeGain", { node: +el.dataset.id, db: +e.target.value });
  if (e.target.dataset.duck) { send("duck", { node: +el.dataset.id, key: e.target.dataset.duck, value: +e.target.value }); duckLabel(e.target); return; }
  if (e.target.type === "range") setRange(e.target.closest(".slider"));
});
nodesEl.addEventListener("change", (e) => {
  const c = e.target.dataset.ctl;
  if (c === "channel") send("inputChannel", { value: +e.target.value });
  if (c === "monitor") send("monitor", { value: e.target.checked });
  if (c === "loop") send("musicLoop", { node: +e.target.closest(".node").dataset.id, value: e.target.checked });
});
nodesEl.addEventListener("dblclick", (e) => { // double-click a slider = back to 0 dB
  const r = e.target.closest('input[type="range"]'); if (!r) return;
  r.value = r.dataset.duck ? ({ amount: 12, threshold: -35, release: 300 })[r.dataset.duck] : 0; r.dispatchEvent(new Event("input", { bubbles: true }));
});

// ---------- library ----------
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
  const list = $("#pluginList");
  list.innerHTML = html;
  $("#pluginCount").textContent = `${shown.length}`;
  $("#pluginEmpty").hidden = (S?.plugins || []).length > 0;
  lazyArt();
}
// paint thumbnails only when they scroll into view
const artObserver = new IntersectionObserver((entries) => entries.forEach((en) => {
  if (!en.isIntersecting) return;
  const li = en.target.closest("li"), p = shown[+li.dataset.i];
  if (p) paintArt(en.target, p.name, p.vendor);
  artObserver.unobserve(en.target);
}), { root: $("#pluginList"), rootMargin: "200px" });
function lazyArt() { $$("#pluginList .ti").forEach((t) => artObserver.observe(t)); }

$("#search").addEventListener("input", () => { selIdx = 0; renderLibrary(); });
$("#search").addEventListener("keydown", (e) => {
  if (e.key === "ArrowDown" || e.key === "ArrowUp") {
    e.preventDefault(); selIdx = clamp(selIdx + (e.key === "ArrowDown" ? 1 : -1), 0, shown.length - 1); renderLibrary();
    $("#pluginList li.sel")?.scrollIntoView({ block: "nearest" });
  } else if (e.key === "Enter" && shown[selIdx]) addAtCenter(shown[selIdx]);
});
$$(".chip").forEach((c) => (c.onclick = () => { $$(".chip").forEach((x) => x.classList.toggle("on", x === c)); filter = c.dataset.filter; renderLibrary(); }));
$("#scanNow").onclick = () => send("scan");

function addAtCenter(p, kind = p ? "plugin" : "gain") {
  const r = canvas.getBoundingClientRect(), w = toWorld(r.left + r.width / 2, r.top + r.height / 2);
  send("addNode", { kind, id: p?.id, x: Math.round(w.x - 105), y: Math.round(w.y - 80) });
}
$("#addGain").onclick = () => addAtCenter(null);
$("#addMusic").onclick = () => addAtCenter(null, "music");
$("#addDuck").onclick = () => addAtCenter(null, "duck");
let recording = false;
$("#recBtn").onclick = () => send("record", { value: !recording });
$("#fitView").onclick = fitView;

// drag from library: a ghost follows the pointer; drop on the canvas (or on a cable to splice)
let libDrag = null;
$("#pluginList").addEventListener("pointerdown", (e) => {
  const li = e.target.closest("li[data-i]"); if (!li || e.button !== 0) return;
  libDrag = { p: shown[+li.dataset.i], sx: e.clientX, sy: e.clientY, on: false };
  selIdx = +li.dataset.i; $$("#pluginList li").forEach((x) => x.classList.toggle("sel", x === li));
  $("#pluginList").setPointerCapture(e.pointerId);
});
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
  const hit = document.elementFromPoint(e.clientX, e.clientY);
  $$(".wire.drop").forEach((w) => w.classList.remove("drop"));
  const wire = hit?.closest?.("g[data-k]");
  if (wire) wire.children[1].classList.add("drop");
  libDrag.wire = wire ? { src: +wire.dataset.src, dst: +wire.dataset.dst, port: +wire.dataset.port } : null;
});
$("#pluginList").addEventListener("pointerup", (e) => {
  if (!libDrag) return;
  const d = libDrag; libDrag = null;
  $("#ghost").hidden = true;
  $$(".wire.drop").forEach((w) => w.classList.remove("drop"));
  if (!d.on) return;
  const r = canvas.getBoundingClientRect();
  if (e.clientX < r.left || e.clientX > r.right || e.clientY < r.top || e.clientY > r.bottom) return;
  const w = toWorld(e.clientX, e.clientY);
  send("addNode", { kind: "plugin", id: d.p.id, x: Math.round(w.x - 105), y: Math.round(w.y - 40), ...(d.wire ? { splice: d.wire } : {}) });
});
$("#pluginList").addEventListener("dblclick", (e) => { const li = e.target.closest("li[data-i]"); if (li) addAtCenter(shown[+li.dataset.i]); });

// ---------- meters: engine pushes peaks at 30 Hz, rAF animates with ballistics ----------
const nodeLevel = {}, musicPos = {};
// ---------- docked plugin UI: the engine draws it natively over the node's slot ----------
let openEd = null, lastRect = "";
const edSend = (data) => backend() && backend().emitEvent("ed", data);
function closeEditor() { edSend({ type: "close" }); }
function duckLabel(r) {
  const o = $("output", r.closest(".slider")); const v = +r.value;
  o.textContent = r.dataset.duck === "release" ? `${v} ms` : `${v.toFixed(1)} dB`;
}
let liveShown = false;
function syncEditor() {
  if (!openEd) return;
  const el = nodeEls.get(openEd.id), slot = el && $(".slot", el);
  if (!slot) return;
  const w = openEd.w, h = openEd.h;   // slot is the plugin's own size; at 100% zoom it matches pixel for pixel
  if (slot.style.width !== `${w}px`) { slot.style.width = `${w}px`; slot.style.height = `${h}px`; el.style.width = `${w + 24}px`; drawWires(); }
  const r = slot.getBoundingClientRect(), c = canvas.getBoundingClientRect();
  const moving = (gesture && gesture.type !== "wire") || performance.now() - lastWheel < 300 || world.style.transition;
  const covered = moving || Math.abs(view.z - 1) > 0.01 || $$(".sheet").some((x) => !x.hidden) || !$("#menu").hidden || !$("#ghost").hidden;
  const inside = r.left >= c.left && r.top >= c.top && r.right <= c.right + 1 && r.bottom <= c.bottom + 1;
  liveShown = inside && !covered;
  const msg = { type: "rect", node: openEd.id, x: Math.round(r.left), y: Math.round(r.top), visible: liveShown };
  const key = JSON.stringify(msg);
  if (key !== lastRect) { lastRect = key; edSend(msg); }
}
// touching the picture brings the real plugin back: 100% zoom and fully in view
nodesEl.addEventListener("pointerdown", (e) => {
  if (!e.target.closest(".slot") || liveShown) return;
  e.preventDefault(); e.stopPropagation();
  revealOpen();
});
// pan so the opened plugin fits in view
function revealOpen() {
  const el = openEd && nodeEls.get(openEd.id); if (!el) return;
  const c = canvas.getBoundingClientRect();
  if (Math.abs(view.z - 1) > 0.01) {   // zoom to 100% keeping the node's top-left where it is on screen
    const n = S.nodes.find((m) => m.id === openEd.id), p = pos(n);
    const sx = view.x + p.x * view.z, sy = view.y + p.y * view.z;
    view.z = 1; view.x = sx - p.x; view.y = sy - p.y;
  }
  const w = el.offsetWidth, h = el.offsetHeight, n2 = S.nodes.find((m) => m.id === openEd.id), p2 = pos(n2);
  const r = { left: c.left + view.x + p2.x, top: c.top + view.y + p2.y, right: c.left + view.x + p2.x + w, bottom: c.top + view.y + p2.y + h };
  let dx = 0, dy = 0;
  if (r.right > c.right - 16) dx = c.right - 16 - r.right;
  if (r.left + dx < c.left + 16) dx = c.left + 16 - r.left;
  if (r.bottom > c.bottom - 16) dy = c.bottom - 16 - r.bottom;
  if (r.top + dy < c.top + 16) dy = c.top + 16 - r.top;
  view.x += dx; view.y += dy;
  world.style.transition = "transform .45s var(--ease)"; applyView();
  setTimeout(() => (world.style.transition = ""), 470);
}
let meterBars = { in: [], out: [] }, meterTarget = { in: [0], out: [0, 0] }, clipUntil = { in: 0, out: 0 };
function bindMeters() {
  for (const k of ["in", "out"]) {
    const m = $(`[data-meter="${k}"]`);
    meterBars[k] = m ? $$(".hm", m).map((h) => ({ h, mask: $(".hm-mask", h), peak: $(".hm-peak", h), v: 0, p: 0, hold: 0 })) : [];
  }
}
const toPos = (g) => clamp((20 * Math.log10(Math.max(g, 1e-6)) + 60) / 60, 0, 1); // -60..0 dBFS
let lastT = performance.now();
function frame(t) {
  const dt = Math.min(0.1, (t - lastT) / 1000); lastT = t;
  for (const k of ["in", "out"]) meterBars[k].forEach((b, i) => {
    const tgt = meterTarget[k][i] ?? meterTarget[k][0];
    b.v = tgt > b.v ? tgt : Math.max(tgt, b.v - dt * 0.4); // instant attack, ~24 dB/s release
    if (b.v >= b.p) { b.p = b.v; b.hold = 1; } else if ((b.hold -= dt) < 0) b.p = Math.max(b.v, b.p - dt * 0.15);
    b.mask.style.transform = `scaleX(${1 - b.v})`;
    b.peak.style.transform = `translateX(${b.p * (b.h.clientWidth - 2)}px)`;
  });
  for (const k of ["in", "out"]) $(`[data-clip="${k}"]`)?.classList.toggle("on", t < clipUntil[k]);
  for (const [id, el] of nodeEls) {
    const bar = el._bar || (el._bar = $(".nmeter i", el)); if (!bar || !bar.isConnected) { el._bar = null; continue; }
    const tgt = nodeLevel[id] || 0, v = el._v || 0;
    el._v = tgt > v ? tgt : Math.max(tgt, v - dt * 0.5);
    bar.style.transform = `scaleX(${el._v})`;
  }
  syncEditor();
  requestAnimationFrame(frame);
}
requestAnimationFrame(frame);

// ---------- chrome ----------
const fill = (sel, items, current, label = (x) => x) => {
  sel.innerHTML = "";
  items.forEach((v) => { const o = new Option(label(v), v); if (String(v) === String(current)) o.selected = true; sel.add(o); });
};
let toastT;
const toast = (msg) => { const t = $("#toast"); t.textContent = msg; t.classList.add("show"); clearTimeout(toastT); toastT = setTimeout(() => t.classList.remove("show"), 3200); };

function renderChrome(s) {
  $("#deviceName").textContent = s.output ? s.output.replace(/ ASIO$/, "") : "Sin interfaz";
  $("#deviceDot").className = "dot " + (s.deviceError ? "bad" : s.rate ? "ok" : "warn");
  $("#ratePill").textContent = s.rate ? `${(s.rate / 1000).toFixed(1)} kHz` : "—";
  $("#bufPill").textContent = s.buffer ? `${s.buffer} smp` : "—";
  $("#latPill").textContent = s.latencyMs ? `${s.latencyMs.toFixed(1)} ms` : "—";
  fill($("#deviceType"), s.types, s.deviceType);
  fill($("#deviceSel"), s.outputs, s.output);
  fill($("#rateSel"), s.rates, s.rate, (r) => `${(r / 1000).toFixed(1)} kHz`);
  fill($("#bufSel"), s.buffers, s.buffer, (b) => `${b} samples · ${s.rate ? ((b / s.rate) * 1000).toFixed(1) : "?"} ms`);
  $("#deviceError").textContent = s.deviceError || "";
  fill($("#discordSel"), ["", ...s.discordOutputs], s.discordDevice, (n) => n || "— Ninguno —");
  $("#blCount").textContent = s.blacklisted;
  const pre = $("#presetSelect"), cur = pre.value;
  pre.innerHTML = '<option value="">Presets</option>';
  s.presets.forEach((p) => pre.add(new Option(p, p, false, p === cur)));
}

$("#titlebar").addEventListener("pointerdown", (e) => {
  if (e.button === 0 && !e.target.closest("button, select, input")) win("drag");
});
$("#titlebar").addEventListener("dblclick", (e) => { if (!e.target.closest("button, select, input")) win("maximise"); });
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
$("#savePreset").onclick = () => {
  $("#nameInput").value = $("#presetSelect").value || "voz_directo";
  openSheet("#nameSheet");
  setTimeout(() => { $("#nameInput").focus(); $("#nameInput").select(); }, 30);
};
$("#nameForm").onsubmit = (e) => {
  e.preventDefault();
  const name = $("#nameInput").value.trim();
  if (!name) return;
  send("savePreset", { name }); closeSheets();
};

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
addEventListener("resize", closeMenu);
addEventListener("blur", closeMenu);
document.addEventListener("wheel", (e) => { if (!e.target.closest("#menu")) closeMenu(); }, { capture: true, passive: true });
$("#presetSelect").onchange = (e) => e.target.value && send("loadPreset", { name: e.target.value });
$$(".sheet").forEach((s) => s.addEventListener("mousedown", (e) => { if (e.target === s) closeSheets(); }));
$$("[data-close]").forEach((b) => (b.onclick = closeSheets));
document.addEventListener("keydown", (e) => {
  const typing = e.target.closest("input, select");
  if (e.key === "Escape") { if (!$$(".sheet").some((x) => !x.hidden) && openEd) closeEditor(); closeSheets(); $("#search").blur(); }
  if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "k") { e.preventDefault(); $("#search").focus(); $("#search").select(); }
  if (!typing && (e.ctrlKey || e.metaKey) && (e.key.toLowerCase() === "z" || e.key.toLowerCase() === "y")) {
    e.preventDefault();
    send(e.key.toLowerCase() === "y" || e.shiftKey ? "redo" : "undo");
  }
  if (!typing && (e.key === "Delete" || e.key === "Backspace") && selected) {
    if (selected.kind === "node") send("removeNode", { node: selected.id });
    else { const [src, dst, port] = selected.id.split("-").map(Number); send("unlink", { src, dst, port }); }
    selected = null;
  }
});
new ResizeObserver(drawWires).observe(nodesEl);

// ---------- engine events ----------
let firstState = true;
on("state", (s) => {
  S = s;
  s.shots.forEach((k) => shots.add(k));
  for (const n of s.nodes) { const l = local.get(n.id); if (l && Math.abs(l.x - n.x) < 1 && Math.abs(l.y - n.y) < 1) local.delete(n.id); }
  renderChrome(s);
  renderNodes();
  renderLibrary();
  if (firstState) { firstState = false; applyView(); if (!localStorage.getItem("vl.view")) fitView(); }
});
on("toast", toast);
on("editor", (e) => {
  const was = openEd?.id;
  openEd = e.node ? { id: e.node, w: e.w, h: e.h } : null;
  lastRect = "";
  if (S) renderNodes();
  if (openEd && openEd.id !== was) requestAnimationFrame(revealOpen);
});
on("meters", (m) => {
  meterTarget.in = [toPos(m.in[0])];
  meterTarget.out = [toPos(m.out[0]), toPos(m.out[1])];
  const now = performance.now();
  if (m.in[0] >= 0.99) clipUntil.in = now + 1500;
  if (Math.max(m.out[0], m.out[1]) >= 0.99) clipUntil.out = now + 1500;
  $("#cpuPill").textContent = `CPU ${Math.round(m.cpu * 100)}%`;
  for (const id in m.nodes) nodeLevel[id] = toPos(Math.max(m.nodes[id][0], m.nodes[id][1]));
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
  recording = m.rec >= 0;
  $("#recBtn").classList.toggle("on", recording);
  $("#recText").textContent = recording ? mmss(m.rec) : "Grabar";
  $("#discordDot").className = "dot " + (!S?.discordDevice ? "" : !m.discordOn ? "bad" : m.discordFill > 0 ? "ok" : "warn");
});
on("scan", (p) => {
  $("#scan").hidden = !p.running;
  $("#scanFill").style.transform = `scaleX(${p.total ? p.done / p.total : 0})`;
  $("#scanText").textContent = p.running ? `Escaneando ${p.done + 1}/${p.total} · ${p.current}` : "";
  if (!p.running && p.total) toast(`Escaneo terminado: ${p.total} archivos revisados`);
});
applyView();
send("getState");
