# Neural upscaler (first round, 24 November)

Goal: a small network that upscales the exact ×1 picture to ×2/×4 in real time on the M3. It is trained on pairs
rendered by the game itself (exact ×1 input, exact ×4 render as truth). Everything is in `work/neural/` (not
committed). The data stays local in `/Volumes/tiny-ssd/Projects/pes6-neural/` (format: its `README.md`); it went to
Vast only for training and was deleted with the instance.

## 1. Data: exact pairs from the game

**One run at scale 4 does not contain the ×1 picture.** With `PS2X_GS_SCALE=N`, plane `(i,j)` samples
`(x+(i+.5)/N, y+(j+.5)/N)`. At scale 4 these are 1/8, 3/8, 5/8, 7/8 and none is the pixel centre. Measured against
the ×1 run, the best plane is 34–36 dB in 2D menus, not identical. Only odd scales have a centre plane (scale 3:
plane 4). So every pair comes from **two runs with the same pad script**: scale 1 (input) and scale 4 (truth). For
the ×2→×4 model a third run at scale 2 is added.

**Lockstep capture** (`work/neural/lockstep.patch`, private runtime copy `work/neural/PS2Recomp`, binary
`work/neural/bin/pes6_neural`). In the normal headless loop the pad script and the frame capture run on a 5 ms
polling host thread, so presses and captures land on whichever vblank the loop happens to see, and two runs
diverge. With `PS2X_LOCKSTEP=1` the EE scheduler stops the game thread in `VBlankStart` at every vblank where a press
starts or ends or a frame is due (`PS2X_HEADLESS_FRAME_EVERY`, plus ranges `PS2X_LOCKSTEP_FRAMES=a-b/step`). It waits
until the host loop has applied the pad state and written the frame. With `PS2X_REALTIME=`, `PS2X_AUDIO=0` and a
private copy of `mc0/`:
- two scale-1 runs are **bit-identical** frame by frame (menus → kick-off, vblank 250–4500);
- the scale-1 and scale-4 runs show the same state: box-filtered ×4 vs ×1 is 30–36 dB in menus and 27–29 dB in
  the match, and a replay frame is the same picture side by side.

**Coverage so far** (the Mac was busy; the bulk of the data will come from the Vulkan/Linux runs on Vast).
- One seed: `pad/g1.txt` (`tools/gen_pad.py`, a random walk through the team/settings screens plus random play).
- Runs `g1_s1` + `g1_s4`, vblanks 40–7440, one capture every 40 vblanks: menus, team selection, kick-off, match,
  and a goal replay behind the net at night (Northern Ireland, other kits). No entrance, one camera.
- `tools/make_crops.py` produced 1440 training crops (120 distinct frames) and 192 validation crops (24 frames from
  held-out vblank ranges 3400–3800 and 6800–7440): 128 px ×1 + 512 px ×4, 1.3 GB.
- The ×2 target is the 2×2 box of the ×4 render, i.e. a 4-sample supersampled ×2.

Speed on the M3, shared with two other game instances: scale 1 ≈ 35–50 vblanks/s; scale 4 ≈ 16 vblanks/s in menus
and **3 vblanks/s in the match**. That is why the Mac gives little data.

## 2. Training (Vast.ai)

| | |
|---|---|
| Instance | 62384324, RTX 5090 32 GB, Denmark, reliability 0.9975, $0.762/h, image `pytorch/pytorch:2.7.1-cuda12.8-cudnn9-runtime` |
| Why a 5090 | the nets are tiny (2k–300k parameters) and the whole dataset sits on the GPU as uint8 (random crops gathered on the GPU, no dataloader). An H100 brings nothing here at 5× the price. |
| Upload | 1.3 GB as zstd streams over ssh: 1.5 minutes |
| Time / cost | ~45 minutes, **$0.37** (credit 5.24 → 4.86). Data deleted on the instance, then `vastai destroy instance`; `show instances` = 0 |

`tools/train.py` trains several models at once on the same batches: crops of 64 (r1) / 96 (r2) px, batch 64,
Charbonnier loss, AdamW 2e-3 with cosine decay, bf16, horizontal flips. Round 1: 8 models × 30k steps in 7.5 minutes.
Round 2 (bigger models, 60k steps planned) was stopped at ~17k steps to save credit; its checkpoints are
not fully annealed.

