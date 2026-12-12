<!-- Prepared by Codex (gpt-6.3-astra, read-only) from docs/, work/dis, work/gen and ext/pes6decomp on 12/12/2026; spot-checked by Claude (e.g. the five 0x1015E8 readback call sites in work/dis/main.dis). Claims keep the [F]/[I]/[?] marks of the other documents. -->

# Hardware boundary census

PES6 PAL, SLES-542.03 — resident EE executable and 26 code overlays. Static analysis of the current repository and its generated artifacts, 12 December 2026.

**[F]** Verified in the binaries, generated code, source code or configuration inspected for this census. Previously recorded measurements are explicitly identified as such.  
**[I]** Interpretation, proposed replacement boundary or difficulty estimate.  
**[?]** Unresolved, including paths whose execution cannot be established statically.

## 1. Findings

[F] The hardware dependencies are concentrated in relatively few interfaces. There are 34,044 mapped functions, but only 12 direct submissions to the game's VIF1 DMA queue, three calls to the principal 3D part packet builder, two calls to the 2D packet finalizer and five calls to the GS image readback function.

[F] The resident executable contains all 168 confirmed EE `syscall` instructions. The only overlay with confirmed direct hardware register accesses is `title`, containing the MPEG decoder and its DMA machinery. The other overlays predominantly reach hardware through resident functions.

[?] `https` is an exception to the confidence of this result. Its text contains data or encrypted regions that decode as instructions. Its valid-looking RPC and kernel calls are identified separately below.

[F] Four distinctions are important for the native port.

1. **VU1 geometry and graphics submission are separate dependencies.** The current native renderer already replaces most geometry execution, but the game still constructs VIF packets, maintains a GS texture cache, queues DMA and depends on completion ordering.
2. **VU0 microcode is used for model deformation.** Counting `vcallmsr` alone misses the actual game path, which launches VU0 through VIF0.
3. **ADX decoding already happens on the EE.** The IOP dependency is principally the CRI renderer and mixer, Konami's sound driver, LIBSD and the SPU2.
4. **The EE kernel is a dependency throughout the program.** Its scheduling, interrupt, semaphore and time semantics survive even after the rendering and audio processors have been replaced.

[I] The most effective architectural boundaries are the model part, the 2D draw item, the texture resource, the frame presentation, the CRI renderer, the sound-driver command and the game-facing file/input interfaces. Implementing these boundaries removes the reasons to construct most PS2 packets and communicate with the IOP.

### 1.1 Scope and counting conventions

[F] Addresses are hexadecimal EE virtual addresses. An address without an image prefix belongs to the resident executable. `title:8F7208` means address `0x8F7208` in `title.ovl`. An address prefixed by `@` is an instruction address inside a function.

[F] Counts are **static direct call sites**, including `jal` and external `j` tail calls. They are counts of instructions, not executions or distinct callers. Where a function has several calls from one caller, that caller appears once in the examples.

[F] Unless indicated otherwise, counts in the detailed tables include SDK and middleware callers. The summary distinguishes calls originating in game code from calls internal to libraries. A zero means no direct caller was found. It does not exclude registration as a callback, thread entry, draw task or function pointer.

[F] The resident function map covers `0x100008–0x371150`, with holes. The nominal text extends further, but the area beginning at `0x371180` contains SDK tables, identification data and kernel-mode code copied elsewhere. It is considered separately in §5.4.

[F] The source inventory in `ext/pes6decomp/config/units.txt` provides estimated translation-unit boundaries. These sometimes include adjacent libraries or game functions. For example, the pad manager follows libmtap in the same nominal unit, and the scene manager begins before the nominal end of CRI. Function behavior and callers take precedence over a unit label.

### 1.2 Runtime file abbreviations

The following abbreviations are used in the tables. [F]

| Abbreviation | File or directory |
|---|---|
| `MEM` | `ext/PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp` |
| `RT` | `ext/PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp` |
| `K` | `ext/PS2Recomp/ps2xRuntime/src/lib/Kernel/` |
| `SC` | `K/Syscalls/Dispatcher.cpp`, `System.cpp`, `Thread.cpp`, `Sync.cpp`, `Interrupt.cpp`, `Deci2.cpp` |
| `SIF` | `K/Stubs/SIF.cpp`, `K/Syscalls/RPC.cpp`, `K/Stubs/RPC.cpp` |
| `VIF` | `ext/PS2Recomp/ps2xRuntime/src/lib/ps2_vif1_interpreter.cpp`, `ps2_vif1_async.cpp` |
| `VU` | `ext/PS2Recomp/ps2xRuntime/src/lib/vu/ps2_vu1_*.cpp`, plus `RT` for VU0 |
| `GS` | `ext/PS2Recomp/ps2xRuntime/src/lib/gs/gs_frontend.cpp`, `gs_cpu_backend.cpp`, `ps2_gif_arbiter.cpp`, `ps2_gs_memory.cpp`, `hw/gs_fast_metal.mm` and adjacent `.inl` files |
| `IOP` | `ext/PS2Recomp/ps2xIOP/src/emulator/`, particularly `services/iop_rpc.cpp` and `spu2/spu2.cpp` |
| `HLE` | `recomp/runtime/pes6_hle.cpp`, `work/gen/sdk_bindings.inc`, `recomp/harness/sdk_extra_bindings.txt` |
| `P` | `recomp/runtime/` |
| `NATIVE` | `P/pes6_native.cpp`, `P/pes6_native_objects.cpp`, `P/pes6_native.h` |

[F] The generated SDK binding table currently contains **105 entries**, including 25 CD functions, 23 pad functions and 19 memory-card functions. Four additional multitap functions are installed separately. The figure of 62 SDK bindings in `PHASE1_REPORT.md` describes an earlier build.

[F] An HLE binding replaces the corresponding guest function at dispatch. Consequently, calls and register accesses inside its original implementation can remain present in the executable without executing in the current configuration.

---

## 2. Memory-mapped hardware

### 2.1 Register map

[F] The following register families have direct evidence in the executable, including register addresses obtained through computed pointers.

| Address | Hardware | Principal users |
|---|---|---|
| `10000000–10000030` | EE timer 0 | Game initialization, frame presentation, movie timing |
| `10000800–10000830` | EE timer 1 | Game frame-time measurement |
| `10001000–10001030` | EE timer 2 | SDK time and alarm implementation |
| `10001800–10001830` | EE timer 3 | SDK alarm initialization |
| `10002000–10002030` | IPU CMD, CTRL, BP, TOP | Resident movie code, SDK IPU, `title` MPEG |
| `10003000`, `10003020` | GIF CTRL, STAT | Graph initialization, synchronization, DMA queue |
| `10003800–10003830` | VIF0 STAT, FBRST, ERR, MARK | VU0 initialization and morph synchronization |
| `10003C00–10003C30` | VIF1 STAT, FBRST, ERR, MARK | Graph initialization, readback, packet ring |
| `10004000`, `10005000` | VIF0 and VIF1 FIFO | SDK reset and transfer code |
| `10007010` | IPU input FIFO | SDK IPU initialization |
| `10008000–1000D480` | DMA channels 0–9 | SDK DMA, game renderer, movie decoder, SIF |
| `1000E000–1000E060` | DMAC global control | SDK DMA setup, rendering and movies |
| `1000F000` | INTC_STAT | SDK VSync waits |
| `1000F130`, `1000F180` | Serial output/status | SDK `kputchar` |
| `1000F520`, `1000F590` | D_ENABLER, D_ENABLEW | DMA stop and restoration |
| `11004000` | VU0 data memory | Game morph result transfer to scratchpad |
| `12000000–120000E0` | GS display registers | SDK libgraph, game display, CRI diagnostic color |
| `12001000–12001006` | GS CSR and subwords | SDK reset, synchronization, display and readback |
| `12001040` | GS BUSDIR | Local-to-host image transfer |
| `70000000–70003FFF` | EE scratchpad, 16 KiB | Graphics, deformation, resource work buffers, movies |

[?] No confirmed direct game load or store to the SIF register block at `0x1000F200`, INTC_MASK at `0x1000F010`, GS IMR at `0x12001010`, GS SIGLBLID at `0x12001080`, or the VU1 memory windows was established. SIF registers and IMR are nevertheless accessed through kernel calls. VU1 is populated through packets.

[F] Several common packet words look exactly like hardware addresses. In particular, `0x10000000`, `0x30000000`, `0x50000000` and `0x70000000` are also DMA tag encodings. `0x11000000` can be a VIF command word. A `lui` occurrence alone is insufficient evidence of MMIO.

### 2.2 EE timers and clocks

| Function | Unit | Direct sites and example callers | Access and purpose | Current runtime |
|---|---|---|---|---|
| `12B000` | Game initialization | 1, `1207C0` | [F] Writes timer 0/1 MODE at `10000010`, `10000810`. Also initializes VU and DMA. | `MEM` timer emulation |
| `1CDC30` | Game system | 1, `120290` | [F] Initializes timer 1 COUNT, MODE, COMP and HOLD. | `MEM` |
| `1CDBC0` | Game system | 1, `153E20` | [F] Resets timer 1 COUNT before frame work. | `MEM` |
| `1CDB60` | Game system, `Pes6FrameTimer_Measure` | 1, `1210E0` | [F] Reads timer 1 COUNT. | `MEM` |
| `13E310` | Game display | 1, `1210E0` | [F] Reads timer 0 during frame presentation. Also waits for fields. | `MEM`, `P/pes6_pacing.cpp` |
| `135840` | Game movie loop | 1, `135C40` | [F] Reads timer 0. | Normally skipped by `HLE` |
| `1360F0` | Game movie audio | 9, `136200`, `136B80` | [F] Reads timer 0 while managing audio transfers. | `MEM`, `SIF` |
| `136710`, `136860` | Game movie audio | 1, `135840` and 2, `135840`, `1366C0` | [F] Timer 0 polling. | `MEM` |
| `137690`, `137A50` | Game movie streaming | 1 each, `138800`, `138830` | [F] Timer 0 during IPU/DMA stop and restart. | `MEM` |
| `10FBB8` | SDK `InitAlarm` | 1, `10F6D8` | [F] Reads timer 3 MODE at `10001810`. | Bound SDK implementation in `SC` |
| `10FD00`, `10FD10`, `10FD20` | SDK kernel | 2, 10, 4 respectively, e.g. `10FD30`, `10FE88`, `110080` | [F] Supply uncached addresses `B0001000`, `B0001010`, `B0001020` to privileged writer `10FC90`. | COP0 and address translation in `RT`, `MEM` |
| `10FD30` | SDK counter initialization | 1, `10F6D8` | [F] Timer 2 MODE and cause 11 handler registration. | `MEM`, `K/EeScheduler.cpp`, `SC` |
| `10FF40`, `10FF70`, `110000` | SDK | 0, 1 from `10F6D8`, 0 | [F] Timer 2 MODE. | `MEM` |
| `110080`, `1102D0`, `110578` | SDK | 5, interrupt callback, 6 | [F] Timer 2 COUNT/MODE, overflow and timekeeping. `1102D0` registered by `10FD30`. | `MEM`, scheduler, interrupt HLE |
| `1105C8` | SDK clock reader | 119, `1CDA00`, `2B0C50`, `netlib:…` | [F] Reads timer 2 COUNT/MODE with interrupts disabled. 100 sites are in `netlib`. | `MEM`, `RT` |
| `110E58` | SDK clock conversion | 121, `1CDA00`, `2B0C50`, `2B1360` | [F] Converts the time result using integer arithmetic helpers. | Recompiled EE code |

**Update 12/12 (Codex static census, spot-checked) [F]:** 149 EE-time reads in 94 functions: `110578` 6 callers,
`1105C8` 119 sites in 80 functions (100 in `netlib`), direct T0 COUNT 23 sites in 7 functions, direct T1 COUNT 1.
`10F420` is `DIntr`, not a clock; `1105C8` repeats the `110578` calculation with interrupts masked, and every caller
converts through `110E58`. Uses in an offline match:
- `0x3F0BD0` is the start timestamp of SDK timer entry 0 (pool of 128 × `0x40` at `3F0BC0`, initialised by `10FD30`;
  `1108A0 @110910` stores the `110578` result). `110210`, `110080` and the interrupt handler `1102D0` use it to order and
  fire alarms, so it drives decisions while the alarm is active. One route is `21CA90 @21CAC4 → DelayThread(1)`.
- `1CDB60` (`Pes6FrameTimer_Measure`, T1) is not only profiling: `121180 @12125C` tests the measured value `≥ 2` and
  sets `3FAE65`, which `1210E0 @121128` uses to choose `13EA20` or `13E310` for presentation.
- Movie loops (`135840`, `1360F0`, `136710`, `136860`, `137690`, `137A50`) are bounded waits on T0.
- Seeds: `netlib` seeds the game RNG at `376A98` from milliseconds (`841170`, `8415A0`) and a second LCG (`854790`,
  `854FB0`); offline play does not reach them [I].
- Recommendation [I]: a native clock replaces `1105C8` first (ticks at 147,456,000 Hz, `110E58` kept); `110578` stays
  with the alarm comparator and interrupt until T2 is virtualised as a whole.

[F] The display scheduler and profiling timers are distinct. The main frame wait polls a field counter, while `1CDB60` measures elapsed work.

[I] Introduce a guest-time abstraction with field ticks, elapsed monotonic time and profiling time. In deterministic mode, derive it from the simulation scheduler. Preserve the observed ordering of clock reads and asynchronous completion before replacing the timers.

### 2.3 GS privileged registers, GIF and VSync

| Function | Unit | Sites and callers | Boundary | Current runtime |
|---|---|---|---|---|
| `100270` | Sony libgraph, graph reset | 4, `12B0E0`, `134610`, `135840`, `140590` | [F] CSR reset and subword accesses, interrupt removal, IMR setup, two tail calls to `104F60`. | Recompiled libgraph, `MEM`, `SC` |
| `100410` | Sony libgraph | 2, `12B000`, `134610` | [F] VIF1 FBRST/ERR, FIFO and GIF CTRL reset, VU control register 28. | `MEM`, `VIF`, `RT` |
| `100518` | Sony graph/kernel helper | 1, `100528` | [F] Syscall 128 in display environment construction. | [?] No explicit case 128 in numeric dispatcher |
| `100528` | Sony `sceGsSetDefDispEnv` | 10, `100E00`, `135CD0`, `140590` | [F] Builds the display environment. | Recompiled |
| `1008A0` | Sony `sceGsPutDispEnv` | 2, `101098`, `135CD0` | [F] Writes PMODE, SMODE2, DISPFB1/2, DISPLAY1/2, EXTBUF and BGCOLOR. | `MEM`, GS display state |
| `100D18` | Sony `sceGsPutDrawEnv` | 8, `101098`, `12B0E0`, `134F80` | [F] Polls and starts GIF DMA directly. CHCR store `@100DF0`. | `MEM`, `GS` |
| `101098` | Sony `sceGsSwapDBuff` | 2, both `134750` | [F] Applies the display and drawing environments. | Recompiled plus `MEM`, `GS` |
| `1010F8` | Sony VSync helper | 8, `12B0E0`, `134680`, `134F80`, `140590` | [F] Waits through `1057F0`/`105880` and reads CSR field state. | `MEM`, scheduler |
| `101190` | Sony graphics synchronization | 19, `120E80`, `12B0E0`, `134610`, `134750` | [F] Polls VIF1/GIF DMA, VIF1_STAT, GIF_STAT and VU busy state. | `MEM`, `VIF`, `VU` |
| `101C78` | Sony `sceGsSyncVCallback` | 1, `14A9F0` | [F] Removes and installs the cause 2 INTC callback. | `SC`, scheduler |
| `1057F0`, `105880` | Sony kernel | 1 each, `1010F8` | [F] Acknowledge and spin on INTC_STAT bit 2. Second path uses SetVSyncFlag. | `MEM` implements write-one-to-clear, scheduler sets the bit |
| `134750` | Game movie VBlank handler | 0 direct, registered by `1354E0` | [F] Reads CSR, swaps buffers and submits GIF chains. | EE interrupt dispatch and GS |
| `13E310` | Game frame presentation | 1, `1210E0` | [F] CSR, PMODE, SMODE2, BGCOLOR, EXTDATA/EXTWRITE-related display state, DISPFB1/2, DISPLAY1/2. Sends a display GIF packet. | `MEM`, `GS`, native presentation |
| `140590` | Game display setup | 3, `13E310`, `1402B0`, `140550` | [F] Selects graph mode, installs VBlank callback and builds display environments. | Recompiled plus libgraph |
| `15F648` | CRI `adx_mps2` worker | 0 direct, thread entry constructed in `15FCB0` | [F] Conditional BGCOLOR stores at `@15F6C4` and `@15F6D8`. [I] Diagnostic indication of worker activity. | `MEM` |

[F] The exact normal presentation stores in `13E310` are particularly useful when removing the GS.

| Instruction | Register |
|---|---|
| `13E8B8`, `13E8C0` | `12000000` PMODE |
| `13E8D0` | `12000020` SMODE2 |
| `13E8D8` | `120000E0` BGCOLOR |
| `13E8DC` | `120000D0` EXTWRITE |
| `13E8E4`, `13E8EC` | `12000090`, `120000A0` DISPFB2, DISPLAY2 |
| `13E8F4`, `13E914`, `13E954` | `12000070`, `12000080` DISPFB1, DISPLAY1 |

[F] `MEM` maintains GS privileged state and treats CSR specially. The Metal native presentation path in `gs/hw/gs_fast_own_class.inl` can produce the final image independently of normal GS rasterization. The guest still programs display state.

[I] The recommended presentation interface is `140590` for mode changes and `13E310` for the end of a rendered frame, with a separate native field scheduler. Preserve the movie display path until the movie replacement covers it.

### 2.4 VIF and packet-ring synchronization

| Function | Unit | Sites and callers | Boundary | Current runtime |
|---|---|---|---|---|
| `104870` | Sony VU/VIF initialization | 0 | [F] VIF0 MARK, ERR, FBRST, FIFO and VI28. | `MEM`, `VIF` |
| `1216F0` | Game VIF0 wait | 3, `141660`, `141880` | [F] Synchronizes DMA and polls VIF0_STAT. | `MEM`, `VIF` |
| `1398B0` | Game `Pes6GfxRing_Alloc` | 7, `142630`, `142690`, `1426C0`, `1435B0` | [F] Reads VIF1_MARK to determine when storage can be reused. | `MEM`, `VIF` |
| `139C70` | Game `Pes6GfxRing_Commit` | 1, `142630` | [F] Reads VIF1_MARK, commits tagged packets. | `MEM`, `VIF` |
| `139E40` | Game `Pes6GfxRing_Reset` | 0 | [F] Writes VIF1_MARK zero. | `MEM`, `VIF` |
| `144A90` | Game queue shutdown/drain | 1, `120E80` | [F] Waits on queue state and modifies GIF_STAT. | `MEM`, semaphore HLE |
| `144B50` | Game queue/interrupt setup | 1, `120E80` | [F] Installs D1 handler and modifies D_STAT and GIF_STAT. | `MEM`, interrupt HLE |

[F] The ring starts at `0x43C880`. Its MARKs implement storage lifetime. Removing VIF execution without replacing this completion signal can deadlock the allocator or allow the game to overwrite queued data.

