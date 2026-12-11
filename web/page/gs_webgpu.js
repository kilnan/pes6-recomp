// PES6 Recomp web page: the GPU half of the WebGPU GS device (web/harness/gs_webgpu_device.cpp, docs/WEB_PORT.md).
// Runs on the browser's main thread; the GS thread posts gsInit / gsSubmit / gsWait here (in order).
'use strict';

function pes6InstallGsWebGpu(M, log) {
  let device = null, pipeline = null, segLayout = null;
  let vramBuf = null, readBuf = null, swzBuf = null, vramPtr = 0, vramSize = 0;
  const pool = {}; // name -> GPUBuffer (grows)
  let stats = { submits: 0, waits: 0, quads: 0, tiles: 0, dispatches: 0, upMB: 0, subMs: 0, waitMs: 0, gpuMs: 0, snaps: 0, t: performance.now() };

  const mem = () => M.pes6Memory();
  const gsNull = new URLSearchParams(location.search).has('gsnull');
  const u32 = () => new Uint32Array(mem());

  function buffer(name, bytes, usage) {
    bytes = Math.max(16, (bytes + 3) & ~3);
    let b = pool[name];
    if (!b || b.size < bytes) {
      if (b) b.destroy();
      let cap = 16;
      while (cap < bytes) cap *= 2;
      b = pool[name] = device.createBuffer({ size: cap, usage: usage | GPUBufferUsage.COPY_DST });
    }
    return b;
  }
  function upload(buf, ptr, bytes, at = 0) {
    if (bytes <= 0) return;
    device.queue.writeBuffer(buf, at, new Uint8Array(mem(), ptr, (bytes + 3) & ~3));
  }

  function prelude(defines) {
    let s = '';
    for (const m of defines.matchAll(/#define (\w+) (\d+)u/g)) s += `const ${m[1]}: u32 = ${m[2]}u;\n`;
    s += 'fn GS_SWZ_OFF(psm: u32) -> u32 {\n';
    for (const m of defines.matchAll(/if \(psm == (\d+)u\) return (\d+)u;/g)) s += `    if (psm == ${m[1]}u) { return ${m[2]}u; }\n`;
    s += '    return 0u;\n}\n';
    return s + `
@group(0) @binding(0) var<storage, read_write> vram: array<atomic<u32>>;
@group(0) @binding(1) var<storage, read> swz: array<u32>;
@group(0) @binding(2) var<storage, read> stw: array<u32>;
@group(0) @binding(3) var<storage, read> clutw: array<u32>;
@group(0) @binding(4) var<storage, read> stgw: array<u32>;
@group(0) @binding(5) var<storage, read> recf: array<f32>;
@group(0) @binding(6) var<storage, read> items: array<u32>;
@group(0) @binding(7) var<storage, read> tl: array<u32>; // tiles (3 words each), then the lists at seg.listBase
struct Seg { tileBase: u32, tileCount: u32, listBase: u32, pad: u32 }
@group(1) @binding(0) var<uniform> seg: Seg;

fn VRAM_LD32(i: u32) -> u32 { return atomicLoad(&vram[i]); }
fn TEX_LD32(i: u32) -> u32 { return atomicLoad(&vram[i]); }
fn VRAM_ST32(i: u32, v: u32) { atomicStore(&vram[i], v); }
fn VRAM_ST16(a: u32, v: u32) {
    let sh = (a & 2u) * 8u;
    atomicAnd(&vram[a >> 2u], ~(0xFFFFu << sh));
    atomicOr(&vram[a >> 2u], (v & 0xFFFFu) << sh);
}
fn VRAM_ST8(a: u32, v: u32) {
    let sh = (a & 3u) * 8u;
    atomicAnd(&vram[a >> 2u], ~(0xFFu << sh));
    atomicOr(&vram[a >> 2u], (v & 0xFFu) << sh);
}
fn VRAM_NIB(i: u32, sh: u32, v: u32) {
    atomicAnd(&vram[i], ~(15u << sh));
    atomicOr(&vram[i], (v & 15u) << sh);
}
fn SWZ_LD(i: u32) -> u32 { return swz[i]; }
fn ST_LD(i: u32) -> u32 { return stw[i]; }
fn CLUT_LD(i: u32) -> u32 { return clutw[i]; }
fn STG_LD8(i: u32) -> u32 { return (stgw[i >> 2u] >> ((i & 3u) * 8u)) & 0xFFu; }
fn REC_LD(i: u32) -> f32 { return recf[i]; }
`;
  }
  const kernel = `
@compute @workgroup_size(8, 8, 1)
fn gs_main(@builtin(workgroup_id) wg: vec3<u32>, @builtin(local_invocation_id) l: vec3<u32>,
           @builtin(num_workgroups) nw: vec3<u32>) {
    let wid = wg.x + wg.y * nw.x;
    if (wid >= seg.tileCount) { return; }
    let t = (seg.tileBase + wid) * 3u;
    let tc = tl[t];
    let start = seg.listBase + tl[t + 1u];
    let count = tl[t + 2u];
    let x = i32((tc & 0xFFFFu) * 8u + l.x);
    let y = i32((tc >> 16u) * 8u + l.y);
    for (var k = 0u; k < count; k++) {
        let it = tl[start + k] * 8u;
        let a = items[it];
        let b = items[it + 1u];
        if (x < i32(a & 0xFFFFu) || x >= i32(b & 0xFFFFu) || y < i32(a >> 16u) || y >= i32(b >> 16u)) { continue; }
        gs_fragment(items[it + 2u], items[it + 3u], x, y, items[it + 4u], items[it + 5u], items[it + 6u]);
    }
}
`;

  M.gsInit = async (ptr) => {
    const w = u32(), h = ptr >> 2;
    const done = (state) => { const i = new Int32Array(mem()); Atomics.store(i, h, state); Atomics.notify(i, h); };
    try {
      vramPtr = w[h + 1]; vramSize = w[h + 2];
      const swz = w[h + 3], swzWords = w[h + 4], defPtr = w[h + 5];
      const bytes = new Uint8Array(mem());
      let end = defPtr; while (bytes[end]) ++end;
      const defines = new TextDecoder().decode(bytes.slice(defPtr, end));
      const adapter = navigator.gpu && await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
      if (!adapter) throw new Error('no WebGPU adapter');
      device = await adapter.requestDevice({
        requiredLimits: { maxStorageBufferBindingSize: Math.min(adapter.limits.maxStorageBufferBindingSize, 1 << 30),
                          maxBufferSize: Math.min(adapter.limits.maxBufferSize, 1 << 30) },
      });
      M.gsDevice = device; // the page presents through the same device (pes6.js)
      device.lost.then((i) => { if (self.pes6Rec) self.pes6Rec('gpulost', i.message); log('[gs:webgpu] device lost: ' + i.message); });
      let errCount = 0;
      device.onuncapturederror = (e) => {
        if (self.pes6Rec) self.pes6Rec('gpuerr', e.error.message.slice(0, 300));
        if (++errCount <= 20) log('[gs:webgpu] error: ' + e.error.message);
      };
      const topLeft = /#define GS_FILL_TOPLEFT/.test(defines);
      const common = await (await fetch(topLeft ? 'gs_common_topleft.wgsl' : 'gs_common.wgsl')).text();
      const code = prelude(defines) + common + kernel;
      const module = device.createShaderModule({ code });
      const info = await module.getCompilationInfo();
      const errs = info.messages.filter((m) => m.type === 'error');
      for (const m of info.messages.slice(0, 20)) log(`[gs:webgpu] wgsl ${m.type} line ${m.lineNum}: ${m.message}`);
      if (errs.length) throw new Error(`${errs.length} WGSL error(s)`);
      const S = GPUBufferUsage.STORAGE;
      const storage = (ro) => ({ visibility: GPUShaderStage.COMPUTE, buffer: { type: ro ? 'read-only-storage' : 'storage' } });
      const mainLayout = device.createBindGroupLayout({ entries: [0, 1, 2, 3, 4, 5, 6, 7].map((b) => ({ binding: b, ...storage(b !== 0) })) });
      segLayout = device.createBindGroupLayout({ entries: [{ binding: 0, visibility: GPUShaderStage.COMPUTE, buffer: { type: 'uniform', hasDynamicOffset: true } }] });
      pipeline = await device.createComputePipelineAsync({
        layout: device.createPipelineLayout({ bindGroupLayouts: [mainLayout, segLayout] }),
        compute: { module, entryPoint: 'gs_main' },
      });
      vramBuf = device.createBuffer({ size: vramSize, usage: S | GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC });
      readBuf = device.createBuffer({ size: vramSize, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
      swzBuf = device.createBuffer({ size: Math.max(16, swzWords * 4), usage: S | GPUBufferUsage.COPY_DST });
      upload(swzBuf, swz, swzWords * 4);
      upload(vramBuf, vramPtr, vramSize);
      const ai = adapter.info || {};
      log(`[gs:webgpu] ready: ${ai.vendor || '?'} ${ai.architecture || ''} ${ai.description || ''}, ${code.split('\n').length} lines of WGSL`);
      done(1);
    } catch (err) {
      log('[gs:webgpu] init failed: ' + err.message);
      done(2);
    }
  };

  M.gsSubmit = (ptr) => {
    const t0 = performance.now();
    const w = u32(), h = ptr >> 2;
    const S = GPUBufferUsage.STORAGE;
    const [items, itemCount, states, stateWords, rec, recFloats, clut, clutWords, stg, stgBytes,
      tiles, tileCount, lists, listWords, segs, segCount, uploadVram] = w.subarray(h, h + 17);
    if (uploadVram) { upload(vramBuf, vramPtr, vramSize); stats.upMB += vramSize / 1048576; }
    const bItems = buffer('items', itemCount * 32, S); upload(bItems, items, itemCount * 32);
    const bSt = buffer('st', stateWords * 4, S); upload(bSt, states, stateWords * 4);
    const bRec = buffer('rec', recFloats * 4, S); upload(bRec, rec, recFloats * 4);
    const bClut = buffer('clut', clutWords * 4, S); upload(bClut, clut, clutWords * 4);
    const bStg = buffer('stg', stgBytes, S); upload(bStg, stg, stgBytes);
    const bTl = buffer('tl', (tileCount * 3 + listWords) * 4, S);
    upload(bTl, tiles, tileCount * 12);
    upload(bTl, lists, listWords * 4, tileCount * 12);
    const bSeg = buffer('seg', segCount * 256, GPUBufferUsage.UNIFORM);
    const segData = new Uint32Array(segCount * 64);
    for (let s = 0; s < segCount; ++s) {
      segData[s * 64] = w[(segs >> 2) + s * 2];
      segData[s * 64 + 1] = w[(segs >> 2) + s * 2 + 1];
      segData[s * 64 + 2] = tileCount * 3;
    }
    device.queue.writeBuffer(bSeg, 0, segData);
    M._free(ptr);
    const main = device.createBindGroup({ layout: pipeline.getBindGroupLayout(0), entries: [
      { binding: 0, resource: { buffer: vramBuf } }, { binding: 1, resource: { buffer: swzBuf } },
      { binding: 2, resource: { buffer: bSt } }, { binding: 3, resource: { buffer: bClut } },
      { binding: 4, resource: { buffer: bStg } }, { binding: 5, resource: { buffer: bRec } },
      { binding: 6, resource: { buffer: bItems } }, { binding: 7, resource: { buffer: bTl } }] });
    const segGroup = device.createBindGroup({ layout: segLayout, entries: [{ binding: 0, resource: { buffer: bSeg, size: 16 } }] });
    if (gsNull) { ++stats.submits; return; } // ?gsnull: measurement only, nothing drawn
    const enc = device.createCommandEncoder();
    const pass = enc.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, main);
    for (let s = 0; s < segCount; ++s) {
      const n = segData[s * 64 + 1];
      if (!n) continue;
      pass.setBindGroup(1, segGroup, [s * 256]);
      const x = Math.min(n, 65535);
      pass.dispatchWorkgroups(x, Math.ceil(n / x));
      ++stats.dispatches;
    }
    pass.end();
    device.queue.submit([enc.finish()]);
    ++stats.submits; stats.quads += itemCount; stats.tiles += tileCount;
    if (self.pes6Rec) self.pes6Rec('sub', itemCount);
    stats.subMs += performance.now() - t0;
    report();
  };

  function report() {
    const now = performance.now();
    if (now - stats.t > 5000) {
      const s = (now - stats.t) / 1000;
      log(`[gs:webgpu] ${s.toFixed(1)}s: ${(stats.submits / s).toFixed(1)} submits/s, ${(stats.waits / s).toFixed(1)} waits/s, ` +
          `${(stats.quads / s / 1000).toFixed(1)}k quads/s, ${(stats.tiles / s / 1000).toFixed(1)}k tiles/s, ${(stats.dispatches / s).toFixed(0)} dispatches/s, ` +
          `vram up ${(stats.upMB / s).toFixed(0)} MB/s; per second: submit JS ${(stats.subMs / s).toFixed(0)} ms, ` +
          `wait ${(stats.waitMs / s).toFixed(0)} ms (GPU drain ${(stats.gpuMs / s).toFixed(0)} ms)`);
      stats = { submits: 0, waits: 0, quads: 0, tiles: 0, dispatches: 0, upMB: 0, subMs: 0, waitMs: 0, gpuMs: 0, snaps: 0, t: now };
    }
  }

  // presentation snapshot (QueueSnapshot): SnapBlock = state, data, slot, seq
  const snapBufs = [];
  let snapSeq = 0;
  M.gsSnapshot = async (ptr) => {
    const w = u32(), h = ptr >> 2;
    const data = w[h + 1], slot = w[h + 2];
    if (!snapBufs[slot]) snapBufs[slot] = device.createBuffer({ size: vramSize, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
    const buf = snapBufs[slot];
    const enc = device.createCommandEncoder();
    enc.copyBufferToBuffer(vramBuf, 0, buf, 0, vramSize);
    device.queue.submit([enc.finish()]);
    const tm = performance.now();
    await buf.mapAsync(GPUMapMode.READ);
    if (self.pes6Rec) self.pes6Rec('snap', performance.now() - tm);
    new Uint8Array(mem(), data, vramSize).set(new Uint8Array(buf.getMappedRange()));
    buf.unmap();
    const i = new Int32Array(mem());
    Atomics.store(i, h + 3, ++snapSeq);
    Atomics.store(i, h, 2);
    ++stats.snaps;
  };

  M.gsWait = async (ptr) => {
    const t0 = performance.now();
    await device.queue.onSubmittedWorkDone();
    const t1 = performance.now();
    stats.gpuMs += t1 - t0;
    const enc = device.createCommandEncoder();
    enc.copyBufferToBuffer(vramBuf, 0, readBuf, 0, vramSize);
    device.queue.submit([enc.finish()]);
    await readBuf.mapAsync(GPUMapMode.READ);
    new Uint8Array(mem(), vramPtr, vramSize).set(new Uint8Array(readBuf.getMappedRange()));
    readBuf.unmap();
    ++stats.waits;
    stats.waitMs += performance.now() - t0;
    if (self.pes6Rec) self.pes6Rec('wait', Math.round(performance.now() - t0));
    const i = new Int32Array(mem());
    Atomics.store(i, ptr >> 2, 1);
    Atomics.notify(i, ptr >> 2);
    report();
  };
}