Network (`tools/net.py`): 3×3 conv + ReLU stack. The last conv gives 3·s² channels; pixel shuffle; added to a
bilinear enlargement. The last layer starts at zero, so an untrained net is plain bilinear. Variants: `t8x3`
(8 channels, 3 convs), `s12x4`, `s16x4`, `m24x5`, `m32x6`, `l48x8`, `xl64x10`.

## 3. Results (24 full validation frames, `tools/evaluate.py`, PSNR / SSIM on luma)

Truth ×2 = box of the ×4 render; truth ×4 = the ×4 render. Weights in `work/neural/vast_runs/{main,main2}/`.

| Method | ×2 PSNR | ×2 SSIM | ×4 PSNR | ×4 SSIM |
|---|---|---|---|---|
| Lanczos (PIL) | 28.01 | 0.833 | 26.78 | 0.777 |
| bicubic | 28.14 | 0.838 | 26.86 | 0.783 |
| bilinear | 28.51 | 0.848 | 27.01 | 0.787 |
| t8x3 (r1) | 28.87 | 0.853 | | |
| s12x4 (r1) | 28.94 | 0.854 | | |
| s16x4 (r1) | 28.84 | 0.855 | 27.41 | 0.796 |
| m24x5 (r1) | 29.25 | 0.858 | 27.66 | 0.797 |
| m32x6 (r1) | 29.65 | 0.859 | 27.93 | 0.800 |
| l48x8 (r2, 17k steps) | 29.72 | 0.860 | | |
| xl64x10 (r2, 17k steps) | **29.81** | 0.859 | **28.24** | **0.803** |

On the validation crops during training (`vast_runs/main*/log.txt`) the order is the same: ×2 bilinear 29.14 →
m32x6 30.38 → xl64x10 30.69 (at 12k steps); ×4 27.62 → 28.69 → 29.04.

- **Bilinear beats bicubic and Lanczos** against these targets. The truth is supersampled and smooth; sharp kernels
  amplify the ×1 aliasing.
- The nets gain **+1.1 dB (×2) / +0.9 dB (×4) over bilinear** with r1 `m32x6`, more with bigger models. Edges are
  cleaner and the jaggies on lines and text are gone.
- **What a single ×1 frame cannot give: the goal net, shirt numbers, thin lines.** The ×1 picture aliases them away
  (a 1-pixel net becomes a random dot pattern). The net averages that pattern into grey, while the truth shows
  thin lines. No single-frame model can recover this; see the plan below.
- Side-by-side PNGs (×1 nearest | Lanczos | model | truth), 128×96 ×1 window around the most detailed area:
  `/Volumes/tiny-ssd/Projects/pes6-neural/eval/r1/cmp_<vblank>_x{2,4}.png` (r1, model = `m32x6`) and `eval/r2/`
  (model = `xl64x10`). Example: `cmp_007000_x2.png` (replay behind the goal net), `cmp_003400_x4.png` (menu text).

## 4. Speed on the M3 (640×448 → 1280×896 / 2560×1792)