[I] Replace MARK with monotonically increasing submission and completion numbers. A synchronous first implementation can complete work immediately once the renderer has copied everything needed from guest RAM. An asynchronous implementation needs explicit ownership of referenced geometry and texture data.

### 2.5 DMA and DMAC

#### Channel inventory

[F] `101EF8` indexes the ten-word array at `3711E0`. The table and the initialization mask at `3C3878` give the following mapping.

| Ch. | Base | Device | Reset mask | Confirmed clients |
|---:|---|---|---:|---|
| 0 | `10008000` | VIF0 | 1 | `121750`, `121670`, morph |
| 1 | `10009000` | VIF1 | 1 | `1217B0`, `144DF0`, `145200`, GS readback |
| 2 | `1000A000` | GIF | 1 | `121530`, `121490`, `100D18`, `134750`, `134F80` |
| 3 | `1000B000` | IPU → memory | 1 | Movie DMA |
| 4 | `1000B400` | Memory → IPU | 1 | Movie bitstream supply |
| 5 | `1000C000` | SIF0 | 0 | `1081C0`, kernel SIF chain initialization |
| 6 | `1000C400` | SIF1 | 0 | [I] SIF DMA transport, no confirmed independent game channel kick |
| 7 | `1000C800` | SIF2 | 0 | [?] Present in table, no confirmed client |
| 8 | `1000D000` | Scratchpad → memory | 1 | Model packets, morph, movie work |
| 9 | `1000D400` | Memory → scratchpad | 1 | VU0 result copy, model work, movie work |

[F] Channel offsets used include CHCR `+00`, MADR `+10`, QWC `+20`, TADR `+30`, ASR0/1 `+40/+50` and SADR `+80`.

#### SDK DMA primitives

| Function | Direct sites and callers | Operation |
|---|---|---|
| `101DA0` | 7, `102228`, `102290`, `102308` | [F] Wait for channel idle, recover through `102538`. |
| `101E10` | 1, `102500` | [F] Alternate channel wait. |
| `101E98` | 5, DMA send/receive helpers | [F] Converts guest pointers to DMA addresses, including scratchpad conventions. |
| `101EF8` | 10, `121530`, `121750`, `1217B0`, `134750`, `141470`, `141660`, `141880`, `144DF0` | [F] Resolve channel pointer. |
| `101F20` | 1, `12B000` | [F] Reset selected channels through the pointer table, clear D_STAT and configure D_CTRL. |
| `102000` | 1, `101F20` | [F] Read/write D_CTRL `E000`, D_PCR `E020`, D_SQWC `E030`, D_RBSR `E040`, D_RBOR `E050`. |
| `102210` | 0 | [F] Read and write D_STADR `E060`. |
| `102228` | 6, `121490`, `121670`, `134750`, `134F80`, `145200` | [F] `sceDmaSend`, source chain, CHCR `0x105`, store `@102280`. |
| `102290` | 4, `141470`, `141660`, `141880` | [F] `sceDmaSendN`, normal transfer, CHCR `0x101`, store `@1022F0`. |
| `102308` | 0 | [F] `sceDmaSendI`, interleave, store `@102368`. |
| `102380`, `1023C8`, `102448` | 0 each | [F] Receive variants, STR stores `@1023B8`, `@102434`, `@1024B8`. |
| `1024C8` | 14, `121490`, `121500`, `121670`, `1216F0`, model/morph functions | [F] `sceDmaSync`, tests STR or waits. |
| `102500` | 0 | [F] Alternate synchronization helper. |
| `102538` | 2, `101DA0`, `101E10` | [F] Stops channel with interrupts disabled, D_ENABLER/D_ENABLEW and CHCR manipulation. |

[F] These routines are recompiled Sony SDK code. They are not among the 105 generated SDK bindings. `MEM` implements the channel register semantics, packet traversal, VIF/GIF delivery, scratchpad DMA and completed DMA causes. `RT::drainCompletedDmacHandlers` forwards completed causes to the interrupt machinery.

#### Game DMA submission

| Function | Direct sites and callers | Operation |
|---|---|---|
| `121530` | 1, `120B20` | [F] Acquire GIF channel 2. |
| `121750`, `1217B0` | 1 each, `120B20` | [F] Acquire VIF0 and VIF1 channels. |
| `121490` | 1, `13E310` | [F] `Pes6Gif_Send`, waits and sends a GIF DMA chain at `@1214E0`. |
| `121500` | 1, `120E80` | [F] GIF DMA synchronization. |
| `121670` | 3, `141470`, `141660`, `141880` | [F] VIF0 DMA submission through `@1216C8`. |
| `142040` | 5, `1435B0`, `144200`, `144880` | [F] Writes D_STAT for D8/D9, programs MADR/QWC and starts normal DMA at `@142078`. |
| `1424E0` | 2, `1428B0`, `142ED0` | [F] Direct D8 transfer from scratchpad `+2000`. CHCR store `@14261C`. |
| `144DF0` | 1, `120B20` | [F] Initializes the DMA queue, channel pointers, synchronization objects and worker `145120`. |
| `144CA0` | 12, listed below | [F] `Pes6DmaQueue_Send`, enqueues a chain with interrupts masked. Calls `145200` when appropriate. |
| `145200` | 4, `144CA0`, `145050`, `145120`, itself | [F] Dispatches queued item kinds. Chain submission `@145288` calls `102228`. Also contains indirect calls at `145308` and `145324`. |
| `145020` | 0 direct, registered `@144B78` | [F] D1 interrupt handler. Calls `145050`. |
| `145050` | 1, `145020` | [F] Advances queue, releases storage and can start the next transfer. |
| `145120` | 0 direct, entry pointer at `144FD0` | [F] Worker waits on semaphores, dispatches DMA and releases packet storage. |
| `139150` | 2, `145050`, `145120` | [F] Packet-storage release path. |

[F] Every direct call to `144CA0` passes channel 1 as its first argument. The second argument is also 1 at all twelve sites.

| Caller | Instruction | Producer or role |
|---|---|---|
| `13BE40` | `13C134` | [F] Scene/frame GS commands |
| `13C290` | `13C30C` | [F] Alternate scene packet |
| `142630` | `142678` | [F] Model ring commit |
| `142A20` | `142A38` | [F] Static transfer packet at `3764A0` |
| `144860` | `144870` | [F] VU1 program upload chain at `3BF680` |
| `144BD0` | `144C7C` | [F] Queue control/synchronization packet |
| `147050` | `14711C` | [F] Texture-related packet |
| `153610` | `1536B8` | [F] GS state packet |
| `153710` | `1539F4` | [F] Texture/composite packet |
| `1CEC70` | `1CECA4` | [F] General graphics packet submission |
| `1E62E0` | `1E62F8` | [F] 2D-related submission |
| `1F5040` | `1F5080` | [F] Draw-list packet submission |

[I] `144CA0` is the narrowest general observation boundary for VIF1 work. It is too late to recover all high-level object information economically. Retain it as a compatibility and verification boundary while replacing the producers.

### 2.6 SIF and other EE registers

| Function | Unit | Sites and callers | Boundary and runtime |
|---|---|---|---|
| `1081C0` | Sony SIFCMD | 1, `108920` | [F] D_STAT bit 5, SIF0 CHCR at `1000C000`, `105740` SetDChain, DMAC handler `108728`. Normally bypassed by bound SIF initialization. |
| `108728` | Sony SIFCMD | 0 direct, registered by `1081C0` | [F] SIF DMA interrupt, `105750` and `ei`. `SIF`, `SC`. |
| `105760`, `105770` | Sony kernel | 8 and 7, `1081C0`, `108920`, `10E8C0` | [F] SIF SetReg/GetReg syscalls. `SC` → `K/Stubs/SIF.cpp`. |
| `108178`, `108190` | Sony SIFCMD | 1 from `108920`, 0 | [F] Software SIF register helpers. Bound by `HLE`. |
| `106DC0` | Sony TTY, `kputchar` | 3, `106EA8` | [F] Serial status and transmit at `1000F130`, `1000F180`. `MEM` register handling. |
| `108048` | SDK `printf` | 308 total, 54 classified game sites, e.g. `netlib:843E10` | [F] Bound host-side diagnostic output. Original TTY formatting code remains present. |

[I] Serial output can become a logging sink. The SIF hardware register dependency disappears with replacement of the remaining IOP consumers and SDK initialization.

---

## 3. Graphics producers

### 3.1 3D model path

[F] The call graph below is established by the direct calls, `ext/pes6decomp/config/symbol_addrs.txt`, `P/pes6_game_types.h`, `NATIVE` and the packet contents.

```text
120E80  RunFrame
  draw task -> 17B2C0  World_DrawTask
                 17B6B0  stadium/world
                   -> 142EC0 -> 142ED0
                   -> 1428B0
                   -> 142810 -> 143410
                 142E10  DrawSkinned
                   -> 141C90  BonePalette_Build
                   -> 142ED0  Model_Draw
                        -> 141470  morph preparation
                        -> 1424E0  scratchpad copy
                        -> 144470  model part iteration
                             -> 142090 -> 134120  cull
                             -> 1435B0  construct part
                                  -> 143EA0  material/kernel
                                  -> 146CF0  texture
                             -> 144880  scratchpad flush
                        -> 142630  ring commit
                             -> 144CA0 -> 145200 -> 102228
```

| Function | Sites and callers | Function of interest |
|---|---|---|
| `17B2C0` | 0 direct, draw task | [F] World model traversal. |
| `17B6B0` | 3, `17B1B0`, `17B2C0` | [F] World/stadium model dispatch. |
| `142E10` | 1, `17B2C0` | [F] Skinned model wrapper. |
| `141C90` | 1, `142E10` | [F] Computes view-space bone palette, 64 bytes per matrix. |
| `142EC0` | 4, `17B6B0`, `182620`, `select:93C620` | [F] Model draw wrapper, including an overlay caller. |
| `142ED0` | 2, `142E10`, `142EC0` | [F] Main model preparation and drawing. |
| `1428B0` | 1, `17B6B0` | [F] Parallel model draw path. |
| `142810` | 4, `17B6B0` | [F] Additional path using `143410`. |
| `144470` | 2, `1428B0`, `142ED0` | [F] Iterates parts, builds headers and shadow-view references, culls, calls part builder. |
| `143410` | 1, `142810` | [F] Alternate part-iteration route. |
| `142090` | 3, `143410`, `144470` | [F] Calls `134120` for bounds/clip work. |
| `1435B0` | 3, `@143514`, `@144734`, `@144764` | [F] Main per-part VIF1 chain builder. |
| `143EA0` | 1, `1435B0` | [F] Kernel choice, material register generation and texture binding. |
| `143C30`, `143D30` | 1 each, `1435B0` | [F] Additional material/pass paths, also call `146CF0`. |
| `143290` | 1, `1435B0` | [F] UV-related preparation. |
| `144920` | 7, `1435B0`, `143C30`, `143D30` | [F] Material/UV packet work. |
| `1440B0`, `1440C0`, `1440E0` | 2, 1, 6 | [F] Packet construction helpers. `1440E0` emits a REF-style tag with caller-supplied payload and VIF words. |
| `143550`, `144100` | 3 each, `143410`, `144470` | [F] Model header/control packets and guard-band state. |
| `144200`, `1443D0` | 3 each, `143410`, `144470` | [F] Prepares scratchpad-resident model and material work. |
| `144880` | 3, `143410`, `144470` | [F] Flushes scratchpad through D8. |
| `142630` | 4, `1427D0`, `1428B0`, `142ED0` | [F] Ring allocation, commit, queued submission. |
| `144860` | 1, `142A60` | [F] Submits the static VU1 microprogram chain. |

[F] `1435B0` handles a model in `a0`, a part in `a1` and a packet cursor in `a2`. The packet incorporates:

- [F] Header and vertex data, predominantly REF transfers.
- [F] Bone indices and palette addresses from `*(0x3E97FC)` and adjacent state.
- [F] Morph data from `*(0x4FDF04)`.
- [F] Lighting from `*(0x3E9808)+0x400` and the part record.
- [F] Texture/CLUT uploads and a material block containing GS A+D registers.
- [F] VIF commands that select the VU1 programs.
- [F] A scratchpad-size check at `1438B8` against 6,144 bytes, followed by the flush path at `143B64`.

[F] The VU1 upload at `3BF680` starts with an END tag and an MPG command. The first microprogram payload starts at `3BF698`. `GAME_INTERNALS.md` and `NATIVE_ROADMAP.md` record 15,816 bytes of microcode and 15 MPG blocks.

#### VU1 program inventory

[F] Program numbers below are VU program entry identifiers used in the renderer documentation and implementation, not EE code addresses.

| Entry | Purpose |
|---|---|
| `10` | Rigid model header and vertex format dispatch |
| `150` | Palette/skinned header and shadow-view setup |
| `60`, `70` | Lighting variants |
| `90` | UV transformation |
| `D0` | Standard projection, texturing, fog and output |
| `E0` | Back-face variant |
| `130` | Shadow output |
| `140` | Full clipping path |
| `80`, `A00`, `700`, `480`, `680` | [?] Additional entries recorded in earlier diagnostics, not fully classified |

[F] The current runtime processes VIF1 in `VIF`, VU1 in `VU`, XGKICK and GIF in the GS pipeline. `NATIVE` installs function hooks at `142ED0`, `142E10`, `142EC0`, `1428B0`, `143410` and `1435B0`.

[F] `P/pes6_native_objects.cpp` reads the model data directly and reproduces the relevant transformations. For accepted parts, the native path can suppress VU1 runs and insert native output at the appropriate point in the command stream. The packet currently supplies material state and ordering. `PES6_NATIVE_NOPACKET` suppresses some redundant payloads.

[F] Earlier measurements in `PORT_STATUS.md` §7 reported 1,034,524 parts in one match interval, of which 10,879 fell back to VU1. The principal residual case was stadium geometry requiring clipping. These are historical measurements, not measurements from this census.

[I] **Recommended cut:** replace `1435B0` with a native part submission taking the original model and part pointers, the computed palette, lighting, texture identity and render state. Preserve the enclosing culling and draw order initially. Remove `144470` and `143410` packet-specific work after the part interface can represent all passes.

### 3.2 VU0 deformation

[F] This is a separate processor dependency from normal VU0 arithmetic.

| Function | Sites and callers | Boundary |
|---|---|---|
| `1413B0` | 1, `120B20` | Initializes scratchpad-based work state, including `0x4FDF00`. |
| `141470` | 3, `142810`, `1428B0`, `142ED0` | Builds the VIF0 upload, references `3BDEC0`, invokes deformation paths and converts or transfers the result. |
| `141660` | 1, `141470` | Builds VIF0 UNPACK commands and `MSCAL 2`, synchronizes, transfers VU0 data and accumulates the morph. |
| `141880` | 1, `141470` | Alternate VIF0 path with `MSCAL 0` and D9/D8 transfers. |
| `121670`, `1216F0` | 3 each | VIF0 submission and wait. |
| `1032D8`, `1032E8` | 3, 6 | SDK packet initialization and tag handling. |
| `103340`, `1033D8`, `103448` | 2, 1, 3 | SDK VIF0 packet and DMA-tag helpers. |
| `1034A0`, `1034B8` | 5, 1 | SDK VIF command/payload helpers. |

[F] Key physical transfers:

| Instruction | Transfer |
|---|---|
| `1415E0` | `sceDmaSendN`, channel 8 |
| `1417A8` | Channel 9 from `11004000`, SADR `2000` |
| `1419B8` | Channel 9 from `11004000` |
| `141A18` | Channel 8 back to main memory |

[F] The deformation program receives V4-16 deltas and a scalar weight. The EE reads the resulting vectors and their indices from scratchpad, adds them to base vertices, converts them and supplies V3-32 geometry to the VU1 path. This sequence is also described in `PHASE2_STATUS.md`, session 38.

[F] `ps2_vif1_interpreter.cpp` contains the game's VIF0 UNPACK and MSCAL support despite its filename. `RT` supplies the microprogram hook. `MEM` explicitly supports DMA from a VU memory address into the scratchpad, with a PES6-specific explanatory comment.

[I] **Recommended cut:** initially replace `141660` and `141880` with CPU deformation functions. Preserve the result layout expected by `141470`. Later replace `141470` with a native vertex deformation pass integrated with the renderer.

[?] The complete set of deformation formats and all non-match callers still need validation, particularly editor-created models, faces and hands.

### 3.3 2D draw lists and GS command emitters

[F] The four draw layers occupy `0x52B170`, with 36-byte entries. The item callback is at `+8`, its argument at `+4`. `1EC140` calls the callback indirectly at `1EC2AC`.

| Function | Sites and callers | Responsibility |
|---|---|---|
| `1EC100`, `1EC110`, `1EC120`, `1EC130` | Draw-task wrappers | [F] Render layers 0, 1, 3, 2 respectively. |
| `1EC140` | 4, the four wrappers | [F] Sort lists, run draw callbacks, manage packet allocation and flush. |
| `1EC390` | 5, `1D9430`, `1E1BE0`, `1E5990`, `1EFB90`, `1F3BB0` | [F] Submit a draw item to a layer. |
| `1EC450` | 1, `1DB970` | [F] Layer-0 submission. |
| `1EC4C0` | 11, `1D83E0`, `1DB410`, `1DF8D0` | [F] Attach an item callback and argument. |
| `1EC540` | 12, `1D83E0`, `1DB410`, `1DF8D0` | [F] Allocate a draw-list item. |
| `1EC570`, `1EC650` | 1 and 3, `1EC140` and recursion | [F] Draw-list preparation and sorting. |
| `1F50A0` | 1, `1EC140` | [F] Packet allocation/start. |
| `1F5040` | 2, `@1EC26C`, `@1EC2F0` | [F] Ends the VIF packet and sends it through `144CA0`. |

[F] The seven principal item drawing functions are identified in `P/pes6_game_types.h` and wrapped in `P/pes6_hud.cpp` and `P/pes6_menus.cpp`.

| Draw callback | Item | Submission | Direct callers of callback |
|---|---|---|---|
| `1ECAA0` | Primitive list | `1EFB90` | 1, `1F23A0`, plus indirect list dispatch |
| `1DEA50` | Text object | `1E1BE0` | 1, `1F1C30`, plus indirect |
| `1D8750` | Sprite node | `1D9430` | 1, `1F0900`, plus indirect |
| `1E5970` | GS state object | `1E5990` | 1, `1F1510`, plus indirect |
| `1DB050` | Textured quad list | `1DB970` | 0 direct |
| `1F2110` | Generic node type 1 | `1F3BB0` | 0 direct |
| `1F0C50` | Generic node type 2 | [I] Shared generic-node machinery | 0 direct |

[F] Additional identified emitters include `1ED030`, the type-1 primitive emitter, `1EBF50`, coordinate conversion to GS fixed-point space, and `1EB5C0`/`1EB9B0`, sprite transformation paths.

[F] The packet stream beneath these callbacks is also used outside the normal four-layer rendering path.

