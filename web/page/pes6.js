// PES6 Recomp, browser page (docs/WEB_PORT.md, phase 1).
// 1. The user's ISO is copied into OPFS (origin-private storage) once; the files the runtime reads loose (boot ELF,
//    SYSTEM.CNF, ROMLIST.DIR, OVER.AFS, IOP/*) are extracted from it with a small ISO9660 reader.
// 2. pes6_web.js (Emscripten, main() in a pthread, WasmFS OPFS backend at /opfs) is started.
// 3. Each animation frame: the latest GS picture is copied from shared memory to the canvas, and the keyboard and
//    gamepad state is written into shared memory for the pad.
// ?iso=<url> (or <html data-iso="url">) fetches the ISO from the server instead of the file picker; ?env=NAME=VALUE,... passes
// runtime options.
'use strict';

const $ = (id) => document.getElementById(id);
const logEl = $('log');
function log(msg) {
  logEl.textContent += msg + '\n';
  logEl.scrollTop = logEl.scrollHeight;
  console.log('[pes6]', msg);
}
const params = new URLSearchParams(location.search);
const ISO_NAME = 'pes6.iso';
const READY_NAME = 'ready.json';

// ---------- OPFS ----------
async function opfsRoot() { return navigator.storage.getDirectory(); }
async function opfsDir(path, create = true) {
  let d = await opfsRoot();
  for (const part of path.split('/').filter(Boolean)) d = await d.getDirectoryHandle(part, { create });
  return d;
}
async function opfsWrite(path, data /* Blob | ReadableStream | ArrayBuffer */) {
  const parts = path.split('/').filter(Boolean);
  const name = parts.pop();
  const dir = await opfsDir(parts.join('/'));
  const fh = await dir.getFileHandle(name, { create: true });
  const w = await fh.createWritable();
  if (data instanceof ReadableStream) await data.pipeTo(w);
  else { await w.write(data); await w.close(); }
}
async function opfsFile(path) {
  const parts = path.split('/').filter(Boolean);
  const name = parts.pop();
  const dir = await opfsDir(parts.join('/'), false);
  return (await dir.getFileHandle(name)).getFile();
}
async function storedReady() {
  try { return JSON.parse(await (await opfsFile(READY_NAME)).text()); } catch { return null; }
}

// ---------- ISO9660 ----------
const SECTOR = 2048;
async function readBytes(blob, off, len) { return new Uint8Array(await blob.slice(off, off + len).arrayBuffer()); }
function dirRecords(buf) {
  const out = [];
  for (let p = 0; p < buf.length;) {
    const len = buf[p];
    if (len === 0) { p = (Math.floor(p / SECTOR) + 1) * SECTOR; continue; } // records do not cross sectors
    const dv = new DataView(buf.buffer, buf.byteOffset + p, len);
    const lba = dv.getUint32(2, true), size = dv.getUint32(10, true), flags = buf[p + 25], nlen = buf[p + 32];
    let name = String.fromCharCode(...buf.subarray(p + 33, p + 33 + nlen));
    if (!(nlen === 1 && (buf[p + 33] === 0 || buf[p + 33] === 1))) {
      name = name.replace(/;\d+$/, '').replace(/\.$/, '');
      out.push({ name, lba, size, dir: (flags & 2) !== 0 });
    }
    p += len;
  }
  return out;
}
async function isoListDir(blob, lba, size) { return dirRecords(await readBytes(blob, lba * SECTOR, size)); }
async function extractFromIso(blob) {
  const pvd = await readBytes(blob, 16 * SECTOR, SECTOR);
  if (pvd[0] !== 1 || String.fromCharCode(...pvd.subarray(1, 6)) !== 'CD001') throw new Error('not an ISO9660 image');
  const rdv = new DataView(pvd.buffer, 156, 34);
  const root = await isoListDir(blob, rdv.getUint32(2, true), rdv.getUint32(10, true));
  const want = ['SYSTEM.CNF', 'ROMLIST.DIR', 'OVER.AFS', 'SLES_542.03'];
  const byName = Object.fromEntries(root.map((e) => [e.name, e]));
  for (const n of want) if (!byName[n]) throw new Error(`${n} not on the disc: is this PES6 PAL (SLES-54203)?`);
  for (const n of want) {
    const e = byName[n];
    log(`extract ${n} (${(e.size / 1048576).toFixed(1)} MB)`);
    await opfsWrite(`disc/${n}`, blob.slice(e.lba * SECTOR, e.lba * SECTOR + e.size));
  }
  if (!byName.IOP) throw new Error('IOP folder not on the disc');
  const iop = await isoListDir(blob, byName.IOP.lba, byName.IOP.size);
  for (const e of iop.filter((x) => !x.dir)) await opfsWrite(`disc/IOP/${e.name}`, blob.slice(e.lba * SECTOR, e.lba * SECTOR + e.size));
  log(`extract IOP/ (${iop.length} files)`);
  // boot ELF (recomp/tools/mk_boot_elf.py): keep only the first program header
  const s = byName['SLES_542.03'];
  const elf = new Uint8Array(await blob.slice(s.lba * SECTOR, s.lba * SECTOR + s.size).arrayBuffer());
  const dv = new DataView(elf.buffer);
  if (dv.getUint32(0, false) !== 0x7f454c46 || dv.getUint16(44, true) !== 40) throw new Error('unexpected SLES_542.03');
  dv.setUint16(44, 1, true);
  await opfsWrite('SLES_542.03', elf.buffer);
  await opfsDir('mc0');
}

