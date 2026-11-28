# A second, fast GS renderer ("PCSX2 style"): feasibility study

Status: study of 24/11/2026 (session 42); **a first prototype exists since 25/11 (session 45), see "Prototype" right
below**. Companion to `docs/GS_METAL.md` (the exact renderer) and `docs/GS_VULKAN.md`.

## Sessione 47 (26/11): niente attesa del GPU su upload e CLUT [F]

**Il problema** (profilo in partita, `PS2X_VU1_THREAD=1`, renderer veloce, scala 2): il thread worker VIF1/VU1/GS
passava il ~56% del tempo in `-[MTLCommandBuffer waitUntilCompleted]`. A ogni trasferimento host→local (texture via
PATH2/DIRECT: `BeginTransfer`/`UploadImage`) e a ogni `LoadClut`, `cpuWrites`/`cpuReads` facevano `submit(true)` appena
c'era lavoro GPU in coda che toccava la memoria locale, in qualunque pagina. Il thread di gioco, a sua volta, aspettava il
worker per l'85% del tempo.

**La correzione** (`gs_fast_metal.mm`): il lavoro GPU sulla memoria locale (e sui piani ×N) è tracciato per pagina da 8 KiB.
- Pagine toccate dalle op registrate dall'ultimo submit (`m_recAll`/`m_recWrite`, `notePages`) e, per ogni command buffer
  inviato e non ancora completato, le pagine che legge e quelle che scrive (`m_inflight`).
- Load legge le pagine del target, Store le scrive, Decode/DecodeRT leggono le pagine della texture, Snapshot legge le
  pagine che la presentazione guarda. Il blit copia tutta la memoria locale, ma della copia si guardano solo quelle.
  Draw non tocca la memoria locale: target e pool.
- Una scrittura CPU su pagine `p` aspetta solo il command buffer più recente che legge o scrive `p`. Una sola coda,
  quindi aspettarlo vuol dire aspettare anche quelli prima. Una lettura CPU aspetta solo quello più recente che scrive
  `p`. Le op registrate che toccano `p` vengono inviate prima (`waitPages`).
- Il resto non cambia: write-back dei target sporchi su quelle pagine, invalidazione di target e texture dopo la
  scrittura, `ReadVram`/`SnapshotVram`/`Reset` con attesa completa.
- Scelta rispetto alla copia via GPU da staging: quella richiede uno swizzle in scrittura sul GPU per tutti i PSM, e
  gli upload parziali di pagina leggono comunque lo stato corrente. Le fence per pagina tolgono le attese senza
  cambiare chi scrive cosa.

**Identità [F]** (`work/vu1fast/gsr/`: `x1.sh`, `xn.sh`, gs_replay privato con il runtime della correzione):

| traccia | ×1 veloce = registrazione | `--async` ×1 | ×2 veloce = esatto ×2 (nativo / immagine ×2) |
|---|---|---|---|
| menu | 414/414 | 414/414 | 414/414 / 414/414 |
| closeup | 309/309 | 309/309 | 309/309 / 309/309 |
| match_wide | 328/328 | 328/328 | 328/328 / 328/328 |
| match_wide_fastlive | 479/479 | 479/479 | 479/479 / 479/479 |
| menus_fastlive | 859/859 | 859/859 | 859/859 / 859/859 |
| pause_menu | 230/230 | 230/230 | 230/230 / 230/230 |

**Verifica dal vivo [F]:** partita registrata con il renderer veloce nuovo (`PS2X_GS_RECORD`, scena 8 + 1500 vblank,
10 s; `PS2X_VU1_THREAD=1`, VU1 fast, tempo reale, `PS2X_PRESENT_SYNC=1`), riprodotta con il renderer esatto: **371/371
identiche** (`work/vu1fast/gsr/live_fast_x1_sync.trace.gz`).
- Attenzione per le prossime verifiche dal vivo: in headless con `PS2X_HEADLESS_PRESENT=1` la presentazione è asincrona.
  Allora gli hash registrati sono quelli delle immagini mostrate (in ritardo di 1-3 presentazioni): il replay normale ne
  trova identiche solo le immagini senza disegno (89/500), `--async` 469/500. Per la verifica serve
  `PS2X_PRESENT_SYNC=1`.

**Attese e tempi** (`PS2X_GS_FASTSTATS=1`, nuova riga "CPU accesses to local memory"):
- replay: da ~50.000 attese per traccia a ~200-900. Quelle rimaste sono tutte letture CPU di pagine appena scritte da un
  write-back (presentazione sincrona, CLUT).
- tempo del replay ×1: closeup 7,1 → 3,5 s, match_wide 8,8 → 3,4 s (con `--async` 2,0-2,4 s).

**In partita** (tempo reale, headless, renderer veloce, scala 2, `PS2X_VU1_THREAD=1`, VU1 fast; insieme alle correzioni
`gif-reg` del runtime, vedi `PHASE2_STATUS.md`): **17,4 → 34,0 immagini/s**. `work/perf_procstat` su 20 s: 1,15 core,
3,6 GHz, IPC 5,5, 4,9 W, 118 Mcicli per immagine. Il worker ora: VU1 28%, GS 19% (`UploadImage` 10%), attese del GPU
25%, inattivo 13%.

### Sessione 47b: decode da copie ombra [F]

Le attese GPU rimaste nel worker erano tutte upload di texture su pagine lette da una Decode in volo: 8.658 in una run
(`work/vu1fast/runs/waits1`, `GPU waits by caller: upload-begin`).
- Ora una Decode legge da una **copia ombra** delle sole pagine della texture, fatta quando la Decode viene registrata.
  Una copia ombra per command buffer, grande quanto la memoria locale e, se serve, i piani: un buffer `Shared` riciclato
  quando il command buffer finisce. Il kernel non cambia, cambia solo il buffer legato agli indici 0/2.
- È la stessa cosa che il GPU avrebbe letto: si usa solo se nessuna scrittura GPU in sospeso tocca quelle pagine.
  Altrimenti (write-back di un target) si legge la memoria locale come prima.