| SDK/helper entry | Sites | Example callers | Role |
|---|---:|---|---|
| `102FD8`, `102FE8` | 4, 2 | `121590`, `1349C0`, `134F80` | GIF packet initialization |
| `103050`, `1030C8`, `103160` | 8, 3, 3 | `1349C0`, `13E310`, `13EB10` | GIF DMA tag construction |
| `1031F0`, `103208` | 10, 10 | `1349C0`, `134F80`, `13EB10` | GIF packet sections |
| `1032B0` | 133 | `1349C0`, `134F80`, `13C560`, `13EB10` | GIF register/payload output |
| `1034D0`, `1034E0` | 9, 13 | `13BE40`, `13C290`, `144BD0` | VIF packet setup/tag handling |
| `103538`, `103590`, `103628`, `103698` | 32, 3, 2, 9 | `103918`, `139F10`, `13A700`, `1F5040` | DMA tag variants |
| `1036F0`, `103748` | 22, 22 | `139F10`, `13A250`, `13A700` | DIRECT-related packet sections |
| `103778`, `103790` | 23, 23 | `103918`, `139F10`, `13A250` | Packet section helpers |
| `103838`, `103850` | 1, 3 | `103918`, `1036F0`, `103B00` | Packet space and stream management |
| `1038D0` | 23 | `103918`, `13A700`, `13BE40`, `1F50A0` | Append a word |
| `1038E8` | 268 | `139F10`, `13A250`, `1CF0A0`, `1D8750` | Append GS A+D |
| `103918` | 1, `13DF00` | | GS transfer packet helper |

[F] The complete direct caller-function set of `1038E8` is:

| Group | Functions |
|---|---|
| SDK | `103918` |
| Game scene/state | `139F10`, `13A250`, `13A700`, `13AE70`, `13B0D0`, `13B850`, `13BE40`, `13C560`, `13D840`, `153610` |
| Game graphics | `1CEAB0`, `1CEDC0`, `1CF0A0`, `1CF3F0`, `1CF7D0`, `1CFBB0`, `1CFEC0`, `1D01C0`, `1D04D0`, `1D07E0`, `1D0A30`, `1D0C40`, `1D0E80`, `1D1080`, `1D13D0`, `1D1670`, `1D1870`, `1D1CB0`, `1D2030`, `1D2470`, `1D27E0`, `1D2B20`, `1D2DB0`, `1D4260` |
| UI and nodes | `1D8750`, `1E5810`, `1F0D10`, `1F2C40` |

[F] There are 264 game-originating calls to this A+D helper. The other four originate in the SDK packet helper.

[F] Additional packet submission exists through `1CEC70` (44 sites, including `17B2C0` and `184200`) and `1E62E0` (one site, `1E5420`). These require coverage beyond the seven primary draw item functions.

[F] The current HUD and menu layers intercept packet generation around the draw callbacks and `1F5040`. The Metal backend can render selected content into native targets, but the game still maintains draw lists and writes command data.

[I] **Recommended cut:** preserve sorting and item lifetime at `1EC140`. Replace its seven callback families with native sprite, quad, text and state operations. Use `1F5040` as the flush/barrier interface. Inventory the remaining `1CEC70` and scene/state packets before deleting general GIF DIRECT handling.

### 3.4 Texture uploads and GS memory management

| Function | Sites and callers | Role |
|---|---|---|
| `138C00`, `138C10` | 2, 7 | [F] Texture-related wrappers, including `1CE940`, `1CEA10`, `153710`. |
| `138C70` | 2, the preceding wrappers | [F] Texture binding and packet preparation. |
| `138F00` | 6, `146040`, `1473A0`, `147610`, `149E40` | [F] `Pes6GsPacket_AppendImageUpload`. Builds BITBLTBUF, TRXPOS, TRXREG, TRXDIR, IMAGE tag and data REF. |
| `145380`, `145CF0` | [F] Named cache invalidation entries | Invalidate texture cache state, locked and unlocked variants. |
| `145440`, `145460`, `145480`, `145490` | [F] Named accessors | Obtain CLUT, pixels, cache key and PSM. |
| `1454C0` | 165, `138C70`, `146CF0`, `147140` | [F] Frequently used texture/cache operation. |
| `145FD0` | 1, `138C70` | [F] Calls `146040`. |
| `146040` | 1, `145FD0` | [F] `Pes6TexCache_Bind`, checks resident slots and produces TEX0, uploads on miss. |
| `146CF0` | 3, `143C30`, `143D30`, `143EA0` | [F] Model-material texture binding and upload path. |
| `149530`, `145D70` | 1 each, `146CF0` | [F] Cache/transfer work for model textures. |
| `1493F0` | 9, `147CE0`, `147D10`, `147D40` | [F] Texture cache lookup. |
| `146E90` | 3, `145D70`, `149530` | [F] Builds additional transfer packets. |
| `147D40`, `147D70`, `147DA0` | 6, 5, 2 | [F] Cache-list operations used from `138C70`, `146CF0` and related functions. |
| `147050` | 0 direct | [F] Calls `147140`, builds and submits a VIF1 texture packet. |
| `147140` | 1, `147050` | [F] Calls upload builders `1473A0`, `147610`. |
| `1473A0`, `147610` | 1 each, `147140` | [F] Call `138F00`. |
| `149E40` | 1, `149E10` | [F] Additional upload producer. |
| `13DF00` | 1, `13DEC0` | [F] Uses SDK transfer builder `103918`. |

[F] Two important cache structures are the 24-byte VRAM slots at `507A90` and the cache list at `50AD90`. The former is associated with `146040`, the latter with the 3D path through `146CF0` and `1493F0`.

[F] The native renderer still consumes material and texture state derived from GS packets. `GS_OFF.md` §9–11 describes the existing native texture recognition and GPU retention, while `gs_cpu_backend.cpp` and `ps2_gs_memory.cpp` still implement GS storage and transfer semantics.

[F] The earlier packet census in `PORT_STATUS.md` measured 31,331 texture/CLUT QWC per field out of 40,405 remaining part-packet QWC with NOPACKET enabled. In that run, texture data accounted for approximately 78% of the remaining part stream.

[I] **Recommended cut:** start at both `146CF0` and `146040`. Produce native texture handles from the original image, palette, format, dimensions and generation. Preserve GS-style partial updates, CLUT changes and render-to-texture identity explicitly. Retain `138F00` as a compatibility fallback until the independent upload producers are covered.

### 3.5 GS local-to-host transfers

[F] Readback is a real game dependency, independent of whether the normal picture is rasterized by the emulated GS.

| Caller | Calls | Instruction addresses | Upstream caller |
|---|---:|---|---|
| `1480E0` | 2 | `14837C`, `148494` | `147FE0` |
| `152420` | 1 | `1525F8` | `153A20` |
| `1526B0` | 2 | `1528F4`, `1529F4` | `260CB0` |

[F] All five call `1014A8`, the store-image packet setup function, followed by `1015E8` (`sceGsExecStoreImage`). The latter accesses D1 registers, VIF1 status/FIFO, GIF CTRL, GS CSR and BUSDIR. It calls the IMR kernel wrappers at `105680` and `1056A0`.

[F] Particularly useful instruction addresses are:

- `1018AC` — starts the normal-direction setup transfer on D1.
- `101950` — changes BUSDIR.
- `101A54` — starts reverse-direction D1 DMA with CHCR `0x100`.
- `101A08`, `101C1C` — additional BUSDIR stores on recovery/completion paths.

[F] `MEM` has explicit reverse-direction D1 recognition using `m_gsReadbackCallback`. The GS backend provides data from the emulated VRAM representation. `GS_OFF.md` documents the problems caused by reading pages whose GS rasterization was skipped.

[?] The precise screen or data product requested by each of the five sites has not been established here.

[I] **Recommended cut:** replace `1015E8` with an explicit readback of a named native surface or texture, initially preserving the exact transfer packing. Classify the three callers before replacing each with a higher-level operation.

---

## 4. Scratchpad and uncached memory

[F] The scratchpad is used both as a processor-visible buffer and as a DMA endpoint. The game also uses uncached main-memory aliases, including `0x20000000 | address`.

| Function | Sites and callers | Use |
|---|---|---|
| `100D18`, `1015E8` | 8, 5 | [F] Detect scratchpad pointers when constructing DMA addresses. |
| `1413B0` | 1, `120B20` | [F] Initializes scratchpad work pointer. |
| `141470` | 3, model draw paths | [F] Intermediate vertex data at scratchpad base. |
| `141660`, `141880` | 1 each, `141470` | [F] VU0 result copies and indexed deformation work. |
| `1424E0` | 2, `1428B0`, `142ED0` | [F] Scratchpad `+2000`, uncached destination and D8 transfer. |
| `1426C0` | 2, `1428B0`, `142ED0` | [F] Initializes graphics cursors with `70002000` and `70001E80`. |
| `143410`, `144470` | 1, 2 | [F] Build packet headers from `70000000`. |
| `1435B0` | 3 | [F] Computes cursor offset, checks 6 KiB threshold, writes D8 SADR and flushes to the ring. |
| `143C30`, `143D30`, `143EA0` | 1 each | [F] Read material work through scratchpad pointer globals. |
| `144200` | 3 | [F] D9/D8 transfers and scratchpad work near offsets `3000–3DE0`. |
| `1443D0` | 3 | [F] Writes prepared state through scratchpad pointer at `3E7444`. |
| `144880` | 3 | [F] Final D8 transfer. |
| `1D9E40` | 1, `1D9B80` | [F] Scratchpad workspace, copy/decompression helper `14AD10`. |
| `1E14C0` | 1, `1E06D0` | [F] Scratchpad allocation and temporary graphics/resource processing. |
| `1E1DC0` | 1, `1E1C80` | [F] Scratchpad temporary buffer. |
| `258720` | 1, `258470` | [F] Scratchpad byte processing and copies. [?] Exact resource format. |
| `title:8FAE48` | 2, `title:8FAF18`, `title:8FBD68` | [F] Assigns MPEG work buffers at `70000000`, `+1800`, `+1B00`, `+3300`, `+3600`. |
| `title:8F8BB8`, `title:8FC218` | 1, 2 | [F] D9 and D8 transfers for movie processing. |

[F] The initialized resident pointer globals `3E743C`, `3E7440`, `3E7444` contain `70003800`, `70003000`, `70003000`. Loads through `$gp` are therefore sufficient to access scratchpad without constructing a scratchpad literal locally.

[F] A separate example of a false positive is `title:8FCDE8`: `0x700003FF` is written into IPU_CMD. It is a command word, not a dereferenced scratchpad address.

[F] `MEM` manages scratchpad storage, aliases and DMA. The program also invokes explicit cache management around many buffer operations.

[I] Replace graphics and MPEG scratchpad areas with aligned temporary buffers owned by each subsystem. Preserve overlapping lifetimes until the relevant D8/D9 transfers have been removed. The smaller resource-processing callers can then use ordinary temporary allocations.

---

## 5. EE syscalls and privileged instructions

### 5.1 Syscall census

[F] All 168 mapped resident `syscall` instructions have an immediately preceding `addiu v1,zero,imm`. All use an encoded syscall field of zero. The actual syscall number therefore comes from `$v1`.

[F] Generated code calls `runtime->handleSyscall(rdram, ctx, 0)`. `RT::handleSyscall` obtains register 3 and invokes `K/Syscalls/Dispatcher.cpp`. Unrecognized numbers reach the runtime's TODO path.

[F] The regular kernel stub bank starts at `104F40`. Some function-map records combine several stubs. The following tables use the actual individual stub entry, normally four bytes before its `syscall`.

**Numbers in the syscall tables are decimal.** Negative numbers are signed immediates.

### 5.2 Kernel calls with direct callers

| Entry | No. | Operation | Direct sites and example callers | Runtime |
|---|---:|---|---|---|
| `100008` | 60, 61 | [F] SetupThread, SetupHeap at `1001C8`, `1001E4` | ELF entry | `SC/System.cpp` |
| `100218` | 35 | [F] ExitThread at `100224` | 2, `1C02D8`, `1C1AF8` | `SC/Thread.cpp` |
| `100518` | 128 | [?] Graph configuration helper | 1, `100528` | No explicit dispatcher case |
| `104F60` | 2 | [F] SetGsCrt / GsSetCrt | 2, `100270` | `SC/System.cpp` |
| `104F80` | 4 | [F] Exit mapped to ExitThread | 1, `10FAD8` | `SC` |
| `104FA0`, `104FB0` | 6, 7 | [I] Kernel execution/load paths | 1 each, `10FA90`, `10FA20` | [?] No explicit numeric cases |
| `105010`, `105020` | 13, 14 | [?] SDK kernel management | 4, 1, `10EBA0`, `10EC00` | No explicit numeric cases |
| `105040`, `105050` | 16 | [F] AddIntcHandler variants | 6, 1, `101C78`, `12A7C0`, `1354E0`, `10FD30` | `SC/Interrupt.cpp` |
| `105060` | 17 | [F] RemoveIntcHandler | 5, `100270`, `101C78`, `135370` | Interrupt HLE |
| `105070`, `105080` | 18 | [F] AddDmacHandler variants | 3, 2, `1081C0`, `1354E0`, `144B50`, `title:8FCCD8`, `title:8FCE98` | Interrupt HLE |
| `105090` | 19 | [F] RemoveDmacHandler | 5, `108440`, `12A6D0`, `135370`, `title` | Interrupt HLE |
| `1050A0`, `1050B0` | 20, 21 | [F] EnableIntc, DisableIntc | 1 each, `105EA8`, `105E40` | Interrupt HLE |
| `1050C0`, `1050D0` | 22, 23 | [F] EnableDmac, DisableDmac | 1 each, `105F78`, `105F10` | Interrupt HLE |
| `1050E0` | 252 | [F] SetAlarm alias | 2, `https:C01A70`, `https:C235F0` | `SC` |
| `105100–105130` | −26 to −29 | [F] Interrupt-context enable/disable INTC and DMAC | 1 each, wrapper entries `105FE0`, `106000`, `106020`, `106040` | Interrupt HLE |
| `105160` | 32 | [F] CreateThread | 29, `106138`, `113368`, `12AE10`, `1354E0` | `SC/Thread.cpp` |
| `105170` | 33 | [F] DeleteThread | 25, `115658`, `12AFA0`, `135370` | Thread HLE |
| `105180` | 34 | [F] StartThread | 1, `1064A0` | Thread HLE |
| `1051A0` | 36 | [F] ExitDeleteThread | 10, `113368`, `15F450`, `15F4A8` | Thread HLE |
| `1051B0` | 37 | [F] TerminateThread | 22, `115658`, `12AFA0`, `135370` | Thread HLE |
| `1051F0` | 41 | [F] ChangeThreadPriority | 29, `106138`, `113368`, `12AFD0` | Thread HLE |
| `105210` | 43 | [F] RotateThreadReadyQueue | 6, `106060`, `135350`, `135830`, `135840` | Thread HLE |
| `105250` | 47 | [F] GetThreadId | 25, `106138`, `116CC0`, `12AFD0` | Thread HLE |
| `105260` | 48 | [F] ReferThreadStatus | 9, `1064A0`, `15F998`, `15FA00` | Thread HLE |
| `105270` | −49 | [F] iReferThreadStatus | 1, `15F948` | Thread HLE |
| `105280` | 50 | [F] SleepThread | 12, `109998`, `15F9E8`, `https:C01A70` | Thread HLE |
| `105290` | 51 | [F] WakeupThread | 10, `106060`, `15F998`, `160150` | Thread HLE |
| `1052A0` | −52 | [F] iWakeupThread | 1, `106228` | Thread HLE |
| `1052D0`, `1052E0` | 55, −56 | [F] SuspendThread variants | 2, 1, `106060`, `15FA68`, `106340` | Thread HLE |
| `1052F0` | 57 | [F] ResumeThread | 1, `15FA00` | Thread HLE |
| `105340` | 62 | [F] EndOfHeap | 1, `105A60` | `SC/System.cpp` |
| `105360` | 64 | [F] CreateSema | 62, `106138`, `12A7C0`, `12AF40`, `138120` | `SC/Sync.cpp` |
| `105370` | 65 | [F] DeleteSema | 136, `106138`, `12AD80`, `137610`, `144DB0` | Sync HLE |
| `105380` | 66 | [F] SignalSema | 176, `109A48`, `12ADE0`, `137170`, `145120` | Sync HLE |
| `105390` | −67 | [F] iSignalSema | 25, `106228`, `12AC50`, `12ACD0`, `2CE0B0` | Sync HLE |
| `1053A0` | 68 | [F] WaitSema | 144, `106060`, `12AD50`, `144A90`, `145120` | Sync HLE |
| `1053B0` | 69 | [F] PollSema | 41, `113868`, `113B88`, `113E88` | Sync HLE |
| `1053C0` | −70 | [F] iPollSema | 4, `12AC50`, `12ACD0` | Sync HLE |
| `1053D0`, `1053E0` | 71, −72 | [F] ReferSemaStatus variants | 6, 3, `12A750`, `12A740`, `https` | Sync HLE |
| `105400`, `105410` | 74, 75 | [F] Set/GetOsdConfigParam | 2, 10, `10F798`, `2D9640`, `2D96C0` | `SC/System.cpp` |
| `1055E0` | 100 | [F] FlushCache | 49, `100008`, `134F80`, `140590`, `1FCEE0` | Cache HLE |
| `105630` | 107 | [?] Reboot-related kernel operation | 1, `10E8C0` | No explicit numeric case |
| `105670` | 111 | [F] GetOsdConfigParam2 | 3, `2D9790`, `2D97F8`, `2D9860` | System HLE |
| `105680` | 112 | [F] GsGetIMR | 1, `1015E8` | System HLE |
| `1056A0` | 113 | [F] GsPutIMR | 3, `100270`, `1015E8` | System HLE |
| `1056D0` | 115 | [F] SetVSyncFlag | 1, `105880` | `SC`, scheduler |
| `105700` | 118 | [F] sceSifDmaStat | 8, `111990`, `112E30`, `1360F0` | Bound SIF HLE |
| `105720` | 119 | [F] sceSifSetDma | 11, `108570`, `16DA08`, `255BA0` | Bound SIF HLE |
| `105730` | −119 | [F] isceSifSetDma | 1, `108570` | Bound SIF HLE |
| `105740`, `105750` | 120, −120 | [F] SetDChain variants | 1 each, `1081C0`, `108728` | SIF HLE |
| `105760`, `105770` | 121, 122 | [F] SIF SetReg/GetReg | 8, 7 | SIF HLE |
| `105780` | 123 | [?] SDK shutdown path | 1, `10FB00` | No explicit numeric case |
| `105790` | 124 | [F] Deci2Call | 12, `106640`, `106688`, `1066B0` | `SC/Deci2.cpp` |
| `1057C0` | 127 | [F] GetMemorySize | 1, `10EE78` | System HLE |
| `1057D0` | 130 | [F] InitTLB | 1, `10EE78` | System HLE |

[F] The following additional syscall instructions occur outside the regular stub bank.

