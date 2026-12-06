# To do

Ordered roughly by priority. Details of finished work are in `PHASE2_STATUS.md`.

## In progress
- Spikes on players' faces and arms (session 38).

## Picture and frame rate (after session 39)
- Measure `PS2X_GS_SCALE` 1/2 and `PES6_FRAME_INTERVAL_MAX=1` again on an idle machine (`work/upscale/seq.sh`,
  `work/upscale/det.sh`): the session-39 numbers were taken with load average 20-120.
- Done (session 42, `docs/GS_METAL.md`): ×N picture in one pass for all planes (byte-identical, window latch at ×2
  ~16 → ~3.5 ms per vblank on an idle machine); window filter `PS2X_PRESENT_FILTER` (bilinear default at ×N, widened
  when shrinking = resolve) and `PS2X_AA=fxaa`, live on F1/F2 with an overlay; `PS2X_GS_TEX_FILTER=force-bilinear`
  (F3); top-left fill rule in both renderers, opt-in (`PS2X_GS_FILL_RULE=top-left`). Defaults at ×1 unchanged.
  Comparisons in `work/upscale/aa/`. For playing now: ×1 with `PS2X_PRESENT_FILTER=sharp PS2X_AA=fxaa` or
  `PS2X_PRESENT_FILTER=metalfx` (MetalFX spatial, ~0.8 ms GPU; full speed).
- ×2 in the match is not playable at full speed on the M3 (session 42, windowed, idle machine: 14–21 images/s, GS
  27–43 ms of GPU per frame; ×1: 25). Decision (24/11): no more work on the exact ×2; a second, fast renderer is
  studied in `docs/GS_FAST_RENDERER.md` (exact renderer as the oracle).
- Fill rule: decide whether top-left becomes the default (compare with PCSX2 on a GS dump of the pitch and a fade).
- Window picture, follow-ups: Retina windows draw at point resolution (raylib without `FLAG_WINDOW_HIGHDPI`), so on
  a MacBook screen the ×2 picture is shrunk to points and then enlarged by the compositor: try HIGHDPI (the filter
  shader then needs the framebuffer size, `GetRenderWidth`). SMAA 1x if FXAA is not enough at ×1 (needs the
  area/search textures). Probably most of the ~3.5 ms left (not measured separately) at ×N is the native CPU presentation of plane 0, whose
  picture the window does not show (only its size is used): skip or shrink it when the ×N picture is shown.
- (Superseded by the fast-renderer study) cheaper GPU work per fragment for ×2/×3 in the exact renderer (CLUT entries
  resolved once per CLUT version instead of per texel; triangle-shaped raster instead of bounding quads).
- `PES6_SKIP_ENTRANCE=1` leaves the match frame interval at 1 (slow motion when the host cannot draw 50/s): restore 2.
- 50 images/s in the match (`PES6_FRAME_INTERVAL_MAX=1`) needs ~2x today's match throughput (VU1 and GPU).

## GS record/replay (sessions 44-45, `docs/GS_RECORD_REPLAY.md`)
- [F, session 45] 3D traces replay exactly (cause: VU1 round-toward-zero leaking into the GS set-up; fixed in the
  frontend). Open: the CPU backend replays `match_wide` 324/328 (Metal 328/328).
- Record an in-game replay (pause menu "Replay": the scripted Up presses moved the cursor one or two lines), team
  select, Master League, training; a ×2 replay as reference; per-draw bisection in `gs_replay`.

## Fast renderer prototype (session 45, `docs/GS_FAST_RENDERER.md` "Prototype")
- `PES6_GS_RENDERER=fast`: bit-exact on all traces and live, GPU ~2.1-3.4x lower than the exact renderer at ×1.
- [F, session 46] `PS2X_GS_SCALE=2/3` (identical to the exact ×2/×3 on all traces), asynchronous presentation, frame→display
  copy read from the target, decodes hoisted out of render passes; played in the window to the match at ×1 and ×2.
- Next: the CPU side of ×N presentation (interleaving N² planes on the window thread: ~10 ms at ×2) → present the display
  target directly on the GPU; uploads on the GPU timeline (each upload after queued GPU work waits for it); texture pool
  recycling (a full pool = a GPU wait); then the real fixed-function steps with tolerances (study §6).