The machine was loaded the whole time (load average 15–30: two other game instances and builds), so the numbers
are pessimistic. Core ML: fp16, fixed input 1×3×448×640, `metal/cmlbench` (Swift, preallocated input, median of 100
predictions, including Core ML's own input/output conversion). Metal: hand-written kernels `metal/nsr.metal`
(fp16 weights, float accumulation, one dispatch per layer; output checked against PyTorch: max difference 1 level,
69.6 dB), GPU time per frame.

| Model | MAC / input px | ANE (Core ML) | GPU (Core ML) | GPU (own Metal) |
|---|---|---|---|---|
| ×2 t8x3 | 1.7k | **1.5 ms** | 4.6 ms | 2.5 ms |
| ×2 s12x4 | 2.6k | **2.6 ms** | 4.9 ms | 3.1 ms |
| ×2 s16x4 | 3.6k | **2.9 ms** | 4.3 ms | 5.4 ms |
| ×2 m24x5 | 9.7k | **4.6 ms** | 9.0 ms | 14 ms |
| ×2 m32x6 | 41k | 7.8 ms | 12.6 ms | 52 ms |
| ×2 l48x8 | 130k | 18 ms | 62 ms | - |
| ×2 xl64x10 | 300k | 33 ms | 112 ms | - |
| ×4 s16x4 | 12k | 6.1 ms | 16 ms | 9.7 ms |
| ×4 m24x5 | 18k | 9.5 ms | 21 ms | 26 ms |
| ×4 m32x6 | 47k | 11.5 ms | 36 ms | 68 ms |
| ×4 xl64x10 | 306k | 41 ms | 120 ms | - |

- **The Neural Engine is the right place.** It is 2–4× faster than the GPU for these nets and leaves the GPU to the
  GS renderer, which is the bottleneck in the match. Within the < 5 ms target on a loaded machine: ×2 up to `m24x5`.
  On an idle machine probably `m32x6` ×2 and `s16x4` ×4 as well (to be measured again idle).
- The hand-written Metal kernels only beat Core ML-on-GPU for the smallest nets (no tiling, no simdgroup matrices).
  They are kept as the reference and fall-back, e.g. for Windows/Vulkan the same kernels are easy to port.
- Integration into the runtime: done in session 43, see "In the game (session 43)" below.

## 5. Plan for the second round

### 5.1 More and more varied data (Vulkan agent, Vast)
Same format (`/Volumes/tiny-ssd/Projects/pes6-neural/README.md`): triples of lockstep runs at scales 1, 2, 4 per pad
script. Coverage to add:
- many seeds of `gen_pad.py` (teams, kits);
- entrance (`PES6_SKIP_ENTRANCE` unset) for close-ups of faces;
- stadiums, weather (rain, snow) and day/night from the match settings screen. Needs a scripted walk that sets them
  explicitly, not only random presses;
- cameras: Wide / Normal / Zoom / Dynamic from the pause menu;
- replays, Master League / training screens.

Aim: 50–100 k crops. The x2→x4 model needs the scale-2 runs.

### 5.2 Temporal model (TAAU-style)
A single ×1 frame does not contain the goal net or shirt numbers; several frames do, if their samples differ. Input:
the current ×1 frame plus the 1–3 previous frames, or better the previous **output**, fed back (recurrent; cheaper
and keeps the history).
- **Alignment.** Static scenery (pitch, stands, goal) can be reprojected exactly. The game's camera matrices are
  already read from memory (`pes6_state`, `docs/MEMORY_MAP.md`) and the Z buffer is in GS memory (Z16S at
  0x0C0), so per-pixel motion vectors for the background cost little. Players move on their own; the net learns
  the residual, or per-player motion comes later from the skeleton data.
- Without motion vectors, a first try: early fusion of 2–4 frames, a receptive field large enough for slow camera
  pans, and disocclusion handled by the net.
- Training needs **sequences**: consecutive drawn frames (the match draws every second vblank). Capture them with
  `PS2X_LOCKSTEP_FRAMES=a-b/2` ranges, in both runs.

### 5.3 Sub-pixel jitter of the ×1 sampling (in the GS; to coordinate)
This is what makes temporal accumulation recover real detail: with a different sub-pixel offset each frame,
several ×1 frames together hold the information of a higher resolution. What the renderer needs:
1. **A per-frame sample offset at scale 1.** `gs_shade` already takes the sample position (natively `x+0.5`;
   `(i+0.5)/N` per plane at scale N). Add an offset `(jx, jy)` from a short sequence. 2 phases (0 / ½ px diagonal)
   or 4 (Halton 2,3 or the ±¼ px rotated grid as in DLSS/FSR). It changes per **drawn frame**, not per vblank:
   switch when the game swaps buffers / copies the frame into the display buffer.
2. **Only 3D primitives are jittered.** Sprites keep native-pixel coverage and texel selection as in the scale-N
   design: HUD, text, the frame→display-buffer copy (sixteen 1:1 sprites), the menus. Otherwise the HUD shakes and
   the frame copy resamples. The criterion is the same as for scale N (sprite kind, or `GSF_HITEX`-style flags).
3. **Expose the offset.** The upscaler needs it per frame: a runtime variable next to the presented frame. The
   headless capture writes it into the PNG name or a side file (`frame_<vblank>.png` + `jitter_<vblank>.txt`).
4. **Switch:** `PS2X_GS_JITTER=0|2|4`, default 0 (no change to the exact path). With jitter, the ×1 picture
   seen without the network shimmers by ±½ px. It is only meant together with the temporal upscaler, or a plain TAA
   resolve as a by-product.
5. Truth for training: the ×4 run without jitter (or with the ×4 grid, which already contains all the jitter
   phases as sub-samples). Input: the jittered ×1 run, lockstep, same pad script.
6. Effects on the game: none. Read-backs (the freeze frame) see a picture shifted by a fraction of a pixel, which is
   invisible.

### 5.4 Losses and model
- L1/Charbonnier, plus an **edge loss** (L1 on Sobel gradients, weight ~0.1–0.5) so that thin lines are not averaged
  away, plus a small **perceptual** term (VGG features, as in `ki-neural`). Check on the net/numbers crops that it
  sharpens without inventing patterns. A GAN only if these are not enough: it invents detail.
- Compare: plain conv stack vs a version with one pixel-unshuffle at the input (works at ½ resolution: 4× fewer
  MACs for the same receptive field, which suits ×4).
- ×2→×4 from the real ×2 render (data from 5.1), for strong machines.
- Runtime: Core ML on the ANE behind `PS2X_NEURAL=1|2|4`, in the presentation path, default off.

## In the game (session 43)

`PS2X_PRESENT_FILTER=neural` (×2 model) / `neural4` (×4 model), also in the F1 cycle; **F4** switches between
`neural` and the filter used before it. Settings panel: filter "Rete neurale", "Modello rete" =
`PES6_NEURAL_SIZE=small` (`x2_s16x4`) | medium (default, `x2_m32x6`) | large (`x2_xl64x10`); `recomp/play.sh` and the
app's launcher turn it into `PS2X_NEURAL_MODEL=work/neural/coreml_r3b/<model>_512x512.mlmodelc` (app: copied into
`Contents/Resources/neural/` by `build_app.py` when present); `neural4` = `x4_m32x6_512x512`. The weights are not in
the repository; without them the filter is bilinear with a `[neural]` log line.