| Entry or containing function | Numbers and locations | Direct callers |
|---|---|---|
| `106228`, `106340` | −47 at `106238`, `106350`, GetThreadId | 3 including `109218`, `15F948`, `https:C01A70`; 0 |
| `10EC88`, `10ECD0`, `10ECE0` | 90 Copy, 91 GetEntryAddress, 116 SetSyscall | 1, 2, 4, all from `10ECF0` |
| `10ECF0` | 85, −85 at `10EDBC`, `10EDCC` | 1, `10F6D8` |
| `10EDD8` | 86 at `10EDDC` | 5, including `10EDE8`, `10EEB8` |
| `10EDE8` map record | −86, 87, −87, 88, −88, 89 at `10EE1C–10EE6C` | 0 direct at individual stubs |
| `10F0C0` map record | −84 at `10F1D8` | 0 direct |
| `10F4F8` | 90 Copy | 1, `10F590` |
| `10F580` | 131 FindAddress | 4, `10F5C8` |
| `10F6C8` | 116 SetSyscall | 2, `10F5C8` |
| `10F730`, `10F740`, `10F788` | 116, 90, 91 | 3, 1, 1, `10F800` |
| `10F8B0`, `10F8F0` | 90, 116 | 4, 1, `10F900` |
| `10FB50`, `10FB60`, `10FBA8` | 116, 90, 91 | 3, 2, 1, `10FBB8` |

[?] The numeric dispatcher maps several `0x50–0x5A` numbers to event-flag operations. The linked kernel initialization code also contains patch and compatibility machinery. The intended meaning of all secondary stubs in that machinery should be confirmed before treating every one as a genuine game event-flag dependency.

### 5.3 Linked syscall stubs with no direct calls

[F] These individual entries have zero direct incoming calls in the mapped code. Their numbers are included to distinguish linked SDK coverage from requirements demonstrated by a direct caller.

| Entries | Syscall numbers, in address order |
|---|---|
| `104F40`, `104F50`, `104F70`, `104F90` | 0, 1, 3, 5 |
| `104FC0–105000` | 8, 9, 10, 11, 12 |
| `105030`, `1050F0`, `105140`, `105150` | 15, 253, −254, −255 |
| `105190`, `1051C0`, `1051D0`, `1051E0` | 35, −38, 39, 40 |
| `105200`, `105220`, `105230`, `105240` | −42, −44, 45, −46 |
| `1052B0`, `1052C0`, `105300`, `105310` | 53, −54, −58, 59 |
| `105320`, `105330`, `105350`, `1053F0` | 60, 61, 63, 73 |
| `105420–105450` | 76, 77, 78, 79 |
| `105460–105500` | 80, 81, 82, −83, 84, −85, 86, 87, −88, 89, −90 |
| `105510–105590` | 91, 92, −92, 93, −93, 94, −94, 95, −95 |
| `1055A0–1055D0` | 96, 97, 98, 99 |
| `1055F0–105620` | 102, −103, −104, −106 |
| `105640–105660` | 108, 109, 110 |
| `105690`, `1056B0`, `1056C0` | −112, −113, 114 |
| `1056E0`, `1056F0`, `105710` | 116, 117, −118 |
| `1057A0`, `1057B0` | 125, 126 |

[F] This includes unused variants of thread, semaphore, event-flag, cache, interrupt and SIF operations. It also includes ResetEE and various system-management calls.

[I] Do not implement all of these simply because the stubs are linked. Resolve address-taken uses and any outstanding runtime observations first.

### 5.4 Kernel initialization, copied code and newlib

[F] The resident startup path calls `10F6D8` from `_start`. Its direct callees include `10F488`, `10F5C8`, `10FBB8`, `10FD30`, `10FF70`, `106138`, `10F800`, `10ECF0` and `1113F0`.

| Function | Sites and callers | Platform work |
|---|---|---|
| `10F5C8` | 1, `10F6D8` | [F] Kernel pattern scan and patch. Overridden by `HLE` to return zero. |
| `10ECF0` | 1, `10F6D8` | [F] References `3713B8` and kernel destination `80075000`, Copy, SetSyscall, flushes. |
| `10F800` | 1, `10F6D8` | [F] References `371A28` and `80074000`, kernel installation and flushing. |
| `10FBB8` | 1, `10F6D8` | [F] Alarm initialization, references `3721F0` and `80076000`. Bound by `HLE`. |
| `10F900` | 3, `10FA20`, `10FA90`, `10FB00` | [F] Further kernel copy/registration helpers. |
| `10EE78`, `10EEB8` | 1 each, `10FA18`, `10EE78` | [F] Memory-size and TLB initialization, privileged register writes. |
| `10FA90` | 1, `connect:AE2790` | [F] Kernel execution path ending in syscall 6. |
| `105A60` | 1, `1C7380` | [F] Heap helper using COP0 Status, interrupt masking and EndOfHeap. |
| `1C7380` | 5, `1C2820`, `1C3C00` | [F] newlib `_sbrk_r`, bridges to the kernel heap. |
| `1CD540` | 1, `1C7AA0` | [F] newlib `_write_r` → SDK `105928` → TTY helpers `106D00`, `106AB8`. |

[F] The otherwise excluded resident data area contains real machine code. Examples include TLB-writing and probing sequences beginning around `371450`, `37148C`, `3714D4`, `371510`, `3715C0`, `371658`, and exception/interrupt sequences around `372828–3728BC`.

[F] These instructions explain much of the difference between the broad opcode census and the mapped-function census. They are not ordinary game functions at those resident addresses.

[I] Replace the SDK boot sequence with explicit host startup once its observable initialization results are known. Provide heap limits and allocation through the guest memory abstraction until pointers and structures have been converted to native representations.

### 5.5 COP0, interrupt instructions and cache operations

[F] The mapped resident functions contain 33 `mfc0`, 11 `mtc0`, 23 `ei`, three `di`, four `eret`, 17 `cache`, 65 `sync` and 19 `sync.p` instructions. `title` adds four `ei` and six `sync`.

| Functions | Sites and callers | Privileged access |
|---|---|---|
| `100008` | ELF entry | [F] `ei`, `sync.p`. |
| `105A60` | 1, `1C7380` | [F] Status reads, `di`, two `ei`, heap critical section. |
| `105BB0` | 2, `105C58`, `105CD8` | [F] Four cache instructions, two COP0 register 28 reads. |
| `105C58` | 21, `111990`, `1480E0`, `14AAB0`, `1EC140` | [F] `SyncDCache`, COP0 Status. |
| `105CF0` | 2, `105D98`, `105E18` | [F] Four cache instructions, two register 28 reads. |
| `105D98` | 6, `1391A0`, `15B6D0`, `16E350`, `16E570`, `16F0C8` | [F] `InvalidDCache`, COP0 Status. |
| `105E30` | 1, `1064A0` | [F] Status read. |
| `105E40`, `105EA8` | 5, 8 | [F] Status reads in DisableIntc/EnableIntc. |
| `105F10`, `105F78` | 5, 6 | [F] Status reads in DisableDmac/EnableDmac. |
| `1063D8` | 13, `109B50`, `113D78`, `21CA90` | [F] Status read in `DelayThread`. |
| `106618` | 0 direct, pointer in `1063D8` | [F] `ei` in delay callback. |
| `108728`, `10A1A0`, `1117A0` | 0 direct, callbacks installed by `1081C0`, `10A1E8`, `1117E8` | [F] `ei` in SIF, FILEIO and pad-related completion paths. |
| `108870` | 40, `108570`, `1092A8`, `1097D0` | [F] Nine cache instructions and synchronization barriers. Bound `sceSifWriteBackDCache`. |
| `10EEB8` | 1, `10EE78` | [F] Two writes of COP0 Wired, register 6. |
| `10F0C0` map record | 0 direct | [F] Status, Cause, EPC, BadVAddr and register 23, three exception returns. |
| `10F420` | 93 total, 29 game | [F] `DIntr`, two Status reads, `di`, `sync.p`. |
| `10F470` | 105 total, 28 game | [F] `EIntr`, Status read and `ei`. |
| `10FC90` | 3, `10FD00/10/20` | [F] Privileged timer writer, Status reads/writes, ErrorEPC write and `eret`. |
| `1102D0` | Registered by `10FD30` | [F] Timer interrupt, `ei`. |
| `12AC50`, `12ACD0` | Registered by `12A7C0` | [F] Game INTC handlers, `ei`. |
| `134700`, `134750` | Registered by `1354E0` | [F] Movie DMA/VBlank handlers, one and two `ei` respectively. |
| `145020` | Registered by `144B50` | [F] DMA queue completion, `ei`. |
| `14A890`, `14A960` | 3, 5, including `155A30`, `155A60`, `17FFE0`, `17FFF0` | [F] Callback-table modifications, one and two `ei`. |
| `14AA30` | Registered by `14A9F0` | [F] Main field callback, `ei`. |
| `155D00` | Registered through `155A30`/`155AA0` | [F] CRI callback, `ei`, calls `1607F8`. |
| `253750` | Function pointer in `26E9C0`, `26ED70` | [F] Game audio completion code, two `ei`. |
| `2DAF48` | Callback supplied by `2DB028` | [F] SDK network completion, `ei`. |
| `title:8FD370`, `title:8FD4B8` | Registered by `title:8FCCD8`, `title:8FCE98` | [F] Movie D3 and D4 handlers, two `ei` each. |

[F] `10F420` generated code reads `ctx->cop0_status` and clears bit `0x10000` for DI. Generated cache operations inspected at `105BB0` are explicitly emitted as ignored cache instructions. The runtime represents the other relevant processor and kernel state in `RT`, `MEM`, `K/EeScheduler.cpp` and `SC`.

[F] There are 24 game-originating calls to `FlushCache`, 14 to `SyncDCache` and one to `InvalidDCache`. Examples include graphics buffer preparation, SIF uploads, title movie DMA and overlay installation.

[I] The native replacement must preserve ordering, exclusivity and memory lifetime. It should not reproduce cache-line operations on ordinary coherent host RAM. A real graphics API upload or mapped-buffer flush remains necessary where required by the host API.

### 5.6 Other processor traps

[F] The mapped resident text contains 117 `break` instructions. Of these, 116 encode break code 7. The exceptional one is at `10F418`. `title` contains another three code-7 breaks.

[I] The code-7 cases are consistent with compiler-generated arithmetic checks. They do not establish another hardware service.

[F] `RT::handleBreak` and `RT::handleTrap` raise COP0 exceptions. These paths need a defined failure policy if the EE CPU context is removed.

---

## 6. VU0 control and arithmetic

### 6.1 COP2 control register access

[F] Resident code contains 60 `cfc2`, 41 `ctc2`, one `vcallmsr` and zero `vcallms`. The sole `vcallmsr` is in SDK code. No confirmed corresponding control instructions occur in the offline overlays.

| Functions | Sites and callers | Control use |
|---|---|---|
| `100410` | 2, `12B000`, `134610` | [F] Read/write VI28, VU reset/control. |
| `101190` | 19 | [F] Three reads of VI29, VU busy/status. |
| `1025E8` | 2, `1027A8`, `102918` | [F] Read VI29. |
| `102600` | 1, `12B000` | [F] Read/write VI28. |
| `102618`, `1026C8`, `1026F8` | 0 direct each | [F] VI28 control manipulation. |
| `102748` | 2, `102618`, `102678` | [F] Read VI29. |
| `102788` | 1, `102678` | [F] Write VI27/CMSAR0 and execute `vcallmsr` at `102794`, in the return delay slot. |
| `102798` | 1, `102678` | [F] Read VI26/TPC. |
| `1027A8` | 0 direct | [F] 22 control reads, VI0–15, 16, 17, 18, 20, 21, 22. |
| `102918` | 0 direct | [F] 21 control writes, VI0–15, 16, 18, 20, 21, 22. |
| `102A80` | 2, `102D00`, `102E90` | [F] `sceVuCheckBusy`, VI29. |
| `102AB0`, `102AF0` | 9, 10 | [F] SDK VU memory helpers, save/restore VI1 around access. |
| `102B38` | 1, `12B000` | [F] VI28 control. |
| `102B50`, `102C00`, `102C30` | 0 direct each | [F] VI28 control, including VU1 debug/trigger helpers. |
| `102C80` | 2, `102B50`, `102BB0` | [F] VI29. |
| `102CC8` | 1, `102BB0` | [F] `sceDevVu1Exec`, VI31/CMSAR1 write. |
| `104738`, `104780`, `1047E0` | 0 direct each | [F] Read/write VI16/STATUS. |
| `104870` | 0 direct | [F] VI28 and VIF0 reset. |
| `12B980` | 3, `19ABD0`, `19C240`, `19D380` | [F] Read VI22/Q at `12BA48`. |
| `134120` | 1, `142090` | [F] Eight VI18/CLIP reads during model culling. |
| `140F40` | 16, `1CF0A0`, `1CF3F0`, `1CF7D0` | [F] Writes VI21/I at `140F9C`. |
| `1420F0` | 2, `1428B0`, `142ED0` | [F] VI18/CLIP. |
| `143040` | 1, `1A6B10` | [F] VI18/CLIP. |

[F] The generated `102788` implementation stores `ctx->vu0_cmsar0` and invokes `runtime->vu0StartMicroProgram`. Its immediate caller `102678` has zero direct callers. Similarly, the SDK route to `102CC8` has no demonstrated game caller.

[F] The game-specific Q, I and CLIP accesses are coupled to vector arithmetic. They can be removed with the corresponding math rewrite. The physically significant VU0 microprogram dependency is the VIF0 morph route in §3.2.

### 6.2 VU0 macro arithmetic by module

[F] Counts from `work/code_census.json`. The original census's `cop2_vu0_macro` field includes the resident `vcallmsr`. Subtracting that instruction leaves 1,823 resident arithmetic-class instructions under the same decoding rule.

| Image | Macro-class words | Arithmetic excluding micro launch |
|---|---:|---:|
| main | 1,824 | 1,823 |
| training_challenge | 93 | 93 |
| enter | 9 | 9 |
| game | 56 | 56 |
| select | 4 | 4 |
| training_common | 116 | 116 |
| https | 43 | [?] 43 syntactic matches |
| memorycard, netlib, training_explanation, training_situation, select1, formation, bootset, result, ending, training_free, mc_conv, league_common, defaultdataset, lobby, leaguecup, masterleague, connect, edit, ime | 0 each | 0 each |

[F] Total excluding `https` and the single micro launch is **2,101 arithmetic-class instructions**.

[I] Ordinary vector arithmetic should remain CPU-side code. It can be translated to native math or SIMD independently from removing VU microprogram execution.

---

## 7. EE scheduling, synchronization and interrupts

### 7.1 Game-facing primitives

[F] The large number of SDK-internal semaphore calls overstates the number of game-facing interfaces.

| Interface | Game-originating sites | Examples |
|---|---:|---|
| `105160` CreateThread | 5 | `12AE10`, `12AED0`, `1354E0` twice, `2CDF80` |
| `1064A0` StartThread wrapper | 5 | `12AE10`, `12AEA0`, `1354E0` twice, `2CDF80` |
| `105170` DeleteThread | 3 | `12AFA0`, `135370` |
| `1051B0` TerminateThread | 3 | `12AFA0`, `135370` |
| `1051F0` ChangeThreadPriority | 2 | `12AFD0`, `2CDF80` |
| `105210` RotateThreadReadyQueue | 5 | `135350`, `135830`, `135840` |
| `105250` GetThreadId | 2 | `12AFD0`, `2CDF80` |
| `1063D8` DelayThread | 1 | `21CA90` |
| `105360` CreateSema | 7 | `12A7C0`, `12AF40`, `138120`, `2CDF80` |
| `105370` DeleteSema | 8 | `12A7C0`, `12AD80`, `137610`, `144DB0` |
| `105380` SignalSema | 13 | `12A760`, `12ADE0`, `137170`, `144A90`, `145120` |
| `105390` iSignalSema | 4 | `12AC50`, `12ACD0`, `12ADB0`, `2CE0B0` |
| `1053A0` WaitSema | 15 | `12A760`, `12AD50`, `137170`, `144A90`, `145120`, `2CE0C0` |
| `1053C0` iPollSema | 4 | `12AC50`, `12ACD0` |
| `1053D0`, `1053E0` ReferSemaStatus | 1 each | `12A750`, `12A740` |
| `105040`, `105060` INTC add/remove | 5, 1 | `12A7C0`, `1354E0`, `135370` |
| `105070`, `105080`, `105090` DMAC add/remove | 2, 2, 4 | `1354E0`, `144B50`, `12A6D0`, `title` |
| `105E40`, `105EA8` INTC disable/enable | 1, 6 | `12A7C0`, `135370`, `1354E0` |
| `105F10`, `105F78` DMAC disable/enable | 4, 5 | `12A6D0`, `135370`, `1354E0`, `title` |

[F] Total at the selected kernel entry points is **109 game/overlay-originating call sites**, excluding `https`. This includes the title decoder within the overlay count.

[F] The same entry-point set contains another 516 library-originating sites and 257 candidate sites in `https`. There are also 57 game/overlay calls to `DIntr`/`EIntr`, counted separately.

[F] Important game wrappers are `12AD50` and `12ADE0`, with 33 direct callers each, plus `12AD80`, `12AE10`, `12AEA0`, `12AED0`, `12AF40`, `12AFA0`, `12AFD0`. They sit between application code and the SDK thread/semaphore services.

### 7.2 Registered hardware callbacks

| Registration | Cause | Callback | Purpose |
|---|---|---|---|
| `101C78 @101CE8`, supplied by `14A9F0` | INTC 2 | `14AA30` | [F] Main field tick and callback table |
| `12A7C0 @12A8A4`, `@12ABB4` | INTC 3 | `12AC50` | [F] Game interrupt synchronization |
| `12A7C0 @12A98C`, `@12AAC4` | INTC 2 | `12ACD0` | [F] Game interrupt synchronization |
| `1354E0 @135790` | INTC 2 | `134750` | [F] Movie display |
| `10FD30 @10FDD8` | INTC 11 | `1102D0` | [F] SDK timer |
| `1081C0 @108348` | DMAC 5 | `108728` | [F] SIF0 |
| `1354E0 @1357CC` | DMAC 2 | `134700` | [F] Movie GIF completion |
| `144B50 @144B78` | DMAC 1 | `145020` | [F] VIF1 queue completion |
| `title:8FCCD8 @8FCD70` | DMAC 3 | `title:8FD370` | [F] IPU output |
| `title:8FCE98 @8FCFB0` | DMAC 4 | `title:8FD4B8` | [F] IPU input |

[F] `14A9F0` supplies `14AA30` at `14AA14`. The handler increments `0x3E9830` and iterates eight entries at `0x50D440`, each containing a callback and argument. The indirect callback instruction is `14AA64`.

[F] `14AAA0` reads the counter. It has 17 direct sites, including five in `13E310`, and callers `13EA20`, `13B2A0`, `13B780` and `1402B0`.

[F] `13E2D0` sets the frame interval/mode. It has 13 sites, including `game:C394C0` at `C3951C` and `C395EC`. The state is at `4FDC11/4FDC12`.

[F] The prior timing measurements in `GAME_INTERNALS.md` and `P/pes6_pacing.cpp` establish that normal PAL match simulation advances at 50 ticks/s while the game can render every second field. `13AE70` advances logic according to the interval. `PES6_FRAME_INTERVAL_MAX` intercepts the counter read to change the rendering interval.

### 7.3 Current scheduler and replacement strategy

