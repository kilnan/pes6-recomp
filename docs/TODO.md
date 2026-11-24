# To do

Ordered roughly by priority. Details of finished work are in `PHASE2_STATUS.md`.

## In progress
- Spikes on players' faces and arms (session 38).

## Picture and frame rate (after session 39)
- Measure `PS2X_GS_SCALE` 1/2 and `PES6_FRAME_INTERVAL_MAX=1` again on an idle machine (`work/upscale/seq.sh`,
  `work/upscale/det.sh`): the session-39 numbers were taken with load average 20-120.
- Cheaper ×2 presentation on the window thread (16 ms per vblank): present the display buffer once over all planes
  instead of N^2 full CPU presentations, or do it on the GPU.
- Cheaper GPU work per fragment for ×2/×3 in the match (CLUT entries resolved once per CLUT version instead of per
  texel; triangle-shaped raster instead of bounding quads).
- Thin light seams on two-triangle quads: a fill rule (top-left) in both renderers instead of inclusive edges.
- `PES6_SKIP_ENTRANCE=1` leaves the match frame interval at 1 (slow motion when the host cannot draw 50/s): restore 2.
- 50 images/s in the match (`PES6_FRAME_INTERVAL_MAX=1`) needs ~2x today's match throughput (VU1 and GPU).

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
  1. move `work/vk/gs_vk_device.cpp` into the runtime (`PS2X_GS_BACKEND=vulkan`, CMake option) — ~1 day;
  2. pipeline cache / offline SPIR-V (start-up 1–7 s), mirror mode downloading only written pages — 2–4 days;
  3. run `vkreplay` (trace recorded on the Mac, hashes from Metal) on the NVIDIA Linux box and on Windows GPUs
     before the game builds there; **AMD's Windows driver may lack `VK_EXT_fragment_shader_interlock`** (check).
  **Checked on a real NVIDIA (RTX 5070, Linux, `docs/LINUX_VULKAN_TRIAL.md`):** pixel interlock is there and the
  ordered 32/16/8-bit read-modify-write in a storage buffer is exact, **but only with the buffers declared
  `coherent`** (without it the result is as wrong as with no interlock: stale L1). Headless NVIDIA containers need an
  ICD manifest pointing at `libEGL_nvidia.so.0`. Test program: `work/linux/vktest/vkorder.cpp`.
- **Linux build**: works with no source change (`docs/LINUX_VULKAN_TRIAL.md`): clang + `-march=native` (SSE4.1/SSSE3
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