- Se una pagina già copiata per una Decode della stessa registrazione è cambiata nel frattempo (upload in mezzo), la
  registrazione viene inviata prima e si comincia una copia nuova (contatore "early submits").
- `PS2X_GS_FAST_SHADOW=0` = come prima.

Identità [F]:
- 6 tracce identiche a 1× e a 2× (nativo e immagine ×2).
- Dal vivo con `PS2X_PRESENT_SYNC=1`: **382/382 identiche** (`gsr/live_shadow_x1_sync.trace.gz`).
- `--async`: identiche se si accettano fino a 8 presentazioni di ritardo (prova con una copia di gs_replay con la
  finestra a 8). Con la finestra a 3 del tool, 225-229/230 e 327/328: il replay, più veloce, accumula più ritardo.
  Non sono immagini sbagliate.

Misura [F] (tempo reale, headless, ×2, `PS2X_VU1_THREAD=1`, VU1 fast; `runs/waits1` → `runs/shadow1`):
- primi 120 s della partita: **29,8 → 44,9 immagini/s**;
- finestra procstat: 35,9 → 50,2 immagini/s, Mcicli per immagine 99 → 101: il lavoro non si sposta sulla CPU;
- copie: ~38 MB/s;
- worker occupato 89% → 76%;
- attese GPU per upload: 8.658 → 2.

### Sessione 48: immagine ×1 sul GPU, buffer in pool, arrotondamento per pacchetto [F]

- **Presentazione nativa (×1) sul GPU.** Lo stesso kernel `fast_present_hi` con N=1 produce il `PresentationFrame` di
  `GSCpuBackend::PresentFromLocalMemory`: 640×512, immagine in alto a sinistra, zeri attorno.
  - `PlanPlanesInterleaved` ora restituisce anche `displayFbp`, `sourceFbp` e `usedPreferred`.
  - Percorso asincrono: la composizione segue la copia snapshot, nello stesso command buffer. Percorso sincrono: un
    command buffer suo; non serve più la copia della memoria sulla CPU.
  - I casi non coperti dal piano tornano al presenter CPU: FBP 0 con il ripiego su un frame nero, formati non a
    colori, interlacciato non Weave.
  - Esattezza:
    - `gs_replay` ×1: 6/6 tracce identiche alla registrazione;
    - ×2: nativa e ×2 identiche all'esatto;
    - `--async` ×1: ogni hash è un'immagine del renderer esatto ×1, su 5 tracce.
  - Contatore: `1x pictures` nella riga `[gs:fast] ... composed on the GPU`.
- **Buffer per submit in pool.** Vertici, stati, CLUT e record vanno in buffer condivisi riutilizzati quando il GPU ha
  finito, invece di 4 `newBufferWithBytes` per submit.
- **Arrotondamento una volta per pacchetto.** `GS::processGIFPacket` mette round-to-nearest per tutto il pacchetto, non
  più due `fesetround` per disegno in `vertexKick`.
  - L'unica conversione che dipende dal modo, la Z a 32 bit del vertice, usa il modo del chiamante: `GS::vertexZ`
    tronca in modo esplicito se il chiamante è in round-toward-zero (l'XGKICK del VU1), quindi il risultato non cambia.
  - Verifica dal vivo: registrazione in partita con il renderer fast, worker VU1 attivo, riprodotta con l'esatto:
    302/302 immagini identiche.
- Misure: `docs/PHASE2_STATUS.md`, sessione 48.

### Sessione 47d: immagine ×N composta sul GPU — integrata [F]

- Prima la CPU componeva a ogni presentazione l'immagine ×N dai piani (`GSCpuBackend::PresentPlanesInterleaved`).
  Ora lo fa il kernel `fast_present_hi` in `gs_fast_metal.mm`, con le stesse tabelle di indirizzi e la stessa
  aritmetica: fetch CT32/CT24/16 bit, merge con `blendPresentationChannel`, sfondo, `0xFF` in alfa.
  - Le tabelle arrivano da `GSCpuBackend::PlanPlanesInterleaved` (nuova, in `gs_cpu_backend.{h,cpp}`: il preambolo di
    `PresentPlanesInterleaved` senza la composizione).
  - Le tabelle sono messe in cache come buffer GPU, con chiave (psm, base, fbw, origine, dimensioni).
  - I casi che il piano non copre tornano al percorso CPU.
- Finestra e headless fanno lo stesso percorso: la presentazione asincrona copia la memoria nello slot snapshot
  (`m_snap`).
  - Subito dopo, nello stesso command buffer, si codifica la composizione in `m_snapHi[slot]`.
  - `Present` pubblica il buffer con `gsHwPublishHiResFrame`.
  - La presentazione sincrona (renderer bloccato) compone in un command buffer suo e aspetta.
- Interruttore: `PS2X_GS_FAST_GPUPRESENT=0` torna alla CPU. Contatore: `[gs:fast] x2 pictures composed on the GPU`
  (con `PS2X_GS_FASTSTATS`).
- **Esatto.**
  - `xn.sh 2`: ×2 identico all'esatto ×2 su tutte e 6 le tracce (414, 309, 328, 479, 859 e 230 su 414, 309, 328, 479,
    859 e 230).
  - `--async`: ogni coppia di hash (nativo, ×2) è una coppia prodotta dal renderer esatto, 0 discordanze su 5 tracce.
  - Le immagini sono confrontate per coppia, non riga per riga, perché in async quale immagine viene presentata dipende
    dai tempi.
- **Misura** (`eff.sh`: menu al tetto, finestra 45-70 s, 2 coppie alternate):
  - Mcicli per immagine: 61 → 38/39;
  - W CPU: 2,50/2,60 → 1,39/1,36 (−46%);
  - core: 0,96 → 0,70;
  - GHz: 3,1 → 2,7;
  - fps invariati (49).
  - GPU: mediana per immagine 3,00 contro 3,15 ms in `gs_replay` (`menus_fastlive`), nel rumore.
- Non fatto: saltare la composizione se l'immagine non cambia. Il costo CPU rimasto è una memcpy di 4 MB per immagine,
  sul thread di presentazione.

