# AUDIO.IRX, LIBSD, SDRDRV: design of a native host service (13/12)

Static analysis by Codex (gpt-6.3-astra, read-only) of the recompiled IOP modules (`work/iopaot/iop_aot.cpp`), the EE
side (`SoundDriver_Command` 0x24FA00) and the SPU2 emulation, written for the next step of `IOP_AUDIO.md` §6 (3c/3d)
and of `PORT_STATUS.md` job 4. Tags as in the rest of the docs: [F] read in the code, [I] inferred, [?] open.

**Spot checks (Claude, 13/12):** the key-on counts per core in the reference run `work/iopaudio/runs/a0/log.txt`
(48 on core 0, 74 on core 1: AUDIO drives both SPU2 cores, not only core 0 as `IOP_AUDIO.md` §4.1 said) [F]. The rest is
not re-verified; treat it as the map for stage 0 (instrumentation), whose traces will confirm or correct it.

Status of the audio cut before this design (measured 13/12, full CPU-vs-CPU match, `LOGIC` + `WALL`):
`PES6_AUDIO_CRI=native PES6_IOP_MODULES=min PES6_IOP_AUDIO_AOT` reaches vb62000 with the same 35-scene sequence as the
emulated path; the timeline is one vblank earlier from vb136 (an IOP-internal change, which the timing wall does not
cover, `PORT_PLAN.md` §5) and the CPU match then takes another course (other commentary clips, ends ~1,000 vblanks
earlier). Two runs of that configuration give the same 1,239 state hashes: it is deterministic, so it can serve as the
new native audio baseline (`work/portcheck-rewrite/runs/wa_audio`, `wa_audio2`).

---

**Stage 3, first step, done (13/12, evening): SDRDRV's dispatcher runs natively** (`PES6_SDRDRV_NATIVE=1`,
`ps2xIOP/src/emulator/services/iop_rpc.cpp`, in `ps2recomp-local.patch`). The emulator already runs RPC servers
synchronously (`IopRpcBridge::handleRpc` calls the server function with `executeGuestFunction`), so the native
dispatcher replaces SDRDRV's function at module offset `0x588` in that same place: for the six function numbers
PES6 sends it clears the return word (offset `0x14E0`), reads the request from the server buffer, calls LIBSD
through SDRDRV's own import stubs (`0x10D4` Init, `0x10DC` SetParam, `0x10EC` SetSwitch, `0x110C` SetCoreAttr,
`0x115C` SetEffectAttr: read from the disassembly of the IRX), stores the result where the dispatcher stores it
(Init and SetEffectAttr only) and returns the same pointer. Anything else, or a module whose first words are not
SDRDRV's dispatcher, runs the original. SDRDRV.IRX is still loaded (its start registers the server).
- **29 of 29 calls served natively** in a match (1 Init, 16 SetParam, 4 SetSwitch, 4 SetCoreAttr, 2+2
  SetEffectAttr, which returns -210 as the original does).