[F] EE scheduling is implemented in `K/EeScheduler.cpp` and `SC`. The game runs recompiled functions under a dispatcher that can transfer execution between EE threads. The existing status report identifies `EeDispatcherTransfer` and C++ unwinding as a measurable cost.

[F] Important worker definitions include:

- `144DF0` → `145120`, DMA queue worker.
- `1354E0` → `135350`, `1383D0`, movie idle/decode workers.
- `2CDF80` → `2CE0C0`, with completion `2CE0B0`, disc-service work.
- `15FCB0` → `15F648`, CRI worker.
- `116D28` → `116CC0`, memory-card RPC server loop.
- `2DAB58` → `2DAAE8`, network RPC server loop.

[I] Remove subsystem workers as their consumers become native. Replace the remaining EE scheduling with an explicit simulation scheduler that can run field callbacks, enqueue completions and represent blocking operations. Converting every EE thread to an unrestricted host thread would introduce ordering and reproducibility risks.

---

## 8. SIF RPC and IOP modules

### 8.1 Shared RPC boundary

| Entry | Sites | Callers | Current handling |
|---|---:|---|---|
| `108920` `sceSifInitRpc` | 19 | `1207C0`, `120A00`, `255DC0`, SDK clients | [F] Bound `SIF` |
| `108AC0` `sceSifExitRpc` | 1 | `10EA90` | [F] Bound |
| `1090C8` `sceSifBindRpc` | 21 | Service table below | [F] Bound `K/Stubs/SIF.cpp` and RPC helper |
| `1092A8` `sceSifCallRpc` | 160 | Service table below | [F] Bound `K/Syscalls/RPC.cpp` |
| `1094A8` `sceSifCheckStatRpc` | 7 | `113D78`, `113E18`, `12E460`, `255DB0` | [F] Bound |
| `1094E8` `sceSifSetRpcQueue` | 4 | `116CC0`, `16E140`, `2DAAE8`, `2FAAA0` | [F] Bound |
| `109580` `sceSifRegisterRpc` | 4 | Same four | [F] Bound |
| `109778`, `1097D0` | 1 each | `109998` | [F] Bound GetNextRequest/ExecRequest |
| `109998` | 4 | RPC server loops | [F] Recompiled loop, sleeps and obtains/executes requests |
| `108AE8`, `108B90` | 3, 9 | `108E00`, `1090C8`, `1092A8` | [F] Bound packet allocation/free |
| `108570`, `1086A8` | 2, 11 | `1086A8`, `1086E8`, `1081C0`, `108920` | [F] Bound SIF command transport |
| `108870` | 40 | RPC and DMA helpers | [F] Bound cache writeback helper |

[F] The 21 bind instructions occur in 20 direct caller functions. The first pad initializer binds two services.

#### Complete bind-site inventory

| Bind caller | Bind instruction | Service ID | Client structure | Direct RPC calls in family |
|---|---|---|---|---:|
| SDK `10A1E8` | `10A2A4` | `80000001` FILEIO | `3EF400` | [F] 1 shared transport call in `109B50` |
| SDK `10D610` | `10D65C` | `80000003` IOP heap | `3EF500` | [F] 9 |
| SDK `10DB60` | `10DB94` | `80000006` LOADFILE | `3EF8C0` | [F] 10 |
| SDK `111650` | `1116B4`, `111708` | `80000100`, `80000101` PADMAN | `3F3200`, `3F3228` | [F] 14 |
| SDK `112D80` | `112DB4` | `80000701` SDRDRV | `3F3580` | [F] 3 |
| SDK `113868` | `113934` | `80000597` CD search | `3F37C0` | |
| SDK `113B88` | `113C64` | `80000595` CD N-command | `373C50` | |
| SDK `113E88` | `113F64` | `80000593` CD S-command | `374600` | |
| SDK `114090` | `11415C` | `80000592` CD init | `3F37E8` | |
| SDK `114378` | `114464` | `8000059A` CD readiness | `3F3810` | |
| SDK `114590` | `114650` | `8000059C` CD service | `3F3810` | [F] 14 across the six CD clients |
| SDK `1153C0` | `1154A8` | `80000400` MCSERV | `3F3880` | [F] 21 |
| USB keyboard `12E650` | `12E6B8` | `80000211` USBKEYBD | `3FB6A0` | [F] 5 |
| SDK `154CB8` | `154D0C` | `80000900` MTAPMAN | `50D780` | [F] 6 |
| CRI `16E6E0` | `16E724` | `90000200` DTX | `3861C0` | [F] 3 |
| Game `255DC0` | `255DE8` | `770` AUDIO | `58C690` | [F] 2 |
| SDK `2D9C80` | `2D9CE0` | `80001101` NETCNFIF | `5E5F00` | [F] 3 |
| SDK `2DEAE0` | `2DEB0C` | `625` socket/network service | `5E7FC0` | [F] 39 |
| `https:C01780` | `https:C017C4` | [?] Passed in argument | Dynamic | [F] 1 candidate RPC entry |
| `https:C2A070` | `https:C2A088` | `90000100` | `CEBD40` | [F] 29 additional candidate RPC entries |

[F] Total `sceSifCallRpc` sites are 130 outside `https`, plus 30 in `https`. Only two resident game functions call it directly outside the classified platform and middleware wrappers, `255C10` and `255CF0`.

[F] The reverse direction is present as well. `109580` registers four EE-side servers:

| Registration function | Service ID | EE handler |
|---|---|---|
| `116CC0` | `80000400` | `117100` |
| `16E140` | `90000200` | `16E090` |
| `2DAAE8` | `80001101` | `2DAA00` |
| `2FAAA0` | `80001500` | [?] Argument-derived handler |

[F] The runtime selects an RPC service through `K/Syscalls/RPC.cpp`, `ps2_iop_transport.h` and `ps2_iop_host.cpp`. `IOP/services/iop_rpc.cpp` can invoke an IRX server through `executor.executeGuestFunction`. An implementation provided by HLE can handle the request before guest dispatch.

[I] The usable replacement boundary is the client/service protocol. Reproducing the SIF transaction format indefinitely is unnecessary once all consumers are native.

### 8.2 SIF DMA

[F] `105720` has eleven direct call sites. The table uses the actual `jal` addresses. Several earlier trace reports record the return address, eight bytes later.

| Caller | `jal` | Purpose |
|---|---|---|
| `108570` | `10867C` | [F] SDK command transport |
| `1097D0` | `109938` | [F] RPC request execution |
| `10E8C0` | `10E9B4` | [F] IOP restart transport |
| `111990` | `111A4C` | [F] Pad-related data transfer |
| `112E30` | `112E68` | [F] `sceSdTransToIOP` |
| `1360F0` | `136138`, `136178` | [F] Movie audio transfer |
| `16DA08` | `16DCDC` | [F] CRI DTR PCM transfer |
| `16E570` | `16E6B4` | [F] CRI DTX work exchange |
| `255BA0` | `255BF0` | [F] Konami sound-bank upload |
| `https:BFA8F8` | `https:BFA9D4` | [?] Network/DNAS-side transfer |

[F] `105700` DMA-status calls occur at `1119E0`, `112E90`, `1361B0`, `16DDB8`, `16E010`, `255B90`, `2FAEB8` and `https:BFA9E8`.

[F] `105730` is called once, from `108570`, for interrupt-context SIF DMA.

[F] `K/Stubs/SIF.cpp` applies SIF DMA transfers immediately and provides the status behavior. The IOP side is handled by the SIF import and RPC bridge. The historical `IOP_AUDIO.md` measurements identify DTX control traffic every field and DTR PCM traffic while streams play.

### 8.3 Loading, reboot and IOP heap

| Entry | Sites and callers | Boundary |
|---|---|---|
| `1207C0` | 1, `120290` | [F] Game IOP boot, initial RPC/heap/CD setup, reboot and two module-table loops. |
| `120A00` | 1, `1207C0` | [F] Reboot with `DNAS300.IMG`, synchronize, rebuild EE-side services. |
| `1206C0` | 1, `120290` | [F] Second module table, `AUDIO.IRX`. |
| `1205C0` | 2, `2FAA90`, `3083C0` | [F] Generic module table loading for PSP and network-related services. |
| `120520` | 2, `2FAA80`, `308380` | [F] Reverse module-table cleanup, LOADFILE commands 7 and 8. [I] Stop/unload. |
| `10E560` | 4, `1205C0`, `1206C0`, `1207C0` twice | [F] Public module-loading wrapper. |
| `10E338` | 2, `10E560`, `10E580` | [F] `_sceSifLoadModule`, bound by `HLE`, optionally wrapped by `P/pes6_iopmods.cpp`. |
| `10DB60` | 9, `10DD28`, `10DF30`, `10E138` | [F] LOADFILE client bind, initialization RPC 255. |
| `10DCF0` | 1, `120A00` | [F] LOADFILE state reset. |
| `10DD28` | 2, `10E2F8`, `10E318` | [F] LOADFILE command 6. |
| `10DF30`, `10E138` | 2 each, `120520`, `https:BFBA00` | [F] LOADFILE commands 7 and 8. |
| `10E1C8` | 4, `1207C0`, `2DB160`, `https:BFAD18`, `https:BFBA00` | [F] Module search, command 9. `HLE` returns −1. |
| `10E268` | 0 | [F] LOADFILE command 10. |
| `10E5A0` | 2, `10E6A8`, `10E6C8` | [F] `_sceSifLoadElfPart`, bound. |
| `10EA90` | 2, `120A00`, `https:C00900` | [F] Reboot IOP, bound. |
| `10EA40` | 1, `120A00` | [F] Sync IOP, bound. |
| `10D610` | 4 total, 3 game | [F] InitIopHeap. |
| `10D698` | 9 total, 4 game, `136B80`, `136ED0`, `255B80` | [F] AllocIopHeap. |
| `10D800` → `10D788` | 9 calls to wrapper, 1 to primitive | [F] FreeIopHeap, used by movie and CRI code. |
| `10D708`, `10D820`, `10D910` | 0 direct | [F] Bound AllocSysMemory, LoadIopHeap, FreeSysMemory. |
| `10D980`, `10D9F0`, `10DA60`, `10DAE0` | [?] No demonstrated game client | [F] IOP heap RPC commands 6–9. |

[F] The SDK module loader reaches `K/Syscalls/System.cpp`. The runtime loads guest modules or supplies an HLE service. `P/pes6_iopmods.cpp` supports selective skipping and optional loading of recompiled IOP audio modules.

### 8.4 IRX inventory

[F] The following tables are resident data. The game loader advances through 20-byte records containing module-name pointers, argument information and module state.

| Table | Names and string addresses | Loader |
|---|---|---|
| `374760` | `3C54D8` SIO2MAN, `3C54F0` MTAPMAN, `3C5500` PADMAN, `3C5510` MCMAN, `3C5520` MCSERV | `1207C0 @1208A8` |
| `374760`, continued | `3C5530` LIBSD, `3C5540` SDRDRV, `3C5550` CRI_ADXI, `3C5580` USBD, `3C5598` USBKEYBD, `3C55A8` CDVDSTM | Same |
| `374850` | `3C55B8` AUDIO | `1206C0 @120770` |
| `374880` | `3C55C8` DEV9, `3C55D8` AVETCP, `3C55E8` DEVGLUE, `3C55F8` AVEPPP, `3C5610` AVEDHCP | `1207C0 @120960` |
| `3B43C0` | `3DC968` USBPSPCM | `2FAA90` → `1205C0 @120668` |
| `3B7120` | `3DD578` NETCNF, `3DD5D8` NETCNFIF, `3DD5F0` SMAP, `3DD600` BSDSOCKI, `3DD610` IOPINT | `3083C0` → `1205C0 @120668` |

[F] All are `.IRX` names. The reboot image string is at `3C5638`. The boot module arguments include `thpri=39 sdinit=0 spucore=1` for CRI_ADXI, `dev=10` for USBD and `debug=0` for AVEPPP.

[F] The earlier instrumentation in `IOP_AUDIO.md` §2 recorded the first 17 modules loading in ordinary startup. The remaining six are linked through additional tables. Their presence does not establish that the normal offline boot loads them.

| Module group | Present runtime behavior |
|---|---|
| SIO2MAN, MTAPMAN, PADMAN | [F] EE pad/multitap HLE supplies the active interface. |
| MCMAN, MCSERV | [F] Standard libmc calls are host-bound. See the unbound command exception in §11. |
| CDVDSTM | [F] EE stream functions have HLE bindings. |
| LIBSD, SDRDRV, CRI_ADXI, AUDIO | [F] Audio modules can be executed in the IOP or through IOP AOT. CRI_ADXI may be omitted with native CRI. |
| USBD, USBKEYBD | [F] Keyboard RPC exists, with optional no-keyboard HLE. |
| DEV9, AVETCP, DEVGLUE, AVEPPP, AVEDHCP | [F] Search override prevents the normal game from detecting DEV9. |
| USBPSPCM | [F] Separate PSP-link module table and EE RPC registration. [?] End-to-end behavior. |
| NETCNF, NETCNFIF, SMAP, BSDSOCKI, IOPINT | [F] Separate network table. [?] Actual working runtime support. |

[F] `PES6_IOP_MODULES=min` skips the runtime's list of thirteen otherwise loaded modules and supplies the keyboard responses needed by their EE clients. `PES6_AUDIO_CRI=native` independently skips CRI_ADXI. These settings are implemented in `P/pes6_iopmods.cpp`.

[F] `tools/iop_aot.sh` targets AUDIO, LIBSD, SDRDRV and CRI_ADXI. Ahead-of-time execution retains the IOP ABI, memory and service dependencies.

[I] Once audio, keyboard and the remaining optional services have replacements, replace `1207C0`/`1206C0` with host platform initialization and `1205C0`/`120520` with explicit feature lifecycle calls.

---

## 9. Audio

### 9.1 Sony sound library and SPU2

| Function | Sites and callers | Boundary |
|---|---|---|
| `112D80` | 1, `120290` | [F] Initializes RPC and binds `80000701` SDRDRV. |
| `112ED8` | 42, `120290`, `136350`, `136710`, `136860`, `136A80`, `136B80` | [F] `sceSdRemote`. Contains three `1092A8` call sites. |
| `112E30` | 0 direct | [F] `sceSdTransToIOP`, SIF transfer and status helper. |
| `1360F0` | 9, `136200`, `136B80` | [F] Movie audio SIF DMA transfers. |
| `136B80`, `136A80` | Movie initialization/teardown | [F] Allocate/free IOP storage and issue sound-side operations. |

[F] The existing runtime sends the RPC to the sound service through `SIF` and the IOP. SPU2 implementation is in `ext/PS2Recomp/ps2xIOP/src/emulator/spu2/spu2.cpp`. `P/pes6_audio.cpp` consumes stereo output at 48 kHz, with WAV and host-output support.

[F] `IOP_AUDIO.md` records 31 SDRDRV requests in its measured startup/title trace, including initialization and the `0x8010`, `0x8030`, `0x8070`, `0x8130`, `0x8131` command families.

[?] A separate callable resident symbol named exactly `SD_call` was not established. The verified direct Sony EE entry is `sceSdRemote` at `112ED8`. Konami's own sound RPC is a different interface.

### 9.2 CRI ADX

[F] Game-facing CRI streaming functions are concentrated in the resident CRI code and the game's audio wrappers.

| Function | Sites | Examples or purpose |
|---|---:|---|
| `164EB0` `ADXT_Create` | 8 game | `24EDE0`, `24F440` |
| `165338` `ADXT_Destroy` | 1 game | `24F3E0` |
| `165968` `ADXT_Stop` | 1 game | `24EFC0` |
| `165A58` `ADXT_GetStat` | 5 game | `24F210`, `24F280` |
| `1661A8` `ADXT_GetNumSmpl` | 1 game | `24F4E0` |
| `166770` `ADXT_SetOutVol` | 1 game | `24EF60` |
| `166998` | 1 game | `252000` |
| `1676B0` `ADXT_Pause` | 1 game | `24EF20` |
| `168170` | 1 game | `24EEF0` |
| `168378` `ADXT_StartAfs` | 1 game | `24F030 @24F168`, return address `24F170` |
| `1685D8`, `168638` | 1 each | `24F030` |

[F] There are 23 game-originating sites in this ADXT range. The EE decoder includes mono `15AA80` and stereo `15B028`. `IOP_AUDIO.md` §4 and `P/pes6_audio_cri.cpp` establish that the IOP path consumes decoded PCM.

#### CRI renderer and transport

| Entry | Sites and callers | Role |
|---|---|---|
| `161310` | 1, `15E5E0` | ADXRNA_Init → PS2RNA_Init `174BA8` |
| `161328` | 1, `15E770` | Finish |
| `161348`, `161360` | 1 each, `164F08`, `165368` | Create/destroy renderer |
| `1613C8`, `1613E0` | 4, 6 | Transfer and playback switches |
| `1613F8`, `161410`, `161428` | 1, 4, 1 | Time, available data and room |
| `161478` | 2, `1671B8` | ExecServer → `175D70` |
| `1614A8`, `1614C0` | 1 each, `168FC8` | Channel count and sample rate |
| `1614D8`, `1614F0`, `161508`, `161520` | 1, 1, 2, 1 | Volume, pan, balance, sample depth |
| `1615B0`, `1615D8`, `1615F0`, `161608`, `161618` | 1 each | Additional renderer controls |
| `16E6E0` | 3, `174BA8`, `178F08`, `179160` | Bind DTX `90000200` |
| `16E1C0`, `16E230` | 1 each, `16E350`, `16E4E8` | Remote DTX creation/destruction |
| `16E848` | 25, `174BA8`, `174E78`, `175390`, `178B70` | `DTX_CallUrpc` |
| `16E570` | 1, `16E950` | DTX work transfer, SIF DMA at `16E6B4` |
| `16DA08` | 1, `16DD78` | DTR PCM transfer, SIF DMA at `16DCDC` |
| `16DD78`, `16DFE0` | 1 each, `175D70`, `1758C0` | Transfer completion/status |
| `16E140` | RPC server entry | Registers `90000200`, callback `16E090` |

[F] The renderer interval `161310–161618` has 35 direct incoming sites, all from the middleware. The range includes thin wrappers, getters and unused operations, not 35 distinct renderer functions.

[F] `P/pes6_audio_cri.cpp` already implements an optional host renderer. It consumes decoded PCM from guest SJRBF objects, reproduces the CRI renderer's buffering and volume behavior, performs mixing and rate conversion, and can avoid loading CRI_ADXI.

[I] **Recommended cut:** complete the existing ADXRNA replacement first. Later replace ADXT at the 23 game-facing sites, if replacing the CRI decoder and file layer is desirable. Preserve the sample-consumption clock, since commentary and stream completion depend on it.

### 9.3 Konami AUDIO.IRX