async function importIso(source /* File | Response */, size) {
  const t0 = performance.now();
  log(`copying the ISO into browser storage (${(size / 1073741824).toFixed(2)} GB)…`);
  await opfsWrite(ISO_NAME, source instanceof Response ? source.body : source.stream());
  log(`copied in ${((performance.now() - t0) / 1000).toFixed(1)} s`);
  await extractFromIso(await opfsFile(ISO_NAME));
  await opfsWrite(READY_NAME, new Blob([JSON.stringify({ size, at: new Date().toISOString() })]));
  log('ready');
}

// ---------- recorder (F9 downloads it) ----------
// Every animation frame, new picture, pad send, key, focus/visibility change, snapshot readback time (gs_webgpu.js)
// and heartbeat gap over 100 ms, with its time in ms since the page loaded. For the freezes in docs/WEB_PORT.md.
const recEv = [];
function rec(type, val) {
  if (recEv.length >= 500000) recEv.splice(0, 100000);
  recEv.push([Math.round(performance.now() * 10) / 10, type, val]);
}
self.pes6Rec = rec;
function recDownload() {
  const blob = new Blob([JSON.stringify({ ua: navigator.userAgent, url: location.href, at: new Date().toISOString(), events: recEv })], { type: 'application/json' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = `pes6-rec-${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 10000);
}

// ---------- input ----------
// PS2 bit order: SELECT=0 L3=1 R3=2 START=3 UP=4 RIGHT=5 DOWN=6 LEFT=7 L2=8 R2=9 L1=10 R1=11 TRI=12 CIR=13 CRO=14 SQU=15
const KEYS = {
  ArrowUp: 4, ArrowRight: 5, ArrowDown: 6, ArrowLeft: 7, KeyZ: 14, KeyX: 13, KeyA: 15, KeyS: 12,
  KeyQ: 10, KeyW: 11, Digit1: 8, Digit3: 9, Enter: 3, ShiftRight: 0, Backspace: 0,
};
const GP = [14, 13, 15, 12, 10, 11, 8, 9, 0, 3, 1, 2, 4, 6, 7, 5]; // standard gamepad button i -> PS2 bit
const keysDown = new Set();
let onInput = null; // set by start(): sends the pad state to the game at once (not from the animation frame)
addEventListener('keydown', (e) => {
  if (e.code === 'F9') { e.preventDefault(); recDownload(); return; }
  if (e.code in KEYS) { e.preventDefault(); if (!e.repeat) { keysDown.add(e.code); rec('key', e.code); } if (onInput) onInput(); }
});
addEventListener('keyup', (e) => { if (keysDown.delete(e.code)) rec('keyup', e.code); if (onInput) onInput(); });
addEventListener('blur', () => { keysDown.clear(); rec('blur'); if (onInput) onInput(); });
addEventListener('focus', () => rec('focus'));
document.addEventListener('visibilitychange', () => rec('vis', document.visibilityState));
function readPad() {
  let buttons = 0;
  for (const k of keysDown) buttons |= 1 << KEYS[k];
  const axes = [0x80, 0x80, 0x80, 0x80];
  for (const gp of navigator.getGamepads ? navigator.getGamepads() : []) {
    if (!gp) continue;
    gp.buttons.forEach((b, i) => { if (b.pressed && i < GP.length) buttons |= 1 << GP[i]; });
    for (let a = 0; a < 4 && a < gp.axes.length; ++a) {
      const v = Math.abs(gp.axes[a]) < 0.12 ? 0 : gp.axes[a];
      axes[a] = Math.max(0, Math.min(255, Math.round((v + 1) * 127.5)));
    }
    break; // first pad = player 1
  }
  return { buttons, axes };
}

// ---------- options (panel: F2 or the gear) ----------
// Saved in localStorage. frameSkip: 'auto' or the vblanks skipped between two pictures, written into shared memory
// at run time (the game copies fewer pictures back from the GPU); pictureCopy and presenter apply at the next start.
const OPT_KEY = 'pes6-options';
const options = Object.assign({ frameSkip: 'auto', pixelated: false, hud: true, pictureCopy: 'async', presenter: 'webgpu' },
  JSON.parse(localStorage.getItem(OPT_KEY) || '{}'));
if (params.has('frameskip')) options.frameSkip = params.get('frameskip'); // tests: not saved
if (params.get('present') === '2d') options.presenter = '2d';
let onOptions = () => {};
function saveOptions() { localStorage.setItem(OPT_KEY, JSON.stringify(options)); onOptions(); }
function applyLook() {
  $('screen').classList.toggle('pixelated', options.pixelated);
  $('hud').style.display = options.hud ? '' : 'none';
}
function setupOptions() {
  const bind = (id, key, get, set) => { const el = $(id); set(el, options[key]); el.addEventListener('change', () => { options[key] = get(el); saveOptions(); applyLook(); }); };
  const sel = [(el) => el.value, (el, v) => { el.value = String(v); }];
  const chk = [(el) => el.checked, (el, v) => { el.checked = !!v; }];
  bind('o-frameskip', 'frameSkip', ...sel);
  bind('o-pixelated', 'pixelated', ...chk);
  bind('o-hud', 'hud', ...chk);
  bind('o-presentation', 'pictureCopy', ...sel);
  bind('o-presenter', 'presenter', ...sel);
  const toggle = () => $('opts').classList.toggle('hidden');
  $('gear').addEventListener('click', toggle);
  addEventListener('keydown', (e) => { if (e.code === 'F2') { e.preventDefault(); toggle(); } });
  $('o-restart').addEventListener('click', () => location.reload());
  applyLook();
}

// ---------- run ----------
async function start() {
  $('panel').classList.add('hidden');
  // created inside the click (a user gesture), so it may start playing
  let audio = null;
  try { audio = new AudioContext({ sampleRate: 48000, latencyHint: 'interactive' }); } catch (err) { log('no audio: ' + err.message); }
  const canvas = $('screen');
  const t0 = performance.now();
  // options that need a restart go to the game as environment settings; ?env=... from the URL wins
  const env = [`PS2X_PRESENT_SYNC=${options.pictureCopy === 'sync' ? 1 : 0}`];
  if (params.get('env')) env.push(params.get('env'));
  const opts = {
    pes6Env: env.join(','),
    print: (s) => console.log(s),
    printErr: (s) => console.log(s),
    locateFile: (p) => p,
  };
  pes6InstallGsWebGpu(opts, log); // PS2X_GS_BACKEND=hw (?env=PS2X_GS_BACKEND=hw)
  const mod = await createPes6(opts);
  log(`module started in ${((performance.now() - t0) / 1000).toFixed(1)} s`);
  if (audio) {
    try {
      await audio.audioWorklet.addModule('audio_worklet.js');
      const node = new AudioWorkletNode(audio, 'pes6-audio', { numberOfInputs: 0, outputChannelCount: [2] });
      node.port.postMessage({ memory: mod.pes6Memory(), base: mod._pes6_web_audio(), size: mod._pes6_web_audio_ring() });
      node.connect(audio.destination);
      if (audio.state !== 'running') audio.resume().catch(() => {});
      addEventListener('keydown', () => { if (audio.state !== 'running') audio.resume(); });
    } catch (err) { log('audio failed: ' + err.message); }
  }
  const base = mod._pes6_web_shared();
  const L = Array.from({ length: 11 }, (_, i) => mod._pes6_web_layout(i));
  $('gear').classList.remove('hidden');
  // frame skip: fixed, or 'auto' = raised while the game runs below its 50 vblank/s, lowered when it keeps up
  let skip = 0, goodSecs = 0;
  const setSkip = (n) => {
    skip = n;
    Atomics.store(new Int32Array(mod.pes6Memory()), (base + L[10]) >> 2, n);
    $('o-skipnow').textContent = `now: ${n ? `${n} of ${n + 1} pictures skipped` : 'every picture shown'}`;
    rec('skip', n);
  };
  onOptions = () => { if (options.frameSkip !== 'auto') setSkip(Number(options.frameSkip)); else goodSecs = 0; };
  onOptions();
  if (options.frameSkip === 'auto') setSkip(0);
  function autoSkip(speed) {
    if (options.frameSkip !== 'auto' || speed === 0 || document.hidden) return;
    if (speed < 47) { goodSecs = 0; if (skip < 3) setSkip(skip + 1); }
    else if (speed >= 49.5 && ++goodSecs >= 5 && skip > 0) { goodSecs = 0; setSkip(skip - 1); }
  }
  // WebGPU presentation needs the GS device, made when the game starts its GS (gsInit): chosen at the first picture
  let present = null;
  const startedAt = performance.now();
  function choosePresenter() {
    const want2d = options.presenter === '2d';
    if (!want2d && opts.gsDevice) {
      try { const p = gpuPresenter(opts.gsDevice, canvas); log('presenting through WebGPU'); return p; }
      catch (err) { log('WebGPU presentation failed, using the 2D canvas: ' + err.message); }
    } else if (!want2d && performance.now() - startedAt < 10000) return null; // the device may still come
    log('presenting through the 2D canvas');
    return canvasPresenter(canvas);
  }
  const views = () => { const m = mod.pes6Memory(); return { m, u32: new Uint32Array(m), i32: new Int32Array(m), u8: new Uint8Array(m) }; };
  let lastHash = 0, lastSeq = -1, lastPad = '', frames = 0, fpsT = performance.now(), padSeq = 0, lastRaf = performance.now(), rafGapMax = 0;
  function draw(from) {
    const { m, u32, i32 } = views();
    const seq = Atomics.load(i32, (base + L[0]) >> 2);
    if (seq === lastSeq) return;
    if (!present && !(present = choosePresenter())) return;
    lastSeq = seq;
    const slot = u32[(base + L[1]) >> 2];
    const w = u32[(base + L[2]) / 4 + slot], h = u32[(base + L[3]) / 4 + slot], ptr = u32[(base + L[4]) / 4 + slot];
    if (!w || !h) return;
    // content check: a hash of every 61st pixel; 'pic' marks a picture that differs from the last one
    const px = new Uint32Array(m, ptr, w * h);
    let hash = 0;
    for (let i = 0; i < px.length; i += 61) hash = (Math.imul(hash, 31) + px[i]) | 0;
    if (hash !== lastHash) { lastHash = hash; rec('pic'); }
    present(m, ptr, w, h);
    ++frames;
    rec('frame', from === 'raf' ? seq : `${seq} ${from}`);
  }
  function sendPad() {
    const pad = readPad();
    const key = pad.buttons + ':' + pad.axes.join(',');
    if (key === lastPad) return;
    lastPad = key;
    const { u32, i32, u8 } = views();
    u32[(base + L[6]) >> 2] = pad.buttons;
    u8.set(pad.axes, base + L[7]);
    Atomics.store(i32, (base + L[5]) >> 2, ++padSeq);
    rec('pad', pad.buttons);
  }
  onInput = sendPad;
  setInterval(sendPad, 8); // gamepads have no events for buttons and sticks
  function tick() {
    const now = performance.now();
    rafGapMax = Math.max(rafGapMax, now - lastRaf);
    lastRaf = now;
    rec('raf');
    draw('raf');
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);
  // heartbeat: HUD, and drawing when the animation frames stop (the freezes in docs/WEB_PORT.md)
  let lastBeat = performance.now(), lastVb = -1;
  setInterval(() => {
    const now = performance.now();
    if (now - lastBeat > 100) rec('beatgap', Math.round(now - lastBeat));
    lastBeat = now;
    if (now - lastRaf > 100) draw('timer');
    if (now - fpsT >= 1000) {
      const dt = now - fpsT;
      const fps = frames * 1000 / dt;
      frames = 0; fpsT = now;
      const vb = views().u32[(base + L[8]) >> 2];
      const speed = lastVb < 0 ? 0 : (vb - lastVb) * 1000 / dt;
      lastVb = vb;
      // game speed = vblanks per second (PAL: 50); pictures shown per second are at most the screen's rate
      autoSkip(speed);
      $('hud').textContent = `game ${speed.toFixed(1)} vblank/s · shown ${fps.toFixed(1)} fps · skip ${skip} · rAF gap max ${rafGapMax.toFixed(0)} ms · F2 options · F9 saves a log`;
      rec('hud', [Math.round(fps * 10) / 10, Math.round(speed * 10) / 10]);
      rafGapMax = 0;
    }
  }, 50);
}

// ---------- presentation ----------
function canvasPresenter(canvas) {
  const ctx = canvas.getContext('2d', { alpha: false });
  let image = null;
  return (mem, ptr, w, h) => {
    if (canvas.width !== w || canvas.height !== h) { canvas.width = w; canvas.height = h; image = null; }
    if (!image) image = ctx.createImageData(w, h);
    const src = new Uint32Array(mem, ptr, w * h), dst = new Uint32Array(image.data.buffer);
    for (let i = 0; i < src.length; ++i) dst[i] = src[i] | 0xff000000;
    ctx.putImageData(image, 0, 0);
  };
}
// The picture (RGBA8 in shared memory) goes to a texture and is drawn with one triangle; alpha forced to 1.
function gpuPresenter(device, canvas) {
  const ctx = canvas.getContext('webgpu');
  const format = navigator.gpu.getPreferredCanvasFormat();
  ctx.configure({ device, format, alphaMode: 'opaque' });
  const module = device.createShaderModule({ code: `
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var smp: sampler;
struct VO { @builtin(position) pos: vec4f, @location(0) uv: vec2f };
@vertex fn vs(@builtin(vertex_index) i: u32) -> VO {
  let x = f32((i << 1u) & 2u);
  let y = f32(i & 2u);
  var o: VO;
  o.pos = vec4f(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
  o.uv = vec2f(x, y);
  return o;
}
@fragment fn fs(v: VO) -> @location(0) vec4f { return vec4f(textureSample(tex, smp, v.uv).rgb, 1.0); }` });
  const pipeline = device.createRenderPipeline({
    layout: 'auto',
    vertex: { module, entryPoint: 'vs' },
    fragment: { module, entryPoint: 'fs', targets: [{ format }] },
    primitive: { topology: 'triangle-list' },
  });
  const sampler = device.createSampler({ magFilter: 'nearest', minFilter: 'nearest' });
  let tex = null, group = null;
  return (mem, ptr, w, h) => {
    if (!tex || tex.width !== w || tex.height !== h) {
      if (tex) tex.destroy();
      canvas.width = w; canvas.height = h;
      tex = device.createTexture({ size: [w, h], format: 'rgba8unorm', usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST });
      group = device.createBindGroup({ layout: pipeline.getBindGroupLayout(0), entries: [{ binding: 0, resource: tex.createView() }, { binding: 1, resource: sampler }] });
    }
    device.queue.writeTexture({ texture: tex }, new Uint8Array(mem, ptr, w * h * 4), { bytesPerRow: w * 4 }, [w, h]);
    const enc = device.createCommandEncoder();
    const pass = enc.beginRenderPass({ colorAttachments: [{ view: ctx.getCurrentTexture().createView(), loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 0, 1] }] });
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, group);
    pass.draw(3);
    pass.end();
    device.queue.submit([enc.finish()]);
  };
}

async function init() {
  setupOptions();
  if (!crossOriginIsolated) {
    log('This page needs cross-origin isolation (COOP/COEP headers) for SharedArrayBuffer: serve it with web/serve.py.');
    return;
  }
  const ready = await storedReady();
  if (ready) {
    log(`ISO found in browser storage (${(ready.size / 1073741824).toFixed(2)} GB, ${ready.at})`);
    $('start').disabled = false;
    $('forget').disabled = false;
  }
  $('iso').addEventListener('change', async (e) => {
    const f = e.target.files[0];
    if (!f) return;
    $('start').disabled = true;
    try { await importIso(f, f.size); $('start').disabled = false; $('forget').disabled = false; }
    catch (err) { log('ERROR: ' + err.message); }
  });
  $('start').addEventListener('click', () => start().catch((err) => log('ERROR: ' + err.message)));
  $('forget').addEventListener('click', async () => {
    const root = await opfsRoot();
    for (const n of [READY_NAME, ISO_NAME, 'SLES_542.03']) await root.removeEntry(n).catch(() => {});
    await root.removeEntry('disc', { recursive: true }).catch(() => {});
    log('stored ISO removed (memory card kept)');
    $('start').disabled = true; $('forget').disabled = true;
  });
  const url = params.get('iso') || document.documentElement.dataset.iso; // a hosted copy may name its ISO on <html data-iso>
  if (url && !ready) {
    try {
      const r = await fetch(url);
      if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`);
      await importIso(r, Number(r.headers.get('content-length')) || 0);
      $('start').disabled = false; $('forget').disabled = false;
    } catch (err) { log('ERROR: ' + err.message); return; }
  }
  if (params.has('autostart') && !$('start').disabled) start().catch((err) => log('ERROR: ' + err.message));
}

const g = document.createElement('script');
g.src = 'gs_webgpu.js';
document.head.appendChild(g);
const s = document.createElement('script');
s.src = 'pes6_web.js';
s.onload = () => init();
s.onerror = () => log('pes6_web.js not found: build it with web/build.sh harness and copy it next to this page.');
document.head.appendChild(s);
