// PES6 Recomp web page: plays the 48 kHz stereo int16 ring that web_main.cpp's audio pump fills in the wasm memory.
// Layout at `base`: writePos (u32), readPos (u32), ring (int16 x 2 x size).
class Pes6Audio extends AudioWorkletProcessor {
  constructor() {
    super();
    this.i32 = null;
    this.port.onmessage = (e) => {
      const { memory, base, size } = e.data;
      this.i32 = new Int32Array(memory);
      this.ring = new Int16Array(memory, base + 8, size * 2);
      this.w = base >> 2;
      this.r = (base >> 2) + 1;
      this.mask = size - 1;
    };
  }
  process(_inputs, outputs) {
    const out = outputs[0];
    const L = out[0], R = out[1] || out[0];
    if (!this.i32) return true;
    const w = Atomics.load(this.i32, this.w);
    let r = Atomics.load(this.i32, this.r);
    for (let i = 0; i < L.length; ++i) {
      if (((w - r) | 0) > 0) {
        const at = (r & this.mask) * 2;
        L[i] = this.ring[at] / 32768;
        R[i] = this.ring[at + 1] / 32768;
        r = (r + 1) | 0;
      } else {
        L[i] = 0; R[i] = 0;
      }
    }
    Atomics.store(this.i32, this.r, r);
    return true;
  }
}
registerProcessor('pes6-audio', Pes6Audio);