| Function | Sites and callers | Boundary |
|---|---|---|
| `255DC0` | 1, `24F520` | [F] Initializes RPC, binds service `770` at `255DE8`. |
| `255C10` | 1, `24FA00` | [F] Synchronous RPC at `255CBC`, 16-byte request and reply. |
| `255CF0` | 3, `24F830`, `24FA00` | [F] Asynchronous RPC at `255D8C`, 16-byte request. |
| `255DB0` | 4, `24F830`, `24FA00` | [F] `SoundDriver_IsBusy`, checks RPC completion. |
| `24FA00` | 6, `24FB20` | [F] `SoundDriver_Command`, game-level command assembler/dispatcher. |
| `24FB20` | 62, `2515B0`, `2515D0`, `2515F0`, `251610` | [F] Higher-level sound-command route. |
| `255B80` | 2, `251A70`, `251AC0` | [F] IOP allocation wrapper. |
| `255BA0` | 6, `254C20`, `255600`, `2558D0` | [F] Sound-bank DMA. |
| `255B90` | 6, same three callers | [F] DMA-status helper. |
| `254BE0`, `254BD0` | [F] Named sound-upload functions | Start and query bank upload. |
| `253750` | Callback address in `26E9C0`, `26ED70` | [F] Completion/interrupt code. |

[F] RPC client storage is at `58C690`. The upload state includes `58C5F8`, `58C5FC`, `58C604`.

[F] The earlier protocol study in `IOP_AUDIO.md` §§3 and 10 identified command packets, bank transfers, SPU2 voices, ADSR, effects and a sequencer. It recorded 45 different commands and identified an AUDIO.IRX RPC handler at IOP-relative `6378`.

[F] The current runtime can execute the original audio IRX code, interpreted or AOT, and drives the emulated SPU2.

[I] **Recommended cut:** implement a native `770` service against captured command and bank data. Initially retain voice generation through the existing SPU2 C++ implementation. Then replace register-level voice programming with a native mixer and sequencer. Finally remove the SIF-facing wrappers in favor of a game audio API at `24FA00`.

[?] Command completion values, bank lifetime, sequence timing, reverb and voice stealing require dedicated validation. Treating every command as successful could break game initialization or audio progression.

---

## 10. CD/DVD, filesystem and overlays

### 10.1 CD service

[F] `HLE` binds 25 libcdvd functions. `P/pes6_iso.cpp` replaces `113868` separately with an ISO9660 directory lookup returning the game's real sector numbers.

| Entry | Function | Sites and examples |
|---|---|---|
| `113438` | sceCdInitEeCB | 0 |
| `113718` | sceCdCallback | 1, `2CDF80` |
| `113868` | sceCdSearchFile | 2, `113B68`, `16EA10` |
| `113CE0` | sceCdNcmdDiskReady | 2, `1147B0`, `114990` |
| `113D78` | sceCdSync | 17, `113260`, `113868`, `2CDE30` |
| `113E18` | sceCdSyncS | 3, `113E88`, `114090`, `114378` |
| `114090` | sceCdInit | 1, `121370` |
| `114378` | sceCdDiskReady | 1, `114590` |
| `1147B0` | sceCdRead | 2, CRI `16CD70`, `16F950` |
| `114990` | sceCdSeek | 1, CRI `16D718` |
| `114A60` | sceCdGetDiskType | 2, `114AF8`, `netlib:847760` |
| `114B20` | sceCdGetError | 4, `16CC20`, `16D718`, `2CDE30` |
| `114BB8` | sceCdBreak | 2, `16CD70`, `2CDE30` |
| `114D28` | sceCdMmode | 1, `121370` |
| `114E20` | sceCdReadClock | 8, including `memorycard:650D50`, `memorycard:650EF0`, `league_common:931180` |
| `114EE0` | sceCdStInit | 1, `136ED0` |
| `114F10` | sceCdStStart | 1, `136ED0` |
| `114F48`, `114F78` | sceCdStSeekF, sceCdStSeek | 0 |
| `114FA8` | sceCdStStop | 1, `136E60` |
| `114FE0` | sceCdStRead | 1, `136DC0` |
| `115168`, `1151B8`, `115210` | StPause, StResume, StStat | 0 |
| `115258` | sceCdStream | 10, SDK stream wrappers |

[F] Other original CD client functions include `113B68`, `113B88`, `113E88`, `114590` and `114C70`. `114C70` is called from `2CDE30` and issues S-command `0x21` at `114CC4`. It is not a named entry in the generated binding table.

[F] There are 19 classified game/overlay sites into `1132C8–1153BF`. The two direct `sceCdRead` sites belong to CRI and are additional to those 19.

[F] `K/Stubs/CD.cpp` implements the EE CD services. Disc lookup is supplied by `P/pes6_iso.cpp`. `2CDF80` registers the game callback `2CE0B0` and creates the worker `2CE0C0`. `2CDE30` handles disc status and recovery, including calls from the movie loop and per-frame servicing.

### 10.2 FILEIO and CRI filesystem

| Entry | Unit | Sites and callers | Boundary |
|---|---|---|---|
| `10A1E8` | SDK FILEIO | 20 total, 1 game from `2CDF80` | [F] Init, binds `80000001` in the original implementation. HLE returns success. |
| `10A480` | SDK FILEIO | 1, `120A00` | [F] Reset, HLE returns success. |
| `10A6E8` | SDK | 14 total, 4 game, `136ED0`, `17E9B0`, `1802A0` | [I] Open path |
| `10A978` | SDK | 19 total, 5 game, `136E60`, `136ED0`, `17E9B0` | [I] Close |
| `10AAF0` | SDK | 16 total, 6 game | [I] Seek, command 4 |
| `10AD30` | SDK | 16 total, 3 game, `136DC0`, `17E9B0`, `1802A0` | [I] Read |
| `10AFA0`, `10B260`, `10CD50` | SDK | 3, 4, 1 | [F] Additional file operations from CRI and peripheral support code. |
| `10CF90` | SDK | 10 total, 6 game, `2CDCA0`, `2CDE30` | [F] Device command path, command 23 |
| `109B50` | SDK RPC | Shared call transport | [F] Issues `1092A8` |
| `16EA10` | CRI DVCI | 6, `16EC88`, `16ED10`, `16EE28` | [F] CD file search |
| `16CD70`, `16F950` | CRI | 1 each, `16D138`, `16FF38` | [F] CD read |
| `16D718` | CRI | CD seek/error path | [F] Calls `114990`, `114B20` |
| `16D7A0`, `16D858`, `16D8D0`, `16D990` | CRI | 7, 4, 6, 2 | [F] Alternative file-oriented access paths |

[F] The FILEIO range has 26 game-originating calls under the classification used here. Together with libcdvd this gives 45 direct game/overlay sites.

[?] Several original FILEIO routines are present without individual generated bindings. The availability of `fioOpen`/`fioRead` in the generic runtime does not establish that each guest call reaches those host implementations. The alternate host-file and peripheral paths require execution coverage.

#### AFS interface

[F] The game-facing ADXF cut has fourteen direct sites.

| CRI function | Sites | Game callers |
|---|---:|---|
| `15C038` LoadPartition | 1 | `181200` |
| `15C5A0` GetPtStat | 1 | `181290` |
| `15CBF8` Open | 2 | `1811B0`, `253B80` |
| `15CF60` OpenAfs | 1 | `181160` |
| `15D0B8` Close | 2 | `181120`, `253B80` |
| `15D668` ReadNw | 2 | `1810C0`, `253B80` |
| `15DA78` Seek | 1 | `181060` |
| `15DC50` GetFsizeSct | 2 | `181020`, `253B80` |
| `15DE78` GetStat | 2 | `180FE0`, `253B80` |

[F] Game file handling is concentrated in `17E110–1817BF`. `1807D0` polls partition state through `181290`. `1810C0` has three direct sites, including `17E830` and `180620`. `181160` has five. The audio-side `253B80` directly uses five ADXF operations.

[I] **Recommended cut:** implement archive-backed asynchronous file operations behind the nine ADXF functions or their `180FE0–181290` wrappers. Keep the existing ISO reader as an initial backend. Preserve sector-oriented offsets, asynchronous status transitions and completion callbacks. Replace `sceCdReadClock` separately with a host time provider or deterministic clock.

### 10.3 Overlay loading

| Function | Sites and callers | Boundary |
|---|---|---|
| `1FCEE0` | 2, `1FCB10`, `1FCDE0` | [F] Post-load installation, FlushCache at `1FCF00` and `1FCF08`, BSS initialization and static initializer handling. |
| `1FCB10` | Install-from-memory path | [F] Calls `1FCEE0`. |
| `1FCDE0` | Disc completion callback | [F] Calls `1FCEE0`. |
| `1FC850` | 2, `1FC780`, `league_common:937530` | [F] Slot release. |

[F] `P/pes6_images.cpp` maintains one address-indexed dispatch table and activates/replaces overlay functions according to the MWo3 image. Module identity matters because the overlay slots overlap. The original overlay loader also depends on the EE cache semantics described in §5.

[I] A clean port can eventually replace overlay loading with module/scene lifecycle calls and data-resource loading. This is separate from replacing CD access. Guest pointers into overlay code and data remain a constraint until their users are rewritten.

---

## 11. Controllers, multitap and memory card

### 11.1 Controllers

[F] The ordinary game path is `153E20 → 154110 → 154550 → 1551D0`. The movie loop also calls `154550`.

| SDK entry | Game sites | Game callers |
|---|---:|---|
| `111650` scePadInit | 1 | `155510` |
| `1118E0` | 1 | `1554D0` |
| `111AA8` scePadPortOpen | 1 | `155510` |
| `111EF8` scePadRead | 1 | `1551D0` |
| `111F70` scePadGetState | 1 | `1551D0` |
| `1120D8` scePadGetReqState | 3 | `155680` |
| `112168` scePadInfoAct | 1 | `155680` |
| `112398` scePadInfoMode | 4 | `155680` |
| `1124D0` scePadSetMainMode | 1 | `155680` |
| `112588` scePadSetActDirect | 2 | `155680` |
| `112650` scePadSetActAlign | 1 | `155680` |
| `112888` scePadInfoPressMode | 1 | `155680` |
| `112908` scePadEnterPressMode | 1 | `155680` |
| `112BC0` scePadSetWarningLevel | 1 | `155510` |

[F] Total is **20 game-side sites**. `1118E0` is the exception to the named pad bindings. It calls `112C28`, executes an RPC and invokes `108520`.

[F] Other bound pad functions include `111C90` PortClose, `112020` SetReqState, `112280` InfoComb, `112728` GetButtonMask, `1127D8` SetButtonInfo, `112960` ExitPressMode, `1129B8` SetVrefParam, `112A88` GetPortMax, `112AF0` GetSlotMax and `112B58` GetModVersion. Some are called only from the original SDK implementation.

[F] The input layer uses `K/Stubs/Pad.cpp`, `ps2_pad.cpp`, `ps2_pad_gc.mm` and `P/pes6_input.cpp`. The game retains its own edge detection, repeat and logical-player mapping.

### 11.2 Multitap

| Entry | Game sites | Callers |
|---|---:|---|
| `154CB8` sceMtapInit | 1 | `155510` |
| `154DD8` sceMtapPortOpen | 6 | `155510`, `2E9380`, `memorycard:623D70` |
| `154E48` sceMtapPortClose | 2 | `memorycard:623E80`, `connect:AE2190` |
| `154F98` sceMtapGetConnection | 29 | `155140`, `memorycard:6232C0`, `memorycard:623350` and others |

[F] Total is **38 sites**. `P/pes6_mtap.cpp` explicitly replaces all four functions with runtime pad stubs. The original client binds `80000900`.

[F] The additional original SDK helpers `154C58`, `155008` and `155078` issue further multitap protocol operations. `155078` is called by `154CB8`. Their presence accounts for some of the original RPC traffic bypassed by the bindings.

[F] The game uses:

- `50D8C0`, eight records of `0x140` bytes.
- `50D4B0`, logical controller state with stride `0x58`.
- `3C73A0`, controller order `0,4,1,2,3,5,6,7`.
- `3E9838`, connected-slot mask.
- `155140`, establishes one or four available slots per port.
- `155680`, mode, request and actuator management.

[I] **Recommended cut:** replace `1551D0` with a host controller snapshot, and `155510`/`155140` with host enumeration. Keep original logical mapping and edge/repeat processing initially. Maintain a distinct abstraction for the memory-card-side multitap ports.

**Status 12/12:** done behind `PES6_PAD_NATIVE=1` (`docs/PAD.md`): `155510`, `1551D0` and `155680` are native, libpad is no longer called, `155140` and libmtap unchanged. Same inputs and game code, but not bit-exact: the EE does less work, so the timing against the IOP moves. Over a 12,000-vblank run only the audio streaming phase changed; in a full CPU-vs-CPU match a load ended one vblank later and the match played out differently.

### 11.3 Memory card

[F] The game calls the following functions directly.

| SDK entry | Game sites | Example callers |
|---|---:|---|
| `1153C0` sceMcInit | 1 | `21DBF0` |
| `1157D8` RPC command 21 | 1 | `memorycard:623D70 @623E34` |
| `115898` sceMcOpen | 2 | `217AA0`, `219D30` |
| `1159C0` sceMcMkdir | 1 | `21B5B0` |
| `1159F8` sceMcClose | 5 | `214D20`, `216F30`, `217FC0` |
| `115AB8` sceMcSeek | 3 | `216F30`, `2176E0`, `2194F0` |
| `115C48` sceMcRead | 1 | `217380` |
| `115D60` sceMcWrite | 1 | `219970` |
| `115ED8` sceMcSync | 5 | `21CA90`, `21D2D0` |
| `115FF8` sceMcGetInfo | 10 | `215B10`, `216460`, `216860` |
| `1161E8` sceMcGetDir | 8 | `215630`, `215A20`, `215F20` |
| `116508` sceMcFormat | 1 | `2167E0` |
| `1165D8` sceMcDelete | 2 | `214DB0`, `2150F0` |
| `1166F8` sceMcFlush | 1 | `218EC0` |
| `116BB0` sceMcGetEntSpace | 2 | `21AE50`, `21BAD0` |

[F] Total is **44 game/overlay sites**, of which 43 target named HLE-bound functions.

[F] Other standard bindings with no direct call sites are `115718` ChangeThreadPriority, `1163C8` Chdir, `1167B8` SetFileInfo, `116988` Rename and `116AE0` Unformat.

[F] `21CA90` has 27 direct callers, including `214A60` and `214ED0`. It is a significant shared synchronization point. `21DBF0` is called from `2E9380`.

[F] Host card operations are in `K/Stubs/MemoryCard.cpp`. They expose card storage through host directories. `ext/PS2Recomp/ps2xIOP/src/modules/mcserv.cpp` implements an additional protocol-level MCSERV service.

**[F] An uncovered boundary exists.** `1157D8` issues command 21 at `115850`, with a 48-byte request and four-byte reply. It is called directly from the memory-card overlay and is absent from `sdk_bindings.inc`. The generic MCSERV operation mapping inspected does not name command 21.

[F] The other unbound commands identified in `sdk_extra_bindings.txt` are 53 at `116178`, 22 at `1171C0` and 27 at `1172D0`. Their functions have zero direct callers in this scan.

[?] Whether command 21 executes in normal card management, how it is answered in all runtime configurations, and its effect on multitap or card detection remain unresolved.

**Update 12/12 [F]:** the only caller, `memorycard:623D70(which)`, opens the memory-card side of the multitap (`sceMtapPortOpen(port + 2)`, flags at `0x65C0D0 + port`). For every port whose open succeeded it calls `sceMtapGetConnection(port + 2)` and then command 21 with the port number at request `+4`, ignoring both results. The function returns whether any open failed. So command 21 is a notification to MCSERV that the port has a multitap, not a query. Measured: it is dispatched once at boot during the card check (`PES6_RANGE_TRACE=1157d8-1157dc`, 6,000-vblank menu run), it is answered through the runtime's generic `SifCallRpc`, and no unknown-RPC message is logged. A native card service can treat it as a no-op that returns 0.

[I] **Recommended cut:** implement a native saved-game storage service behind the existing libmc interface, preserving the game's serialization, directory structure, card identity and asynchronous result codes. Resolve command 21 before retiring the legacy RPC path.

---

## 12. Movies, IPU and MPEG

### 12.1 Game-facing player

[F] The direct call instruction `title:901660` is inside `title:901580`, reached from `title:901560`. It calls `135C40`.

| Function | Sites and callers | Operation |
|---|---|---|
| `135DA0` | Title player | [F] Sets the movie filename. |
| `135CD0` | 1, `title:901580` | [F] Movie display setup. |
| `135C40` | 1, `title:901580` | [F] Main play operation. |
| `1354E0` | 1, `135C40` | [F] Creates movie workers, initializes streaming and IPU, installs INTC/DMA handlers. |
| `135840` | 1, `135C40` | [F] Feeds the decoder and handles playback/skip. |
| `135370` | 1, `135C40` | [F] Removes handlers, restores DMA state and deletes workers. |
| `134F80` | 2, `135C40`, `135CD0` | [F] Restores graphics environment and submits GIF DMA. |
| `136ED0` | Movie setup | [F] CD stream search/init/start or alternate FILEIO path. |
| `136DC0`, `136E60` | Movie loop/cleanup | [F] Read and stop the stream. |
| `1383D0` | Worker address supplied by `1354E0` | [F] Decoder thread. |
| `1381A0` | 1, `1383D0` | [F] Decoded image handling, calls `1349C0` twice and `title:8FBC58`. |
| `1349C0` | 2, `1381A0` | [F] GIF image transfer and movie drawing packets. |
| `134700`, `134750` | Registered callbacks | [F] GIF and field completion. |

[F] The player also uses `134370`, `1343D0`, `134440` for stream buffers and `1385F0`, `138600` for completion state, as documented in `GAME_MOVIES.md`.

### 12.2 Resident IPU and channel access

[F] The IPU register set is `10002000` CMD, `10002010` CTRL, `10002020` BP, `10002030` TOP. D3 and D4 use `1000B000` and `1000B400`.

| Function | Unit | Sites and callers | Register work |
|---|---|---|---|
| `1048D0` | Sony IPU | 2, `1049C0`, `104AA8` | D_ENABLER/D_ENABLEW, D3 CHCR |
| `104948` | Sony IPU | 2, same | D_ENABLER/D_ENABLEW, D4 CHCR |
| `1049C0` | Sony IPU | 1, `title:8FC1C8` | Read D3/D4 state, CTRL, BP |
| `104AA8` | Sony IPU | 1, `title:8FC1F0` | Restore D3/D4, issue IPU commands |
| `104BF8` | Sony IPU | 1, `title:8FB250` | Poll CTRL |
| `104C60` | Sony IPU | 1, `104CD8` | Stop/configure D4 |
| `104CD8` | Sony IPU | 1, `title:8FBAC0` | CTRL reset, CMD and input FIFO `10007010` |
| `135370` | Game | 1, `135C40` | D_CTRL restoration |
| `1354E0` | Game | 1, `135C40` | D_CTRL and D_STAT setup |
| `137170` | Game | 1, `1387B0` | D4 MADR, IPU BP |
| `137610` | Game | 1, `138610` | D4 stop, QWC/MADR/TADR reset |
| `137690` | Game | 1, `138800` | D3/D4 restoration and starting, IPU commands, timing |
| `137A50` | Game | 1, `138830` | Save/stop D3/D4, CTRL and BP |
| `137BA0` | Game | 1, `138860` | D4 suspend/resume and MADR |
| `137FA0` | Game | 2, `138120`, `1383D0` | Write D4 QWC/MADR/TADR, mask and restart DMA |

### 12.3 Title overlay IPU inventory