- **To vb1.300** (`LOGIC`): EE RAM identical in all 25 hashes (the game gets the same replies); IOP RAM differs in 77
  words: 74 in the stack of the synchronous calls (`0x1FFD60`–`0x1FFEE4`, the dispatcher's dead frame), two saved
  return addresses in a thread stack (`0x14AEC8`, `0x14AEE0`) and one word of AUDIO's memory (`0xD1F2C`): the IOP
  saves the dispatcher's instructions and its threads are a little further on at the snapshot [I].
- **Whole match with the timing wall** (`sd_long_wall` against `wa_ref`): **scenes identical, vblanks included**,
  scratchpad identical in all 1.239 hashes; IOP different (the timing above), EE from vb3.250. Without the wall the
  IOP's shift reaches the EE at vb1.950 and the CPU match takes another course (as for the minimal modules).
- Next: charge the dispatcher's instruction count to the IOP clock (then the IOP state could become exact), then
  register the server natively and stop loading SDRDRV.IRX.

**Correction to stage 1 and the first real step (Claude, 13/12).** LIBSD already runs as native code through the
IOP AOT (`IOP_AUDIO.md` §11): only the hardware access goes through the emulator's `read16`/`write16`. Replacing
`GetParam` (stage 1 below) would therefore remove nothing. The first stage that removes a module is stage 3, SDRDRV
(29 RPC calls per match, at vb13 and vb927): an `IopService` on sid `0x80000701` in `ps2xIOP` (like
`modules/mcserv.cpp`; the services are created in `iop_subsystem.cpp`) that decodes the six function numbers and
calls the LIBSD entry points with `IopEmulator::callFunction(address, a0..a3, gp)` (`iop_emulator.cpp:763`, already
used to start modules), with SDRDRV no longer loaded. Verification: the same ordered SPU2 register writes
(`PS2X_SPU2_TRACE_REGS`) and the same replies; the reply now comes without SDRDRV's thread, so the IOP timeline moves
and the comparison with the emulated path is on the register trace, not on the state hashes. Not done this night.

**Why the minimal-module cut moves the timeline (measured 13/12).** EE RAM at vb200, `LOGIC` + `WALL`, with and
without `PES6_IOP_MODULES=min` (`PES6_REWRITE_EXITDUMP`): 74 words in 26 regions differ. Almost all are IOP addresses
the EE keeps: module-area addresses shifted by **0x37A00** (e.g. `0x5D690` → `0x25C90`, in `0x385944`, `0x390050`…,
`0x50E8C8`) and IOP heap addresses shifted by **0xCC80** (e.g. `0x12E640` → `0x1219C0`, in `0x385974`, `0x38DBDC`…,
`0x3962A4`, `0x58439C`, `0x58C624`): the skipped IRX images and the heap their start functions take. The rest are a few
CRI words at `0x374770`–`0x3748E4` (`1` → `0x101`, `0x11` → `4`, `0xC` → `0x109`: status, not addresses). Consequence
for stage 9: a host replacement of the IOP must hand the EE **the same addresses** as the reference (module bases,
heap blocks, in the same order), or every comparison with the emulated path starts from a different EE state; the
module skip itself would need placeholders that keep the arena and heap layout.


**[I] Recommendation:** retain the existing C++ SPU2, initially including its register interface. Replace LIBSD incrementally, then the Konami command processor and sequencer, then the IOP scheduling machinery. Keep AOT as the differential oracle.

**[F] Three important corrections to `IOP_AUDIO.md` §10**

- The playback word contains separate sound, sequence-slot, voice-group and bank-selector fields.
- `0x1E` selects the upload **type**. `0x1F` selects the bank. `0x30` sets the SPU RAM base address.
- AUDIO uses **both SPU2 cores**. The reference contains 48 core-0 and 74 core-1 key-ons, including 24 initialization key-ons per core.

## Evidence and notation

All addresses below are hexadecimal, relative to the relocated module base unless stated otherwise.

| Abbreviation | File |
|---|---|
| A | `work/iopaot/iop_aot.cpp`, AUDIO section, lines 1–17809 |
| L | Same file, LIBSD section, lines 17810–27004 |
| R | Same file, SDRDRV section |
| E93–95 | `work/gen/main/src/main_chunk_00093.cpp` through `00095.cpp` |
| P | `recomp/runtime/pes6_iopprobe.cpp` |
| K | `tools/konami_sound.py` |
| D | `docs/IOP_AUDIO.md` |
| T | `work/iopaudio/runs/a0/log.txt` |
| S | `ext/PS2Recomp/ps2xIOP/src/emulator/spu2/spu2.cpp` |
| I | `ext/PS2Recomp/ps2xIOP/src/emulator/` |

[F] Independently decoded the raw MIPS instructions. `work/audio_text.bin` matches all 38,704 text bytes at file offset `0x90` of the local AUDIO.IRX.

[F] Normal AUDIO base `B=C7400`, minimal-module base `B=17A00`. LIBSD normal base `47A00`. Relocation matters throughout. D:709–713.

---

## 1. RPC protocol and command table

### EE transport

[F] `SoundDriver_Command`, EE `24FA00`, dispatches according to `(cmd >> 29) & 7`.

| Type | EE operation | Evidence |
|---|---|---|
| 0 | Wait for outstanding RPC, send nowait through `255CF0` | E93:17420–17765 |
| 1 | Wait for outstanding RPC, synchronous `255C10`, return reply word 0 | E93:17420–17765 |
| 2–4 | Insert into EE command queues through `24F5B0` | E93:16306–16893 |
| 5–7 | No corresponding send branch | E93:17420–17765 |

[F] `24F830` drains EE queues, checking `255DB0` for outstanding requests. Preserve this EE code. Some sends occur a vblank after the original command. E93:16936–17369, T:11073–11078.

[F] Send buffer `58C680`, synchronous receive buffer `58C640`, 16 bytes each. Nowait requests have zero receive length. E95:7071–7181,7435–7507, T:2095,11078.

[F] IOP RPC entry `6378`, registered with receive buffer `B+15FE4`. Packet count `(fno >> 21) & 15`. Each record is four little-endian words `cmd,a,b,c`. A:9438–9472,12094–12135.

[F] RPC returns **the persistent buffer `B+15EC0`**. Setters usually leave its contents unchanged. A:12690–12697,13184–13449.

**[I] Preserve stale replies, including unused words.** Returning zero for every setter changes EE-visible memory.

### Measured coverage

[F] Recounted both `SoundDriver_Command` events and actual RPC statistics in `a0`.

| Prefix | Calls | Distinct words | Operation |
|---|---:|---:|---|
| `22` | 412 | 24 | Synchronous controls |
| `82` | 23 | 4 | Queued controls |
| `84` | 24 | 11 | Playback class 2 |
| `86` | 1 | 1 | Playback class 3 |
| `8C` | 15 | 7 | Playback class 6 |
| `8E` | 2 | 2 | Playback class 7 |
| **Total** | **477** | **49** | 412 synchronous, 65 nowait |

[F] Scene counts `0:169, 1:2, 2:238, 3:4, 4:18, 5:5, 8:30, 9:11`. T:17133–17335.

[F] This confirms D:580–583, superseding the earlier 45-kind estimate at D:48–50.

### Immediate class-1 commands

[F] The fast-path whitelist compares **complete command words**, not just the low ten bits. There are exactly 48 `2200xxxx` entries. A:12094–12540,12812–13183.

`N` = observed calls. `–` = absent from `a0`. `R` = reply word 0. Unspecified replies retain their previous value.

| Code | N | Operation [F] | Evidence |
|---|---:|---|---|
| `0B` | – | Configure effect. Core `a[24]`, mode `a[23:16]`, depth from `b`, delay/feedback from lower bytes of `a`. Calls SetEffectAttr. | A:13602–13621,15839–15957 |
| `1B` | 60 | `R=u8[A7AA]`, upload completion latch. | A:13184–13200 |
| `1C` | 60 | Clear completion latch. | A:13184–13210 |
| `1E` | 10 | `A7AB=u8(a)`, upload type 0 SdDt, 1 HD, 2 BD. | A:13330–13349,17531–17751 |
| `1F` | 10 | `A7AC=u8(a)`, bank index. | A:13330–13349 |
| `21` | 54 | `A7B0=a`, BD chunk byte count. | A:13340–13349 |
| `23` | 60 | Under upload semaphore, if idle set phase 1 and `R=1`, otherwise `R=0`. | A:13405–13449 |
| `24` | 2 | `A7C0=a`, HD source pointer in IOP RAM. | A:13349–13368 |
| `25` | 4 | `A7C4=a`, BD DMA staging pointer. | A:13349–13368 |
| `26` | 4 | `A7C8=a`, SdDt source pointer. | A:13349–13368 |
| `27` | 101 | `R=u8[A7CC]`, initialization status. Ready value **7**. | A:13215–13233,16661–16663 |
| `2B` | 4 | `A7D0=0`, reset accumulated BD byte offset. | A:13290–13299 |
| `2C` | 8 | Set bank mapping indexed by low byte of `a`. Remaining three bytes select SdDt, HD, BD respectively. | A:13299–13330 |
| `2E` | – | Directly set `SdDt[bank]=a`. | A:13369–13380 |
| `2F` | – | Directly set `HD[bank]=a`. | A:13381–13392 |
| `30` | 5 | `BDbase[bank]=a`, SPU byte address. | A:13393–13404,17622–17636 |
| `31` | 7 | Configure voice group, allocation bounds, pause exemption and initial gains/pan. | A:13634–13719 |
| `32` | 1 | `97B0=a`, configured voice count, observed 48. | A:13184–13190,10070–10085 |
| `33` | – | `R=mask` of voices 0–23 whose `+04` flag equals 1. | A:13450–13499 |
| `34` | – | Same for voices 24–47, rebased to bits 0–23. | A:13500–13551 |
| `35` | – | `R=A78C`, last core-0 nonzero-ENVX mask. | A:13260–13290,9770–9873 |
| `36` | – | `R=A790`, corresponding core-1 mask. | Same |
| `37` | 1 | `A7A0=a`, signal initialization semaphore `15F10`. Observed `a=7`. | A:13200–13220,16188–16240 |
| `38` | – | Read ENVX for all 48 voices, `R=0`. | A:13241–13265 |
| `39` | 4 | Set left/right effect volume of core `a` to `trunc(b×32767/127)`. Observed `b=50`. | A:13622–13633,15958–15999 |
| `64–66` | – | Whitelisted, fall through immediate dispatcher without a matching action. | A:12500–12540,12812–13183 |
| `102–103` | – | Read MMIX parameter `800/801`, print and return signed halfword. | A:13720–13780 |
| `104` | – | Write MMIX of both cores from `a,b`. `R=7`. | A:13780–13819 |
| `105` | – | SetCoreAttr `(a\|2,b)`. `R=8`. | A:13800–13839 |
| `106` | – | GetCoreAttr `(a\|2)`, return signed halfword. | A:13830–13855 |
| `108` | 1 | `A7A4=a`, sequencer timing mode. Observed 1. | A:14488–14559,5471–5530 |
| `109` | – | Configure override record at `A7DC+248×b[31:24]`, storing `a` and a selector byte. | A:13856–13880 |
| `10A` | – | Set eight packed override bytes from `b,c` for selected record/subrecord. | A:13880–13950 |
| `10B` | – | Reset override configuration, `a=FF` selects all. | A:13976–14368 |
| `10C` | – | Reset selected override subrecords and lookup values. | A:14369–14487 |
| `10D` | – | `R=32-bit active sequence mask`, tests sequence `+30`. | A:13552–13601 |
| `10E` | 3 | For `a<31`, set `sequence[a].reserved=b` at `+594`. Observed slots 0,1,2 reserved. | A:14530–14559,17343–17367, T:2117–2121 |
| `110` | – | Write indexed override lookup word from `b`. | A:13950–13975 |
| `112` | 1 | `R=00060217`, constant. | A:13233–13240 |
| `113,11B,114,115` | – | Return counters `A760,A764,A768,A76C` respectively. | A:14488–14530 |
| `116` | – | `a=0` mute both core masters, `a=1` restore `3FFF`. Four SetParam calls per selected branch. | A:14560–14636 |
| `11A` | 1 | `AA28=a`, enables additional sequencer note processing when 1. Observed 0. | A:14488–14495,4649–4690 |

[?] The musical interpretation of the `109–110` override records needs further work. Their consumer can suppress notes or enqueue substituted sounds and uses guest system time. A:4273–4636.

### Queued class-1 commands

[F] Everything outside the immediate whitelist enters the same FIFO with flag 1. Consumed by `7A78`. No new synchronous reply is produced. A:12540–12575,11506–11604,14646–14876.

| Full word / suffix | N | Operation [F] | Evidence |
|---|---:|---|---|
| `82000000` | – | Set pause flags `A7BC/BD=1`, `BE=0`. Save and zero both cores' effect volumes. | A:15340–15401,16000–16114 |
| `82000001` | – | Clear pause flags, set resume flag `BE=1`, restore effect volumes. | Same |
| `82000002` | – | Clear pause/resume flags, restore effect volumes, release non-exempt sounds. | A:15402–15563 |
| `82000003` | – | Pending output mode `162E4=1`, centered output [I: mono]. | A:14980–14997,3183–3240 |
| `82000004` | 1 | Pending output mode `162E4=2`, stereo pan-table path. | A:14990–14997,11119–11134 |
| `82000005` | – | Stop active sequences and request KOFF for voices marked `+2E=1`. | A:14998–15101 |
| `82000006` | 4 | First global gain `15F04=min_unsigned(a,15)×8`, dirty `A7D5`. | A:15227–15269 |
| `82000007` | 4 | Second global gain `15F08=min_unsigned(a,15)×8`, dirty `A7D4`. | Same |
| `82000008` | 14 | Stop sound identified by playback word `a`. Lookup SdDt, stop matching direct voices or sequence/pending records. | A:15306–15315,11766–12030 |
| `22000009` | 8 | Set group gain `+0C=a&FF`, group `(a>>8)&FF`, dirty `+14/A7D6`. | A:14877–14905 |
| `2200000A` | – | Same for second group gain `+10`. | A:14905–14931 |
| `8200000F–14` | – | Explicit no-operation branches. | A:14700–14876 |
| `2200001D` | – | sysmem calls and diagnostic printing. | A:15315–15340 |
| `22000028` | – | Stop sequences, force release/KOFF, zero both cores' effect volumes. | A:15564–15694 |
| `22000029` | 1 | Stop active sequences. For every configured voice write ADSR1=`000F`, ADSR2=`1FC0+(a&3F)`, request KOFF. | A:15695–15815 |
| `8200002A` | – | Clear voice flags and set both KOFF masks to `FFFFFF`. | A:15815–15829,16115–16187 |
| `2200002D` | – | Set pending group pan `+18`, dirty `+20/A7D7`. | A:14930–14960 |
| `2200003A` | – | Alternate fade direction ±1, step 3, sequence slot 0. | A:15270–15305,10744–10905 |
| `8200003B` | – | Explicit no-op. | A:14646–14690 |
| `22000107` | 2 | Queued, no matching handler, no action. | A:14646–14876, T:7163,12475 |
| `2200010F` | – | Pending signed group pitch adjustment `+24`, dirty `+2C/A7D8`. | A:14950–14990 |
| `22000111` | – | Diagnostic call and `10E8` voice adjustment routine. | A:15815–15829,3581–3709 |
| `82000117` | – | Like stop-all `05`, excluding bank selector zero. | A:15102–15226 |

[F] Unmatched words reach `84A4` without effect. This includes additional EE-side constants such as `2200000C`, `2200000D`, `8200000E`. E94:6848–6972, A:14646–14876,15829.

### Playback commands, classes 2–9

[F] Common path `6700 → 1BA0 → 680C → 939C`. Classes 0 and 10–15 are ignored by the RPC jump table. A:12094–12696,17395–17530, D:593–600.

| Field | Extraction | Meaning |
|---|---|---|
| Type | `cmd>>29` | EE transport |
| Class | `(cmd>>25)&15` | Playback family |
| Bank selector | `(cmd>>18)&7` | Index into `15F24` mapping |
| Voice group | `(cmd>>15)&7` | Allocation bounds and mix |
| Sequence slot | `(cmd>>10)&31` | Explicit or automatic sequence allocation |
| Sound ID | `cmd&3FF` | SdDt index |
| `a` | `hi16,lo16` | Volume and pan |
| `b` | `hi16,lo16` | Additional signed adjustment [I: pitch], control/flags |
| `c` | Full word | Preserved in FIFO, zero in observed playback |

[F] Evidence A:12575–12696,6810–6853,17395–17530. `1BA0` increments `A784`, a request serial. It does **not** allocate a physical voice.

| Class | Observed complete playback words, hexadecimal | Calls |
|---|---|---:|
| 2 | `84028400×12`, `8405001E`, `84087870`, `841C792D`, `841C7933`, `841C7934`, `841C793A`, `841C793D×2`, `841C793E`, `841C793F`, `841C7940×2` | 24 |
| 3 | `86087865` | 1 |
| 4–5 | None | 0 |
| 6 | `8C070016×4`, `8C07001D×5`, `8C080091`, `8C1C014D`, `8C1C0152`, `8C1C0158`, `8C1C0173×2` | 15 |
| 7 | `8E080077`, `8E080078` | 2 |
| 8–9 | None | 0 |

[F] T:2420–2421,11456–11462,12545–16993,17280–17335.

Example `8C1C0173` means class 6, selector 7, group 0, sound `173`. `a=007D007F` means volume 125, pan 127. T:12926.

[F] Classes 2–5 and 6–9 have separate allocation policies. Actual `tvag/tmid` routing is determined by the SdDt lookup result. A:6676–6810,17395–17530.

---

## 2. Driver state

### Global layout

[F] Relative to AUDIO base `B`. Leading `1` on BSS addresses is significant.

| Offset | Structure | Evidence |
|---|---|---|
| `97B0/4/8` | Configured voices 48, timing constants 480 and 120 | A:13184–13190,5471–5530 |
| `97BC` | Fixed-point pitch conversion table | A:2195–2467 |
| `A4BC` | Interleaved L/R pan coefficients | A:3183–3230 |
| `A5BC` | Four-word request metadata scratch | A:12540–12696 |
| `A760–76C` | Diagnostic counters | A:14488–14530 |
| `A770/774` | Pending KON masks cores 0/1 | A:9972–10020 |
| `A778/77C` | Pending KOFF masks | A:10021–10069 |
| `A780/784/788` | FIFO count, request serial, sequence-stop count | A:4637–4648,7684–7702,11506–11604 |
| `A78C/790` | ENVX masks | A:9770–9873 |
| `A794/798/79C` | Query masks, voices and sequences | A:13450–13601 |
| `A7A0/A7A4` | Init mode, sequencer timing mode | A:13200–13220,14520–14540 |
| `A7A8–AC` | Direct-play count, upload phase, completion, type, bank | A:17237–17307,17531–17785 |
| `A7B0` | Transfer length | A:13340–13349 |
| `A7B4–BA` | Saved effect volumes | A:16000–16114 |
| `A7BC–BF` | Pause, pause processing, resume processing, recalculate | A:11271–11505,15340–15421 |
| `A7C0/C4/C8` | HD, BD staging, SdDt pointers | A:13349–13368 |
| `A7CC/A7D0` | Ready status, BD running offset | A:16661–16663,17622–17690 |
| `A7D4–D8` | Gain/pan/pitch dirty flags | A:10906–11134 |
| `A7DC` | Override records, stride `248`, eight subrecords of `48` | A:4273–4636,13856–14487 |
| `AA28` | Override enable | A:4649–4690 |
| `AB50–AB80` | RPC decode scratch and split playback arguments | A:12094–12696 |
| `ABA4` | 32 sequence records, stride `598` | A:5471–5530,6344–6572 |
| `15EC0` | Persistent RPC reply | A:12690–12696 |
| `15F00` | Current sequencer slot | A:6573–6675 |
| `15F04/06,08/0A` | Pending/current global gains | A:10906–10950 |
| `15F0C–20` | Startup, upload and command semaphores | A:9438–9472,11605–11675 |
| `15F24` | Eight bank mappings, stride `0C` | A:13299–13330 |
| `15F84/FA4/FC4` | Eight HD pointers, SdDt pointers, BD SPU bases | A:13369–13404 |
| `15FE4` | RPC input buffer | A:9438–9472 |
| `16024` | Direct-play records, stride `2C` | A:17237–17307 |
| `162E4/E5` | Pending/current output mode | A:11119–11134 |
| `162E8–F4` | Wet voice-routing masks | A:8849–9081,10456–10550 |
| `162F8` | Eight voice groups, stride `30` | A:6810–6853,13634–13719 |
| `16478` | Sequence-stop stack | A:7684–7702,10343–10455 |
| `164F8` | Command FIFO, stride `34` | A:12697–12811 |
| `171F8` | 48 physical voices, stride `7C` | A:6810–7508,10070–10222 |

[I] Layout implies capacities of 64 FIFO records, 16 direct-play records and 32 sequence stops. No general FIFO bounds check is apparent in `680C`. Preserve valid ordering and instrument overflow.

### Bank translation

[F] `2C` configures a three-way mapping. Reconstructed from T:2071–2081 and A:13299–13330.

| Selector | SdDt | HD | BD |
|---:|---:|---:|---:|
| 0 | 0 | 0 | 0 |
| 1 | 1 | 1 | 1 |
| 2 | 2 | 1 | 1 |
| 3 | 3 | 2 | 2 |
| 4 | 4 | 1 | 1 |
| 5 | 5 | 1 | 1 |
| 6 | 6 | 1 | 1 |
| 7 | 3 | 1 | 1 |

[F] `638` scans SdDt entries from `+10`, matching the word at entry `+08`. `tvag` returns type 1 and bytes `+10..12`. `tmid` returns type 2, sequence pointer `entry+20`, value `entry+10`. A:2559–2670, K:66–89.

[F] `3910` walks HD Prog → Sset → Smpl → Vagi. Sample ADSR words come from Smpl record `+12/+14`. Voice start byte address is `BDbase + Vagi.offset`. A:7799–8411,8849–8875, K:29–49.

[F] A sound can produce multiple voices through the program/sample-set loops. One RPC does not imply one KON.

### Voice allocation and priority

[F] `31` argument layout `flags:group:first:last`, one byte each. Cursor starts at `first`, advances **before** testing, wraps after `last`. A:13634–13719,6810–6906.

| Group | Physical voices | Pause exempt |
|---:|---|---|
| 0 | 0–39 | No |
| 1 | 44–47 | Yes |
| 2 | 40 | No |
| 3 | 47 | No |
| 4 | 47 | No |
| 5 | 42–43 | Yes |
| 6 | 41 | No |
| 7 | No observed `31` | [?] |

[F] T:2084–2093. These are overlapping ranges, so independent per-group voice pools would be wrong.

| Allocation rule | Evidence |
|---|---|
| [F] First pass scans at most `last-first+1` candidates. | A:6810–7140 |
| [F] Classes 2–5, groups 1/5/6 accept a free software voice without the ordinary ENVX test. | A:6900–6970 |
| [F] Other normal candidates require `voice.+04 == 0` and `GetParam(ENVX)==0`. | A:6970–7140 |
| [F] Exhaustion, classes 2–5 outside special groups return `-1`. | A:7378–7508 |
| [F] Special groups 1/5/6 permit forced reuse, marking `voice.+05=1`. | A:7140–7251,7378–7508 |
| [F] Classes 6–9 have a further scan comparing resident class to 6, with a forced-reuse path. | A:7252–7377 |
| [I] Priority is encoded by class, group and current envelope. No general numeric priority heap was found. | A:6810–7508 |

[F] Physical voice record:

| Offset | Meaning |
|---|---|
| `00–03` | Sound/track/note identity fields |
| `04/05` | Allocated, forced reuse |
| `0C–28` | Pitch calculation inputs |
| `2C/2D` | Effect routing flags |
| `2E` | 0 for classes 2–5, 1 for classes 6–9 |
| `30/34` | Originating command, lifetime counter |
| `38/3C` | ADSR1/2 |
| `40/44/48/4C` | VOL_L, VOL_R, PITCH, pan |
| `50` | Sample start byte address |
| `54/55/56` | Pending start, volume dirty, pitch dirty |
| `60/64` | Sample index, combined volume |
| `68–74` | Request metadata |

A:8411–8490,8768–9081,9874–9971,10070–10342.

[F] Direct-class voices have a 16-tick guard before ENVX-based reclamation. `4F28` releases the software allocation when ENVX becomes zero. A:9874–9971.

### Gain, pan and reverb

[F] Group fields `+04/+08` current gains, `+0C/+10` pending gains, `+14` dirty, `+18/+1C` pending/current pan, `+20` dirty, `+24/+28` pending/current pitch adjustment, `+2C` dirty. A:10906–11134,13634–13719.

[F] Global gain selection uses class test `2EF4`. Classes 4,5,8,9 use `15F0A` among valid playback classes. Others use `15F06`. A:6676–6810,3130–3183.

[F] Preserve successive integer truncations:

```text
v = (baseVolume * globalGain) >> 7
v = (v * groupGain1) >> 7
v = (v * groupGain2) >> 7
L = (v * panTable[2*pan]) >> 7
R = (v * panTable[2*pan+1]) >> 7
```

A:3130–3230. The earlier base-volume calculation also uses intermediate shifts, clamping and scaling by `3FFF`. A:2513–2558.

[F] `920` combines voice, channel and group pan around 64 and clamps to 0–127. `224` calculates pitch with signed tuning, table lookup and saturation at `3FFF`. A:2195–2467,2873–2986.

[F] Reverb uses the existing SPU2 effect engine, per-voice wet routing, core effect registers and effect work areas. `87BC` configures effect mode `104` on both cores. A:16188–16534.

---

## 3. KDT1 sequencer

### Structures

[F] `8C2C` validates KDT1 and initializes a sequence. The `M` header branch prints an error. There is no demonstrated SMF playback path here. A:16678–16967.

| Sequence offset | Meaning |
|---|---|
| `00/04` | Current command, sequence data pointer |
| `0C/10` | Track count, ticks per quarter |
| `1C` | Sequence step count, initially 1 |
| `24/28` | Restart flag, finished-track count |
| `30/38` | Active flag, current track |
| `50/52/54` | Fade direction, step, gain up to `1FC` |
| `58 + track×3C` | Track state |
| `418 + channel×14` | 16 channel records, program, gains, pan, pitch |
| `558–560` | Current playback descriptor |
| `564–56C` | Pending playback descriptor |
| `570` | Replacement/start phase |
| `574/584` | Request metadata and parameters |
| `594` | Reserved from automatic slot selection |

[F] Track fields relative to sequence base plus `track×3C`: `+58` channel, `+64` length, `+68` data offset, `+6C` delta-read flag, `+74` byte cursor, `+7C` countdown, `+84` ended, `+90` last note. Adjacent words hold loop snapshots.

A:5434–5470,5471–5550,16678–16967,16968–17236.

[F] Header `KDT1`, size, TPQ, track count, little-endian `u16` lengths, concatenated track data. Observed TPQ 480. K:52–63, D:620–625.

### Event decoder

[F] `227C` fetches one sequential byte. `22F4` iterates active tracks, decrements positive countdowns and processes zero-time events immediately. A:5434–6240.

- Delta uses a big-endian seven-bit VLQ. Bit 7 means another delta byte.
- Event argument bit 7 means **another event follows at the same time**. Otherwise the next item is a delta.
- This is not a standard MIDI running-status decoder.

| Opcode | Action | Evidence |
|---|---|---|
| `00–7F` | [F] Note, followed by velocity. Low seven bits zero → note-off, otherwise note-on. Save note. | A:5755–5822 |
| `C6` | [F] Set track channel `arg&15`. | A:6060–6120 |
| `C7` | [F] Global scratch `AA98=min(255,2×arg+10)`. [?] Audible use. | A:5950–6000 |
| `C8` | [F] Signed adjustment `(arg&127)-64`, passed to `1218`. [I] Pitch bend. | A:6030–6060,3710–3830 |
| `C9` | [F] Set channel program through `DDC`. | A:6050–6090,3278–3315 |
| `CA` | [F] Release last note, next item is delta. | A:5900–5950 |
| `CB` | [F] Release last note, continue immediately with another event. | Same |
| `CC` | [F] Sequence `+1C=arg&127`. | A:5990–6029 |
| `CD` | [F] Sequence `+1C=128+(arg&127)`. | A:6029–6040 |
| `CE` | [F] Consume argument without additional observed action. | A:6060–6100 |
| `FF` | [F] Consume following byte, mark track finished, increment ended count, deactivate sequence when complete. | A:6110–6170 |
| Other high-bit opcodes | [F] Generic controller `1D74(op&127,arg&127)`. | A:6170–6224 |

[F] Generic controllers `87` volume, `8A` pan, `8B` second gain/expression route through `1374/E48/F9C`. `E3 14` saves loop state and `E3 1E` restores it. A:4792–5433.

[F] In particular, `F6` is controller `76`, one of the ignored controller branches. `00 F6 90 CC F8 FF FF` therefore sets `+1C=120` and ends the track. A:4792–5433,5823–6224.

### Timing

[F] With observed `108=1`, the sequencer performs `(480×2)/120 = 8` outer steps per sound tick and uses raw event deltas. A:5471–5530,5600–5700,6240–6300.

[F] Otherwise the number of steps comes from sequence `+1C`, and deltas are scaled by integer `delta×60×120/480`. Preserve this separate branch.

[I] Observed mode gives approximately 960 sequence steps per second, consistent with 480 TPQ at 120 BPM. `CC/CD` do not override the eight-step calculation in that mode.

[F] Sequence selector `<30` requests replacement through phases `3→2→1→0`. Selector 30 or 31 searches cyclically through slots 0–30, skipping reserved or active records, rewriting only bits 10–14. Failure drops the request. A:16968–17236,17308–17394,17460–17530.

[F] `tvag` instead stages one direct-play record consumed by `3814`. Both ultimately reach `3910`. A:7703–7798,17237–17307.

---

## 4. Threads, tick order and upload

### Scheduling

| Context | Operation | Evidence |
|---|---|---|
| Thread 14, priority 41 | `4B48`, register RPC `770`, signal startup semaphore, RpcLoop | A:9297–9475 |
| Thread 15, priority 40 | `5FDC`, initialize semaphores, wait for `37`, initialize driver, start timer, enter tick loop | A:11605–11765 |
| Timer callback | `493C`, wake sound thread and return comparison interval | A:9177–9296 |

[F] `496C` calls `USec2SysClock(0x208E)` = **8,334 μs**, allocates a 32-bit timer with source 1, prescaler 1. At 36,864,000 Hz this becomes **307,224 cycles**, nominal **119.990626 Hz**.

A:9177–9296, I:`core/iop_kernel.cpp:288–295`, `imports/iop_timrman.cpp:84–98,424–473`.

[F] The timer is rearmed relative to the cycle at which it was serviced. At 50 Hz expect approximately 2.4 ticks/vblank, not a constant integer. Timer lateness and wakeup behavior matter.

[F] `87BC` performs two `DelayThread(1000000)` calls, one per core, before publishing ready status 7. The observed `37` at vb23, `27` at vb24–124 and initialization continuation at vb124 match this. A:16317–16355,16661–16663, T:880–881,1318,2065–2069, E94:7623–7660.

### Exact worker iteration

[F] A:11676–11765, labels `6058–60C8`.

| Order | Function | Operation |
|---:|---|---|
| 1 | `5EFC` | Lock FIFO, process entries in insertion order, clear count, unlock |
| 2 | `5504` | Commit pending voice starts, process stop stack, issue routing/KON/KOFF |
| 3 | `4F28` | Age and reclaim direct-class voices |
| 4 | `8F30` | Advance pending sequence replacement/start phases |
| 5 | `579C` | Advance fades, schedule sequence stops |
| 6 | `5928` | Commit global/group controls and output mode |
| 7 | `5CB0` | Pause/resume voice processing |
| 8 | `5B68` | Recalculate affected active voices |
| 9 | `52A0` | Write dirty L/R volumes and pitch |
| 10 | `2D8C` | Iterate 32 sequence slots, execute `22F4` |
| 11 | `3814` | Start staged direct samples |
| 12 | `94CC` | Advance upload machine once |
| 13 | `4E20` | Poll all 48 ENVX registers, rebuild masks |
| 14 | `SleepThread` | Wait for timer wakeup |

**[F] Latency consequence:** notes generated at stages 10–11 normally reach hardware through stage 2 of the following iteration. Executing KON immediately on receipt would change the sound.

[F] The first iteration starts after timer installation, before the first sleep. A:11665–11680.

### FIFO

[F] `680C`, protected by semaphore `15F20`. A:12697–12811.

```text
+00  u32 controlFlag
+04  u32 command
+08  u32 a
+0C  u32 b
+10  u32 c
+14  u32 metadata[4]
+24  u32 parameters[4]
```

[F] `controlFlag=1 → 7A78`, zero → `939C`. The latter performs bank lookup and stages playback. A:11506–11604.

### Upload machine

[F] `94CC`, protected by `15F14`. Jump table at `9798`. A:17531–17800.

| Phase | Action | Next |
|---|---|---|
| 0 | Idle | 0 |
| 1, type 0 | `SdDt[bank]=A7C8`, set completion latch | 0 |
| 1, type 1 | `HD[bank]=A7C0`, set completion latch | 0 |
| 1, type 2 | Check `VoiceTransStatus(0,0)`. If ready, suspend interrupts and issue transfer. | 2 on success |
| 1, busy / errors `-210,-201` | Defer | 3 |
| 2 | Poll `VoiceTransStatus(0,0)` until 1, then latch completion | 0 on completion |
| 3 | Increment phase | 4 |
| 4 | Increment phase | 5 |
| 5 | Retry | 1 |

```text
VoiceTrans(
    channel = 0,
    mode    = 0,
    source  = A7C4,
    dest    = BDbase[A7AC] + A7D0,
    bytes   = A7B0
)
```

[F] Successful submission increments `A7D0` immediately. Completion is a separate tick. `1C` clears the independent completion latch. A:17622–17785.

[F] EE upload state machine is visible directly at E95:2572–2795,2980–3200,4966–5669,5894–6346.

| Reference observation | Result |
|---|---:|
| SdDt registrations | 4 |
| HD registrations | 2 |
| BD chunks | 54 |
| `23` submissions | 60 |
| `1B` polls | 60 |
| `1C` acknowledgements | 60 |
| `1B` occurring exactly one vblank after `23` | **60/60** |

[F] T:2199–2349,3335–3340,3924–3929,4512–4563,4581–4641,11165–11166.

[I] Never implement unconditional next-vblank success. Reproduce the worker and DMA deadlines that yield the observed result.

---

## 5. LIBSD and SPU2 interface

[F] AUDIO imports LIBSD ordinals `4,5,6,7,9,11,12,17,19,23`. D:586–590. LIBSD export table at module offset zero.

| Ordinal | LIBSD entry | Host operation | Evidence |
|---:|---:|---|---|
| 4 | `48E4` | Init | L:26782 |
| 5 | `39A0` | SetParam | L:25181–25209 |
| 6 | `39FC` | GetParam | L:25210–25239 |
| 7 | `3A5C` | SetSwitch | L:25240–25260 |
| 9 | `3ACC` | SetAddr | L:25278–25310 |
| 11 | `3FEC` | SetCoreAttr | L:25789–25938 |
| 12 | `40A0` | GetCoreAttr | L:25939 |
| 17 | `1890` | VoiceTrans | L:21615 |
| 19 | `1B10` | VoiceTransStatus | L:21905 |
| 23 | `C2C` | SetEffectAttr | L:20423 |

### Register translation

[F] Register base `1F900000`, local voice `v=physical%24`, core `k=physical/24`, voice selector `(v<<1)|k`. S header:20–22, A:9503–9756.

| LIBSD selector | SPU2 offset | Purpose |
|---|---|---|
| `000,100,200,300,400,500` plus voice | `400k+10v+{0,2,4,6,8,A}` | L, R, pitch, ADSR1, ADSR2, ENVX |
| `800+k` | `198+400k` | MMIX |
| `980,A80` plus core | `760/762+28k` | Master volume |
| `B80,C80` plus core | `764/766+28k` | Effect volume |
| `D80,E80` plus core | `768/76A+28k` | External input volume |
| `F80,1080` plus core | `76C/76E+28k` | Sound input volume |
| `1500,1600` plus core | `1A0/1A4+400k` | KON/KOFF |
| `1800,1900,1A00,1B00` plus core | `188/18C/190/194+400k` | Dry L, wet L, dry R, wet R |
| `1D00+k` | `33C+400k` | Effect end address |
| `2040` plus voice | `1C0+400k+0Cv` | Voice start address |
| `2300+k` | `19A+400k` | ATTR |

[F] LIBSD pointer table `L+4CA0`. SetSwitch writes low halfword followed by upper eight bits. SetAddr writes `byteAddress>>17`, then `(byteAddress>>1)&FFF8`, except `1D00`, which only writes the high part. L:25181–25310.

[F] New voice register order from `5110`:

```text
ADSR1 → ADSR2 → VOL_L → VOL_R → PITCH → SSA_H → SSA_L
```

Then update software KON/KOFF masks. `5504` sends wet L/R masks and KON for core 0, then core 1, followed by KOFF core 0 and core 1. A:9972–10069,10070–10222,10456–10743.

[F] KON cancels pending KOFF for the same voice, and vice versa. Preserve these software masks and their ordering.

[F] The SPU2 already implements register side effects, voice catch-up, loop/address behavior and envelope state. S:207–248,308–402,485–539,932–965.

**[I] First implementation should call the same `Spu2::read16/write16/dmaStart` paths.** A direct voice API should later share the same internal implementation and synchronization barriers.

### SDRDRV

[F] SID `80000701`, dispatcher `588`, return buffer `R+14E0`, masks function number with `FFF0`. R:28099–28270,28640–28699,29024–29035,29247–29312.

| Fno | Calls | Operation |
|---|---:|---|
| `8000` | 1 | Init, argument at request `+4` |
| `8010` | 16 | SetParam, halfwords at `+4,+8` |
| `8030` | 4 | SetSwitch, selector `+4`, mask `+8` |
| `8070` | 4 | SetCoreAttr, halfwords `+4,+8` |
| `8130` | 2 | SetEffectAttr core 0, whole request |
| `8131` | 2 | SetEffectAttr core 1, whole request |

[F] **29 actual RPC calls**, not 31. T:17157,17232–17236. Initialization vb13, reconfiguration vb927. Effect mode words `100`, then `104`. T:4707–4742,4795–4796.

---

## 6. Proposed host architecture

[I] One guest-clock-driven service. No independent host audio timer.

| Component | Responsibility |
|---|---|
| `AudioRpc` | Bind readiness, packet decoding, persistent reply, FIFO |
| `AudioMemory` | Stable 32-bit guest addresses, EE DMA destinations, bank lifetime |
| `KonamiDriver` | Tick order, controls, uploads, arbitration, pending masks |
| `KonamiSequence` | 32 sequence slots, tracks, controller state, note generation |
| `SdDevice` | LIBSD parameter translation, effect setup, DMA deadlines |
| `Spu2` | Existing ADPCM, interpolation, envelope, routing, reverb, output |
| `AudioClock` | Guest cycles, worker readiness, timer deadlines, DMA completion |

[F] Existing scheduler order is SPU2 service → DMA interrupts → callbacks → timers → runnable thread. Idle execution advances to the earliest deadline. I:`iop_emulator.cpp:937–981`.

[I] Preserve this order, including execution costs where a register access crosses a sample boundary. SPU2 produces one sample every 768 IOP cycles. Equal writes per vblank alone are insufficient.

## 7. Staged implementation and verification

| Stage | Remove | Acceptance gate |
|---|---|---|
| **0** | Nothing. Add differential instrumentation. | Capture RPC replies, queue contents, tick cycles, register accesses, DMA, both voice-core outputs. |
| **1** | LIBSD `GetParam` guest execution. | Identical read values, read sample positions, IOP RAM, register trace and WAV. |
| **2** | LIBSD SetParam, SetSwitch, SetAddr guest execution. | Exact ordered write stream and KON/KOFF masks, both cores. |
| **3** | SDRDRV RPC dispatcher, retaining LIBSD backend. | All 29 observed requests and replies, initialization and vb927 register sequence. |
| **4** | AUDIO RPC dispatcher and FIFO producer. | All 477 commands, persistent reply bytes and FIFO records identical. Keep AOT worker. |
| **5** | Upload worker and LIBSD VoiceTrans/Status. | 60 DMA payloads, destination hashes, submission/completion cycles, 60 acknowledgements. |
| **6** | Group controls, voice allocator and register commit. | Per-tick voice records and allocation decisions, exact ENVX reads and KON parameters. |
| **7** | KDT1 interpreter and HD/SdDt lookup. | Track cursors, countdowns, channel state, note events and voice starts identical across all captured sequences. |
| **8** | Remaining LIBSD init/effect implementation. | Register-level equivalence through reset, startup, title and match. |
| **9** | IOP worker, timer, semaphore and heap machinery. | Identical EE replies at the same vblanks, same register/sample timeline, same effects PCM. |
| **10** | IOP module loading in normal play. | Native CRI and equivalent USB/heap services, full deterministic and played-match regression. |

### Smallest useful first step

**[I] Stage 1, replace LIBSD `39FC` only.**

[F] It is a straight-line 24-instruction leaf including the return delay slot. The register read is instruction 22. L:25210–25239.

```text
index  = (entry >> 8) & FF
stride = (entry & 80) ? 28 : 400
offset = paramTable[index]
       + (entry & 1) * stride
       + ((entry & 3E) << 3)
return spu2.read16(base + offset)
```

[I] Add an opt-in fast path to the AOT generator or registered module hook. Only enter when the AOT budget accommodates all 24 instructions. Otherwise retain the original path.

- Preserve the original caller-visible register and HI/LO results during differential testing.
- Charge the same guest cycles and perform the read at the same scheduling boundary.
- Keep the existing SPU2 read synchronization.
- Compare AOT enabled versus the new hook, with identical CRI and module settings.

[F] This removes a real hot function. The reference measured 619,571 SPU2 reads, predominantly ENVX. D:813–816,848–853.

### Verification contract

| Check | Requirement |
|---|---|
| `PES6_IOP_PROBE=1 PES6_IOP_PROBE_SND=1` | Same commands, arguments, callers and vblanks |
| Additional reply probe | Same returned bytes and completion vblank for every synchronous call |
| `PS2X_SPU2_TRACE=1` | Same KON voices, SSA, pitch, ADSR, volumes and DMA |
| `PS2X_SPU2_TRACE_REGS=1` | Same ordered register trace, including KOFF |
| `PS2X_SPU2_PROF=1` | Same sample-indexed read hashes, including ENVX |
| Additional write trace | `(guest cycle, sample, register, value)` equality |
| Effects WAV | Core 0 separately, core 1 voices separately, combined effects with AutoDMA input muted |
| Full WAV | Byte-identical PCM in equivalent configurations |
| `tools/port_check.sh audio` | `IDENTICO`, plus ordinary affected profiles |

[F] `TRACE_REGS` omits ENVX and does not timestamp writes. `PROF` hashes reads with sample position. S:231–245,310–324. Additional instrumentation is essential.

[F] Existing reference gates are strong. AOT matched 107 state checkpoints and 15,056 accesses. Fast SPU2 matched 5,184,651 samples, 619,571 reads and 15,055 trace entries in its separate reference. D:739–750,842–853.

---

## 8. Risks and open points

| Risk | Assessment |
|---|---|
| Both cores produce effects | **High.** A core-0-only replacement loses real voices. T:14464–14609,16585–17024. |
| Timing after removing guest instruction costs | **High.** Same vblank can conceal different sample positions, ENVX and allocation decisions. |
| CRI replacement | **High.** Native CRI already diverges from emulated CRI in clip timing and PCM. Isolate that difference from AUDIO verification. D:434–460. |
| Upload completion | **High.** Premature completion permits the EE to overwrite staging memory before transfer. |
| Stable IOP addresses | **High.** Removing modules changes allocation addresses retained by the EE. D:283–284. |
| Priority and forced reuse | [?] Verify saturated groups, overlapping groups, same-tick stop/restart and rapid repeated effects. |
| KDT1 overrides | [?] System-time-dependent substitutions, controller `C7`, unusual loops and pitch adjustment need differential event tests. |
| Effect setup | [?] Replicate LIBSD preset tables, effect-area clearing and transfer delays before removing LIBSD completely. |
| Coverage | [F] Existing match reference contains only 24 seconds without input. Fouls, goals, substitutions, penalties, replays and pause transitions remain unverified. D:784–789. |
| Performance | [F] With native CRI and AOT, approximately 0.4 M interpreted IOP instructions remain per 500 vblanks. The architectural benefit exceeds the likely immediate speedup. D:770–775,791–797. |

**Conclusion [I]** The protocol, upload machine, memory layout, sequencing loop and LIBSD boundary are sufficiently understood to begin incremental replacement. The main obstacle to bit-exact removal is guest-cycle scheduling, followed by voice arbitration and the less-exercised sequencer paths.

**Work performed [F]** Read-only source inspection, raw MIPS decoding, binary comparison and recount of existing `a0` logs. No files changed, builds, emulator runs or commits. The sandbox blocked the process-list check, so no live verification was attempted. No new `IDENTICO` result is claimed.