- Window measurements so far were made with other agents' jobs on the GPU (see `PHASE2_STATUS.md`, session 46): repeat
  on an idle machine before deciding on ×2 for play.

## Frame skip (session 45, `PS2X_FRAMESKIP`)
- Measured headless only (×3: the match goes from ~31% to ~45-55% of real speed). Try it in the window with a pad at
  ×2/×3; maybe a pace taken from the game (PES6's frame interval byte) instead of the measured shortest frame.

## Graphics roadmap (agreed 24 November)
Exact ×2 costs ~27–43 ms GPU per match frame on the M3 (per-pixel GS emulation, no fixed-function blending/depth/
texturing), so the match falls to ~15–20 images/s. Instead of optimising the exact path:
1. **Neural upscaler** on top of the exact ×1 picture (quick win, also the answer for slow machines). Below.
2. **Fast renderer, PCSX2-style, optional** (`PES6_GS_RENDERER=fast`; prototype since session 45, see above): textures decoded and cached as native
   textures, hardware blending/depth/alpha test where possible, exact path as fallback; any internal resolution.
   PCSX2's GS hardware renderer is GPL-3.0 like this repository (reuse with attribution). The exact renderer is the
   oracle: automatic per-frame fast-vs-exact comparison finds glitches. Opens HD texture packs (replace cached
   textures, e.g. with neural-upscaled ones). Feasibility study: `docs/GS_FAST_RENDERER.md`.
3. **Our own renderer on modern APIs** (see "native rendering" below): grows with the memory map and the gradual
   decompilation.
Exact ×1 + filter (`PS2X_PRESENT_FILTER`) + FXAA (`PS2X_AA`) is the recommended way to play today.

## Frame rate ideas (parked 24 November)
- Real 50/60 images/s: `PES6_FRAME_INTERVAL_MAX=1` at ×1, measure on an idle M3.
- Neural frame interpolation (25→50 / 30→60): training pairs for free from interval-1 runs (frames t, t+2 → t+1);
  costs ~1 game frame (~40 ms) of input lag; option for solo play. Better order: reach 50/60 real images first,
  then interpolate 60→120 (~17 ms lag, smaller motion, fewer artefacts) for 120/144 Hz displays. 25/30→50/60 stays
  available as the player's choice (settings panel: interpolation off / ×2, with a note on the added lag).
- Zero-lag "predictive" variant without guessing: the match logic steps at 50 Hz but draws at 25, so the in-between
  state (players, bones, ball, camera from `docs/MEMORY_MAP.md`) exists. Use it to warp the last picture (or guide the
  network) to the true midpoint: real motion, no future frame needed.
- Run-ahead (as in RetroArch): the game is deterministic, so step the logic one tick ahead with the current input to
  cut input lag, independent of frame rate (costs extra CPU).
- Final answer: native renderer interpolating game state (graphics roadmap step 3).

## Neural upscaler (decided 24 November)
- Models ×1→×2, ×1→×4 and ×2→×4 trained on pairs the game renders itself (lockstep runs at scale 1/2/4); output
  fitted to any window with the area resolve. Both paths stay selectable in the settings panel: slow machines run
  the game at ×1 and let the network upscale; strong PCs render ×2 for real and upscale ×2→×4. Panel entry
  "Neural upscaling: off / ×2 / ×4" next to the internal resolution, later "Automatic" (picks by measured frame time).
- **First round done** (`docs/NEURAL_UPSCALE.md`): lockstep capture (`PS2X_LOCKSTEP=1`, private runtime
  `work/neural/`) makes runs at different scales identical vblank by vblank (two ×1 runs bit-identical); 1632 crop
  pairs from one seed; 10 variants trained on a Vast RTX 5090 ($0.37); +1.1 dB (×2) / +1.2 dB (×4) over bilinear,
  cleaner edges, but goal net and shirt numbers cannot come back from one ×1 frame. Core ML on the ANE: ×2 `m24x5`
  4.6 ms, `s16x4` 2.9 ms, ×4 `s16x4` 6.1 ms (loaded M3).
- **Second round (r3) done** (NEURAL_UPSCALE.md §6): 3359 Vulkan pairs (36 seeds) + Mac crops, edge loss; r3
  `m32x6` +2.1 dB (×2) / +1.7 dB (×4) over bilinear, `xl64x10` +2.6 / +2.8; MetalFX spatial is below bilinear.
  ANE at 512×512 (the in-game picture): `m32x6` 3.1 ms ×2, 4.9 ms ×4 → default candidate. Exports in
  `work/neural/coreml_r3b/`. Vast ~$1.25.
- Next: complete lockstep (IOP/CD completions in emulated time: today ×1/×4 runs stay in sync only with frequent
  stops; NEURAL_UPSCALE.md §7), then sequences on Vast/Vulkan and a temporal model with sub-pixel jitter of the ×1
  sampling (`PS2X_GS_JITTER`, §5.3, needs the GS); perceptual loss; ×2→×4 model (needs scale-2 runs); runtime
  integration (`PS2X_NEURAL`, Core ML on the ANE only, in the presentation path).

## After upscaling: native rendering ("KI / Dark Rift" approach)
- Read skeletons, animations, models, ball and camera from game memory and draw players and ball with our own
  renderer: interpolation between game updates (the match logic steps at 50 Hz, the original picture is drawn at
  25 Hz; display at 50/60/120 Hz), PBR lighting, real shadows, any resolution. Hybrid first (players and ball
  native, the rest from the GS), then stadium and pitch.
  - Groundwork done (session 40, `docs/MEMORY_MAP.md`, `recomp/runtime/pes6_state.{h,cpp}`): positions, velocities,
    camera matrices, model instance per player, pose layer 0 (19 bones) verified on captured frames.
  - Next: bone names/hierarchy for the 19 bones; exact per-player scale; mesh/vertex format of the part models
    (0x1435B0, session 31/38) to draw them ourselves; per-matrix check against VU1 (`work/mmap/bonetrace.py`).
- Later: HD replacement models.
- Further: a fully remade UI (menus, HUD) driving the original game logic underneath.

## Long-term vision: the original game as an engine, our own presentation
The recompiled game runs in a sandbox (headless, its own drawing switched off), computes everything (physics, AI,
rules, animation, Master League). Each update we read its state from memory (22 players + ball positions and
already-computed bone poses, camera, clock, score, events, current menu screen and selection) and present it our
way: modern renderer with interpolation to 60/120 Hz, new HUD and menus, any resolution, free cameras/replays.
Our UI drives the game through simulated pad input (safest) or direct writes where useful (e.g. team selection).
Main work: the memory map. Risk: places where the game depends on its own drawing (read-backs).
Steps, each useful on its own:
1. Match memory map (players, ball, camera, score); our HUD over the original picture.
   Players, ball, camera, clock, controller done [F] (session 40); still open: the score the HUD shows (0x591EF8 [?]),
   play-state events (foul, throw-in, goal, replay, pause), action ids, stamina scale.
2. Players and ball drawn natively with interpolation, the rest still original.
3. Match launcher in our UI.
4. Original drawing off during the match, everything ours.
5. Menus, one screen at a time.

## Dream: up to 22 human players ("Pro Clubs" style)
PES6 natively allows 8 pads (2 multitaps) with a cursor per pad that jumps between players. Steps:
1. 8 players natively (multitap emulation + netplay). Multitap done (session 41): 8 local controllers; netplay open.
2. "One fixed footballer per pad" mode (lock each pad's cursor; AI no longer drives human-controlled players):
   needs the "who controls whom" logic and the AI decision point for each player.
   Found (session 40): player +0x47 = controlling pad (8 = AI), per-pad cursor table 0x592800 (8 × 0x28, +0x10 =
   player id), cursor assignment in game.ovl 0xAD0720. Open: the AI decision point (candidates listed in the map)
   and a lock test.
3. Extend controller tables/cursors beyond 8, up to 22.
Shares the same groundwork as the native renderer, new UI and decomp: the memory map of players and control (`docs/MEMORY_MAP.md`).

## Far future: an original football game (clean room)
Not a derivative of PES6. The decomp/analysis side writes behaviour specifications only (ball physics, AI
positioning, passing/shooting/stamina factors), never code or code structure; a separate project, written from
scratch by people/processes that never saw the code, implements them in its own engine, with its own character
and changes. All assets new; no Konami/PES trademarks, no licensed names/faces/clubs without licences;
balancing values re-tuned rather than copied; check gameplay patents. Get legal advice before going public.

## Towards a real PC/Mac app (after the fast renderer)
Two layers, the first one is what makes it a "real app":
1. **Remove the PS2 underneath** (hundreds of key functions, not thousands): GS → our own renderer (graphics roadmap
   step 3); VU1 microcode (skinning/lighting) → real shaders; SPU2 → a plain mixer; IOP (files, memory card, pads)
   → direct host I/O. The game logic stays recompiled C and already runs natively. Result: native windows,
   resolutions, 60 fps, no hardware emulation.
2. **Understand all game logic** (~15–20k functions: AI, physics, rules, Master League): gradual decompilation
   below, needed for deep changes (22 players, new rules, robust online, new UI). Build on pes6decomp (~32%).
Still derived from Konami's code: distributable only like the SM64/OoT ports (no assets, own disc required).

## Gradual decompilation on top of the recomp
Replace recompiled functions one at a time with hand-written, readable C/C++ (real names and types), each verified
by running old and new side by side on the same state (differential testing, as done for the VU1 fast path):
no need for Konami's exact compiler, and the game stays playable at every step. Start from what the native
renderer and the new UI need (match state, memory map), then match logic, then the rest. Roughly 15-20k
functions in total (game.ovl alone: 4,577).

## Next
- **Local multiplayer, follow-ups** (session 41 done: up to 8 controllers, emulated multitap, see "Done"): try it
  with two or more real pads (only scripted pads were tested); a hot-key or small overlay to show/swap which pad is
  which controller; per-pad mapping files (`PS2X_GAMEPAD_MAPPINGS` is global); rumble (`scePadSetActDirect` is a stub).
- **Online play** (netplay, rollback or lockstep on pad input; the game is deterministic and we own the pacing): later.
  Goal: a shared Master League with friends. Both machines must start from the identical memory card (sync `mc0/`
  automatically at session start); both end with the same updated career.
  Everyone plays on the SAME team (co-op): **PES6's Master League accepts all 8 controllers on the user's side**
  (session 41; the opponent is always the CPU there); the multitap emulation exists, so netplay must be N-way (one
  host, several clients) and only has to carry pad input per controller position.
- **Shared Master League save in the cloud** (iCloud/Dropbox folder + a lock so only one person plays at a time):
  cheap, can come before netplay.
- **Vulkan backend** for the GS: feasibility and prototype done on the Mac (session 39, `docs/GS_VULKAN.md`).
  MoltenVK exposes the ordered pixel interlock and it orders correctly; the prototype device in `work/vk/` (core and
  shader unchanged) is **byte-identical to Metal** in the game (tee mode: 1529 sync points, menus + 3D entrance) and
  on a replayed 1.9 GB trace in both memory modes (zero-copy import and the discrete-GPU mirror). Next:
  1. Done (session 43, `docs/GS_VULKAN.md` §7): in the runtime as `recomp/patches/ps2recomp-vulkan.patch`
     (`PS2X_GS_BACKEND=vulkan`, CMake `PS2X_VULKAN`, `PS2X_GS_SCALE=N`, tee/rec test modes), = Metal byte for byte on
     the Mac at ×1 and ×4; built and run on Linux + RTX 4090. Open: apply the patch in `recomp/setup.sh` (and merge with
     the session-42 graphics patch: CMake Metal block, `gs_frontend.cpp`), re-run tee after that merge; on NVIDIA ~3% of
     the bytes differ from Metal by ~1 level (not FMA contraction; probably GLSL division accuracy: a `GS_DIV` macro in
     the common shader); ×1/×4 lockstep runs drift apart after ~vblank 7500 in the match (game state, not the GPU);
  2. pipeline cache / offline SPIR-V (start-up 1–7 s), mirror mode downloading only written pages — 2–4 days;
  3. run `vkreplay` (trace recorded on the Mac, hashes from Metal) on Windows GPUs before the game builds there
     (NVIDIA Linux done in session 43: `work/vkint/tools/gs_vkreplay.cpp`, traces in `work/vkint/traces`); **AMD's Windows driver may lack `VK_EXT_fragment_shader_interlock`** (check).
  **Checked on a real NVIDIA (RTX 5070, Linux, `docs/LINUX_VULKAN_TRIAL.md`):** pixel interlock is there and the
  ordered 32/16/8-bit read-modify-write in a storage buffer is exact, **but only with the buffers declared
  `coherent`** (without it the result is as wrong as with no interlock: stale L1). Headless NVIDIA containers need an
  ICD manifest pointing at `libEGL_nvidia.so.0`. Test program: `work/linux/vktest/vkorder.cpp`.
- **Linux build**: works (session 43: with the Vulkan device, `work/vkint/linux/box.sh` + `harness/CMakeLists.txt`, a
  libdispatch shim for the ×N presentation, zlib for `pes6_state.cpp`; first version `docs/LINUX_VULKAN_TRIAL.md`): clang + `-march=native` (SSE4.1/SSSE3
  intrinsics), a Linux harness CMake (no frameworks, no sse2neon on x86, static libs as a group), VU1 AOT as `.so`.
  To do: fold `work/linux/harness/CMakeLists.txt` into `recomp/CMakeLists.txt` (platform conditions) and `setup.sh`
  (`-march`, Wayland off); a Linux `play.sh` (window via X11/Wayland, ALSA/Pulse audio, evdev pads) untested.
- **DirectX 12 backend (optional, after Vulkan)**: only if Vulkan gives trouble on some Windows GPUs. Can be developed
  on Linux: cross-compile for Windows, run under Wine + VKD3D-Proton on an NVIDIA GPU (D3D12 Rasterizer Ordered
  Views map to `VK_EXT_fragment_shader_interlock`). Final check on a real Windows PC: a cloud Windows VM with a GPU
  (AWS g4dn/g5 Windows AMI, Azure NVads A10 v5), see `docs/LINUX_VULKAN_TRIAL.md` section 4. Vast.ai cannot (Linux
  containers only).
- **Windows build** (`docs/GS_VULKAN.md` §5.6): clang-cl for the generated chunks, x64 without sse2neon, patch
  portability gaps (`std::aligned_alloc` in gs_hw_renderer.cpp, `dlopen` in ps2_vu1_fast.cpp), VU1 AOT as a DLL,
  `play.ps1`, pads; presentation through raylib/OpenGL fed by the GPU snapshots (no interop needed at first).
  Estimate with the Vulkan device: 3–4 weeks; test on NVIDIA/AMD/Intel.
- **Player build tool, follow-ups** (the tool itself is done, see "Done" below): try it on a second Mac with only the
  Command Line Tools + Homebrew cmake/ninja (never tested on a machine without the developer setup); a Developer ID
  signed/notarised build is not possible (the app contains the game), so check what Gatekeeper says about
  `Build PES6.command` in a ZIP download (right-click > Open is documented); keep the "What works" list in README.md
  and docs/PLAY_IT.md in step with the sessions; gamepad mapping step inside the app instead of
  `recomp/pad_calibrate.sh`; a settings line for `PS2X_PAD_KEYBOARD` / `PS2X_MULTITAP` (session 41).
- **Upstream to PS2Recomp**: small separate PRs for the runtime fixes (scratchpad DMA from VU memory, SQRT.S, CVT.W.S, MMI, VIF1 read-back, VU1 fast path, Metal GS, SPU2).
- **Gameplay video** (1-2 min) before announcing it to players (Evo-Web, r/WinningEleven, PES 6 groups).

## Done (recent)
- **Session 44 (25 November):** options-save bug (dropped delay slot in the recompiler, `docs/OPTIONS_SAVE_BUG.md`);
  `PS2X_MC_ROOT` works; `PES6_SKIP_INTRO=1|title` (PAL dialog + logos, settings panel "Avvio"); `PS2X_PAD_SCRIPT` in the
  window; GS record/replay (`docs/GS_RECORD_REPLAY.md`, traces in `work/gsrec/`).
- **Local multiplayer, up to 8 controllers** (session 41): every host pad (GLFW or `PS2X_PAD_SOURCE=gc`) gets a
  PS2 port/slot in PES6's controller order, with hot-plug; keyboard shared with controller 1 or its own controller
  (`PS2X_PAD_KEYBOARD`); emulated multitap on both ports (`PS2X_MULTITAP`); headless pad scripts drive any
  controller (`P<n>:` prefix, `PS2X_PAD_CONNECT`, `UNPLUG`). Exhibition: 4 + 2 humans in a match with their own
  cursors; Master League: 8 controllers on the user's team.
- **Build tool for players** (24 November): `Build PES6.command` / `recomp/app/build_app.py`: checks tools and the
  disc (serial, SHA-1 of SLES_542.03 and OVER.AFS, Redump MD5 as information), runs `recomp/setup.sh` step by step
  with progress and resume (`work/app-build/`), self-test, VU1 AOT recording, makes `PES 6.app` (generic icon drawn
  by `recomp/app/make_icon.c`, launcher `recomp/app/launcher.sh` with play.sh's settings, saves in
  ~/Library/Application Support/PES6 Recomp, log in ~/Library/Logs/PES6 Recomp).
- **Player README** in English (README.md, "Play it") and Italian (`docs/PLAY_IT.md`), with "How it was made and how
  it is verified".
- **`.recomp.json`** at the repository root (status "playable").

## Salvataggio opzioni che blocca l'avvio (25 novembre) — risolto (sessione 44)
- Causa [F]: byte 0x1712 = lingua del commento (blocco opzioni +0x2FA). Il codice ricompilato di `memorycard.ovl`
  perdeva un'istruzione nel delay slot di un salto (`lbu a1,5(s1)` a 0x64869C): la mappa delle funzioni aveva un inizio
  di funzione proprio lì e PS2Recomp metteva un NOP al posto del delay slot fuori dalla funzione. La lingua letta dalla
  card diventava 1 (francese) e il salvataggio successivo la scriveva. Bug del ricompilatore, non del gioco. Dettagli e
  bozza di issue per PS2Recomp: `docs/OPTIONS_SAVE_BUG.md`.
- Fatto: fix in `ps2xRecomp/src/lib/function_emitter.cpp` (delay slot vero), rigenerati memorycard/main/game (altri 3
  delay slot persi, in main e game.ovl); `recomp/fix_options_save.py` resta come rete di sicurezza per le card vecchie.
- Fatto: `PS2X_MC_ROOT` ora funziona (`recomp/harness/main.cpp`); play.sh usa per default `work/boot/mc0` (la card di
  sempre), i test usano copie private.
- Da fare: `tools/funcmaps.py` accetta come inizio di funzione un `jal` trovato nei dati di un altro overlay (qui
  `https.ovl`): rifiutare gli inizi che cadono in un delay slot (cambia le mappe: serve una rigenerazione completa);
  guardare se i 3 altri delay slot persi (main 0x1CC700, game 0xAA1110) spiegano qualche difetto visto finora.

## Idee per la cronaca (25 novembre, da valutare)
- **Cambiare la voce della cronaca**: la telecronaca è registrata nei file audio del disco (E_SOUND.AFS). Idea: estrarre le frasi, convertirle offline con un modello di conversione della voce (RVC o simili; voce inventata o la propria, niente imitazioni di persone reali da pubblicare) e farle suonare al posto delle originali (sostituzione in fase di lettura dal disco, file solo locali in work/). Fattibile anche prima di capire il gioco: basta il formato dell'AFS e dell'audio.
- **Cronaca generata da una rete neurale**: due strade.
  1. dallo stato del gioco (chi ha la palla, posizioni, eventi): richiede di aver capito le strutture dati di PES6 (vedi "Towards a real PC/Mac app");
  2. da un modello che "guarda" la partita (visione + linguaggio + sintesi vocale), indipendente dal codice del gioco ma con più ritardo.

## Ideas (6 December 2026, for later)
- **PES6 on iPhone (iPhone 13, A15)**: the port is ahead-of-time compiled (no JIT, which iOS forbids) and already
  draws with Metal, so the work is the app shell (UIKit, Core Audio), pads through the GameController framework
  (touch controls are a separate, longer job), loading the user's own disc image through the Files app, and
  performance on the phone (heat, battery, lighter renderer options). Estimate: 2-4 agent nights for a first
  playable version with a pad; first check how much of the port depends on macOS-only libraries. Personal install
  from Xcode only, no App Store (Konami's game). Bonus for VR: running on the phone removes the video encode, cable
  and decode, so head-to-picture latency is about one frame; it reuses the lens correction and head pose of the
  iPhone stereo viewer (`stereoview`).
- **Stereo viewer, generic version**: after the PES-first version, a generic Mac → iPhone headset streamer
  (ScreenCaptureKit mirror tool for any SBS or flat content, Wi-Fi fallback), split into its own open-source repo
  and published on the App Store. Market check (6/12): nothing current does wired, low-latency Mac → iPhone headset
  streaming with lens correction and head tracking.