[F] `ext/pes6decomp/config/overlays/title/domains.txt` identifies the `8F7448` region as Sony libmpeg. The boundary around its final callbacks is approximate. Calls below are restricted to `title` and relevant resident callers to avoid other images occupying the same addresses.

| Title function | Direct sites and example callers | Register family |
|---|---|---|
| `8F6910` | 1, `8F7448` | D9 status |
| `8F7208` | 1, `8FC038` | D3/D4 QWC, D4/D9 status, CTRL, BP, TOP |
| `8F7448` | 1, `8F7208` | MPEG picture/decode path, D3/D4 and IPU |
| `8F7778` | 5, `8F7BA0`, `8F7D40` | CMD, BP, TOP |
| `8F7D40` | 1, `8F7448` | CTRL, CMD, BP, TOP |
| `8F8298` | 2, `8F7448`, `8F9AC8` | CMD, BP, TOP |
| `8F8410` | 2, `8F8908`, `8FAA38` | CTRL, BP, D4 QWC |
| `8F8578` | 10, `8F7778`, `8F7D40` | CMD, CTRL, BP, D4 QWC |
| `8F86F8` | 83, `8F7778`, `8F7BA0` | IPU command emitter |
| `8F87E0` | 9, `8F7448`, `8F8298` | IPU command emitter |
| `8F8870` | 2, `8F8940`, `8FAA70` | IPU command emitter |
| `8F8908` | 13, `8F7208`, `8F7448` | CTRL polling |
| `8F8BB8` | 1, `8F6910` | D9 SADR/TADR/QWC/CHCR |
| `8F9A28` | 1, `8F7D40` | D3 MADR/QWC/CHCR |
| `8F9F80` | 1, `8FAA78` | CMD and D4 transfers |
| `8FA418` | 0 | CTRL |
| `8FA558` | 0 | CMD |
| `8FA660` | 0 | CTRL |
| `8FAA38` | 15, `8F9F80`, `8FA558` | CTRL |
| `8FABD8` | 5, `8F9AC8`, `8FA868` | BP |
| `8FAE48` | 2, `8FAF18`, `8FBD68` | CTRL, scratchpad workspace |
| `8FB150` | 1, `8FBB78` | D4 TADR/QWC/CHCR |
| `8FB250` | 1, `8FBC58` | D3/D4/D9 reset, DMA enable, CTRL |
| `8FBAC0` | 1, resident `1354E0` | D3/D4 setup and reset |
| `8FBC58` | 2, resident `1381A0`, `8FAF18` | CTRL |
| `8FC218` | 2, `8FC4A8`, `8FC768` | D8/D9 scratchpad DMA |
| `8FCCD8` | 2, `8FCE98` | D3 setup, D_STAT, CMD/CTRL |
| `8FCE98` | 2, `8FC4A8`, `8FC768` | D3/D4, D_STAT, CMD/CTRL |
| `8FD370` | 0, D3 callback | D_STAT, D3 continuation and CMD |
| `8FD4B8` | 0, D4 callback | D_STAT and D4 continuation |
| `900398` | 4, `8F7208`, `8F7448` | D3/D4 reset and CTRL |
| `900438` | 2, `8F7208`, `8F7448` | D3 reset, DMA enable and CTRL |

[F] Direct CHCR stores in the overlay provide useful verification points.

| Channel | Store instructions in `title` |
|---|---|
| D3 | `8F9A9C`, `8FB298`, `8FBB18`, `8FCDD0`, `8FD0AC`, `8FD25C`, `8FD410`, `8FD498`, `9003D8`, `9004C4` |
| D4 | `8FA0BC`, `8FA1B8`, `8FB22C`, `8FB2A0`, `8FBB24`, `8FD004`, `8FD1DC`, `8FD518`, `8FD574`, `9003E0` |
| D8 | `8FC3C4` |
| D9 | `8F8D00`, `8FB2A8`, `8FC348` |

[F] This list includes channel stops and resets as well as starts.

### 12.4 Runtime and cut

[F] `MEM` handles IPU register reads, reset state and the CTRL busy bit. This is insufficient to provide the original MPEG decoding pipeline.

[F] `P/pes6_hle.cpp` normally replaces `135840` with immediate success. This leaves setup and teardown in place. `PES6_PLAY_MOVIES` retains the original loop.

[F] `P/pes6_movies.cpp`, with `PES6_MOVIES=mac`, replaces `135C40` itself, locates the PSS on the ISO, uses AVFoundation and the movie presenter in `gs/hw/gs_hw_movie.inl`, sends PCM to host output and handles skipping.

[I] **Recommended cut:** retain `135C40` as the sole public movie interface. Complete the native player and remove movie-specific EE workers, D3/D4, IPU, MPEG scratchpad and GIF upload requirements together. This is one of the cleanest complete subsystem removals.

---

## 13. USB, PSP link and network

### 13.1 USB keyboard

| Function | Sites and callers | Boundary |
|---|---|---|
| `12E0B0` | 1, `12ED40` | [F] Keyboard startup |
| `12E160` | 2, `362A10`, `362B10` | [F] Polling and command management |
| `12E650` | 2, `12E0B0` | [F] Bind service `80000211` |
| `12E600` | 1, `12E0A0` | [F] Additional keyboard lifecycle helper |
| `12E590` | 1, `12E160` | [F] RPC 1, nowait, keyboard information |
| `12E520` | 1, `12E160` | [F] RPC 2, nowait |
| `12E4B0` | 1, `12E160` | [F] RPC 3, nowait |
| `12E460` | 3, `12E160` | [F] CheckStatRpc |
| `12E3E0`, `12E370` | 1 each, `12E160` | [F] RPC 4 and 5, synchronous |

[F] The five commands use 32-byte request/reply buffers. `P/pes6_iopmods.cpp` supplies successful binding and no-keyboard replies to `12E590`, `12E520` and `12E4B0` when the minimal-module option is enabled.

[?] Commands 4 and 5 are not covered by those three overrides. Determine whether they should become host keyboard configuration operations.

### 13.2 PSP link

| Function | Sites and callers | Boundary |
|---|---|---|
| `2FAA70`, `2FAA80`, `2FAA90` | 1 each, `mc_conv:8F9720` | [F] PSP-side initialization and module lifecycle |
| `2FAAA0` | 2, `2FB130` | [F] Semaphores, threads, SIF initialization and EE server registration `80001500` |
| `2FACA0` | 3, `2FAF70`, `2FB0A0` | [F] Additional PSP transport lifecycle |
| `2FADF8` | 2, `2FAAA0`, `2FACA0` | [F] SIF DMA completion checking at `2FAEB8` |
| `2FAFE0`, `2FB060` | Game-facing wrapper callers `2FAA30`, `2FAA40` | [F] Additional linked PSP operations |

[F] USBPSPCM is referenced by the table at `3B43C0`, with its name at `3DC968`. The standard minimal-module list does not include USBPSPCM.

[?] A usable host PSP-link implementation was not established.

[I] Treat the conversion/import feature as an optional service, with a clear unsupported result or a native file import mechanism. Keep it separate from normal memory-card saving.

### 13.3 Network configuration and sockets

[F] Network code exists in the resident executable as well as `netlib`, `connect`, `lobby`, `https` and `ime`. The presence of resident client code and tables means disabling the five overlays alone does not remove every network-related initialization action.

| Entry | Sites and callers | Boundary |
|---|---|---|
| `2DB160` | 1, `select:932D90` | [F] Module search through `10E1C8` |
| `3083C0` | 1, `30BAF0` | [F] Load network module table, initialize network configuration and socket clients |
| `308380` | 1, `309750` | [F] Cleanup and module unloading |
| `2D9C80` | 1, `2D9D28` | [F] NETCNFIF bind `80001101` |
| `2D9D28` | 18 total, 1 direct game call from `3083C0` | [F] Ensure initialized client |
| `2D9D68`, `2D9E30` | 0 direct each | [F] Synchronous NETCNFIF RPC commands 11 and 15 |
| `2DB028` | 15, `2D9FB0`, `2DA018`, `2DA0A8` | [F] Shared asynchronous network configuration RPC |
| `2DAF48` | Callback from `2DB028` | [F] Completion with interrupt-state handling |
| `2DAAE8` | Entry pointer from `2DAB58` | [F] Register EE RPC server `80001101`, handler `2DAA00` |
| `2DEAE0` | 1, `3083C0` | [F] Bind service `625` |
| `2DCEE0–2DE9C0` | 39 RPC issuing functions | [F] Socket/network operations detailed below |

[F] A broad count into nominal `sdk/netcnfif` and `sdk/bsdsock` units would give 658 game/overlay calls. This would be misleading. `2DCA30` alone accounts for 311 sites and simply returns a global value. The following inventory counts the directly verified RPC-producing socket functions.

#### Socket RPC producers

[F] Each entry issues one direct `sceSifCallRpc`. Numbers are decimal RPC commands. Counts are direct callers outside `https`.

| Entry | Command | Sites | Example caller |
|---|---:|---:|---|
| `2DCEE0` | 41 | 1 | `netlib:85B0D0` |
| `2DCF70` | 40 | 4 | `netlib:85AD80` |
| `2DD010` | 39 | 1 | `netlib:85ADE0` |
| `2DD0A0` | 38 | 1 | `netlib:85AEA0` |
| `2DD140` | 47 | 1 | `netlib:85B630` |
| `2DD1F0` | 46 | 1 | `netlib:85B630` |
| `2DD2D0` | 48 | 1 | `netlib:85AB90` |
| `2DD360` | 45 | 1 | `netlib:85B520` |
| `2DD400` | 44 | 1 | `netlib:85B630` |
| `2DD4C0` | 43 | 1 | `netlib:85B520` |
| `2DD550` | 42 | 1 | `netlib:85B630` |
| `2DD5E0` | 37 | 1 | `netlib:85AB90` |
| `2DD670` | 34 | 2 | `netlib:85B2A0` |
| `2DD700` | 36 | 2 | `netlib:85B520` |
| `2DD790` | 35 | 2 | `netlib:85B380` |
| `2DD840` | 33 | 2 | `netlib:85B380` |
| `2DD8D0` | 32 | 1 | `netlib:85ADE0` |
| `2DD960` | 31 | 1 | `netlib:85AEA0` |
| `2DDA00` | 30 | 3 | `netlib:85ADE0` |
| `2DDAB0` | 29 | 3 | `netlib:85AEA0` |
| `2DDB80` | 28 | 1 | `connect:AEE4B0` |
| `2DDC50` | 18 | 7 | `netlib:836F40`, `lobby:9FB1B0` |
| `2DDD10` | 17 | 1 | `netlib:843D50` |
| `2DDDD0` | 20 | 4 | `netlib:843C50`, `lobby:9FB6F0` |
| `2DDE90` | 21 | 1 | `netlib:8622B0` |
| `2DDF30` | 11 | 4 | `netlib:843D00` |
| `2DE080` | 12 | 2 | `netlib:843D30` |
| `2DE190` | 4 | 1 | `netlib:843C50` |
| `2DE260` | 15 | 3 | `netlib:85ADE0` |
| `2DE2D0` | 14 | 21 | `netlib:843C50`, `netlib:846370` |
| `2DE380` | 13 | 0 | Only `https:C20438` found |
| `2DE430` | 8 | 3 | `netlib:874700`, `lobby:9FDD40` |
| `2DE530` | 9 | 2 | `netlib:874540`, `lobby:9FDFE0` |
| `2DE610` | 7 | 2 | `netlib:85F470`, `lobby:9FDFE0` |
| `2DE6E0` | 3 | 4 | `netlib:843C50`, `lobby:9FB6F0` |
| `2DE7A0` | 26 | 1 | `netlib:85F470` |
| `2DE880` | 25 | 2 | `netlib:85B2A0` |
| `2DE910` | 24 | 2 | `netlib:85B380` |
| `2DE9C0` | 23 | 5 | `netlib:85AEA0` |

[F] These functions account for 97 incoming sites outside `https` and 11 additional sites in `https`.

[F] The observed game-facing NETCNFIF wrapper entries are `2D9D28`, `2D9EB0`, `2D9ED0`, `2D9FB0`, `2DA018`, `2DA0A8`, `2DA838`, `2DA8F8`, `2DA938`, `2DA9C0`, `2DAC60`. They have 16 incoming game sites, including callers `netlib:843E10`, `netlib:843E80`, `connect:AE8450`, `connect:AE9050` and `3083C0`.

[F] The active platform override at `10E1C8` returns −1, causing the game to see no network adapter. No dedicated binding for all the socket functions above was found in the generated SDK binding table.

[I] For an offline native port, preserve the current unavailable-adapter behavior at the game-facing level and skip network module initialization. For an online feature, define a host networking interface above `netlib` and the lobby/connect logic. Original service availability and protocol compatibility are separate questions.

### 13.4 HTTPS overlay uncertainty

[F] The mapped `https` image contains 3,224 functions and 158,068 mapped words. The broad opcode classifier finds 66 syscall-like words, 17 `mfc0`, five `mtc0`, five `ctc2`, 175 cache-like words and 43 macro-class COP2 words.

[F] None of those 66 syscall-like words equals the normal zero-encoded `0x0000000C` used by the resident executable. They occur in five mapped regions:

| `https` function | Syscall-like words |
|---|---:|
| `B937D0` | 6 |
| `BBCB90` | 37 |
| `BF6070` | 15 |
| `C00AB0` | 3 |
| `C242C0` | 5 |

[F] The largest cache-like concentration is 100 words in `B9C1B0`. Fifteen of the seventeen `mfc0`-like words occur in `BFF980`. The `ctc2` matches occur in `B941C0`.

[?] These counts cannot be accepted as privileged hardware accesses. `PHASE1_REPORT.md` also identifies malformed targets and unsupported words in this image.

[F] The following regular-looking RPC clients do have valid direct transfers to the resident RPC entry.

| Group | Functions in `https` |
|---|---|
| Generic bind/call | `C01780`, `C01818` |
| Second bind | `C2A070`, service `90000100` |
| RPC client entries | `C28FC0`, `C291B0`, `C29230`, `C292B0`, `C29320`, `C29380`, `C29400`, `C29450`, `C294F0`, `C29550`, `C29630`, `C29680`, `C29740`, `C29800`, `C29870`, `C29930`, `C29990`, `C299F0`, `C29A50`, `C29AB0`, `C29BD0`, `C29C90`, `C29D30`, `C29DD0`, `C29E30`, `C29E90`, `C29EF0`, `C29F60`, `C29FD0` |

[F] `C01780` has a caller at `https:BFAAA0`. `C2A070` has incoming sites from `connect:AE2020`, `connect:AE5210` and `https:C2A820`.

[?] The precise service ownership and validity of all HTTPS overlay function boundaries remain open. No confirmed additional direct MMIO accesses were established there.

---

## 14. Subsystem summary and recommended cuts

[F] The counts below are static call sites at the named interfaces. They deliberately overlap where subsystems share an interface. They must not be added into one grand total.

[I] Difficulty estimates refer to removing the underlying PS2 dependency while maintaining game behavior. They assume the existing native renderer, HLE and audio work can be reused.

| Subsystem | Game-side sites [F] | Narrowest recommended cut [I] | Difficulty [I] |
|---|---:|---|---|
| Graphics 3D | 3 into `1435B0` | Native model-part submission at `1435B0`, preserve enclosing traversal | High |
| VU0 deformation | 3 into `141470`, 2 into its microprogram-producing children | CPU morph at `141660`/`141880`, then `141470` | Medium–high |
| Graphics 2D | 6 item submissions, 2 packet flushes, 7 known indirect draw families | `1EC140` and callbacks, flush at `1F5040` | High |
| General graphics commands | 264 A+D calls, 133 GIF helper calls, 44 calls to `1CEC70` | Replace scene/state emitters with explicit native operations | High |
| Textures | 9 combined sites into `138F00` and `146CF0` | Native texture handles at `146CF0` and `146040`, fallback at `138F00` | High |
| GS readback | 5 from 3 functions | `1015E8`, then replace caller-specific readbacks | Medium–high |
| Display and VSync | 22 across `13EA20`, `13E310`, `140590`, `14AAA0` | Native field scheduler and `13E310` presentation | Medium–high |
| Timers | 119 calls to `1105C8`, plus direct game timer accesses | Monotonic/simulation clock and frame profiling API | Medium |
| DMA | 12 queue submissions, 6 Send, 4 SendN, 5 direct-helper sites | `144CA0` completion interface, eliminate packet producers and D8/D9 copies | High |
| Audio | 42 Sony remote calls, 23 ADXT sites, 4 AUDIO RPC-wrapper sites, 6 bank-upload sites | ADXRNA, `24FA00`, `255BA0`, host mixer | Very high |
| CD/filesystem | 45 SDK-facing sites, 14 ADXF sites | Archive service at ADXF or `180FE0–181290`, separate clock provider | Medium |
| Pad/multitap | 20 pad, 38 multitap | `1551D0`, enumeration at `155510`/`155140` | Low–medium |
| Memory card | 44, including 1 unbound command | Host storage with libmc-compatible asynchronous completion | Medium |
| Threads/sync/interrupts | 109 selected kernel calls, plus 57 DIntr/EIntr | Game wrappers and explicit completion/field scheduler | Very high |
| IOP module lifecycle | 11 selected loader/reboot sites, 10 heap sites | `1207C0`, `1206C0`, `1205C0`, `120520` | Low after consumers are replaced |
| Movies | 1 call to `135C40` | Existing native movie interface | Low–medium |
| USB keyboard | 11 lifecycle/polling sites | `12E160` and keyboard initialization | Low |
| PSP link | 5 identified game-facing sites | `2FAA70–2FAA90`, optional import service | Medium or omit |
| Network | 97 socket-client sites, 16 configuration-wrapper sites, 1 socket initialization | Adapter availability for offline mode, host service above `netlib` otherwise | Low offline, very high online |
| Overlay platform | 2 installation, 2 release sites | `1FCEE0`, `1FC850`, scene/module lifecycle | Medium–high |

[F] For clarity, the selected DMA count of 27 combines different levels of the call graph. It excludes direct register stores in `100D18`, `1015E8`, `1424E0`, the IPU path and initialization/reset code, which are enumerated separately.

[F] The 109 kernel-site count includes the title overlay's decoder calls. The 257 candidate HTTPS sites in the same interface set are excluded. The summary's network count excludes the unresolved HTTPS-specific services.

### 14.1 Suggested removal order

| Order | Work | Dependency removed |
|---:|---|---|
| 1 | [I] Finish native movie playback and retain the `135C40` interface | MPEG, IPU, D3/D4, movie scratchpad and part of Sony sound setup |
| 2 | [I] Finish input, card and archive service coverage, including command 21 | SIO2-related modules, CD services, most FILEIO and peripheral dependencies |
| 3 | [I] Make keyboard and unused-module behavior independent of RPC binding | Additional IOP startup dependencies |
| 4 | [I] Complete native CRI renderer, then implement the Konami audio service | CRI_ADXI, AUDIO, SDRDRV, LIBSD, IOP execution and ultimately SPU2 |
| 5 | [I] Replace VU0 deformation and finish 3D clipping coverage | VIF0 and VU0 microprogram execution, residual VU1 workloads |
| 6 | [I] Introduce native texture identity, partial updates, render surfaces and explicit readback | GS VRAM addressing, CLUT and transfer emulation |
| 7 | [I] Replace 3D and 2D packet production, retaining submission-order checks | VIF1, GIF, graphics DMA, MARK ring and graphics scratchpad |
| 8 | [I] Replace field scheduling and remaining workers with explicit host services | EE timers, interrupt delivery and most kernel emulation |
| 9 | [I] Remove SDK startup, copied kernel code and overlay execution machinery as data structures are converted | Remaining PS2-specific bootstrap and dispatch |

