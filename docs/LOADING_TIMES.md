# Loading times (27/11)

Question: would handling the IOP side differently give instant loading? First measure where the time goes.

## Method

Headless runs from boot to the match with the deterministic pad script `recomp/harness/pad/mc_to_match_noentrance.txt`,
`PES6_SKIP_INTRO=1`, `PES6_SKIP_ENTRANCE=1`, audio off, native layer on.
- `PES6_SCENE_LOG=1` logs the game's scene stack (level 0: 2 boot/memory card, 3 title, 4–5 menus, 9 pre-match, 8 match).
- `PS2X_STATE_HASH_EVERY=10` is used only as a timestamped tick every 10 vblanks.
- The script is in the session scratchpad: `run.sh <name> <secs>` with `HZ=<vblank rate>`.

Facts found on the way:
- Disc reads (`sceCdRead`) are HLE: served from the ISO at once, with no seek or transfer timing.
- Vblanks are always paced by the host clock (`vblankPeriodMicroseconds`, EeScheduler.cpp), even without `PS2X_REALTIME`.
- `PS2X_VBLANK_HZ` accepts 10–120. Above 120 it silently falls back to 60.

## Results

| Run | Vblanks/s held | Match (scene 8) reached at | Wall time to match |
|---|---|---|---|
| 50 Hz (normal) | 50 | vb4179–4193 | 83.7–83.9 s |
| 120 Hz | 120 everywhere (boot, memory card, menus, pre-match load) | vb4431 | 37.0 s |

Phases (wall time):

| Phase | 50 Hz | 120 Hz |
|---|---|---|
| Boot / memory card (scene 2/1 → 2/2) | 300 vb, 6.0 s | 305 vb, 5.1 s* |
| Menus → pre-match (5 → 9) | 413 vb, 8.3 s | 589 vb, 4.8 s |
| Pre-match loading (9/5 → 9/6) | 247 vb, 4.9 s | 269 vb, 2.2 s |

\* In the first seconds the 120 Hz run was still at 111–131 vb/s.

## Reading

- Loading is bound by vblanks, not by work: at 120 Hz the host keeps 120 vb/s throughout. So the game mostly waits (fades,
  fixed-frame loops, vblank-counted waits), and the CPU has at least 2.4× headroom while it does.
- Some phases take a few more vblanks at 120 Hz (5 → 9: 413 → 589). Part of that time is bound by real work or by IOP
  timing in wall time, but the phase is still faster overall (8.3 → 4.8 s).
- Practical lever, with no IOP rewrite: a **loading turbo**. Raise the vblank rate only while the scene stack shows a
  loading or transition scene, then go back to 50 Hz. The 120 Hz cap must be lifted to go further.
- Open points:
  - audio during loading: mute it, or let the music play fast;
  - the pad: menus must not read inputs at turbo speed;
  - deciding which scenes count as "loading".
- The IOP rewrite only matters for whatever is still bound by real work after the turbo.

## Loading turbo (`PES6_LOAD_TURBO`, 28/11)

Opt-in (`PES6_LOAD_TURBO=1` = 300 Hz, or a rate in Hz up to 2000; panel: Avvio → «Caricamenti veloci»). In the scene
dispatcher override (`pes6_scene.cpp` + `pes6_pacing.cpp`, 0x17A3C0) the scene stack decides: level 0 = 0/1/2 (boot, PAL dialog,
memory card, logos) and 9 (pre-match) → the vblank period is set at run time (`ps2xSetVblankTurboPeriod`,
EeScheduler.cpp: an override with no 10..120 Hz limit, 0 = back to the configured rate) and the speakers are muted
(`pes6::setAudioMuted`: the SPU2 output stops reaching the ring buffer; the WAV, if any, keeps it). Title screen,
menus and match run at the normal rate. During the turbo the host pads and keyboard read as released
(`ps2xPadHostMute`, ps2_pad.cpp): a key held for 100 ms would otherwise be seen for 30 guest frames. Scripted and
override input (`PES6_SKIP_INTRO`, which answers the PAL dialog, and pad scripts) still goes through.

Headless, ×1, deterministic pad script (wall time of the turbo phases from the log):

| Turbo rate | Boot → title (scene 3) | Pre-match (scene 9 → 8) |
|---|---|---|
| off (50 Hz) | 925 vb, 18.5 s | 261 vb, 5.2 s |
| 300 Hz | 1325 vb, **4.4 s** | 385 vb, **1.3 s** |
| 600 Hz | 1976 vb, 3.5 s | 824 vb, 1.4 s |
| 1200 Hz | — | 2037 vb, 1.7 s |

Above ~300 Hz the phases become bound by real work (more vblanks for the same progress), so 300 Hz is the default.
About 18 s less waiting from start-up to the match (the menus in between are the player's own time). The deterministic
pad script presses at fixed vblanks, so its boot→match total is not a fair measure of the turbo.

Fix (28/11, first live test): without `PES6_SKIP_INTRO` the PAL 50/60 Hz dialog (scene 1/0/0) waits for the player, but
it ran at turbo speed (the cursor raced) with the pads muted, so the game was stuck. Scene 1 is now excluded, and any turbo
scene that stays unchanged for 2 s of wall time drops the turbo until the scene changes (`[pes6] load turbo: ... waits
for input`), which also covers memory card prompts.
