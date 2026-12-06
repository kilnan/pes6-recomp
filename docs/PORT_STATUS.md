# Stato del port: dove va il tempo, cosa resta della PS2, prossimi lavori (1/12)

Solo misura e piano: nessun codice toccato. Legenda: **[F]** misurato qui, **[I]** dedotto, **[?]** aperto.
Confronto con `NATIVE_ROADMAP.md` §1.1 (25/11) e §7 (26/11).

## 0. In breve

- **Il VU1 non c'è più in partita**: 0,4% del tempo CPU attivo (era il 61% del thread di gioco il 25/11). Il 98% della
  geometria passa dalla trasformazione sul GPU (`PES6_NATIVE_SKIN=all`).
- **Il processo costa 58 Mcicli per immagine in partita**, con la configurazione dell'utente (×2, il nostro target,
  MSAA, 16:9, HUD e menu nostri). Il 25/11 erano 108 a ×1 con l'emulazione pura, il 26/11 73 a ×1. Usa 0,81 core e
  2,7 W. Nei menu: 21 Mcicli per immagine, 0,41 core.
- **Oggi il costo più grande che viene dalla PS2 sono le texture.** Il gioco le carica nella VRAM GS emulata
  (swizzle sulla CPU) e il nostro renderer le decodifica da lì. Questo vale il 14% del tempo attivo, più buona parte
  delle copie di memoria (11%) e i mipmap. Seguono il driver Metal (21%) e il codice EE ricompilato (19%).
- **Il thread di gioco ha margine**: in partita è attivo al 55%, il resto è sonno di pacing (mediana ~37%) e attese
  sul worker. Il worker VIF1/GS è attivo al 57%.
- **IOP**: il 97,4% delle istruzioni IOP gira ricompilato (AOT), l'interprete fa il resto. IOP più SPU2 valgono il 3%
  del tempo attivo, contro il 6% di solo interprete del 25/11.
- **Scoperta collaterale**: il cambio di thread EE passa da un'eccezione C++ (`EeDispatcherTransfer`) con
  l'unwind e le ricerche di dyld. Costa l'1,8% del tempo attivo in partita e il 6,4% nei menu.

## 1. Come è stato misurato

- **Binario**: quello dell'app, `PES 6.app/Contents/MacOS/pes6-game`, con le sue dylib (`vu1_aot.dylib`,
  `iop_aot.dylib`) e il suo disco (`Contents/Resources/game`).
- **Impostazioni**: `settings.txt` dell'utente, letto e non modificato, con le espansioni di `recomp/app/launcher.sh`:
  VU1 thread + fast, renderer fast, `PES6_NATIVE=all`, e da `PES6_INTERP=1` e `PES6_RENDERER=own…` anche
  `PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all`. Valgono anche `PES6_GS_NORASTER=1`, `PES6_HUD=own`, `PES6_MENUS=own`,
  `PES6_MOVIES=mac`, `PS2X_GS_SCALE=2`. Le opzioni audio nuove (`PES6_AUDIO_CRI`, `PES6_IOP_MODULES`) sono commentate,
  quindi spente.
- **Carta**: una copia di quella dell'utente (`work/boot/mc0`), poi cancellata.
- **Esecuzione**: headless in tempo reale con `PS2X_HEADLESS_PRESENT=1`, SPU2 accesa ma senza altoparlanti, script
  `mc_to_match_noentrance.txt`. Con la carta dell'utente lo script arriva in scena 8 (allenamento libero, 3D pieno)
  dopo il filmato del Mac e l'ingresso. Timeout con kill del gruppo, nessun processo orfano.
- **Run `p2`** (420 s), due campioni con `sample`:
  - menu: 15 s, scena 4, da 15 s dopo l'ingresso nella scena;
  - partita: 20 s, da 40 s dopo la scena 8.
- **Run `g1`** (400 s): senza `sample`, contatori del processo (`work/perf_procstat`) su 31 s di menu e 61 s di
  partita, più `ioreg` per il GPU.
- **Analisi**: `work/vu/selfprof.py` e uno script più fine, che separa le aree e calcola il tempo inclusivo dei
  sottoalberi (`ana.py`, nello scratchpad, non copiato).
- **Condizioni**: load average 2,7–3,5. L'emulatore della fase 4 (l'altro agente) girava in parallelo per parte
  delle run, e lo sfondo animato di macOS (`WallpaperAerialsExtension`) era attivo. I campioni, i log e lo script
  restano nello scratchpad della sessione.

## 2. Dove va il tempo oggi

### 2.1 Partita: tempo CPU attivo di tutti i thread (13.748 campioni attivi su 20 s) [F]

I Mcicli per immagine sono la quota di campioni applicata ai 58 Mcicli per immagine misurati in `g1` [I: proporzione].
Le colonne di confronto sono:
- **25/11**: percentuale del thread di gioco quasi saturo, ×1, VU1 sincrono, 108 Mcicli per immagine;
- **26/11**: Mcicli per immagine a ×1 del piano efficienza (§7), con il worker VU1.