[I] Steps 1–4 and 5–7 can progress independently. Removing kernel scheduling should follow the removal of its major asynchronous users. That ordering materially reduces the behavior the replacement scheduler needs to reproduce.

---

## 15. Open questions

1. **[?] Indirect calls.** The mapped instructions contain 1,592 `jalr`-class words. Some are draw callbacks, thread entries and service tables. A complete resolved indirect call graph is still missing. A direct-call count of zero cannot establish dead code.
2. **[?] HTTPS.** Separate executable code from data or encrypted regions before assigning hardware semantics to its privileged-opcode matches. The 30 RPC call sites and two bind sites need independent validation.
3. **[?] Computed MMIO.** The literal and constant-propagation audit finds direct register addresses, known channel pointers and known `$gp` scratchpad pointers. It cannot prove the absence of hardware addresses constructed from arbitrary runtime data or passed through several functions.
4. **[?] GS readback products.** Determine the exact source rectangle, format and consumer for each of the five `1015E8` sites. Confirm behavior in replay, save/edit screens and exceptional graphics transitions.
5. **[?] Additional graphics producers.** Classify all 44 calls to `1CEC70`, indirect queue items in `145200`, special scene packets and infrequent VU1 programs before retiring the packet backend.
6. **[?] VU0.** Verify every morph format and the reachability of dormant SDK VU0/VU1 debug execution routines. Establish whether any non-model activity relies on VU microprogram state.
7. **[?] Card RPC 21.** Determine its meaning and result contract at `memorycard:623E34`. Confirm the handling of commands 22, 27 and 53 under indirect dispatch.
8. **[?] Remaining peripheral calls.** Resolve `1118E0`, keyboard commands 4/5, USBPSPCM registration and the alternate FILEIO/device-command paths.
9. **[?] Kernel semantics.** Confirm the purpose of syscall 128 and unhandled management calls 6, 7, 13, 14, 107 and 123, including whether their direct callers can execute in supported configurations. Validate the secondary alarm/TLB stubs independently of the dispatcher's naming.
10. **[?] Audio protocol.** Complete command, bank, voice and sequence coverage for `770`, plus the exact requirements on SDRDRV after original movie playback is removed.
11. **[?] Runtime reachability.** This census is a static inventory. Existing historical traces cover ordinary startup, menus and matches better than the editor, conversion, networking, every replay mode and exceptional recovery paths.
12. **[?] Native completion ordering.** Establish the minimum observable behavior of VIF1_MARK, D1 completion, EE callback execution, disc operation completion and stream consumption. Removing a processor without replacing its completion semantics can leave a functional dependency on its former scheduler.

---

## 16. How the census was made

### 16.1 Inputs and restrictions

[F] The analysis was read-only. No repository files were written, no build was performed, no game or emulator executable was run, and no card, application, user setting or emulator lock was accessed for modification.

[F] The sandbox denied the initial `ps` process inspection, and the escalation request failed. The remaining work was restricted to reading the repository and offline analysis of existing artifacts. No claim is made about whether another game process was active.

[F] The main inputs were:

- `AGENTS.md`
- `docs/PORT_STATUS.md`, especially §7
- `docs/NATIVE_ROADMAP.md` §2
- `docs/NATIVE_PORT.md`
- `docs/GS_OFF.md`
- `docs/IOP_AUDIO.md`
- `docs/GAME_MOVIES.md`
- `docs/GAME_INTERNALS.md`
- `docs/MEMORY_MAP.md`
- `docs/PHASE0_REPORT.md`, `PHASE1_REPORT.md`, `PHASE2_STATUS.md`
- `docs/DESIGN_OVERLAYS.md`
- `tools/funcmaps.py`
- `work/funcmaps/images.json`, `work/funcmaps/*.csv`
- `elf/SLES_542.03`, `work/overlays/*.ovl`
- `work/dis/main.dis`, `title.dis`, `game.dis`, `memorycard.dis`
- `work/code_census.json`
- `work/gen/main/raw/` and `work/gen/sdk_bindings.inc`
- `ext/pes6decomp/config/units.txt`, `domains.txt`, `symbol_addrs.txt`, overlay inventories and selected decompiled source
- `recomp/harness/sdk_extra_bindings.txt`
- `recomp/runtime/` and the runtime files listed in §1.2

### 16.2 Static scan

[F] The scan operated on the original little-endian EE instruction words using the current function maps. It did not require a disassembler or recompilation.

| Result | Count |
|---|---:|
| Code images | 27 |
| Mapped functions | 34,044 |
| Resident mapped functions | 10,132 |
| Mapped words across all images | 3,028,627 |
| Resident mapped words | 625,693 |
| `jal` words | 223,328 |
| External `j` words retained for call-site analysis | 2,573 |
| Direct transfer records | 225,901 |
| Confirmed resident `syscall` instructions | 168 |
| Generated SDK bindings | 105 |

[F] The initial coarse hardware scan searched for `lui` building the register windows. A subsequent per-function constant-propagation pass tracked signed offsets, `ori`, pointer arithmetic, initialized resident words, `$gp` and known channel tables. Individual results were checked against disassembly and source. An additional pass without the `lui` prefilter exposed the scratchpad accesses in `143C30`, `143EA0` and `1443D0`.

[F] The broad main opcode census and the mapped census differ as follows.

| Opcode class | `work/code_census.json` | Mapped resident functions |
|---|---:|---:|
| syscall | 168 | 168 |
| mfc0 | 46 | 33 |
| mtc0 | 37 | 11 |
| ei/di | 27 | 26 |
| eret | 5 | 4 |
| cache | 18 | 17 |
| cfc2 | 60 | 60 |
| ctc2 | 41 | 41 |
| vcallmsr | 1 | 1 |

[F] The additional privileged instructions in the copied kernel area, and data decoded as instructions, account for the difference. The candidate cache instruction at `37122C`, for example, is the word `BE2AAAA4` in the data area.

### 16.3 Reproducible call-site and opcode scan

The following is a consolidated read-only version of the Python analysis used for the call graph, syscall list, target counts and module totals. Run from the repository root with `python3 -B` and provide the code on standard input.

```python
import bisect
import collections
import csv
import glob
import json
import re
import struct
from pathlib import Path

root = Path(".")
catalog = json.loads(
    (root / "work/funcmaps/images.json").read_text()
)["images"]

units = []
for line in (root / "ext/pes6decomp/config/units.txt").read_text().splitlines():
    if re.match(r"^[0-9a-fA-F]{8}\s", line):
        address, name, *_ = line.split()
        units.append((int(address, 16), name))

def unit_of(address):
    return units[bisect.bisect(units, (address, "~")) - 1][1]

functions = {}
images = {}
calls = collections.defaultdict(list)

for item in catalog:
    if not item["code"]:
        continue
    module = item["name"]
    base = item["load"]

    if module == "main":
        data = (root / "elf/SLES_542.03").read_bytes()[0x800:]
    else:
        matches = glob.glob(f"work/overlays/*_{module}.ovl")
        assert len(matches) == 1
        data = Path(matches[0]).read_bytes()

    images[module] = (base, data)

    with open(f"work/funcmaps/{module}.csv") as stream:
        for row in csv.DictReader(stream):
            start = int(row["start"], 16)
            end = int(row["end"], 16)
            count = (end - start) // 4
            words = struct.unpack_from(
                f"<{count}I", data, start - base
            )
            functions[module, start] = words

            for index, word in enumerate(words):
                opcode = word >> 26
                if opcode not in (2, 3):
                    continue
                target = (word & 0x03FFFFFF) << 2
                if opcode == 2 and start <= target < end:
                    continue
                calls[target].append(
                    (module, start, start + 4 * index, opcode)
                )

def source_class(record):
    module, function, pc, opcode = record
    if module == "https":
        return "https"
    if module != "main":
        return "game"
    # libmtap and the game pad manager share a nominal unit.
    if 0x1550E0 <= function < 0x155A00:
        return "game"
    if (0x12E370 <= function < 0x12E730
            or 0x154C58 <= function < 0x154CB8):
        return "library"
    if unit_of(function).startswith("game/"):
        return "game"
    return "library"

def show(target, module=None):
    records = calls.get(target, [])
    if module:
        records = [
            record for record in records
            if record[0] in ("main", module)
        ]
    print(f"\n{target:08X}", len(records),
          collections.Counter(map(source_class, records)))
    for image, function, pc, opcode in records:
        print(f"  {image}:{function:08X} @{pc:08X}",
              "jal" if opcode == 3 else "j")

print("images", len(images))
print("functions", len(functions))
print("words", sum(map(len, functions.values())))
print("transfers", collections.Counter(
    record[3] for records in calls.values() for record in records
))

for (module, function), words in functions.items():
    for index, word in enumerate(words):
        if word & 0xFC00003F != 0x0000000C:
            continue
        pc = function + 4 * index
        previous = words[index - 1] if index else 0
        number = previous & 0xFFFF
        if number >= 0x8000:
            number -= 0x10000

        if word == 12 and previous >> 16 == 0x2403:
            print("syscall", module, hex(function), hex(pc),
                  number, "stub callers", len(calls.get(pc - 4, [])))
        else:
            print("unconfirmed syscall-like word",
                  module, hex(function), hex(pc), hex(word))

for target in (
    0x1435B0, 0x1EC390, 0x1EC450, 0x1F5040,
    0x138F00, 0x146CF0, 0x1015E8,
    0x144CA0, 0x102228, 0x102290, 0x142040,
    0x1090C8, 0x1092A8, 0x105720, 0x105700,
    0x10E560, 0x112ED8, 0x168378,
    0x1157D8, 0x135C40, 0x14AAA0,
):
    show(target)

totals = collections.defaultdict(collections.Counter)

for (module, function), words in functions.items():
    for word in words:
        op = word >> 26
        rs = (word >> 21) & 31
        if op == 16:
            if rs == 0:
                totals[module]["mfc0"] += 1
            if rs == 4:
                totals[module]["mtc0"] += 1
        if op == 18:
            if rs == 2:
                totals[module]["cfc2"] += 1
            if rs == 6:
                totals[module]["ctc2"] += 1
            if rs >= 16:
                if word & 63 in (56, 57):
                    totals[module]["vcall"] += 1
                else:
                    totals[module]["macro"] += 1
        if op == 47:
            totals[module]["cache"] += 1
        for encoding, name in (
            (0x42000038, "ei"),
            (0x42000039, "di"),
            (0x42000018, "eret"),
            (0x0000000F, "sync"),
            (0x0000040F, "sync.p"),
        ):
            if word == encoding:
                totals[module][name] += 1

for module in images:
    print(module, dict(totals[module]))
```

### 16.4 Reproducible hardware-address scan

Append the following to the preceding script. [F] This reproduces the constant-address discovery method. [I] It is a candidate generator. Control flow, volatile state, address aliases, call-clobbered registers and values arriving through arguments still require inspection.

```python
def hardware_address(address):
    if address is None:
        return False

    address &= 0xFFFFFFFF
    if 0x70000000 <= address < 0x70004000:
        return True

    if 0x80000000 <= address < 0xC0000000:
        address &= 0x1FFFFFFF

    return (
        0x10000000 <= address < 0x10010000
        or 0x11000000 <= address < 0x11010000
        or 0x12000000 <= address < 0x12010000
    )

def trace_constants(module, function, words):
    registers = [None] * 32
    registers[0] = 0
    registers[28] = 0x3EF370
    resident = images["main"][1]

    for index, word in enumerate(words):
        op = word >> 26
        rs = (word >> 21) & 31
        rt = (word >> 16) & 31
        rd = (word >> 11) & 31
        funct = word & 63
        immediate = word & 0xFFFF
        signed = immediate - 65536 if immediate >= 32768 else immediate

        x, y = registers[rs], registers[rt]
        destination = rt
        value = None
        address = None

        if op == 15:
            value = immediate << 16
        elif op in (8, 9, 24, 25):
            if x is not None:
                value = x + signed
        elif op in (12, 13, 14):
            if x is not None:
                value = (x & immediate, x | immediate,
                         x ^ immediate)[op - 12]
        elif op in (0, 28):
            destination = rd
            if op == 0 and x is not None and y is not None:
                if funct in (32, 33, 44, 45):
                    value = x + y
                elif funct == 37:
                    value = x | y
                elif funct == 0:
                    value = y << ((word >> 6) & 31)
        elif (op in (26, 27, 30, 31)
              or op >= 32 and op not in (47, 51)):
            if x is not None:
                address = (x + signed) & 0xFFFFFFFF
            if (op in (35, 39) and address is not None
                    and 0x100000 <= address < 0x3E977C):
                value = struct.unpack_from(
                    "<I", resident, address - 0x100000
                )[0]
            if op in (31, 49, 54, 57, 62) or 40 <= op <= 46 or op >= 56:
                destination = 0
        elif (op in (16, 17, 18) and rs < 3) or op in (10, 11):
            pass
        else:
            destination = 0

        if destination:
            registers[destination] = (
                None if value is None else value & 0xFFFFFFFF
            )

        yield (function + 4 * index, op, address,
               value, tuple(registers))

for (module, function), words in functions.items():
    for pc, op, address, value, registers in trace_constants(
            module, function, words):
        if hardware_address(address):
            print("MMIO candidate",
                  f"{module}:{function:08X}",
                  f"@{pc:08X}", f"{address:08X}", f"op={op}")

# Resolve constant call arguments after the branch delay slot.
for target in (0x1090C8, 0x109580, 0x101EF8, 0x105040,
               0x105070, 0x105080, 0x144CA0, 0x142040):
    for module, function, call_pc, kind in calls[target]:
        for pc, op, address, value, registers in trace_constants(
                module, function, functions[module, function]):
            if pc == call_pc + 4:
                args = [
                    hex(v) if v is not None else "?"
                    for v in registers[4:8]
                ]
                print(hex(target), module, hex(function),
                      hex(call_pc), args)
                break

resident = images["main"][1]

for table in (0x3711E0, 0x3C3878):
    values = struct.unpack_from("<10I", resident, table - 0x100000)
    print(hex(table), [hex(v) for v in values])

for table, count in (
    (0x374760, 11), (0x374850, 1), (0x374880, 5),
    (0x3B43C0, 1), (0x3B7120, 5),
):
    for index in range(count):
        address = table + 20 * index
        row = struct.unpack_from("<5I", resident, address - 0x100000)
        name = row[1] - 0x100000
        print(hex(address),
              resident[name:name + 64].split(b"\0", 1)[0])
```

### 16.5 Reproducing subsystem counts

Append this section to the first script. [F] These are the target sets used to prevent inconsistent inclusion of library-internal calls.

```python
def addresses(spec):
    result = set()
    for part in spec.split():
        limits = [int(s, 16) for s in part.split("-")]
        if len(limits) == 1:
            result.add(limits[0])
        else:
            result.update(range(limits[0], limits[1], 4))
    return sorted(result)

groups = {
    "3D": "1435b0",
    "2D": "1ec390 1ec450",
    "2D flush": "1f5040",
    "textures": "138f00 146cf0",
    "readback": "1015e8",
    "display": "13ea20 13e310 140590 14aaa0",
    "DMA": "102228 102290 142040 144ca0",
    "CD": "1132c8-1153c0",
    "FILEIO": "10a1e8-10d610",
    "ADXF": "15c038-15e000",
    "ADXT": "164eb0-168640",
    "pad": "111650-112c28",
    "multitap": "154cb8 154dd8 154e48 154f98",
    "card": "1153c0-117380",
    "threads and interrupts": (
        "105040-105150 105160-105300 105360-1053f0 "
        "1064a0 106228 1063d8 105e40 105ea8 105f10 105f78"
    ),
    "interrupt masking": "10f420 10f470",
    "cache": "1055e0 105c58 105d98 108870",
    "IOP lifecycle": (
        "10dcf0 10df30 10e138 10e560 10e580 "
        "10ea90 10ea40 10e1c8"
    ),
    "IOP heap": "10d610 10d698 10d800",
    "movies": "135c40",
    "RPC": "1090c8 1092a8",
    "Sony audio": "112ed8",
    "AUDIO RPC wrappers": "255c10 255cf0",
    "bank upload": "255ba0",
    "keyboard": "12e370-12e6f0",
    "network configuration": (
        "2d9d28 2d9eb0 2d9ed0 2d9fb0 2da018 "
        "2da0a8 2da838 2da8f8 2da938 2da9c0 2dac60"
    ),
}

for label, spec in groups.items():
    records = [
        record for target in addresses(spec)
        for record in calls.get(target, [])
    ]
    print(label, len(records),
          dict(collections.Counter(map(source_class, records))))

socket_functions = {
    function for module, function, pc, kind in calls[0x1092A8]
    if module == "main" and 0x2DCEE0 <= function <= 0x2DE9C0
}
socket_records = [
    record for function in socket_functions
    for record in calls.get(function, [])
]
print("socket functions", len(socket_functions))
print("socket callers",
      dict(collections.Counter(map(source_class, socket_records))))
```

### 16.6 Source cross-checks

Representative read-only commands used alongside the Python scan:

```sh
head -80 tools/funcmaps.py
head -40 ext/pes6decomp/config/units.txt
cat recomp/harness/sdk_extra_bindings.txt
cat work/gen/sdk_bindings.inc

rg 'syscall|mfc0|mtc0|vcallms|cfc2|ctc2|sync.p' work/dis/main.dis

rg 'lui\s+\w+,0x(1000|1001|1100|1200|7000|b000)' \
  work/dis/main.dis work/dis/title.dis work/dis/game.dis

rg -i 'irx|dnas300' work/main_strings.txt

rg -n 'replaceFunction|lookupFunction|installMultitap' \
  recomp/runtime/pes6_*.cpp

rg -n 'handleSyscall|vu0StartMicroProgram|drainCompletedDmacHandlers' \
  ext/PS2Recomp/ps2xRuntime/src/lib/ps2_runtime.cpp

rg -n '0x1000|0x1100|m_gsReadbackCallback|kSprFromChannel' \
  ext/PS2Recomp/ps2xRuntime/src/lib/ps2_memory.cpp

rg -n 'case |SetDChain|GsPutIMR|SetVSyncFlag' \
  ext/PS2Recomp/ps2xRuntime/src/lib/Kernel/Syscalls/Dispatcher.cpp

rg -n 'Pes6Dma|Pes6GfxRing|Pes6GsPacket|Pes6DrawList|Pes6Model' \
  ext/pes6decomp/config/symbol_addrs.txt
```

[F] No `IDENTICO`/`DIVERSO` result is applicable to this census. It made no code changes and performed no runtime verification. The principal remaining measurement is a resolved indirect-call and execution-coverage census across the less frequently exercised scenes, using the static boundaries identified above.