- **Code**: `ps2xRuntime/src/lib/ps2_neural.{h,mm}` (in `ps2recomp-local.patch`), used by `ps2_present_post.inl`.
  Core ML is loaded at run time (`dlopen` + `NSClassFromString`), no link change. Input/output names, shape, fp16/fp32
  and the scale are read from the model, so retrained models load by changing only the file. A smaller picture is
  padded (edges repeated), a larger one goes in overlapping tiles.
- **Asynchronous**: one worker thread (QoS user-interactive); a picture submitted while it is busy replaces the queued
  one; the window never waits and shows the newest finished result. The window re-uploads the same game picture every
  vblank, so a sparse hash skips pictures identical to the last one submitted.
- **512×512 exports**: in the match the picture is 512×512 (menus 512×448); the 448×640 exports needed two tiles per
  picture, the `_512x512` ones need one.
- **Compute units**: `PS2X_NEURAL_UNITS=ane` (default) | all | gpu | cpu. With `all` Core ML also put work on the GPU and
  competed with the GS renderer: the match fell to 5.5 game frames per second (41 with `nearest`).
- **Cost per picture** (`[present] neural ...` line with `PS2X_PRESENT_STATS=1`; menus, play.sh, r3 models):
  small 2.0 ms, medium 4.5 ms, large 12.3 ms predict + 0.35 ms conversion (NEON) + 0.7 ms GL upload, latency =
  predict + conversion (one picture late at most).
- **Speed of the game** (MacBook Air M3, window, ×1, `mc_cross_all.txt` to minute 6 of the match, game frames per
  second from `PS2X_GS_OPSTATS=fps`, `work/neural_ig/runs/wb_*.log`, before the skip of identical pictures):
  nearest 41.1, metalfx 40.6, neural (r1 `m32x6`, ane) 9–22, (units all) 5.5. A separate process that only runs the
  network on the ANE at 50 pictures/s also took the game from 41 to ~28: on this fanless Mac the Neural Engine work
  itself costs the game speed (shared power/memory budget), not only the integration. The machine load (Spotlight,
  other jobs) varied between runs (load 5–38), so the single numbers are noisy. To measure again with the skip and
  the small model.

## Files