### Sessione 47c: upload a ×N replicati sul GPU — provato e scartato [F]

- Idea: un upload che copre pagine intere (con un formato che scrive tutti i byte: CT32, CT16/S, Z32, Z16/S, T8, T4)
  lascia quelle pagine uguali nella memoria locale e nei piani. I piani si potevano quindi aggiornare con un blit GPU,
  dalla copia ombra e nell'ordine del command buffer, invece che con tre upload CPU in più.
- Esatto: ×2 identico all'esatto ×2 su tutte e 6 le tracce, ×1 invariato.
- **Più lento** dal vivo, nelle stesse condizioni della macchina: primi 120 s di partita 34,0 contro 42,3 immagini/s,
  Mcicli per immagine 99 contro 90 (`runs/repl1` contro `runs/norepl1`).
- Il motivo: nascono attese nuove (4.403 attese CPU sui piani: upload parziali e decode ×N su pagine con una
  replicazione in sospeso), più le copie ombra e gli invii anticipati.
- Codice tolto; il tentativo è salvato in `work/vu1fast/gsr/gs_fast_metal.replicate_attempt.mm`.

## Session 46: internal resolution, asynchronous presentation, direct render-to-texture [F]

All of it in `ps2xRuntime/src/lib/gs/hw/gs_fast_metal.mm` (plus two small helpers in `gs_hw_renderer.cpp` /
`gs_hw_present.h` and one `#ifdef` in `gs_hw_shader_common.h`); `gs_frontend.h` untouched. Every step was replayed on all
six traces in `work/gsrec/` (scripts and results in `work/gsrec/s46/`: `x1check.sh`, `xncheck.sh <N>`, `bench.sh`).

- **`PS2X_GS_SCALE=2..8` works with the fast renderer** (it was ignored). Same model as the exact renderer's planes
  (`docs/GS_METAL.md`, "Higher internal resolution"), so the exact ×N renderer is the oracle: targets are N times larger
  textures in which fine pixel `(fx, fy)` = GS pixel `(fx/N, fy/N)` of plane `(fx%N) + (fy%N)*N`, sampled at the same
  sub-pixel position (the fragment entry computes `spx/spy` exactly as `gs_fs_hi`); the vertex shader keeps GS
  coordinates (clip space does not depend on the viewport, which is the fine size). Load/store kernels move fine pixels
  between the target and the right plane; planes 1..N²-1 are one page-aligned allocation shared with the GPU, with a CPU
  backend per plane for the CPU-side operations (uploads, local-to-local copies, clears, `WriteVram`, reset), exactly
  like the exact renderer. `m_hiDetail` (pages drawn since their last upload) decides `GSF_HITEX`; such a texture is
  decoded from the planes into an N-times larger linear texture (`gs_texel_hi` reads it through `gs_texel_fetch` under
  `GS_TEXEL_FETCH`). The N-times picture: `GSCpuBackend::PresentPlanesInterleaved` on local memory + planes (CPU presenter
  per plane as fallback), handed to the window / `gs_replay` with `gsHwPublishHiResFrame`; `gsHwSetScale` makes
  `gsHwScale()` report N. Forced bilinear (F3, `PS2X_GS_TEX_FILTER`) now also applies to the fast renderer.