| Area | % attivo | Mcicli/img | 25/11 (% thread di gioco) | 26/11 (Mcicli/img ×1) | Funzioni principali (self) |
|---|---|---|---|---|---|
| **VU1** (AOT + fast) | **0,4** | **0,2** | **60,6** | **~27** | `VU1AotGenerated::runf0`; restano solo le parti non native (§3) |
| EE ricompilato (`img_*`) | 19,4 | 11,3 | 7,7 | 6,2 | `0x13E310` 4,7%, `0x14AAA0`, `0x1493F0`, `0x1435B0` (costruzione dei pacchetti dei modelli) |
| Runtime EE (dispatch, memoria, scheduler, timer) | 7,0 | 4,1 | 6,5 (con VIF/DMA) | 6 | `dispatchGuestBranch` 6,4% self, `translateAddress`, `writeIORegister` |
| Cambio di thread EE con eccezioni (unwind + dyld) | 1,8 (+0,5 libunwind) | ~1,3 | — | — | `__cxa_throw` in `EeScheduler::blockCurrent` → `_dyld_find_unwind_sections` |
| Livello nativo (`pes6::native`) | 1,9 | 1,1 | — | — | `objectPrepare` 6% inclusivo, `appendInterp` |
| VIF1/DMA | 5,3 | 3,1 | (sopra) | 2 | `processVIF1Data` 5,7% self (60% inclusivo del worker), `Vif1Async::scanJob` |
| **GS: upload nella VRAM emulata (CPU)** | **14,4** | **8,4** | (in GS 8,3) | 3,8 | `GSCpuBackend::UploadImage` 11,8% del worker, `WriteP8`/`WriteP4`/`WriteCT32`, `ReadTexture`, `LoadClut` |
| GS frontend | 0,4 | 0,3 | (in GS) | 1,2 (`fesetround`) | `vertexKick`; con `NORASTER` il GS non rasterizza |
| Renderer nostro (fast, own, skin, interp) | 7,6 | 4,4 | — | ~5 | `FastRenderer::leanTexture` 4,4% del worker, `prepare`, `ownTexture`, `SubmitSkin`, `interpSkin`; mipmap 4% inclusivo |
| Driver Metal (AGX, IOGPU, objc, coda) | 21,1 | 12,2 | — | — | coda dei command buffer (`iokit_user_client_trap`, 12% dell'attivo [?: comprende attese nel kernel]), creazione di viste di texture per i mipmap |
| memcpy/memset/malloc/vector | 11,0 | 6,4 | 9,1 | — | `memmove` su worker, thread di gioco e presentazione; `vector::insert` (buffer di pacchetti) |
| IOP: moduli AOT | 1,8 | 1,0 | 5,9 (interprete) | 4,6 | `m_cri_adxi::run` 1,6%, `m_audio`, `m_libsd` |
| IOP: interprete e kernel | 1,0 | 0,6 | (sopra) | (sopra) | `runCpu`, `IopKernel` |
| SPU2 | 0,4 | 0,2 | — | — | a blocchi (`PS2X_SPU2=fast`) |
| Presentazione (thread principale) | ~3,9 | ~2,3 | — | 5 | `memmove` e mutex intorno a `copyLatchedHostPresentationFrame` [headless: senza display link né intermedie] |
| Altro | 6,6 | 3,8 | — | 3 | mutex, `fesetround`, `PadScriptPlayer` |

Attese e margine [F]:

| Thread | attivo | attese |
|---|---|---|
| Thread di gioco | 55% | 45% (`[sched] paced sleep` 13–64%, mediana ~37%) |
| Worker VIF1/GS | 57% (`worker busy` 39–74%) | attese del thread di gioco su di lui: 1–12% per finestra (`gs-priv`, `vif1-reg`) |
| Thread principale (presentazione headless) | 5% | il resto in `sleep_for` |

Il ritmo resta a 50 immagini al secondo (`[gs:fps]` 48,3–50,5). Audio al 100% del tempo reale, 0 underrun.

Lettura:
- Del vecchio collo di bottiglia (VU1 61%) non resta niente.
- Il lavoro che viene ancora dalla PS2 è soprattutto:
  1. **texture**: il gioco le manda alla VRAM GS, noi le swizzliamo sulla CPU e poi le ridecodifichiamo per il nostro
     renderer. `decodes from shadow copies`: 430.690 decodifiche, 10 GB copiati in 420 s;
  2. **costruzione dei pacchetti VIF** sull'EE e il loro **parsing** sul worker, anche per le parti che poi
     disegniamo noi;
  3. il **dispatch del codice ricompilato**.
- Il driver Metal pesa quanto l'EE: molti submit (~140/s) e mipmap generati a ogni upload.

### 2.2 Menu (scena 4, 2.960 campioni attivi su 15 s) [F]

Il thread di gioco è attivo al 17,5% e il worker al 7,3%; il pacing dorme il 75–87%. Ripartizione del tempo attivo:
- EE ricompilato 29,5%, runtime EE 13,9% (`dispatchGuestBranch`);
- renderer nostro 10,6%, upload nella VRAM emulata 9,7%, driver Metal 6,2%;
- unwind/dyld delle eccezioni EE 6,4%;
- IOP AOT 4,4%, interprete IOP 2,0%, SPU2 1,1%;
- **VU1 0%**.

`g1`: 21,4 Mcicli per immagine, 0,41 core, 0,74 W.

### 2.3 Processo intero [F, `g1`, senza `sample`]

| | Mcicli/img | Minstr/img | core | W (processo) |
|---|---|---|---|---|
| menu (31 s) | 21,4 | 92 | 0,41 | 0,74 |
| partita (61 s) | 58,0 | 206 | 0,81 | 2,71 |
| `p2` partita, con `sample` | 59,3 | 209 | 0,97 | 2,07 |
| 25/11, ×1, emulazione pura (dal vivo) | 108 | — | — | — |
| 26/11, ×1, nuovi default (§7) | 73 | — | 0,99 | 4,3 |

### 2.4 GPU per immagine [I, misura sporca]

- **`[gs:fast] GPU busy`** dà ~100–107% in partita, cioè 20–21 ms di somma delle durate dei command buffer per
  immagine a 50 img/s. È un **limite superiore**: i command buffer si sovrappongono. Nei menu la stessa somma dà
  115–130%, impossibile per un lavoro 2D: la metrica conta le sovrapposizioni e non va usata come tempo GPU.
- **`ioreg` (Device Utilization, tutto il GPU)**:

  | condizione | utilizzo GPU |
  |---|---|
  | menu, mediana | 76% |
  | partita, mediana | 93% (p10 92, p90 94) |
  | a riposo, prima della run | 44–65% |
  | a riposo, dopo | 0–43% |

  A riposo il GPU era già occupato dallo sfondo animato di macOS e dall'emulatore della fase 4. Al netto del fondo
  (~40–50%), la partita headless (×2, target nostro a 1440 righe, MSAA ×4, senza intermedie) usa **circa metà del GPU,
  ~9–11 ms per immagine** [I]. È coerente con gli 8,6–16 ms per immagine intermedia misurati il 28/11
  (`NATIVE_PORT.md` §3.11).
- **Da rifare su macchina scarica**, con lo sfondo statico e l'interpolazione nella finestra, con un contatore per
  passata (`MTLCounterSampleBuffer`) o con l'instrument "Metal System Trace". Le misure del GPU vanno sempre fatte con
  lo sfondo statico: quello animato da solo tiene il GPU al 30–40%.

## 3. Cosa gira ancora "da PS2"

Stato: **nativo** = codice del Mac che non imita l'hardware; **ricompilato** = codice PS2 tradotto in C++;
**emulato** = l'hardware imitato (registri, tempi).

| Area | Stato oggi (configurazione dell'utente) | Cosa resta della PS2 | Cosa servirebbe per toglierlo |
|---|---|---|---|
| **EE (codice del gioco)** | **ricompilato** al 100% (ELF + 26 overlay); 37+ funzioni riscritte a mano, ma **spente nell'app** (`PES6_REWRITE` non è in settings.txt) | dispatch guest (`dispatchGuestBranch`), contesto R5900 a 128 bit, conteggio dei cicli, FPU/VU0 macro con semantica PS2 | fase 4 (in corso, altro agente); accendere i gruppi verificati nell'app; a lungo termine, chiamate dirette tra funzioni note |
| **Thread e syscall EE** | **emulati**: `EeScheduler`, semafori, interruzioni, thread guest cooperativi | cambio di thread con `throw EeDispatcherTransfer` (1,8–6,4% del tempo attivo) | cambio di contesto senza eccezioni (continuazione o fibra), poi thread del gioco mappati su primitive dell'host |
| **VU0** | macro mode **ricompilato** inline; micro mode (morph di volti e mani via VIF0) **emulato** (interprete) | ~0% di CPU; il morph passa ancora da VIF0 → VU0 → scratchpad | morph in C++ o sul GPU nello skinning (`NATIVE_PORT.md` §4, riga 4); basso valore |
| **VU1** | **nativo per il 98% della geometria** (trasformazione e skinning sul GPU: giocatori, ombre, palla, stadio); il resto passa dal VU1 AOT fast | fallback per parte: stadio "range fail" 49.350 su 697.086 (7%), palla "program fail" 6.555 (14%), host path "behind the eye" 50.058, kernel 0x140 (primi piani/clipping) | coprire i fallback (programma della palla, range dello stadio, clipping 0x140), poi VU1 solo come riferimento (`PS2X_VU1_VERIFY`) |
| **VIF1/GIF/DMA** | **emulati**: il gioco costruisce catene DMA e pacchetti VIF per ogni parte, il worker li analizza (`processVIF1Data`), il livello nativo legge i tag | 5% del tempo attivo sul worker, più la costruzione dei pacchetti sull'EE | far saltare al gioco la costruzione dei pacchetti per le parti native (`NATIVE_PORT.md` §6 p.4), leggendo modelli e ossa dalle strutture; per il 2D, le draw list (già lette per i menu) |
| **GS** | rasterizzazione **spenta** in uso normale (`PES6_GS_NORASTER=1`: 0 ricadute, 14.500 immagini dal nostro target in `p2`); il frontend (registri, privilegiati, CLUT) e la **VRAM emulata** restano | upload delle texture swizzlati nella VRAM (14% del tempo attivo), decodifica dalle copie ombra, seme del target, copie e render-to-texture (sfondo sfocato), letture del gioco (fermo immagine) | texture native (decodificate dai dati del gioco, residenti sul GPU); poi i passi 4–6 di `GS_OFF.md` (seme sostituito, pagine non valide, sprite che leggono il proprio pixel); il GS esatto resta solo come riferimento |
| **Immagine e presentazione** | **nativo**: nostro target 16:9, HUD dai dati del gioco, menu dalle draw list, intermedie, immagine a 32 bit | il display buffer riceve la nostra immagine per le letture del gioco (`PES6_DISPLAY_FILL`) | — (fatto); resta il seme dal target GS (§GS) |
| **Filmati** | **nativo** (`PES6_MOVIES=mac`, AVFoundation) | — | — |
| **IOP** | 17 IRX caricati (13 fermi); i 4 moduli audio **ricompilati** (`iop_aot.dylib`: il 97,4% delle istruzioni IOP); kernel IOP, SIF RPC/DMA e heap **emulati**; USBKEYBD interpretato | 3% del tempo attivo (AOT + interprete + SPU2); i tempi IOP sono in cicli guest | `PES6_IOP_MODULES=min` e `PES6_AUDIO_CRI=native` (esistono, opt-in, non nelle impostazioni dell'utente); AUDIO.IRX come servizio nativo sul sid 0x770 (`IOP_AUDIO.md` §6 3c); heap IOP finto (3d) |
| **SPU2** | **emulata** a livello di registri, in C++ a blocchi (stessi campioni del riferimento) | voci, ADSR, riverbero imitati; 0,4% | mixer nativo dopo il servizio AUDIO nativo (3c/3d); oppure si tiene così (è già nativa nel costo) |
| **Timer / vblank** | **emulati**: timer EE pigri, vblank a 50 Hz guest, pacing sull'orologio reale (`PS2X_REALTIME`) | il gioco avanza a tick di vblank; le completion IOP/CD in tempo guest | tempo dal Mac (fase 3: "il tempo segue l'orologio del Mac"); prima serve il determinismo (`NATIVE_ROADMAP.md` §6 p.2), che ne è la base |
| **Memory card** | **nativo (HLE)**: libmc (19 funzioni) → cartella `mc0/`; MCMAN/MCSERV caricati ma fermi | i file restano nel formato del gioco (salvataggi PS2) e la "carta" ha la sua dimensione (8 MB) | non caricare MCMAN/MCSERV (`IOP_MODULES=min`); salvataggi in un formato del Mac: facoltativo |
| **Pad** | **nativo (HLE)**: libpad (23 funzioni) e libmtap → GameController, tastiera, script; fino a 8 pad | il modello del pad PS2 (pressioni, analogici a 8 bit); PADMAN/SIO2MAN fermi | — per il port; il controller virtuale per 11 giocatori viene dopo |
| **CD/DVD** | **nativo (HLE)**: `sceCd*` e stream dall'ISO, letture immediate; AFS letti dal gioco | i file del disco restano nel loro formato (AFS, overlay); CDVDSTM fermo | — per il port; l'estrazione degli asset serve solo alle texture native |

Riassunto per area del tempo CPU attivo in partita:

| | % |
|---|---|
| nativo (renderer, livello nativo, presentazione, Metal) | ~35 |
| ricompilato (EE, IOP AOT, VU1 AOT) | ~22 |
| emulazione della PS2 (VRAM GS, VIF1/DMA, runtime EE e scheduler, interprete IOP, SPU2) | ~30 |
| comune (memcpy/malloc, altro) | il resto |

## 4. I prossimi 5 lavori (fasi 2–5)

Fase 4 (codice riscritto) continua in parallelo con l'altro agente e non è in questa lista. Stime per un agente su un
M3, rischi per l'esattezza e per i tempi.

| # | Lavoro | Fase | Perché adesso | Verifica | Stima | Rischio |
|---|---|---|---|---|---|---|
| 1 | **Texture native**: catalogo delle texture del gioco (nome/indirizzo nei dati del modello e delle draw list, già usato da "texture per nome" dei menu); decodifica una volta, texture residenti sul GPU con mipmap; l'upload nella VRAM emulata saltato per quelle note | 2e | è il costo PS2 più grosso rimasto (14% + copie + mipmap) ed è la condizione per spegnere il GS (pagine non valide) | `gs_replay` e le immagini del nostro target identiche con e senza; contatori upload saltati / fallback; `port_check` IDENTICO a interruttore spento | 1–2 sett. | medio: CLUT animate, texture disegnate (render-to-texture), trucchi a palette sulle pagine |
| 2 | **GS spento in uso normale**: passi 4–6 di `GS_OFF.md` (seme sostituito da clear e draw della prima corsa, mappa delle pagine non valide, sprite che leggono il proprio pixel nel nostro passaggio); poi `PES6_GS_NORASTER` di default | 2e | chiude la fase 2: il GS esatto resta solo come riferimento | ingresso, scheda, gol con primo piano, replay, pioggia, Edit, fermo immagine: 0 ricadute, 0 pagine non valide lette | 3–5 g | medio: casi rari (effetto dopo il gol, Edit) |
| 3 | **Geometria senza pacchetti**: coprire i fallback VU1 (palla 14%, stadio 7%, clipping 0x140, "behind the eye"), poi far saltare all'EE la costruzione dei pacchetti VIF per le parti native, leggendo modelli, materiali e ossa dalle strutture del gioco | 3 ("il resto del VU1 diventa shader") | toglie VIF1/DMA (5%), una parte grande del codice EE (costruzione dei pacchetti) e il VU1 dalla strada normale | metrica 2 di `NATIVE_PORT.md` sulle immagini; `PS2X_VU1_VERIFY` a 0 sulle parti rimaste; contatori dei fallback a 0 in partita, replay e primi piani | 2–3 sett. | medio-alto: stato VU persistente, upload e materiali che oggi viaggiano nei pacchetti, primi piani |
| 4 | **Audio senza IOP**: CRI nativo e moduli minimi di default (dopo una partita di controllo con la configurazione dell'utente); poi AUDIO.IRX come servizio nativo sul sid 0x770, con le voci sulla SPU2 in C++ pilotata senza registri; interprete e kernel IOP solo come riferimento | 3c/3d | già pronti a metà (3a, 3b, AOT); toglie l'ultimo processore PS2 dalla strada normale | profilo `audio` di `port_check`, traccia key on/off per voce contro il driver vero, clip e scene uguali | 2–3 sett. (il default di CRI e dei moduli minimi: 1 g) | alto per AUDIO.IRX (banche, sequencer, 45+ comandi; una risposta sbagliata blocca l'avvio); basso per il resto |
| 5 | **Tempo e thread dal Mac**: cambio di thread EE senza eccezioni (continuazioni), determinismo (completion IOP/CD a scadenze guest), poi vblank dall'orologio del Mac; in coda la fase 5 (impostazioni nel gioco, finestre e risoluzioni libere, build con un comando) | 3 → 5 | lo scheduler a eccezioni costa 2–6%; il determinismo serve a ogni sostituzione e al netplay | hash di stato identici tra due run della stessa partita; `[bench] dispatcher transfers` a 0 throw; `port_check` IDENTICO | 1–2 sett. (fase 5 a parte: 1–2 sett.) | medio: scheduler e boot (stalli possibili) |

Ordine: 1 → 2 sono la stessa pista (GS). 3 si può fare in parallelo, perché tocca il livello nativo e non il
renderer. 4 è indipendente da tutto. 5 per ultimo, perché tocca lo scheduler che usano tutti.

Dopo questi cinque lavori, nella strada normale non resta niente della PS2 emulata, tranne il contesto EE ricompilato
e i formati dei dati del disco. Gli emulatori restano come riferimento esatto.

## 5. Non misurato / aperto

- Il GPU per immagine su macchina scarica, nella finestra, con le intermedie a 144 Hz (§2.4).
- Una partita giocata (più effetti e più telecronaca); il profilo è su un allenamento libero senza tasti.
- `iokit_user_client_trap` sulla coda Metal: quanto è CPU e quanto è attesa nel kernel [?].
- Il costo di `fesetround` e `vector::insert` nei buffer dei pacchetti: piccoli, non indagati.

## 6. Lavori 1 e 2 fatti (1/12, sera) [F]

Dettagli in `GS_OFF.md` §8–§10. In breve:
- **Lavoro 2, GS spento**: `PES6_GS_NORASTER` è il default con `PES6_OWN_TARGET` + `PES6_WIDE` (`=0` la via vecchia).
  Passo 5 fatto (mappa delle pagine non disegnate, letture contate in `[gs:stale]`, ricaduta sul GS dopo una lettura
  di pagine lasciate dall'interruttore); passo 4 non serve in uso normale; passo 6 solo contato (33 sprite nel gol,
  restano al GS).
- **Lavoro 1, texture native**: `PES6_TEX_NATIVE` (default) riconosce le texture dal contenuto dei loro blocchi: la
  copia RGBA, la texture Metal e i mipmap restano sul GPU anche quando il gioco ricarica la stessa texture altrove.
  Gli upload nella VRAM emulata si scrivono a righe (`PS2X_GS_UPLOAD_ROWS`, stessi byte). La VRAM resta esatta e
  scritta a ogni upload: saltare gli upload ripetuti (`PES6_TEX_DEDUP`) funziona sulla VRAM ma ha cambiato
  un'immagine del gol, quindi resta opt-in. Non c'è un catalogo delle texture dai dati del gioco: la chiave è il
  contenuto già caricato.
- **Misure** (tempo reale headless, impostazioni dell'utente, copia della carta, stesso script del §1; prima = binario
  dell'app di stamattina, dopo = build del commit):

  | | prima | dopo |
  |---|---|---|
  | menu, Mcicli/img | 20,4 | 18,2 |
  | partita, Mcicli/img | 56,3 | 44,2 (−21%) |
  | upload nella VRAM emulata (% attivo, `sample` 20 s) | 18,9 | 8,2 |
  | driver Metal (%) | 21,1 | 6,8 |
  | memcpy/malloc (%) | 12,8 | 13,7 |

  Partita di controllo della stessa run: 11.000 immagini dal nostro target e 3.500 frame 2D, 0 ricadute, 0 letture
  `[gs:stale]`, suono al 100% del tempo reale, 0 underrun. `port_check` sulla build pulita del commit: tutti i profili
  IDENTICO a interruttori spenti, `gsoff` con le immagini del riferimento `noraster`.
  Le categorie sono quelle dello script `cat.py` (scratchpad), un po' diverse da quelle del §2.1 (lì 14,4 / 21,1 /
  11,0): il confronto vale tra le due colonne. Con anche `PES6_TEX_DEDUP=1` (prova del pomeriggio, prima della scrittura
  a righe) la partita era a 42,2 Mcicli/img.
- **Prossimo**: la copia dell'immagine GS ×2 pubblicata a ogni presentazione (`publishGpuHi`, ~5% dell'attivo) non
  serve quando si mostra il nostro target; la copia per lo sfondo sfocato letta dalla copia GS della scena saltata
  (480 letture nel gol); la causa della differenza con `PES6_TEX_DEDUP`.

## 7. Lavoro 3: censimento (4/12) [F salvo dove indicato]

Solo misura: un contatore diagnostico nuovo, `PES6_NATIVE_CENSUS=<n>` (opt-in, `pes6_native.cpp`; righe
`[native:census]` ogni n vblank per tipo di oggetto e decisione del layer nativo: parti, vertici della strip, QWC
geometrici del record, QWC del pacchetto VIF1 costruito dal gioco divisi per contenuto, corse VU1 rimaste). Tagga ogni
parte allineata (+32 byte nel suo pacchetto), quindi cambia gli hash `ee`/`spr` dello stato (`iop`/`more` identici):
solo per misurare. A interruttore spento `port_check` patch, native, base, user: IDENTICO.

### 7.1 Run

Build `work/harness-build` del commit b244bbb più il contatore. Tutte headless, una alla volta, con timeout e kill del
gruppo; carta = copia di `work/optsave/cards/good`. Ambiente "utente" = quello del §1 per una run headless
(`PES6_NATIVE=all`, `NATIVE_SKIN/GPU=all`, `RENDERER=own:players:msaa:scene:grain`, `OWN_TARGET`, `WIDE`, `FINAL`,
`PRESENT_FRAME`, `INTERP`(+`NOBACK`), ×2, VU1 thread+fast, multitap, `HUD=own`, `MENUS=own`, `GS_NORASTER=1`), più
`PES6_NATIVE_NOPACKET=1`.

| run | come | durata |
|---|---|---|
| `census_goal` | deterministica (`tools/rewrite_run.sh`), `work/native/pads/cpu_vs_cpu.txt` fino a vb23.200, censimento ogni 250 vb | 465 s |
| `census_verify` | idem fino a vb10.000 con `PES6_NATIVE=all,verify` (VU1 acceso per tutto: il denominatore) | 200 s |
| `census_smoke` | deterministica, `mc_to_match_noentrance.txt` fino a vb5.200 | 106 s |
| `np1` / `np0` | tempo reale, `mc_to_match_noentrance.txt`, `sample` 20 s da 40 s dopo la scena 8; NOPACKET 1 / 0 | 179 s ciascuna |
| `d1` / `d0` | deterministica, `cpu_vs_cpu.txt`, `sample` 20 s da vb7.500 (stesso pezzo di partita); NOPACKET 1 / 0 | 196 s ciascuna |

Fasi di `census_goal`: menu fino a vb6.393 (nessuna parte 3D da `0x1435B0`), partita vb6.393–10.000 (3.607 vb), gol
con primi piani e sfondo sfocato vb≈10.000–12.000 (le 480 letture della copia di scena saltata di `GS_OFF.md` §7 a
vb10.000–10.100), poi il visore del replay che aspetta START: vb12.000–23.200, nove cicli identici da 1.250 vb [I: le
finestre del censimento si ripetono uguali]. La traccia GS del replay (`heavy.trace.gz`) non serve: il censimento
vive sull'EE.

### 7.2 Copertura per oggetto e motivo (`census_goal`)

Partita (vb6.393–10.000):

| oggetto | parti | vertici | fallback al VU1 | VU1 rimasto |
|---|---|---|---|---|
| giocatori e modelli illuminati (tipo 2/3, volti col morph compresi) | 625.699 | 35,69 M | 0 (anche 0xE0/0x140 dei primi piani: 0) | 0 |
| ombre dei giocatori | 115.740 | 10,28 M | 0 | 0 |
| ombre della palla | 40.212 | 4,93 M | 0 | 0 |
| palla | 11.006 | 1,32 M | 238 parti / 1.904 vertici (0,14%): parte di tipo ≠ 3 nel modello della palla (motivo 20) | 7,5 ms |
| campo/stadio/folla (tipo 6/1) | 241.867 | 12,52 M | 10.641 parti (4,4%) / 780.392 vertici (6,2%): W ≤ 0 "dietro l'occhio" 10.008 / 724.892, clip nel primo blocco 633 / 55.500 | 744 ms |
| tipo 4, altri tipi, VU1 fuori da `0x1435B0` | 0 | — | — | 0 corse |
| **totale** | 1.034.524 | 64,74 M | 10.879 parti (1,05%), 782.296 vertici (1,21%) | **752 ms = 0,21 ms/vb** |

- In più 775 parti dello stadio (61.200 vertici) rifiutate dalla via GPU per il margine di W ma fatte dalla via host
  sulla CPU: native, non VU1.
- **Quota di lavoro VU1 ancora emulata in partita: 2,3%** (0,21 contro 8,92 ms/vb della stessa finestra con il VU1
  per tutto, `census_verify`: 32.168 ms). La palla "14%" e lo stadio "7% range fail" del §3 sono superati.
- Gol e primi piani (vb10.000–12.000): solo lo stadio cade. 54.835 parti su 272.288 (20%), 3,09 M vertici su 11,30 M
  (27%; 6,8% di tutti i vertici): W ≤ 0 54.380, primo blocco 455. VU1 **1,28 ms/vb**. I volti (morph 1,44 M QWC) e i
  giocatori nei primi piani: tutti nativi.
- Replay dalla rete (vb12.000–23.200): stadio 317.357 parti su 1.380.490 (23%), 14,89 M vertici su 60,47 M (24,6%;
  9,4% del totale), W ≤ 0 315.098, primo blocco 2.259. VU1 **0,98 ms/vb**.
- Run intera (`[native:*] at exit`): palla 238 rifiutate su 50.606; stadio 382.884 su 1.894.696 (W ≤ 0 379.537,
  primo blocco 3.347). `census_smoke` (`mc_to_match_noentrance`): 900 parti dello stadio W ≤ 0, tutte a vb4.000–4.500
  (inquadratura d'apertura), poi 0.
- Conclusione: **l'unico fallback che conta è lo stadio con vertici dietro l'occhio** (più il clip nel primo blocco,
  ~1% di quello). Cresce con la camera vicina alla folla o dentro la rete (primi piani, replay).

### 7.3 Cosa viaggia ancora nei pacchetti (QWC per vblank, partita)

Pacchetti di `0x1435B0` letti dalla catena DMA della parte (CNT/REF, VIFcode); "prima" = `census_verify` (pacchetti
completi), "dopo" = `census_goal` con NOPACKET. Stesso pezzo di partita, stesse parti.

| contenuto | prima | dopo | chi lo usa oggi per le parti native |
|---|---|---|---|
| vertici (REF al blocco dati) | 20.826 | 312 (solo fallback) | nessuno: il layer nativo legge il blocco in RAM |
| morph (REF dal buffer del VU0) | 158 | 0 | nessuno: legge `*(0x4FDF04)` (il morph VU0 resta) |
| ossa (REF alle palette) | 4.762 | 16 | nessuno: legge le palette `*(0x3E97FC)` in RAM |
| texture e CLUT (DIRECT da `0x146CF0`) | 31.324 | 31.331 | **sì**: VRAM GS emulata, poi `PES6_TEX_NATIVE` per contenuto |
| luci (REF 13 + CNT 4, tipo 2/3/4) | 3.000 | 3.000 | no: legge `*(0x3E9808)+0x400` e la parte (+0x60/+0x70) |
| materiale (CNT 9/5 QW, A+D) | 2.694 | 2.695 | **sì**: `objectFinish` copia TEX0/TEX1/MIPTBP/CLAMP/ALPHA/FOGCOL |
| controllo VU (header, MSCAL, ITOP) | 1.373 | 1.374 | no (`vu1Skip`); la posizione nel flusso sì (tag di fine = punto del disegno) |
| tag DMA | 2.870 | 1.677 | — |
| **totale pacchetti delle parti** | **67.007** | **40.405 (−40%)** | |

- Tutto il VIF1 in partita: ~44.000 QWC/vb (693 KB/vb da `[vif1:async]`) [I: finestre di 2 s attribuite ai vblank],
  quindi i pacchetti delle parti ne sono ~92%. Nel gol 62.000 QWC/vb dopo NOPACKET (texture 77%).
- Per le parti native, dopo NOPACKET: **texture 78%**, luci 7,6%, materiale 6,7%, tag 4,2%, controllo 3,4%. La
  geometria è a 0; i 312 QWC di vertici restano solo per i fallback.
- `0x144470` costruisce anche, una volta per modello, la banda di guardia (`0x144100`) e, per ogni luce delle ombre,
  il REF della matrice di vista verso VU 492: il layer nativo ne prende l'indirizzo dall'argomento di `0x1440E0`.
- Censimento: 0 pacchetti non analizzabili su 4,26 M parti (anche quelli tagliati dallo svuotamento dello scratchpad
  a 6.144 byte).

### 7.4 L'EE che costruisce i pacchetti

Funzioni: `0x144470` (parti di un modello: culling `0x142090` → `0x134120`, header `0x144100`, REF di vista delle
ombre) e `0x143410` (l'altra via), → `0x1435B0` (pacchetto della parte: header da `0x376760`, REF vertici/morph/ossa
con `0x1440E0`/`0x1440C0`, luci, UV `0x143290`/`0x144920`, MSCAL) → `0x143EA0` (kernel, materiale con `0x144920`,
texture: `0x146CF0` → `0x149530`/**`0x1493F0`** = ricerca nella lista LRU della cache texture della VRAM `0x50AD90`,
`0x145D70`, `0x1454C0`, `0x146E90`, `0x147D40..DA0`); svuotamento dello scratchpad `0x143B64` → `0x1398B0` + DMA
`0x142040`. Fuori dai pacchetti ma letti dal layer nativo: palette `0x141C90`, morph VU0 `0x141470`/`0x141660`.

`sample` del GameThread (campioni attivi = non in attesa; contengono anche l'attesa del frame del gioco `0x13E310`):

| | `d1` (NOPACKET) | `d0` (senza) | `np1` (tempo reale, NOPACKET) |
|---|---|---|---|
| attivi del GameThread | 5.038 | 5.184 | 5.179 |
| sottoalberi `0x144470` + `0x143410` | 823 (16,3%; 23% senza `0x13E310`) | 879 (17,0%) | 2.083 (40%) |
| – codice del gioco | 271 (5,4%) | 298 (5,7%) | 751 (14,5%) |
| – di cui `0x1493F0` (cache texture) | 76 (1,5%) | 89 (1,7%) | 364 (7,0%) |
| – di cui i costruttori (`0x1435B0`, `0x144470`, `0x143EA0`, `0x144920`, `0x1440E0/C0/B0`, `0x144100`, `0x142030`, `0x1398B0`; self) | 125 (2,5%) | 144 (2,8%) | 200 (3,9%) |
| – layer nativo nostro (`objectPrepare`, `appendInterp`) | 178 (3,5%) | 186 (3,6%) | 384 (7,4%) |
| – runtime EE, fette IOP, lock, malloc/memcpy | il resto | il resto | il resto |
| worker: parsing VIF1/DMA (% dei suoi attivi) | 92 (7,1%) | 427 (27,6%) | 135 (5,1%) |
| worker: upload/lettura VRAM GS | 322 (24,8%) | 320 (20,7%) | 606 (22,8%) |
| worker: VU1 | 102 (7,9%) | 96 (6,2%) | 394 (14,9%) |

- **NOPACKET** sull'EE fa poco (−27 campioni di codice del gioco, ~0,5% degli attivi); sul worker toglie il 78% del
  parsing VIF1 e il 16% del tempo attivo (1.545 → 1.298).
- Il costo EE dei pacchetti dipende molto dalla scena: dal 16% al 40% del GameThread attivo, e la parte che cresce
  è la cache texture (`0x1493F0` 1,5% → 7%) [F per le due finestre; I che segua i cambi di texture].
- Il costo che si toglie saltando `0x1435B0` per le parti native è il codice dei pacchetti (2,5–3,9%) più parte del
  runtime e delle fette IOP che ci cadono dentro; la cache texture resta finché le texture passano per la VRAM GS.

### 7.5 Piano del lavoro 3 (in ordine)

| # | passo | stima | guadagno misurato | rischio |
|---|---|---|---|---|
| 0 | **fatto, §7.7**: `PES6_NATIVE_NOPACKET` di default (dopo `port_check` user/wide/hud/gsoff con l'interruttore acceso e una partita vera) | 0,5–1 g | worker −16% attivo, parsing VIF1 −78% | basso: 0 pacchetti non analizzabili, parti tutte complete |
| 1 | **fatto (opt-in), §7.8**: **stadio W ≤ 0 e clip nel primo blocco sulla via GPU**: clip space nel vertex shader e clipping del piano vicino in hardware (la via GPU non è già bit-esatta); in più la parte di tipo ≠ 3 della palla | 2–4 g (+0,5 g la palla) | VU1 da 0,21/1,28/0,98 ms/vb (partita/gol/replay) a ~0; poi il VU1 resta solo come riferimento | medio: folla e rete a pochi cm dalla camera, triangoli che attraversano W = 0, banda di guardia contro scissor; verifica con la metrica 2 su gol e replay |
| 2 | togliere dai pacchetti nativi anche luci e controllo VU (REF 13 + CNT 4, header, MSCAL) | 1–2 g | −4.400 QWC/vb (−11% del resto) | medio: lo stato VIF (BASE/OFFSET a doppio buffer, parità a `gp−23396`) e la memoria VU che la parte emulata successiva si aspetta |
| 3 | **texture fuori dal pacchetto**: catalogo per id della cache del gioco (`0x146040`/`0x50AD90` → sorgente in RAM), il nostro renderer le lega per id; upload nella VRAM solo per chi la legge (mappa del §6/`GS_OFF.md` §10) | 1–2 sett. | 78% dei QWC rimasti, 21–25% del worker (VRAM), `0x1493F0`+`0x146CF0` 2,6–12% del GameThread | medio-alto: CLUT animate, render-to-texture, la differenza ancora aperta di `PES6_TEX_DEDUP` nel gol; è la stessa pista del lavoro 1 |
| 4 | materiale dai dati del gioco (port di `0x143EA0`: TEX0/TEX1/… dall'id della texture e dalla parte), poi `0x1435B0` saltata per le parti native con una draw list nostra nello stesso ordine | 3–5 g | codice dei pacchetti 2,5–3,9% del GameThread + runtime | medio: ordine rispetto al 2D e alle parti emulate (oggi lo danno i tag nel flusso), cadenza dello scratchpad e del ring (tempo guest, `statehash`) |

Ordine: 0 e 1 subito (indipendenti, piccoli); 2 è facoltativo; 3 prima di 4, perché senza texture e materiale fuori
dal pacchetto `0x1435B0` non si può saltare. Totale 2,5–3,5 settimane, come la stima del §4.

### 7.6 Aperto

- [?] Il costo EE in tempo reale cambia del doppio tra due finestre: serve un profilo lungo su partita, gol e replay.
- [?] Tipo 6 o 1 tra i fallback dello stadio non registrato; che siano folla/tribune vicino alla camera è [I].
- [I] I ~44.000 QWC/vb di tutto il VIF1 sono una stima (KB del worker per finestre di 2 s).
- `port_check check patch native base user` a interruttore spento, sulla build col contatore: **IDENTICO** (patch ok,
  356 interruttori nel catalogo).

### 7.7 Passo 0 fatto: `PES6_NATIVE_NOPACKET` di default (4/12 sera) [F salvo dove indicato]

- **Cosa.** Senza la variabile è acceso quando il layer nativo trasforma sul GPU (`PES6_NATIVE_SKIN` + `PES6_NATIVE_GPU`,
  la configurazione dell'utente: launcher e `play.sh` le impostano già, quindi il launcher non cambia); `=0` pacchetti
  completi come prima, `=1` acceso anche senza GPU. `pes6_native.cpp` (`noPacketOn` → `gpuTransformOn()`),
  `switches.tsv`/`SWITCHES.md`. `port_check`: i profili non forzano più `=0`, usano il default; `NOPACKET=0|1` lo forza.
- **Verifica** (build `work/harness-build`, una run alla volta, ~105 s per profilo):
  - default acceso: `hud menus menushd noraster gsoff` **identico** (gsoff: immagini = quelle del riferimento noraster),
    `base native replay` **identico** (lì è spento: niente GPU o niente gioco);
  - `NOPACKET=0`: `user wide` **IDENTICO** ai riferimenti vecchi (la via spenta non cambia);
  - acceso: `user` DIVERSO (statehash da vb4100: ee, spr, **iop**, more; immagini 3/4 identiche, `ot_400` 12 pixel
    diversi, massimo 2 livelli, nel box 532–538 × 148–152 = l'arbitro al calcio d'inizio), `wide` DIVERSO solo in un
    contatore (vb4398: 58.941 parti scartate dal culling del gioco invece di 58.942; immagini identiche);
  - `NOPACKET=1` esplicito = default acceso (statehash e immagini di `user` uguali byte per byte).
- **Perché cambia lo stato** [I, forte]: NOPACKET cambia solo i byte dei pacchetti dell'EE, eppure diverge anche la RAM
  dell'IOP, alla prima vblank con parti 3D (vb4100; prima tutto uguale). Il tempo guest avanza per dispatch
  (`EeScheduler.cpp`): `0x1435B0` senza i cicli di morph/ossa fa meno dispatch, quindi cambia l'intreccio EE/IOP. Le
  differenze (un pezzo dell'arbitro, una parte nel culling) sono quelle di uno stato spostato, non del disegno.
- **Riferimenti** `user` e `wide` ri-registrati col default (la nuova registrazione = la run di check col default, byte
  per byte); quelli a `=0` restano in `work/portcheck/ref_nopacket0/`.
- **Aperto**: il profilo `patch` oggi è DIVERSO per `PES6_MODAI`/`PES6_MODAI_LOG` (`recomp/game/mod_ai.cpp`, file nuovo
  e non mio di un altro agente, non in `switches.tsv`); il resto del profilo è ok. Partita vera dal vivo non rifatta:
  restano le run `np1`/`d1`/`census_goal` del §7.1 (0 pacchetti non analizzabili).

### 7.8 Passo 1: l'ultimo lavoro VU1 sul GPU (`PES6_NATIVE_ZCLIP=1`, opt-in, 4/12 sera) [F salvo dove indicato]

- **Cosa.** Interruttore spento: tutto come prima (lo shader prende la via nuova solo col bit 0x10 di `kern`). Acceso:
  - stadio (tipo 6/1, kernel 0x140): una parte che la via GPU rifiuta per i piani z (`no(7)`) prova prima l'host
    (esatto, come oggi: le 775 parti "margine di W"); se anche l'host la rifiuta (W ≤ 0, clip nel primo blocco, …) va
    sul GPU con `kern |= 0x10` e 3 thread per posizione della strip (`skin_zclip` in `gs_fast_metal.mm`). Un triangolo
    senza flag z e con W > 0 è disegnato come dalla via di default; gli altri passano dal clipper del VU (0x2E40 →
    0x3160/0x35A0/0x3948) ridotto ai piani −z/+z: test contro |w|, t da |c − s·w|, posizione/colore/uv/vista
    interpolati, colore + 0,5, strip a zig-zag con il suo back-face. x/y restano al clipping di Metal (come già per
    0x140). Float semplice, non bit-esatto.
  - palla: le parti di tipo ≠ 3 del modello della palla ammesse (sono **tipo 6**, 238 su 24.503; via unlit già pronta).
  - file: `pes6_native_objects.cpp` (buildSkin `zclip`, retry dopo il rifiuto dell'host, contatore
    `[native] PES6_NATIVE_ZCLIP`), `gs_fast_metal.mm` (patch locale rigenerata), `switches.tsv`/`SWITCHES.md`.
- **Run** (build `work/harness-build` + `work/ps2runtime-build`, ambiente utente del §7.1 con `NOPACKET=0` in tutte e
  due, così l'EE fa lo stesso lavoro e lo stato resta confrontabile; censimento ogni 250 vb; `PES6_OT_DUMP_VB` ogni 100
  vb da vb9.900, 46 immagini a metà risoluzione 1280×720 del nostro target ×2):
  - `zc_goal0`/`zc_goal1` (`cpu_vs_cpu.txt` fino a vb14.500: partita, gol, primi piani, replay): 291 s / 290 s;
  - `zc_smoke0`/`zc_smoke` (`mc_to_match_noentrance` fino a vb4.700, inquadratura d'apertura): 94 s / 95 s.
- **Copertura** (`zc_goal1` contro `zc_goal0`): stadio rifiutato 136.015 → **0** (r7 134.425, r12 1.590: ora 136.015
  parti sul GPU col clipper z), palla 238 → **0**. VU1 nel censimento, ms/vblank: partita **0,200 → 0,011**, gol/primi
  piani **1,207 → 0,003**, replay **0,937 → 0,002** (resto: 377/163/125 corse attribuite a parti native, c'erano già).
- **Stato**: `iop` e scene identiche per tutta la run; `ee` e `more` diversi dalla prima parte nuova (vb4100 / 163
  campioni su 287) [I: memoria e registri VU1 che le corse saltate non scrivono più; il tempo guest non si muove].
- **Immagini** (`tools/native_frame_cmp.py`, contro il VU1 della stessa run): `zc_goal` 20/46 identiche, 26 diverse;
  PSNR 44,6–65 dB (≥ 86 dB una), fino a 686k px a ±1–3 livelli: è il rumore di campionamento della texture del prato
  già documentato per lo stadio sul GPU (`NATIVE_PORT.md` §2.18: 43–46 dB, ±1–8); ≥ 8 livelli 0–6.400 px per immagine
  sparsi sul prato lontano (11.500–11.800, camera dentro la rete); ≥ 16 livelli fino a 622 px, quasi tutti sull'ultima
  riga in basso (y = 719), dove il VU1 lasciava una riga più scura (73,92,55 contro 84,107,64 della riga sopra; il GPU
  dà 84,108,63) [I: bordo del clipper/scissor del VU]. Nessun buco, crepa o triangolo mancante a occhio nelle tre guardate
  (vb11.300 prato, 11.500 e 12.800 camera nella rete). `zc_smoke`: 9/14 identiche, il tetto e la tribuna bassa a vb4100–4150 26k–37k px tutti a
  1 livello, tre immagini con 1 px.
- **Verifica del default** (interruttore spento, build nuova): `port_check` user wide hud menus menushd noraster gsoff
  base native replay **identico** (~104 s ciascuno); patch: la patch locale riprodotta, il catalogo ok per
  `PES6_NATIVE_ZCLIP`, DIVERSO solo per `PES6_MODAI*` dell'altro agente (§7.7).
- **Con NOPACKET acceso** (`zc_np1`, `mc_to_match_noentrance` fino a vb5.200, 104 s): gira, 900 parti col clipper z,
  310.302 parti senza dati geometrici nel pacchetto.
- **Proposta** (fatta il 5/12, §7.9): accenderlo di default con `PES6_NATIVE_SKIN`, come NOPACKET. Le differenze stanno dentro
  quelle già accettate per lo stadio sul GPU (§2.18), il VU1 in partita va a ~0. Prima: una partita vera dal vivo e
  una run con `NOPACKET` acceso (sposta il tempo guest come al §7.7).

### 7.9 Passo 1 fatto: `PES6_NATIVE_ZCLIP` di default (5/12) [F salvo dove indicato]

- **Cosa.** Stessa regola di NOPACKET: senza la variabile è acceso quando il layer nativo trasforma sul GPU
  (`PES6_NATIVE_SKIN` + `PES6_NATIVE_GPU`, la configurazione dell'utente; il launcher non cambia); `=0` quelle parti
  restano al VU1 come prima. `pes6_native_objects.cpp` (`g_zclip` = `g_skinAny` senza la variabile),
  `switches.tsv`/`SWITCHES.md`. `port_check`: i profili usano il default, `ZCLIP=0|1` lo forza; `KEEP=1` (nuovo) tiene
  le immagini invece di cancellarle dopo l'hash.
- **port_check** (build `work/harness-build`, una run alla volta, ~105 s per profilo), default:
  - `patch base native replay hud menus menushd` **identico** (base/native: niente GPU; replay: niente gioco; hud e
    menu: le immagini cadono dove ZCLIP non agisce);
  - `user` DIVERSO: statehash da vb4100 (`ee`/`more`; `spr` da vb4200, `iop` in 9 campioni su 102 da vb4350), scene
    identiche; immagini 7/8 identiche, `ot_550` 52 px diversi (max 37 livelli, ≥ 16 livelli 7 px, PSNR 72,3 dB) nel
    box 711–722 × 350–355 = il segnalino giallo della palla sul prato [I: una parte di tipo 6 della palla, ora sul GPU];
  - `wide` DIVERSO solo nel contatore vb4398: 58.942 parti scartate invece di 58.941 (lo stesso contatore che si muove
    col tempo guest al §7.7); immagini identiche;
  - `noraster`, `gsoff` DIVERSO solo in `[gs:raster]`: la copia della scena che il GS rasterizza ancora (2 draw) passa da
    85.641 a 95.556 vertici, e un draw di menu in meno (63.304 invece di 63.305); immagini 18/18 identiche (gsoff = le
    immagini del riferimento noraster).
- **Solo ZCLIP**: `ZCLIP=1` esplicito = default byte per byte (statehash, scene, immagini, contatori dei quattro
  profili; in `user` una prima run ha dato un solo hash `more` diverso a vb2350, nei menu prima di qualsiasi parte 3D e
  uguale dal campione dopo; ripetuta: identica [? non determinismo raro, non di ZCLIP]). `ZCLIP=0`: `user wide
  noraster gsoff` **IDENTICO** ai riferimenti vecchi.
- **Riferimenti** `user wide noraster gsoff` ri-registrati = le run di check col default; quelli a `=0` restano in
  `work/portcheck/ref_zclip0/`.
- **App** (5/12): `PES 6.app/Contents/MacOS/pes6-game` = build pulita del commit 9cf69b6 (worktree `work/app-wt`,
  `work/harness-build-app`; `port_check` base user wide hud noraster con quel binario **IDENTICO**); il precedente
  (fb2e603, 1/12) in `work/app-backups/pes6-game.20261205-0036`. Launcher, pannello, dylib e `settings.txt` invariati
  (NOPACKET e ZCLIP sono accesi dal default, il launcher imposta già SKIN/GPU).
- **Partita dal vivo** (tempo reale headless, `settings.txt` dell'utente letto, copia di `work/boot/mc0`,
  `PS2X_HEADLESS_PRESENT=1`, niente altoparlanti, `toward_goal_usercard`, 480 s, timeout e kill del gruppo; nelle due
  run giravano anche 1–2 emulatori dell'altro agente al 100%):

  | run | binario | CPU (user+sys) | `[present]` finestre da 5 s | latch medio | finestre con max > 100 ms | suono |
  |---|---|---|---|---|---|---|
  | `ctl_old` | vecchio | 351 s (0,73 core) | 77, vblank 50,0/s | 2,50 ms | 22 (11 > 500 ms, tutte dopo la partita: salvataggio sulla carta) | 99%, 0 underrun |
  | `new_zclip` | nuovo + `PES6_NATIVE_CENSUS=250` | 373 s (0,77 core) | 79, vblank 50,0/s | 1,74 ms | 1 (101 ms) | 100%, 0 underrun |

  Le due run divergono (tempo reale): `ctl_old` partita con pioggia, un gol (0–1), fine e salvataggio; `new_zclip` altro
  stadio, asciutto, partita fino alla fine della run, un tiro in porta, rimessa dal fondo con camera bassa, niente primi
  piani né replay. CPU non confrontabile alla pari [I]. Nessun crash, nessuno stallo in partita (max 63 ms, vecchio
  41 ms). `new_zclip`: **0 ricadute** (`[native:*] at exit`: palla 48.396/48.396, stadio 1.145.581/1.145.581, giocatori,
  ombre: tutte native; censimento: 0 corse VU1 in 306 righe; ZCLIP 44.004 parti dello stadio e 6.025+139 della palla),
  0 ricadute del nostro target, 0 letture `[gs:stale]`. `ctl_old`: palla 6.731 e stadio 95.575 rifiutati. 17 immagini
  del nostro target guardate (prato, porta e rete, camera bassa con la tribuna): nessun buco, crepa o triangolo mancante.
- **Aperto**: gol, primi piani e replay del nuovo binario coperti solo dalle run deterministiche del §7.8 (`zc_goal1`),
  non dal vivo; il primo `ZCLIP=1` di `user` con un hash `more` diverso a vb2350 [?].

### 7.10 App aggiornata con la telecamera super larga (5/12 pomeriggio) [F salvo dove indicato]

- **Binario**: `PES 6.app/Contents/MacOS/pes6-game` = build pulita di **3b217b5** (contiene ca92494 `PES6_CAM=superwide`
  e le API dell'IA 7e2c47f/8c23b67/3b217b5, tutte opt-in), worktree `work/app-wt`, `work/harness-build-app`, 0 warning.
  **Pannello** `pes6-config` ricompilato da `recomp/app/config_panel.swift` come fa `build_app.py` (`xcrun swiftc -O
  -parse-as-library`): nuova voce «Telecamera della partita» (Del gioco / Super larga). Launcher, dylib e `settings.txt`
  invariati. Precedenti in `work/app-backups/pes6-game.20261205-1357` (9cf69b6) e `pes6-config.20261205-1357` (30/11).
- **port_check** con il nuovo binario (`BIN=`), interruttore spento: `base user wide hud` **IDENTICO**.
- **Pannello** (senza finestre, su una copia di `settings.txt`): `--save` non cambia nulla e tiene `PES6_CAM=superwide`;
  con `PES6_CONFIG_PANEL=0` esce 0 senza finestra; argomento sconosciuto: uso, exit 2.
- **Partite dal vivo** (tempo reale headless, `settings.txt` dell'utente letto, copia di `work/boot/mc0`,
  `PS2X_HEADLESS_PRESENT=1`, niente altoparlanti, `toward_goal_usercard`, `PS2X_EXIT_AT_VB=24000`, timeout e kill del
  gruppo; per tutte le run giravano 2 emulatori dell'altro agente al 100%). "Gioco" = scena 8 fino al primo caricamento
  di `memorycard.ovl` (dopo: menu e salvataggi sulla carta, dove anche il vecchio binario ha finestre da ~1 s come al §7.9):

  | run | binario | CPU (user+sys) / muro | gioco | finestre da 5 s nel gioco | latch medio | max | > 100 ms |
  |---|---|---|---|---|---|---|---|
  | `ctl_old` | vecchio (9cf69b6) | 293 / 537 s (0,55 core) | vb8558–12435 | 15 | 2,51 ms | 333 ms | 4 |
  | `new_superwide` | nuovo + `PES6_CAM=superwide` (`PES6_CAM_LOG=1`) | 504 / 540 s (0,93 core) | vb9008–22193 | 53 | 1,86 ms | 227 ms | 2 |
  | `new_default` | nuovo, senza interruttore | 213 / 320 s (0,66 core) | vb8858–fine (vb13050) | 16 | 1,62 ms | 322 ms | 1 |

  Le run divergono (tempo reale): `ctl_old` esce dal gioco a vb12435 e passa il resto nei menu della carta, quindi la
  CPU non è confrontabile alla pari [I: la camera larga costa di più, GAME_CAMERA.md §7 stima +20% di tempo headless].
  Nessun crash né stallo nel gioco, vblank 50/s, audio 99–100% del tempo reale, 0 underrun, 0 ricadute del nostro target;
  `new_superwide` 0 ricadute del layer nativo (palla 52.889/52.889, stadio 1.934.903/1.934.903). La camera nostra si
  accende al calcio d'inizio (stato 2, rampa 12 immagini) e resta nel gioco (stati 2/3); ingresso e presentazione
  (stati 23/24) restano del gioco; 277.411 "nascondi" dello stadio saltati. 6 immagini del nostro target nel gioco
  guardate: campo largo, cartelloni, tribuna e pubblico di fronte, porta e rete, pioggia; nessun buco o oggetto
  mancante. `new_default`: nessuna riga `[pes6:matchcam]` (modulo non installato), immagini con la camera stretta del
  gioco.
- **Per l'utente**: nel pannello all'avvio dell'app (se nascosto con «non chiedere più»: tenere Option, o
  `open "PES 6.app" --args --config`) → «Telecamera della partita» → «Super larga» → Gioca; il pannello scrive `PES6_CAM=superwide` in `settings.txt`.

### 7.11 App aggiornata con l'AI avversaria nostra (5/12 sera) [F salvo dove indicato]

- **Binario**: `PES 6.app/Contents/MacOS/pes6-game` = build pulita di **635f2a1** (contiene `PES6_AIAPI_VS` e la policy
  `basic`, `docs/AI_API.md` §13-§15; il menu della camera `PES6_CAM_MENU` 441d536 e le riscritture `aipos`
  a881bd7/a5e499e, tutti opt-in), worktree `work/app-wt`, `work/harness-build-app`. **Pannello** `pes6-config`
  ricompilato da `recomp/app/config_panel.swift` come fa `build_app.py`: nuova voce «AI avversaria» (Controlli:
  Originale / Nostra (basic)), «Telecamera della partita» spostata da Prestazioni a Grafica. Launcher, dylib e
  `settings.txt` invariati. Precedenti in `work/app-backups/pes6-game.20261205-2057` (3b217b5) e
  `pes6-config.20261205-2057`.
- **port_check** col nuovo binario (`BIN=`), interruttori spenti: `patch base user wide hud` **IDENTICO**.
- **Pannello** (su una copia di `settings.txt`): `--save` tiene tutte le voci (solo l'ordine di `PES6_CAM` cambia,
  la voce è in un'altra sezione) e tiene `PES6_AIAPI_VS=basic`.
- **Partite dal vivo** (tempo reale headless, l'ambiente del §7.10 con il `settings.txt` attuale, copia di
  `work/boot/mc0`, `PS2X_HEADLESS_PRESENT=1`, niente altoparlanti, `toward_goal_usercard` = il pad 0 gioca,
  `PS2X_EXIT_AT_VB=24000`, timeout e kill del gruppo; in parallelo 1-2 emulatori miei):

  | run | binario | CPU (user+sys) / muro | finestre da 5 s | latch medio | max | > 100 ms | audio |
  |---|---|---|---|---|---|---|---|
  | `ctl_old` | vecchio (3b217b5) | 393 / 537 s | 90 | 0,91 ms | 316 ms | 6 | 100%, 0 underrun |
  | `new_vs` | nuovo + `PES6_AIAPI_VS=basic` | 292 / 536 s | 87 | 0,94 ms | 401 ms | 2 | 100%, 0 underrun |
  | `new_vs_cammenu` | nuovo + `PES6_AIAPI_VS=basic PES6_CAM_MENU=1` | 333 / 537 s | 90 | 1,02 ms | 268 ms | 5 | 100%, 0 underrun |

  Nessun crash né stallo, vblank 50/s, tutte arrivano a vb24000. `new_vs`: dal calcio d'inizio (vb8782) la squadra 1
  (la CPU) è della policy, la squadra del pad 0 resta del gioco, fino alla fine (righe `[aiapi:vs]`); 12.684
  decisioni di squadra, 23.089 risposte del portiere, 68 passaggi, 0-0. `new_vs_cammenu`: la voce «Super wide» del
  menu camera installata, policy dal vb8700, 2 tiri della policy, 1-0 per il pad. Le run divergono (tempo reale): la
  CPU non è confrontabile alla pari [I].
- **Per l'utente**: pannello all'avvio → Controlli → «AI avversaria» → «Nostra (basic)» (`PES6_AIAPI_VS=basic` in
  `settings.txt`); «Originale» = come prima. Cosa aspettarsi e punti deboli: `docs/AI_API.md`, «Come provarla».

### 7.12 App updated: close cameras, camera menu entries by default, real intro skip (6/12 night) [F unless marked]

- **Binary**: `PES 6.app/Contents/MacOS/pes6-game` = build of **b29a098** (9ce5cc5 intro skip + b29a098 close cameras /
  menu entries, on top of the AI commits up to 4a23885), worktree `work/cam3-wt`, `work/harness-build-cam3`, 0 warnings.
  **Panel** rebuilt from `config_panel.swift`: «Telecamera della partita» (Dal menu del gioco / Super larga / Dietro il
  giocatore / Prima persona / Solo del gioco) and «Nostre telecamere nel menu del gioco» (Sì default / No). Launcher,
  dylibs and `settings.txt` unchanged. Previous in `work/app-backups/pes6-game.20261206-0300` (635f2a1) and
  `pes6-config.20261206-0300`; the oldest pair removed (keep 3).
- **Default changed**: the menu entries "Super wide", "Close behind", "First person" are on (`PES6_CAM_MENU=0` turns
  them off); nothing changes until one is picked in the pause menu. `port_check` with the entries on: base user wide hud
  menus menushd gsoff native replay noraster audio patch **IDENTICO** (binary on e01019a + this work), base user wide
  **IDENTICO** again with the installed binary.
- **Control matches** (headless real time, the user's `settings.txt` read, copy of `work/boot/mc0`, pad 0 plays,
  `toward_goal_usercard` to vb14,000): `ctl_old` (old binary) 375 s wall, `new_p3` (+`PES6_CAM=player3rd`) 280 s,
  `new_default` 280 s; all to vb14,000, audio 100% of real time, 0 underruns, no crash. The old binary spent ~95 s
  more before the match: the intro movie waited (`PES6_MOVIES=mac`), the new one skips it with `PES6_SKIP_INTRO`.
  `new_p3`: close camera from the kick-off, 4,110 pad-command calls with our stick quarter.
- **Panel** `--save` on a copy of `settings.txt`: the same lines.
- **For the user**: in a match, Start → Camera Type → RIGHT past Wide: "Super wide", "Close behind", "First person"
  (CROSS keeps it for the next matches, `pes6_camera.txt` next to the card folder); or the panel's «Telecamera della
  partita» to force one in every match. Limits: `GAME_CAMERA.md` §8.4 (black wedges of pitch under the eye on some
  stadiums). Intro: `PES6_SKIP_INTRO=title` (panel «Fino al menu») + «Caricamenti veloci»: menu ~10 s after launch.

### 7.13 App updated: close cameras without black wedges under the eye (6/12 night) [F unless marked]

- **Binary**: `PES 6.app/Contents/MacOS/pes6-game` = build of **42226b9** (`PES6_CAM_FULLCLIP`, on: while a close camera
  is on, every stadium/pitch object takes the full-clipping kernel 0x140; `GAME_CAMERA.md` §8.4), clean worktree
  `work/cam3-wt` at that commit, `work/harness-build-cam3`, 0 warnings. Panel, launcher, dylibs, `settings.txt`
  unchanged. Previous in `work/app-backups/pes6-game.20261206-0343` (b29a098); the oldest removed (keep 3).
- **Pictures** (user card's stadium, headless, our target 16:9): first person 12 → 1 of 32 with black at the bottom
  (the one left is a game close-up, our camera off, black before too), third person 4 → 0 of 5, superwide 0 of 19.
- **port_check**: base user wide hud menus menushd gsoff native replay noraster audio **IDENTICO** (binary on
  4a23885 + the fix), base user wide patch **IDENTICO** with the installed binary.
- **Control match** (as §7.12, `new_p1fix`, `PES6_CAM=player1st`): vb14,000 in 282 s, CPU 118 + 13 s (third person
  §7.12: 122 + 12 s), audio 100% of real time, 0 underruns, no crash; 120,855 stadium objects drawn with full
  clipping, 535,571 stadium parts clipped on the GPU (`PES6_NATIVE_ZCLIP`).

### 7.14 App updated: stereoscopic 3D prototype (6/12 morning) [F unless marked]

- **Binary**: `PES 6.app/Contents/MacOS/pes6-game` = build of **d630e28** (`PES6_STEREO=sbs|anaglyph`, opt-in,
  `GAME_CAMERA.md` §9), clean worktree `work/cam3-wt` at that commit, `work/harness-build-cam3` linked to a private
  runtime build `work/ps2runtime-build-stereo` of the same sources as `ext/` (the shared `work/ps2runtime-build` is not
  rebuilt by me; its next build picks the renderer change up). **Panel** rebuilt: Grafica → «3D stereoscopico» (Spento /
  Affiancato / Anaglifo rosso-ciano); `--save` on a copy of `settings.txt`: the same lines. Previous in
  `work/app-backups/pes6-game.20261206-0613` (42226b9) and `pes6-config.20261206-0613`; the oldest pair removed.
- **port_check** with stereo off: base user wide hud menus menushd gsoff native replay noraster audio **IDENTICO**
  (binary on 42226b9 + the stereo work), base user wide **IDENTICO** with the installed binary; local patch regenerated
  and reproduced, 405 switches catalogued.
- **Control match** (as §7.12, `PES6_CAM=player1st PES6_STEREO=sbs`): vb14,000 in 280 s, audio 100%, 0 underruns, no
  crash; CPU 142 + 14 s (first person without stereo, §7.13: 118 + 13 s; live runs share the machine with the other
  agent's emulators, so the difference is not attributed [I]). The headless presenter of this run does not take the
  in-between-frame path, so the eye views themselves were checked in the offscreen runs of §9.2.
- **For the user**: panel → Grafica → «3D stereoscopico» → Affiancato (a 3D TV/monitor in SBS mode, a headset or video
  glasses that take half side-by-side, parallel free viewing) or Anaglifo rosso-ciano (red-cyan glasses, red on the
  left eye); best with the camera «Prima persona» or «Dietro il giocatore». Depth: `PES6_STEREO_DEPTH` (default 2),
  screen distance `PES6_STEREO_CONV` (metres) in `settings.txt`.

### 7.15 App updated: StereoView iPhone viewer (6/12 morning) [F unless marked]

- **Binary**: `PES 6.app/Contents/MacOS/pes6-game` = build of **f940f47** (`PES6_STEREOVIEW=1`, opt-in, `GAME_CAMERA.md`
  §10, `stereoview/README.md`; links `sv_sender`/`usbmux` and VideoToolbox), clean worktree `work/app-wt` at that
  commit, `work/harness-build-app` linked to a private runtime build `work/ps2runtime-build-app` of `ext/` (patch sha
  matches f940f47; options as `work/ps2runtime-build`, FFmpeg off), 0 warnings. **Panel** rebuilt: Grafica → «Visore
  iPhone (StereoView)» (Spento / Acceso); `--save` on a copy of `settings.txt`: the same lines. Launcher, dylibs,
  `settings.txt` unchanged. Previous in `work/app-backups/pes6-game.20261206-0942` (d630e28) and
  `pes6-config.20261206-0942`; the oldest game backup removed (keep 3).
- **port_check** with the installed binary: base user wide **IDENTICO**.
- **Control matches** (as §7.12, to vb11,000): `ctl_old` (old binary) 220 s wall, CPU 98 + 11 s; `new_sv` (new +
  `PES6_STEREOVIEW=1`) 220 s, CPU 76 + 10 s; both audio 100% of real time, 0 underruns, no crash. `new_sv` opened the
  sender ("streaming 1920x1080 ... (USB)"). A phone with the StereoView app was attached during the run and another
  sender (`sv_test`) was using it: our sender connected and dropped ~30,000 times (phone HELLO received each time),
  0 frames sent. So the headless run shows the sender retrying, not the picture reaching the phone; the stream itself was
  checked in the `82e5001` runs (fake phone) [the flapping is attributed to the second sender, not verified].
- **For the user**: panel → Grafica → «Visore iPhone (StereoView)» → Acceso, with 3D «Affiancato» and «Prima persona»;
  iPhone on the USB cable with the StereoView app open; close any other sender (`sv_test`) first.

### 7.16 App updated: first person that plays, StereoView with the user's settings (6/12 late morning) [F unless marked]

- **Binary**: `PES 6.app/Contents/MacOS/pes6-game` = build of **2f24aa3** (`GAME_CAMERA.md` §11): first person with the
  stick in the player's frame (default in first person, `PES6_CAM_STICK=goal` = as before), head-look `comfort` by
  default (`PES6_HEADLOOK`), `PES6_LOCK=0:auto` (one player), `PES6_STEREOVIEW` turning low latency on without
  `PES6_INTERP`, flat menus to the phone. Clean worktree `work/fp-wt` at that commit, `work/harness-build-fp` linked to
  a private runtime build `work/ps2runtime-build-fp` of `work/fp-ext` (= `ext/` with the regenerated patch; options as
  `work/ps2runtime-build`, FFmpeg off). **Panel** rebuilt: Grafica → «Sguardo con la testa (visore)» (Comodo / Libero /
  Spento); Controlli → «Controlla un solo giocatore» (No / Sì = `PES6_LOCK=0:auto`), «Levetta in prima persona» (Avanti
  per il giocatore / Verso la porta avversaria); `--save` on a copy of `settings.txt`: the same lines. Launcher, dylibs,
  `settings.txt` unchanged. Previous in `work/app-backups/pes6-game.20261206-1123` (f940f47) and
  `pes6-config.20261206-1123`; the oldest pair removed (keep 3).
- **port_check** (new switches off) with the build: base user wide hud menus menushd gsoff native replay noraster audio
  patch **IDENTICO**; base user wide **IDENTICO** again with the installed binary.
- **Control matches** (`work/app-ctl/ctl.sh`, the user's `settings.txt`, copy of the card, real time, to vb11,000):
  `fp_ctl_old` (old binary) 220 s wall, CPU 125 + 14 s; `fp_ctl_new` (new, the user's settings) 222 s, CPU 87 + 9 s;
  `fp_ctl_fp1` (new + `PES6_CAM=player1st PES6_LOCK=0:auto`) 222 s, CPU 92 + 9 s, locked on player 11 at the start of
  open play; all audio 100% of real time, 0 underruns, no crash [the two new runs ran side by side, the old alone: CPU
  times not comparable]. StereoView itself was checked with the fake phone only (§11.4), not in a control match (it
  would stream to a phone left on the cable).
- **For the user**: panel → Grafica: «3D stereoscopico» = Affiancato, «Visore iPhone (StereoView)» = Acceso,
  «Telecamera della partita» = Prima persona, «Sguardo con la testa» = Comodo; Controlli: «Controlla un solo
  giocatore» = Sì, «Levetta in prima persona» = Avanti per il giocatore. «Immagini intermedie» can stay off (low latency
  comes on by itself with the viewer). The iPhone app: Xcode → Run once to install the new version (it now clears to the
  waiting grid when the game quits).

### 7.17 App updated: first person, second round (6/12 early afternoon) [F unless marked]

- **Binary**: build of **e6b5eba** (`GAME_CAMERA.md` §11.5): a calm first-person view (slow heading, 20° dead band, no
  automatic look at the ball), left stick / d-pad / arrows relative to the view (snapped to the game's 8 run
  directions), right stick looks around ±100° and springs back, the view snaps to the new player's body direction at
  a switch. Clean worktree `work/fp-wt` at that commit, `work/harness-build-fp` with the runtime of 7.16 (no ext change).
  **Panel** rebuilt: «Levetta in prima persona» = Rispetto a ciò che vedi (default) / Verso la porta avversaria; texts
  of «Telecamera della partita» and «Controlla un solo giocatore» updated; `--save` on a copy of `settings.txt`: the
  same lines. Previous in `work/app-backups/pes6-game.20261206-1312` (2f24aa3) and `pes6-config.20261206-1312`; the
  oldest pair removed (keep 3).
- **port_check** (first person off) with the build: base user wide hud menus menushd gsoff native replay noraster audio
  patch **IDENTICO**; base user wide **IDENTICO** again with the installed binary.
- **Control matches** (`ctl.sh`, the user's `settings.txt`, to vb11,000, one at a time): `fp2_ctl_old` (2f24aa3) 222 s
  wall, CPU 93 + 12 s; `fp2_ctl_new` (e6b5eba + `PES6_CAM=player1st`, no lock) 223 s, CPU 108 + 14 s; both audio 100%,
  0 underruns, no crash.

### 7.18 App updated: close third person as an orbit camera (6/12 afternoon) [F unless marked]

- **Binary**: build of **eaf4092** (`GAME_CAMERA.md` §11.6: right stick orbits 360° and zooms 2.5 m–15 m, auto-follow behind
  the run / towards the ball, left stick relative to the camera), clean worktree `work/p3-wt`, `work/harness-build-p3`
  linked to `work/ps2runtime-build-sv` (rebuilt from `ext/`, patch unchanged). **Panel** rebuilt (help texts of «Dietro il
  giocatore» and of the stick). Previous in `work/app-backups/pes6-game.20261206-1404` (e6b5eba) and `pes6-config.20261206-1404`; oldest pair
  removed (keep 3).
- **port_check** base user wide **IDENTICO** (the build). **Control match** (`ctl.sh`, the user's settings +
  `PES6_CAM=player3rd`, to vb11,000): 221 s, audio 100%, 0 underruns, no crash. Minimal verification at the user's
  request (one scripted run `o3`, §11.6).