| Path | What |
|---|---|
| `work/neural/lockstep.patch`, `PS2Recomp/`, `rt-build/`, `link.sh`, `bin/` | lockstep runtime and binary |
| `work/neural/run.sh`, `collect.sh`, `pad/`, `tools/gen_pad.py` | data runs |
| `work/neural/tools/make_crops.py`, `train.py`, `net.py`, `evaluate.py`, `export.py`, `to_coreml.py` | dataset, training, evaluation, export |
| `work/neural/vast.sh` | Vast instance: create, push (zstd over ssh), train, pull, guard (timed destroy), destroy |
| `work/neural/vast_runs/` | weights (`*.best.pt`) and training logs |
| `work/neural/wts/*.bin`, `metal/nsr.metal`, `metal/nsr.swift` (`metal/nsr`) | Metal kernels and their weights format |
| `work/neural/coreml/*.mlpackage`, `metal/cmlbench.swift` | Core ML models and benchmark |
| `work/neural/coreml_r3b/*_512x512.mlmodelc` | models used by the game (play.sh, app) |
| `work/neural_ig/` | session 43 test build (`pes6_nn`, `play_nn.sh`, `winbench.sh`, `wbsum.py`, `test/nntest`), runs and shots |
| `/Volumes/tiny-ssd/Projects/pes6-neural/` | runs, crop shards, evaluations (game data: local only) |

## 6. Second training round (r3, 24 November evening)

**Data.** 3359 ×1/×4 pairs from the Vulkan/Linux runs of the other agent: 36 seeds (101–136; the odd seeds include
the entrance), vblanks 2800–7600, filtered at > 22 dB. ×1 and ×4 of a pair always come from the same machine: Mac
×1 and Linux ×4 are never mixed.
- Train: seeds 101–135, 2266 distinct frames × 5 crops = 11 330 crops, plus the 1440 Mac crops of r1.
- Validation: seed 136 (404 crops) plus the Mac validation (192 crops).
- Shards in `/Volumes/tiny-ssd/Projects/pes6-neural/data3/`. They compress ~5.7× with zstd, so the upload of
  8.4 GB took about 15 minutes.

**Training.**
- Machine: Vast 62396680, RTX 5090, Norway, reliability 0.9994, $0.85/h. Credit 13.88 → 12.63, i.e. **~$1.25**
  including two false starts. Data deleted on the instance, then destroyed (`show instances` = 0).
- Recipe for s16x4 / m24x5 / m32x6: Charbonnier + **edge loss** (L1 on the horizontal/vertical differences of the
  error, weight 0.3), 80k steps, crop 64, 2000-step warm-up, gradient clipping at 0.5. Lr 2e-3, and 1e-3 for m32x6.
  24 minutes for 6 models.
- Problem found: with lr 2e-3 and the edge loss, the deep variants **died** (all ReLUs off). Their output stays
  exactly bilinear and never recovers, because the last layer starts at zero. Clipping, the longer warm-up and a
  per-model lr (`--models x2:m32x6@1e-3`) fixed it. A run that stays at the bilinear PSNR is dead; check the log at
  step 2000–4000.
- `xl64x10` was trained separately: Charbonnier only (no edge loss), lr 2e-3, 60k steps, 14 minutes. Its numbers are
  therefore not strictly comparable with the others (the edge loss costs a little PSNR by design).

**Results: full frames, PSNR (luma).** Mac = the 24 r1/r2 validation frames (`eval/r3_mac`); VK136 = 18 frames of
the Vulkan validation seed (`eval/r3_vk136`). MetalFX = the spatial upscaler of `work/aa/mfx/mfx_up`.

| Method | ×2 Mac | ×2 VK136 | ×4 Mac | ×4 VK136 |
|---|---|---|---|---|
| MetalFX spatial | 26.88 | 27.98 | 26.37 | 27.58 |
| Lanczos | 28.01 | 29.41 | 26.78 | 28.02 |
| bilinear | 28.51 | 29.80 | 27.01 | 28.17 |
| s16x4 r1 | 28.84 | 30.60 | 27.41 | 28.95 |
| s16x4 **r3** | 29.52 | 31.31 | 27.81 | 29.36 |
| m32x6 r1 | 29.65 | 31.37 | 27.93 | 29.44 |
| m24x5 **r3** | 30.23 | 31.93 | 28.25 | 29.72 |
| m32x6 **r3** | 30.60 | 32.16 | 28.69 | 30.00 |
| xl64x10 **r3** | **31.14** | **32.80** | **29.81** | **30.94** |

- The bigger and more varied dataset gives **+0.7–1.0 dB** at the same size. r3 `s16x4` now matches r1 `m32x6`.
  r3 `m32x6` is +2.1 dB over bilinear (×2, Mac) and +1.7 dB (×4).