- **Asynchronous presentation** (default in the window, `PS2X_PRESENT_SYNC=1` = synchronous as before): `Flush` and
  `Sync(Presentation)` return at once; `Present` (if the game thread is not inside the renderer) queues the write-back of
  the displayed buffers and a GPU blit of local memory (+ the planes' display byte range) into one of three snapshot
  slots, and shows the newest completed slot with the display registers of its time (at most a presentation or two
  old). Neither thread waits for the GPU there. `gs_replay --async` checks it: every shown picture must be one of the
  recording's pictures of this presentation or of the 3 before.
- **Render-to-texture read directly from the target** (`PS2X_GS_FAST_RTT=store` = the session-45 write-back + decode):
  a texture whose pages touch exactly one dirty target, with the same pixel layout (CT32/CT24 on a 32-bit target,
  CT16/CT16S on the same format), the same buffer width and every 8x8 (16x8) block at the same address as target pixel
  `(u+dx, v+dy)` (checked on the CPU once per key), is copied from the target texture into the pool (`fast_decode_rt`;
  texels outside the target from local memory). The frame→display copy no longer writes the 3D frame back to local
  memory every frame ("texture" write-backs went from ~1 per frame to 0). Cache entries remember the target's draw
  counter and are re-read after the next draw into it.
- **Fewer render passes**: texture decodes from local memory that sit between draws into the same targets are encoded
  before that render pass instead of splitting it (draws only write targets; inside one command buffer only a
  write-back changes local memory; each decode has its own pool range). Match: ~1.8 → ~1.0 passes per submit
  (`PS2X_GS_FAST_HOIST=0` = off). Each pass loads and stores its whole attachments, which costs more at ×2/×3.
- `PS2X_GS_FASTSTATS=1` also prints GPU busy time per 2 s and the asynchronous presentation counters.

Results (all identical, bit for bit):

| trace | ×1 fast = recording | ×2 fast = exact ×2 (native / ×2 picture) | ×3 fast = exact ×3 | `--async` ×1 |
|---|---|---|---|---|
| menu | 414/414 | 414/414 / 414/414 | 414/414 / 414/414 | 414/414 (297 one presentation late, 3 two late) |
| closeup | 309/309 | 309/309 / 309/309 | 309/309 / 309/309 | 309/309 |
| match_wide | 328/328 | 328/328 / 328/328 | 328/328 / 328/328 | 328/328 |
| match_wide_fastlive | 479/479 | 479/479 / 479/479 | 479/479 / 479/479 | |
| menus_fastlive | 859/859 | 859/859 / 859/859 | 859/859 / 859/859 | |
| pause_menu | 230/230 | 230/230 / 230/230 | 230/230 / 230/230 | |

GPU ms per presented frame (median / p95, `gs_replay --repeat 2`, M3; `work/gsrec/s46/bench_D.txt`, the quietest of three
rounds: another agent's game run was on the GPU all evening, and in the noisier rounds both renderers measured 1.5-4x
higher, `bench_C.txt`):

| trace | ×1 exact → fast | ×2 exact → fast | ×3 exact → fast |
|---|---|---|---|
| menu | 3.06 / 9.15 → **1.28 / 3.12** | 10.64 / 33.83 → **4.63 / 11.70** | |
| entrance close-ups | 7.49 / 15.49 → **2.54 / 4.13** | 24.20 / 50.27 → **15.01 / 35.26** | |
| match, wide camera | 8.02 / 16.17 → **2.25 / 3.62** | 37.45 / 64.29 → **6.55 / 12.42** | 71.06 / 149.15 → **34.15 / 56.54** |

So the match at ×2 needs ~6.5 ms of GPU per frame instead of ~37 (5.7x), ×3 about half of the exact renderer. The
close-ups gain least at ×2 (1.6x): their cost is the per-sample shading of heavy overdraw (faces, hair), which this
prototype still runs fully per fine pixel; that is where step 4 of the study (hardware filtering, fixed-function blending)
would pay. The two session-46 GPU-side changes measured no difference on the match trace (`PS2X_GS_FAST_RTT=store
PS2X_GS_FAST_HOIST=0` 2.25 / 6.88 ms vs 2.24 / 6.75 ms at ×1 / ×2): the frame write-back and the extra passes were
not the cost. They stay on (fewer passes, no per-frame write-back of the 3D frame) and can be switched off.

In the window: see `PHASE2_STATUS.md`, session 46.

## Prototype (session 45) [F]

`PES6_GS_RENDERER=fast` (or `PS2X_GS_RENDERER=fast`; settings panel: Grafica → "Renderer grafico" → "Veloce (stile
PCSX2)") selects it; `accurate` / unset = the exact renderer, which stays the default and is not changed by it. If the
fast one cannot start (no Apple GPU, shader error) the exact one is used and the log says so. Metal only. (Session 45
state: ×1 only and synchronous presentation; both added in session 46, above.) Source: `ps2xRuntime/src/lib/gs/hw/gs_fast_metal.mm` + `include/runtime/gs/gs_fast_renderer.h`
(in `recomp/patches/ps2recomp-local.patch`), selection in `gs_frontend.cpp`, `gs_replay ... fast`.

It is not yet the full design of §3 (no RGBA textures, no fixed-function blending): it is the cheapest step that removes
what makes the exact renderer expensive while keeping its arithmetic, so the oracle can demand identity:

| | exact renderer | fast prototype |
|---|---|---|
| frame / Z | swizzled local memory, read-modify-write per fragment under a raster order group | GPU render targets (R32Uint, raw GS pixel values: CT32/24/16, Z32/24/16 as stored), read with **framebuffer fetch** (tile memory; the GPU orders fragments of one pixel); one pass per run of draws to the same frame/Z pair |
| GS pixel arithmetic | `gs_hw_shader_common.h` | the same code (`gs_shade` for coverage, interpolation, texture, TFX, fog, alpha test; `gs_pixel_commit` copied with the fetched values): bit-exact by construction |
| textures | 1-4 swizzle computations + CLUT descriptor reads per texel | decoded once (GPU kernel) into a linear pool of raw texels, key (TBP, TBW, PSM, 2^TW, 2^TH), dropped when one of their 8 KiB pages is written; CLUT = baked values from the CPU backend's CLUT (`SaveClutState`) |
| triangles | bounding box quad, the shader rejects outside pixels | the triangle **grown by one pixel** on each side (the shader still decides coverage exactly; acute corners fall back to the box): about half the fragments |
| local memory | the truth | still the truth outside the targets: a target is loaded from it on first use (GPU kernel) and written back (GPU kernel) before anything reads its pages (a texture = render-to-texture, the presentation: only the displayed buffers, the CPU); CPU-side operations (uploads, local-to-local/host, clears, `WriteVram`, CLUT loads) wait for the GPU and use the CPU backend on the same memory, then drop the targets/textures on the pages they wrote |

Results (gs_replay, best of three rounds, M3; `docs/GS_RECORD_REPLAY.md`):

| trace | identical to the recording | GPU ms/frame median (exact → fast) | p95 (exact → fast) |
|---|---|---|---|
| menu | 414/414 | 2.83 → **1.36** | 8.72 → 3.38 |
| entrance close-ups | 309/309 | 7.29 → **2.61** | 11.94 → 4.39 |
| match, wide camera | 328/328 | 7.87 → **2.29** | 15.00 → 3.66 |

Live: the game played the match headless with `PES6_GS_RENDERER=fast` at full speed, and its recording
(`match_wide_fastlive.trace.gz`, hashes of the fast renderer's pictures) replays 479/479 identical with the exact
renderer, and 20 s of menus (settings, formation, loading into the match; `menus_fastlive.trace.gz`) 859/859:
**the fast renderer is bit-exact against the exact one in the game too**. The pause menu trace: 230/230. Counters (`PS2X_GS_FASTSTATS=1`)
in the match: per presented frame ~2 target write-backs (the 3D frame for the frame→display copy, the display buffer for
the presentation), ~8 texture decodes (textures re-uploaded every frame), no target reload.

Wall time of `gs_replay` is about the same as the exact renderer (the CPU side is unchanged: per-primitive set-up, the
CLUT copy, waits before CPU-side operations); the gain is GPU time.

Next steps, in order of value:
1. Internal resolution (×2/×3) with this structure: targets at N× (the shader's coverage/attributes at sub-pixel
   positions as the exact `GS_HIRES` path does), write-back = the native sample; the frame→display copy reads the N×
   frame target directly instead of a write-back + decode. This is where the study's "×2-×4 at 25 images/s" comes from.
2. Render-to-texture without the round trip: sample the target texture when TEX0 is exactly a target (the frame→display
   copy), instead of write-back + decode of 16 strips per frame.
3. Asynchronous presentation (as session 37 for the exact renderer) and fewer waits: uploads on the GPU timeline
   (staging buffer + kernel) instead of a CPU wait before each upload that follows queued GPU work.
4. Then the study's real "fast" steps where they pay off: RGBA textures with hardware filtering for the common
   cases, fixed-function blending; the oracle then switches from identity to tolerances (§3.3 point 4).

**In one paragraph.** The exact renderer keeps GS local memory as the only truth and runs the whole GS pixel pipeline
per fragment under a raster order group. That makes it exact and simple to reason about, but every fragment pays for
swizzled addressing, CLUT lookups and an ordered read-modify-write. At ×2 a match frame costs ~41 ms of GPU on the M3
(`PHASE2_STATUS.md`, session 39), right at the 40 ms a 25 images/s match allows. A second renderer in the style of
PCSX2's hardware renderer would keep render targets and decoded textures as native GPU textures and use the GPU's own
depth test and blending where they match the GS. Pixels would be a few times cheaper, and any internal scale would cost
little more than the fill. It would run as an option (`PS2X_GS_RENDERER=fast`), and the exact renderer would stay the
default **and become the oracle**: the same GS command stream goes through both, and every difference is located
automatically, frame by frame and draw by draw. PES6 is a good candidate because it uses very little of the GS's
trickery (one 3D target, one display buffer, one render-to-texture pattern). Estimate: 7–11 weeks to a fast Metal
renderer that plays PES6 at ×2–×4 with automated checks, plus 2–3 weeks for Vulkan. A wholesale port of PCSX2's GS is
possible under the licence, but it is not the cheaper path.

## 1. Why another renderer, and why not just make the exact one faster

Cost of the exact renderer (measured, `PHASE2_STATUS.md` sessions 36 and 39):

| | GPU ms per frame |
|---|---|
| ×1 match (median / p90) | 23.8 / 41.2 |
| ×2 match (final design, planes) | 40.7 / 59.0 |
| ×3 / ×4 | did not reach the match in 240 s |
| ×1 entrance, coverage only / no texture / everything | 7.5 / 41 / 42 (after the two-halves split; 140 before) |

Session 42, windowed play at ×2 on an idle machine: the match draws 14–21 images/s instead of 25, with 27–43 ms of GPU
per command buffer. The cost has a structural cause: ~8 Mpx of fragments per frame (overdraw ~28 in the entrance),
~90% bilinear T8 with a 32-bit CLUT. Each fragment does 4 texel fetches, each of which is a swizzle computation plus a
CLUT entry descriptor read plus the palette read, and then an ordered frame/Z read-modify-write in the GS format. The
TODO items that remain ("CLUT entries resolved once per CLUT version", "triangle-shaped raster") would give maybe
1.3–1.6× at ×2, probably not 25 stable images/s, and nothing for ×3/×4. A renderer that decodes each texture once into
an RGBA8 texture, samples it with the hardware bilinear filter, and blends in fixed function removes most of the
per-fragment work. That is what PCSX2's and Dolphin's hardware renderers do, and why they reach high internal
resolutions on modest GPUs (PCSX2 on Apple Silicon at 3–4× native is common; not measured here for PES6).

The decision (24/11, with the user) is not to optimise the exact ×2 further but to study this renderer.

## 2. What PES6 needs from the GS (the critical cases)

Known from our own logs (`PS2X_GS_RTTLOG`, `PS2X_GS_HWSTATS`, `PS2X_GS_OPSTATS`, `PHASE2_STATUS.md` sessions 22–41):

| Feature | PES6 usage | Fast-renderer handling | Risk |
|---|---|---|---|
| Render targets | **two**: 3D frame FBP 0x000 CT32 FBW 8 (Z16S at 0x0C0), display FBP 0x080 CT16S; a few single clears elsewhere | two GPU colour textures (RGBA8; the CT16S one keeps 5:5:5:1 semantics by quantising on write, or as RGBA8 with a "16-bit" flag) + one depth texture | low |
| Render-to-texture | **one** pattern: frame→display copy, 16 sprites 32×512, point sampled 1:1, `ABE` with alpha 0x44 (Cs·As + Cd·(1−As)), i.e. the frame is blended into the display with the frame's own alpha | recognise "source = live RT" in the texture cache, sample the RT texture directly (same scale) | low (it is *the* PCSX2 case) |
| Textures | ~90% of textured pixels T8 + CLUT32 (CSM1), bilinear; T4 + CLUT16, CT32, CT16 for UI | decode on first use into RGBA8 (or keep the index texture + a palette texture and filter in the shader, as PCSX2 does for "palette" mode); key (TBP, TBW, PSM, TW/TH, CLUT hash); invalidate by page when uploads hit | medium: bilinear *after* CLUT lookup (GS order) means a palettised texture must be decoded or filtered manually |
| CLUT | loaded from uploads (CLD), CSA offsets, 16- and 32-bit entries; never from a drawn buffer (RTTLOG) | CPU-side CLUT copy per version (we already track versions and "bakes") | low |
| Z | Z16S, ZTST GEQUAL/ALWAYS, ZMSK used | 32-bit float or 16-bit unorm depth; the GS compares integers after the format clamp: map Z to the 16-bit integer grid (as the exact path does) and use `depth16Unorm` with an exact conversion, or emulate in the shader for the few draws where it matters | medium: z-fighting/decal differences |
| Alpha test | ATST with AFAIL modes (KEEP, FB_ONLY, ZB_ONLY) | shader `discard` + two-pass for FB_ONLY/ZB_ONLY (PCSX2 does this) | medium |
| Blending | (A−B)·C>>7 + D: the common modes (alpha, additive, FIX) map to fixed function; `PABE`, `FBA`, colour clamp | fixed function where the equation exists; Metal: programmable blending (framebuffer fetch is native on Apple GPUs) for the rest; Vulkan: copy-and-sample or `VK_EXT_rasterization_order_attachment_access` | medium; needs the census (§6, step 0) |
| Destination alpha test (DATE) | to be measured | stencil-based (PCSX2) or framebuffer fetch | unknown |
| Fog | used in the match (FGE) | shader | low |
| FBMSK | to be measured | colour write mask for whole channels; framebuffer fetch for partial | low/medium |
| Dithering (DTHE) | not implemented by either renderer | ignore (matches the exact one) | — |
| Read-back | VIF1 DIR=0 read of the display after the entrance (freeze frame, 253 rows CT16S), then re-uploaded | download the display texture to local memory on demand (texture → swizzled CT16S on the GPU or CPU) | low, but must be exact for the oracle |
| Local-to-local transfers, `ClearFramebuffer`, single `WriteVram` | rare | "dirty" tracking in both directions: download the RT region, apply on the CPU, invalidate the texture (fallback path, §3.3) | medium |
| Presentation | both circuits read FBP 0x80 (same DBX/DBY), PMODE blend, progressive | sample the display texture directly (no CPU presentation at all) | low |
| HUD and text | 1:1 sprites with `floor(u)` = exact texels | at ×N: sprites with half-texel offsets bleed neighbouring texels (PCSX2's "align sprite"/"round sprite" hacks); the exact path already keeps sprite coverage native | medium |
| Two-triangle quads | pitch, fades | top-left fill rule is native in GPUs | none |

Numbers still to measure (step 0): the blend equations and ATST/DATE/FBMSK combinations actually used, with pixel
areas; how often textures are re-uploaded per frame; how many distinct texture keys per frame; transfers per frame.

## 3. Architecture

### 3.1 Where it plugs in

```
GS frontend (gs_frontend.cpp)  ── GSRasterBackend interface (Submit, LoadClut, BeginTransfer/UploadImage, Present, ...)
   ├─ GSCpuBackend            software, exact
   ├─ GSHwRenderer            exact, GPU (Metal/Vulkan device)            = the ORACLE
   └─ GSFastRenderer (new)    textures + fixed function, any scale (Metal device first, then Vulkan)
```

The frontend already hands every backend the same decoded state (`GSPrimitiveBatch`: vertices, context registers,
TEX0/CLAMP/TEXA/ALPHA/TEST/FRAME/ZBUF). The fast renderer is a new `GSRasterBackend`, so nothing upstream changes.
`PS2X_GS_VERIFY` already runs a shadow backend on the same commands; the oracle mode reuses that mechanism with the
exact renderer as the shadow.

### 3.2 Inside

- **Target cache.** GS frame/Z buffers → GPU textures at N× scale, keyed by (BP, BW, PSM). PES6 needs exactly two
  colour targets and one depth target, so a general PCSX2-style target cache (with its heuristics for buffers that
  move, overlap or change format) can start minimal: create on first use, and fall back to the exact path on any
  aliasing the cache does not understand.
- **Texture cache.** Decoding from local memory (the CPU backend's read functions or the exact shader's swizzle
  tables, on the GPU: a compute "decode" pass that reads local memory and writes RGBA8 is easy because we already have
  local memory as a Metal buffer). Invalidation by 8 KiB page: the exact renderer's `gs_hw_pages.h` page sets are
  reusable as they are. Textures that are a live target → sample the target texture (render-to-texture).
- **Draw.** Batch consecutive primitives with the same pipeline state. Vertex shader: GS screen coordinates → clip
  space at N× with the GS pixel-centre convention; ST/Q or UV → normalised texcoords; the TFX/TCC/fog/alpha-test logic
  in one "uber" fragment shader with function constants (Metal) / specialisation constants (Vulkan) per state.
- **Fallback.** A draw the fast path cannot do (unknown blend, a target aliasing a texture in a way the cache cannot
  map, DATE without stencil support) is drawn by the exact path. That requires coherence between local memory and
  the target textures: download the affected target region into local memory (texture → swizzled format, a compute
  pass), let the exact renderer draw it, and re-upload (or mark the target dirty and re-decode). This is costly and
  the main source of complexity. For PES6 the census should show whether it is needed at all during play; a coarser
  fallback ("this frame goes through the exact path, then reload the targets") is enough to start with.
- **Coherence for the CPU.** Every CPU read of local memory (read-back DMA, `ReadVram`, snapshots, local-to-local
  transfers) must first flush the targets it overlaps into local memory. The exact renderer's sync points
  (`GS_METAL.md`, "Sync points") are exactly the places where this happens.
- **Upscaling.** Targets at N× from the start; sprites in "native pixel" coverage like the exact ×N (half-texel
  alignment for 1:1 sprites); the frame→display copy samples the N× frame, so the display texture is N× too; the
  window draws it with the session-42 filter and AA (`ps2_present_post.inl`), with no CPU presentation at all.

### 3.3 The oracle (the key point)

The exact renderer is byte-exact with the CPU backend (session 32/36 verifications), so it defines "correct". The
fast renderer is checked against it automatically:

1. **Record once, compare offline.** A GS-level trace (the `GSRasterBackend` calls with their data, like the
   device-level trace of `GS_VULKAN.md` §3.4 but one level up) from scripted runs: boot, menus, team select, entrance,
   match, replay, training, Master League screens. Replaying a trace makes the comparison deterministic and lets it
   run on any machine, without the game.
2. **Compare at every presentation and every FINISH** at ×1 (where the exact result is defined): per-frame metrics
   (pixels differing by > k levels, PSNR, largest connected differing region) and a heat map, written to an HTML
   report with exact / fast / diff side by side.
3. **Locate the draw.** When a frame differs beyond a threshold, bisect over the draws of that frame (replay up to draw
   *i* on both, compare the target), and log the first draw whose output differs, with its full state (prim, TEX0,
   CLAMP, ALPHA, TEST, FRAME, ZBUF, CLUT). That turns "the picture is wrong" into "draw 1834: T4 CLUT16 with ATST
   FB_ONLY", which is exactly what the census-driven work needs.
4. **Tolerances.** Bilinear filtering on decoded RGBA8 vs the GS's filtering after the CLUT lookup, and float depth vs
   GS integer Z, produce small, explainable differences. Classify them (≤ 2 levels in filtered regions: accept; any
   difference in Z-tested coverage: report) rather than demanding identity.
5. **At ×N** there is no exact reference beyond the exact ×N planes renderer (also a reference: same sample positions
   only if the fast renderer uses the same sub-pixel sample layout). Comparing fast ×N downsampled to ×1 against the
   exact ×1 catches gross errors (missing draws, wrong targets, HUD misalignment).

The oracle also protects the exact renderer: any change to it can be replayed on all traces.

## 4. PCSX2: what can be reused

PCSX2 is GPL-3.0-or-later (the repository's `COPYING.GPLv3`; most GS files carry "SPDX-License-Identifier:
GPL-3.0+"), compatible with this repository (GPL-3.0). Copying or porting code is allowed with attribution (keep the
copyright headers, mention the origin in the file and in README/NOTICE). Our `ps2_gs_memory.cpp` swizzle tables
already come from the GSdx lineage.

| PCSX2 part (pcsx2/GS/...) | Size (order of magnitude) | Reuse? |
|---|---|---|
| `Renderers/HW/GSTextureCache.*` (targets, sources, palettes, invalidation, RT-as-texture) | ~8–10k lines | **ideas and selected algorithms**: its target/source lookup and dirty-rect handling encode 15 years of game cases; too entangled to lift as a whole (GSState, GSLocalMemory, GSOffset, GSVector, Host config, ImGui OSD, hacks per CRC) |
| `Renderers/HW/GSRendererHW.*` (draw setup, blend/alpha emulation, sprite alignment, hacks) | ~8k lines | **port selectively**: the blend-equation → fixed-function/programmable mapping (`EmulateBlending`), ATST/AFAIL emulation, DATE via stencil, "round sprite/align sprite" logic |
| `Renderers/Metal/GSDeviceMTL.mm` + `tfx.metal`, `convert.metal` | ~3k + 2k lines | **closest to a direct port**: the Metal pipeline-state selection and the TFX/blend shader for Apple GPUs (uses framebuffer fetch for accurate blending). Needs its `GSDevice` base, `GSTexture`, shader cache and the selector structs (`PSSelector`, `VSSelector`, ...) |
| `Renderers/Vulkan/GSDeviceVK.*` + `tfx.glsl` | ~6k + 1.5k lines | same, for the Vulkan device |
| `GSLocalMemory`, `GSBlock`, `GSClut` (SIMD swizzle/unswizzle, CLUT expansion) | ~5k lines | useful for fast CPU texture decoding; we can also decode on the GPU from our own swizzle tables |
| `GSState` (GIF parsing, vertex kick, state) | ~5k lines | **no**: our frontend already does this and feeds every backend |
| CRC game hacks, upscaling fixes database, OSD, capture | — | no (single game; the few PES6 needs are written by hand) |

Two realistic ways:

- **A. Port PCSX2's HW renderer as a subsystem.** Bring in `GSRendererHW` + `GSTextureCache` + `GSDeviceMTL` (+ VK)
  with an adapter that builds PCSX2's `GSState`/`GSVertex`/registers from our `GSPrimitiveBatch`, and stubs for
  Host/config/OSD. Gains: years of game compatibility, accurate blending modes, upscaling fixes. Costs: ~30k lines
  that we do not know, adapter friction (PCSX2's GS consumes raw GIF packets and its own vertex format; the
  frontend boundary is different), a C++ dialect with PCSX2's `common/` library (GSVector, fmt, Console, ...),
  continuous upstream churn. Estimate 6–10 weeks to first light, with uncertain debugging.
- **B. Our own small fast renderer, PCSX2 as the reference.** Write the target/texture caches for what PES6 does (§2),
  port the specific algorithms (blend mapping, ATST, DATE, sprite alignment) and shader pieces from PCSX2 with
  attribution, keep our frontend, our page tracking, our Metal/Vulkan device split. Gains: small, understandable,
  matches our "one game, verified" approach; the oracle catches what we miss. Costs: games other than PES6 are not
  a goal; each PES6 edge case is our work.

**Recommendation: B**, with PCSX2 open next to it (and a PES6 GS dump checked in PCSX2 when in doubt about what the
real-hardware-faithful result is).

## 5. Metal and Vulkan

| | Metal (Apple GPUs) | Vulkan (Windows/Linux, desktop GPUs) |
|---|---|---|
| Blending beyond fixed function | **framebuffer fetch / programmable blending is native and cheap** (tile memory); PCSX2's Metal backend uses it for accurate blending | no framebuffer fetch on most desktop GPUs: copy the target and sample it ("texture barrier" / PCSX2's `PrimitiveID` tracking and copy), or `VK_EXT_rasterization_order_attachment_access` where available; slower for the rare modes |
| DATE | stencil, or fetch | stencil (PCSX2 path) |
| Depth | `depth32Float` / `depth16Unorm` | same |
| Pipeline variants | function constants, pipeline cache | specialisation constants, pipeline cache (start-up compile cost known from `GS_VULKAN.md`) |
| Texture decode | compute shader on the shared local-memory buffer (zero copy on Apple Silicon) | compute shader on the mirrored local-memory SSBO (the mirror already exists in the Vulkan exact device) |
| Device split | a `GSFast::Device` interface next to `GSHw::Device`, kept as thin: textures, pipelines, draw, copy, readback | |

Metal first (the machine we play on; fetch makes blending simple), Vulkan second, sharing the core and an MSL/GLSL
"neutral" shader the way `gs_hw_shader_common.h` does.

## 5b. MetalFX: spatial (done) and temporal (what it would need)

**Spatial** is in the window since session 42 (`PS2X_PRESENT_FILTER=metalfx`, `docs/GS_METAL.md`): ~0.8 ms of GPU
per picture from ×1 to the window, sharper than bilinear, but against the supersampled truth it scores below bilinear
(×2: 27.3 vs 28.9 dB on the neural validation frames) because it sharpens the ×1 aliasing. It cannot create detail
that a single ×1 frame does not contain (goal net, shirt numbers): neither can any single-frame method (neural doc §3).

**Temporal** (`MTLFXTemporalScaler`, the DLSS/FSR2-style path) accumulates several jittered low-resolution frames into
a high-resolution history, so it *can* recover that detail. Its inputs per frame, and where they would come from:

| MetalFX temporal input | Source in this project | Difficulty |
|---|---|---|
| colour at the render resolution | the presented picture (or better the 3D frame before the HUD is composed) | low |
| **jitter offset** (sub-pixel, per frame, Halton) | `gs_shade` already takes the sample position; a per-drawn-frame offset for 3D primitives only, sprites/HUD/frame copy unjittered (`NEURAL_UPSCALE.md` §5.3, `PS2X_GS_JITTER`): **the same jitter the neural temporal model needs** | medium (exact renderer) / low (fast renderer: projection offset) |
| depth | GS Z buffer (Z16S at 0x0C0) of the 3D frame, decoded to a float texture; the fast renderer has it as a depth texture | low/medium |
| **motion vectors** | background (pitch, stands, goals): reprojection from the game's camera matrices (read from memory by `pes6_state`) plus depth, exact; **skinned players and the ball: no per-vertex motion in the GS stream** (VU1 outputs screen positions only). Options: (a) previous-frame positions of the same vertices, matched by primitive order within a player's draw (the vertex count and order of a model are stable frame to frame: cheap if it holds), (b) per-bone motion from the skeleton data in memory (`MEMORY_MAP.md`: pose layer 0, 19 bones), (c) leave them at the camera motion and let the scaler's history rejection (reactive mask) handle the residual (ghosting risk on fast players) | background low; players medium-high |
| exposure, reset on cuts | constant exposure; reset when the camera cuts (replays, menus): detect from the camera matrices | low |
| HUD | must be composed **after** upscaling (or masked as reactive): the GS composes HUD and 3D into one buffer, so the fast renderer (separate passes) or a per-primitive "is HUD" flag in the exact renderer is needed | medium |

Conclusion: MetalFX temporal and the neural temporal model need the same three things from the GS side: per-frame
jitter of 3D primitives only, depth, and motion vectors (camera-exact for the scenery, approximate for players), plus
the HUD kept out of the accumulation. In the exact renderer this is invasive (the HUD and the 3D frame share one
buffer and the frame→display copy blends them). In the fast renderer it falls out naturally: separate draw passes,
a projection jitter, a depth texture, and vertex positions of the previous frame per draw. So temporal upscaling is a
reason more for the fast renderer, after step 4 below (+1.5–2.5 weeks: jitter, depth/motion targets, HUD split,
MetalFX temporal hookup, then the same inputs for the neural temporal model).

## 6. Plan in steps (estimates for one developer-agent, with measurements on an idle M3)

| Step | Content | Time |
|---|---|---|
| 0. Census | `PS2X_GS_CENSUS=1`: per state combination (prim, PSM, CLUT, filter, ALPHA equation, ATST/AFAIL, DATE, ZTST, FBMSK, FBA, PABE, fog) the pixel area and draw count per second, across a scripted run of every screen type; list of transfers, uploads per frame, texture keys per frame | 1–2 days |
| 1. Oracle infrastructure | GS-level trace recorder + replayer, comparison report (metrics, heat maps, side by side), per-draw bisection; runs the exact renderer against itself first (must give zero) | 4–6 days |
| 2. Fast ×1, Metal, 3D frame | targets (CT32 + Z16S, CT16S display), texture cache with page invalidation (CT32, T8/T4 + CLUT32/16), uber shader (TFX, fog, ATST), fixed-function blends found by the census, frame→display copy, presentation from the display texture; fallback = exact path for whole frames on anything unknown | 3–4 weeks |
| 3. Coverage of all screens | menus, UI sprites, transfers/clears/read-back coherence, the freeze frame, ATST two-pass, DATE, programmable blending for the rest; oracle clean on all traces within the tolerances | 1.5–2 weeks |
| 4. Upscaling | N× targets, sprite alignment for HUD/text, copy at scale, window path without CPU presentation; measured ×2/×3/×4 at 25 images/s in the match | 1–1.5 weeks |
| 5. Vulkan device | the same on Vulkan (MoltenVK on the Mac, then NVIDIA/AMD/Intel), blend fallbacks without fetch | 2–3 weeks |

Total: **7–11 weeks** for Metal (steps 0–4), +2–3 weeks for Vulkan. A GO/NO-GO after step 2 (does the match
reach 25 images/s at ×2 with the oracle within tolerances?).

## 7. Risks

- **Coherence between textures and local memory.** The fast renderer's main bug source in every emulator. Mitigated
  by PES6's simplicity (two targets, one copy pattern, one read-back) and by the oracle; the whole-frame fallback keeps
  the game playable while a case is unsupported.
- **Palette filtering.** The GS filters after the CLUT lookup; filtering a decoded RGBA8 texture gives the same
  result, but decoding T8 per CLUT version can be expensive if PES6 changes CLUTs per draw (census). Alternative:
  manual 4-tap filtering in the shader on an index texture + palette texture (PCSX2's way); slower but still far
  cheaper than the exact path.
- **Z precision and fighting.** Z16S integer compare vs float depth: decals/pitch lines could flicker differently.
  Use `depth16Unorm` with the GS integer mapping, verify with the oracle on the pitch.
- **HUD/text at ×N.** Half-pixel offsets of 1:1 sprites; known in PCSX2, needs a sprite-alignment rule.
- **Two renderers to maintain.** The oracle is what makes this affordable: the exact path stays the default and the
  reference, the fast path is optional and tested by replay on every change.
- **PCSX2 code size and churn** if path A were chosen; licence is not a problem (GPL-3.0+ into GPL-3.0, keep
  headers and attribution).
- **Scope creep toward a general PS2 renderer.** Not the goal: PES6 only; other games are not tested.

## 8. What already exists that this reuses

`GSRasterBackend` interface and the frontend's decoded state; the exact renderer as shadow/oracle
(`PS2X_GS_VERIFY` mechanism); page sets and hazard tracking (`gs_hw_pages.h`); swizzle tables generated from the CPU
read functions (`GSHwRenderer::BuildSwizzleTables`); the device-level trace and replayer in `work/vk/` as a model for
the GS-level one; `PS2X_GS_RTTLOG`, `PS2X_GS_HWSTATS`, `PS2X_GS_OPSTATS` as the start of the census; the window
filter/AA (`ps2_present_post.inl`) for presenting an N× texture directly.