- MetalFX spatial is the worst of all against these targets: it sharpens the aliasing.
- The goal net is still not reconstructed (`eval/r3_mac/cmp_007000_x2.png`). As expected, a single ×1 frame does
  not contain it; this needs the temporal + jitter plan.

**Speed on the M3, Neural Engine only** (`cpuAndNeuralEngine`; with `all`, Core ML puts the net on the GPU and the
game drops to 5 images/s). Input 512×512 (the in-game picture, one tile), MacBook Air at rest, short runs (no
fan: long runs throttle), `metal/cmlbench`, median of 60:

| Model | ×2 (512² → 1024²) | ×4 (512² → 2048²) |
|---|---|---|
| s16x4 | 1.2 ms | 3.4 ms |
| m24x5 | 2.0 ms | 4.1 ms |
| m32x6 | **3.1 ms** | **4.9 ms** |
| xl64x10 | 10.3 ms | 12.2 ms |

These are lower than the r1 table (section 4), which was measured with two game instances running. **m32x6 fits the
5 ms target at ×2 and at ×4.**

Files:
- Core ML exports: `work/neural/coreml_r3b/<scale>_<variant>_{512x512,448x640}.mlpackage/.mlmodelc` (XL at 512×512
  only).
- `work/neural/coreml_r3/` contains a first, wrong export (all at 448×640, names with spaces): to be deleted.
- Weights: `work/neural/vast_runs/r3/`, `work/neural/vast_runs/r3xl/`.
- Validation frames copied to the internal disk: `work/neural/evaldata/`.
- Python env on the internal disk (torch 2.7, coremltools 9): `work/neural/.venv`. The `ki-neural` one lives on the
  SSD.

## 7. Temporal model: the plan (postponed)

**What was found.** The ×1/×4 runs stay in sync only when the lockstep stops are frequent. With a capture every 40
vblanks the pairs agree (Mac and Vulkan). A sequence pair captured with stops only from vblank 6400 on
(`g1seq_s1/s4`, every 2nd vblank 6400–7440) is **out of sync**: 10–18 dB box-down PSNR, a different replay on
screen. The game thread is stopped exactly, but the **IOP side (CD reads, RPC completion, the IOP threads) runs in
host time**. A slower renderer (scale 4) lets the IOP finish more work per guest vblank, and the game takes other
branches (loading times, replay timing). The frequent stops of the earlier runs mostly hide this; they do not cure
it.

Plan:
1. **Complete lockstep: IOP and CD in emulated time.**
   - Complete every IOP-side operation the EE waits for (CD sector reads, `sceCdSync`, SIF RPC replies, IOP
     timers/alarms) at a guest cycle count fixed by a model (e.g. N cycles per sector, constant RPC latency) instead
     of when the host thread happens to finish.
   - In practice: queue the completions with a guest-time deadline in the EE scheduler (it already has
     `m_deadlines`), and block the EE at that deadline until the host work is done.
   - Also the audio/SPU2 thread if it signals the game (`PS2X_AUDIO=0` today).
   - Test: two runs with **no** stops at scales 1 and 4 must be bit-identical / box-down ≥ 27 dB at every vblank.
   - Useful beyond the upscaler: netplay and replays need the same determinism.
2. **Sequences on Vast with Vulkan** (not on the MacBook Air: no fan, and the SSD is detachable).
   - Captures of 8–16 consecutive drawn frames (`PS2X_LOCKSTEP_FRAMES=a-b/2`, the match draws every 2nd vblank) at
     several points per seed, scales 1 and 4.
   - `tools/make_seq_crops.py` (already written) turns them into stacked crops: (N,128,128,3K) with the current frame
     first.
   - `train.py --frames K` trains the multi-frame net (`net.py` has `frames=`), with the same arch at `--frames 1`
     as the control.
3. **First temporal model.**
   - Early fusion of 2–3 frames, no alignment: does it recover the net when the camera moves?
   - Then a recurrent version (previous output pixel-unshuffled as input).
   - Then **sub-pixel jitter** in the GS (section 5.3), which gives the frames different samples even with a static
     camera.
   - Then motion vectors from the camera matrices + Z for the background.
4. **Vast safety.** An instance destroys itself:
   - `sleep <expected+30 min> && vastai destroy instance $ID -y` started inside the instance;
   - the API key only in an environment variable of that command, never in a file or log;
   - besides the local guard and the explicit destroy at the end.
