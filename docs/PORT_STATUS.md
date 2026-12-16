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

### 7.19 Materiale e texture per ID, prova dei passi 2–4 (15/12)

Con `PES6_NATIVE_NOPACKET`, sulle parti già accettate dal layer nativo e con un chiamante
riconosciuto, `PES6_NATIVE_DRAW=1` lascia due tag per l'ordine di disegno e gli upload texture.
Le luci e le matrici erano già lette dal layer nativo. Il nuovo percorso ricava il materiale
dai dati della parte e dal template nello scratchpad a `0x70003000`. Aggiorna la parità dei
buffer e i registri del materiale. Salta il corpo di `0x1435B0` e la costruzione VIF di
`0x143EA0`. Mantiene il bind che modifica la LRU e i due helper dei mipmap. Se il cursore
supera la soglia del ring, rientra nella coda DMA originale con il suo frame.

`PES6_NATIVE_DRAW=textures` sposta anche gli upload dal flusso VIF alla lista host.
Per ogni trasferimento riconosciuto copia la sorgente RAM prima di riutilizzare lo scratchpad.
L'ultima versione cerca prima gli ID della texture e della palette nelle due liste per banco
a `0x50AD90`. Se presenti entrambi, promuove i due nodi in testa come `0x1493F0`, compone
TEX0 e salta `0x146CF0`. Se manca uno dei due, consegna entrambe le liste intatte al binder.
Il worker applica i trasferimenti attraverso GIF nello stesso ordine del materiale. Metal usa la
coppia di ID texture e palette per ritrovare una texture espansa, verificando la chiave completa
del contenuto e della CLUT e scartando gli alias all'evizione. [F] Il passo 3 è parziale.
Restano il bind originale sui miss e le scritture in memoria GS per gli upload non deduplicati.
[I] Saltare queste scritture basandosi sul solo ID renderebbe obsolete pagine che possono essere
rilette dal gioco, da una copia o da un altro materiale. Vedi anche `GS_OFF.md` §§10–12.

[F] `ctrl2`, `direct2` e `tex2` in `work/codex/`, stesso binario, profilo grafico di §7.1,
`PS2X_IOP_FRAME_CLOCK=1`, senza audio, fino a vb5200. Target ogni 50 vb da 4100 a 5150.
Tutte le parti sono passate dal nuovo percorso, con 112 riprese, nessuna rimasta in sospeso
e nessuna rifiutata. Nessun materiale mancante, nessun ritorno all'immagine GS. I contatori
del censimento sulle parti native danno zero QWC di luci, controllo, materiale e UV.

| Percorso | Parti | Flush nella coda comune | Immagini uguali su 22 | Pixel diversi in tutto | Δ massimo per canale |
|---|---:|---:|---:|---:|---:|
| Materiali | 310.302 | 14 | 20 | 2 | 3 |
| Materiali e texture | 310.302 | 0 | 19 | 4 | 6 |

[F] 130.026 bind in entrambe le prove. Con `textures` 35.925 upload staccati (27.122.430
QWC di GIF), 0 rimasti sul VIF. Ultimo contatore Metal, 217.952 hit per ID e 23.314 ricerche
per contenuto. Le 26 scene e i 103 hash IOP coincidono. **DIVERSO** sugli hash completi,
con 22 differenze di RAM EE e scratchpad da vb4100. [I] La catena più corta e la diversa
cadenza di svuotamento cambiano la memoria guest. La sola uguaglianza delle scene non
dimostra l'equivalenza dello stato. Entrambe le opzioni restano spente.

[F] Dopo la ricerca diretta nelle liste (`tex3`), 44.957 coppie residenti e 85.069 chiamate
al binder. Stessi 35.925 trasferimenti fuori dal VIF, 0 sul VIF, 113 riprese e 0 pendenti.
Contro `ctrl2`, 21/22 immagini identiche. Due pixel diversi a vb4300, massimo 3 per canale.
Stesse 26 scene e 103 hash IOP, ma restano le differenze di RAM EE e scratchpad.

[F] Ripetendo il controllo con lo stesso binario di `tex3` (`ctrl3`), il confronto
`ctrl2` / `ctrl3` cambia tre pixel, due a vb4300 e uno a vb5000. Delle 22 immagini
di `tex3`, 20 coincidono byte per byte con entrambi i controlli, una solo con il primo
e una solo col secondo. Nessun pixel fuori dai valori osservati nei due controlli.

#### 7.19.1 Partita, gol e replay

[F] `goal0` e `goal1`, come §7.1 fino a vb23250 con il pad CPU, deterministiche senza
pacing, orologio IOP normale e censimento ogni 250 vb. Unica opzione diversa tra le due
prove, `PES6_NATIVE_DRAW=0` oppure `textures`. Uscita regolare in 375 e 349 s. Il carico
degli altri processi variava, quindi questi tempi non misurano il guadagno del percorso.

| Contatore | Spento | Acceso |
|---|---:|---:|
| Parti richieste e disegnate dal layer nativo | 4.642.595 | 4.642.493 |
| QWC nel pacchetto della parte, luci / controllo | 39.605.767 / 22.080.409 | 0 / 0 |
| QWC materiale / texture | 44.759.230 / 569.401.282 | 0 / 0 |
| Pacchetti non analizzati / esecuzioni VU1 censite | 0 / 0 | 0 / 0 |
| Materiali mancanti / immagini di ripiego dal GS | 0 / 0 | 0 / 0 |
| Letture di texture da pagine saltate / dalla copia della scena a 22.500 frame | 5 / 480 | 5 / 480 |

[F] 642.169 coppie residenti, 1.670.200 bind originali, 642.170 catene spostate su host,
0 rimaste sul VIF, 0 rifiuti, 378 riprese e 0 pendenti. Ultimo contatore Metal, 3.749.762
hit per ID e 426.266 ricerche per contenuto. I 570.672.002 QWC GIF spostati comprendono
anche i TEXFLUSH che il censimento non classifica come texture.

[F] 339 target ×2, uno ogni 50 vb da 6300 a 23200. `native_frame_cmp.py --prefix ot_ --box 96`
trova 313 immagini identiche e 26 diverse, in totale 30 pixel con scarto massimo 6 per canale.
Tre immagini hanno scarti fuori da un solo riquadro di 96 px, a vb9400, 11700 e 11900.
Le 26 righe di scena coincidono. Su 464 hash, 339 differenze EE, SPR e `more` da vb6300
e 329 IOP da vb6350. Le 102 parti in meno cadono tutte nella finestra 10750–11000,
60 dei giocatori, 12 ombre e 30 dello stadio. **DIVERSO** per stato e immagini.
[F] Secondo controllo spento `goal2` a vb23250, 353 s. Rispetto a `goal0`, stesse
4.642.595 parti, 464/464 hash EE, SPR e IOP identici, `more` diverso a vb16750 e
vb20600. Cambiano 26 pixel in 24 immagini, massimo 4 per canale. Contro `goal2`,
`goal1` cambia 28 pixel in 25 immagini. Delle 339 immagini di `goal1`, 303 coincidono
con entrambi i controlli e 21 con uno solo. Confrontando ogni singolo pixel con
entrambi i controlli, 16 pixel in 14 immagini hanno un valore diverso da tutti e due,
massimo 6 per canale a vb11900.

[I] La cadenza può influire anche sulla simulazione. La variabilità dei controlli
non basta a spiegare gli scarti di stato. Resta aperto il motivo delle 102 parti in
meno. Prima di togliere la copia in VRAM occorre distinguere i lettori per pagina
e conservare le invalidazioni anche sui trasferimenti evitati.

### 7.20 Continuazioni EE (15/12)

`PS2X_EE_CONTINUATIONS=1` riconosce le foglie SDK di quattro istruzioni nell'intervallo
`0x104F40..0x10FBC0`, controllando forma e punti di ingresso. Le attese e le prelazioni
riprendono sull'istruzione dopo la syscall. I callback RPC, IPU e gli override di syscall
lasciano tornare i chiamanti generati fino al dispatcher. Solo allora il dispatcher inserisce
le invocazioni o elimina il thread, così un riferimento al contesto corrente resta valido
per tutta la risalita. Restano le eccezioni di sicurezza fuori dai punti riconosciuti,
incluse le attese esterne. Il contatore le distingue per sito.

[F] `ee3` e `ee4` in `work/codex/`, stesso binario, profilo base senza pacing, fino a
vb5200. **IDENTICO** fra le due esecuzioni e col riferimento base, 103 hash completi e
26 righe di scena con `cmp`. L'estrazione storica di `port_check` ha 102 hash, anch'essi
identici. L'hash di vb550 segue un messaggio della carta sulla stessa riga in entrambi i log.
81 foglie intercettate. In ciascuna run 55.719 attese, 45.222 prelazioni, 1.644 invocazioni,
4 uscite, 0 sequenze multiple e **0 eccezioni** su tutti i siti. La prima implementazione
copriva solo le syscall e lasciava 1.643 eccezioni sui callback. L'opzione resta sperimentale,
in particolare per le sequenze multiple, assenti dalla prova.

### 7.21 Servizio AUDIO e partita con le tre opzioni (15/12)

[F] `PES6_AUDIO_RPC=1` gestisce il sid `0x770`. In due confronti a parità di moduli
ha servito 477/477 e 473/473 richieste senza ricadute, inclusi i volumi effetti.
**IDENTICO** per stato, scene, FIFO, tracce SPU2, PCM del core 0, WAV completo e stream
CRI. Restano sul worker originale gli upload delle banche, l'allocazione delle voci
e il sequencer. Cambiare separatamente `PES6_AUDIO_CRI` o `PES6_IOP_MODULES` dà
**DIVERSO** sulla scelta delle frasi, rispettivamente agli eventi 41 e 32.
Nessun cambio dei default. Prove e limiti in `IOP_AUDIO.md` §13.

[F] `work/codex/liveB`, pad e impostazioni di §8, con `PES6_REWRITE` vuoto,
`PES6_NATIVE_DRAW=textures PES6_AUDIO_RPC=1 PS2X_EE_CONTINUATIONS=1`, CRI nativo
e moduli minimi. Scena 8 a vb8404, 1.959 tick in gioco, fine a vb12300 in 213 s.
A 210 s audio al 100%, 0 underrun, 0 frame persi, altoparlanti spenti.
756 RPC su 756 senza ricadute, 134.608 trasferimenti EE senza eccezioni,
1.665.725 parti native, 0 rifiutate, 0 pendenti e 237.312 upload tolti dal VIF.
Il log indica che il target è pronto, ma non stampa il contatore delle immagini
presentate dal target. La verifica delle immagini e del ritorno al GS è quella di §7.19.1.

[F] `liveB2`, stesse tre opzioni con CRI e moduli standard, `PES6_REWRITE=all` e
`PS2X_VU1_VERIFY=1`. Scena 8 a vb8498, 2.765 tick in gioco, fine a vb13100.
A 210 s audio al 100%, 0 underrun e 0 frame persi. 778/778 RPC, 115.008 trasferimenti
EE senza eccezioni, 1.916.184 parti native, 0 rifiutate, 0 pendenti e 282.337 upload
tolti dal VIF. Nessun errore del verificatore. L'ultimo contatore VU0 è a 65.536
confronti. Nessuna esecuzione VU1 censita, quindi la prova non esercita casi residui VU1.

### 7.22 Regressione a interruttori spenti (15/12)

[F] **IDENTICO** per tutti gli 11 profili eseguiti con `port_check` sul binario headless
di `work/harness-build`, `base user wide hud menus menushd native replay audio noraster gsoff`.
Log in `work/codex/portlogB`. Copia dello script con risultati separati in `work/codex/offB`,
controllo dello spazio a 6 GiB, stessi lock, riferimenti e confronti. Nessun riferimento
riscritto. `PS2X_HEADLESS=1 PS2X_UNPACED=1`.

[F] Verifica separata di `patch` in `work/codex/patchsanity.py` per evitare checkout
e scritture sull'indice Git. Rigenerazione con `git diff --no-index` identica byte
per byte. Le due patch applicate senza tolleranza alla revisione `e5636981` riproducono
tutti i 110 file di `ext`. `tools/env_switches.py --check` trova 459/459 interruttori.

### 7.23 Rendering e riprese EE (15/12, secondo giro)

[F] `work/codex/g2/trace0` e `tracetextures`, stesso assetto di §7.19.1 con
censimento a ogni vblank. La differenza di 102 parti si concentra a vb10797
(20 giocatori, 4 ombre e 15 stadio) e vb10810 (40, 8 e 15). Su 390 fotogrammi
sono i soli due con hash diversi dei piani di visibilità a `0x4FDFC0`. Vista,
proiezione e 4.775 variazioni di `0x376A98` coincidono.

[F] `PES6_WIDE_CULL_RESUME=1` in `pes6_camera.cpp` applica la scala al ritorno
effettivo dei due costruttori, anche quando lo scheduler riprende una chiamata
sospesa. Il solo aggancio a `0x142B80` riprende da `0x142B90` in cinque frame
nel controllo e sette con i pacchetti ridotti. Correggendo solo questo punto
nella seconda run si arriva a 4.642.694 parti. Restano interruzioni durante il
calcolo della matrice per il test preliminare dei giocatori in `0x12A110`.
Il secondo aggancio copre le dodici riprese del costruttore dopo averne
controllato la destinazione.

[F] Undici dei 16 pixel di §7.19.1 oscillavano di un livello a (403,675).
`PES6_OT_STRICT_DEPTH=1` usa `depth(any)` nei due percorsi MSAA del target
Metal. `depth0` e `depth1`, fino a vb23250, danno 339/339 PNG identici byte
per byte e 26 scene identiche. Il primo usa le continuazioni EE e il secondo
il solo aggancio di `0x142B80` con `PES6_NATIVE_DRAW=textures`.
**DIVERSO** su stato, con scarti EE e SPR da vb6300, IOP da vb6350. A vb6300
cambiano 20.751 parole EE, prevalentemente nel buffer circolare dei pacchetti
da `0x43D1E0`, e il puntatore in `0x3E97FC` passa da `0x461D00` a `0x446300`.

[I] Il valore Z calcolato al centro del pixel può superare quello interpolato
per un campione MSAA coperto. In tal caso la promessa `depth(less)` consente
uno scarto anticipato errato. **Il controllo storico cambia**. Fra `goal0`
e `depth0` coincidono le 464 impronte EE, SPR e IOP, ma cambiano 269 hash
`more` e 4.431 pixel in 77 immagini. I controlli storici restano intatti.

[F] **Confronto simmetrico** con entrambi gli interruttori, normali tempi IOP,
continuazioni EE spente, `cpu_vs_cpu.txt` fino a vb23250. Le run `camera0` e
`cameratextures` (745 e 473 s, carico concorrente variabile) differiscono solo
per `PES6_NATIVE_DRAW=0|textures`. **IDENTICO** per le 26 scene e 339/339
PNG ×2 byte per byte, 0 pixel diversi. 4.642.838 parti in entrambe, +243 e +345
sui due vecchi percorsi. Nella finestra del gol coincidono tutti i 390 record
di vista e visibilità, 11.140 chiamate e 129.354 parti confrontate per frame,
oggetto, tipo e modello. Con `textures`, 642.232 trasferimenti staccati,
0 sul VIF, 0 rifiuti, 378 riprese, 0 pendenti, 0 immagini di ripiego dal GS.
**DIVERSO** su 339 hash EE e SPR da vb6300, 329 IOP da vb6350, 343 `more`
da vb2300 su 464. [I] La catena di pacchetti più corta resta osservabile e il
lavoro del thread VU1 può variare quando si legge `more`. Nessun nuovo default.

[F] `PES6_TEX_PAGES=verify|1`, prova breve a vb5200 con VU1 sincrona,
clock IOP per frame, profondità rigorosa e texture dirette. **IDENTICO** in
entrambi i confronti con l'opzione spenta, 103 hash completi, 26 scene e
22 immagini. Ultimo contatore, 173.156 pagine verificate senza scarti, 4.128
pagine materializzate per il solo hash completo, 0 per gli altri lettori.
Restano 94.087 blocchi di upload ordinari. Mappa e limiti in `GS_OFF.md` §13.

### 7.24 Continuazioni EE, verifica e costo

[F] `PS2X_EE_CONTINUATIONS=1` da solo, prove in `work/codex/g2`.
Il primo giro di `port_check` con `effB` dà **IDENTICO** per gli undici profili
di esecuzione. Nei dieci che usano l'EE, 1.027.490 passaggi al dispatcher,
0 eccezioni. Il profilo `replay` riproduce una traccia GS senza EE.

- `longEE`, CPU contro CPU, LOGIC con `PS2X_IOP_FRAME_CLOCK=1` e
  `PES6_REPLAY_SKIP=1` come `wa_ref`. A vb62000, **IDENTICO** su 1.239
  hash completi e 35 scene. 568.659 passaggi, 0 eccezioni. Il pad automatico
  dà START nel visore del replay e negli intervalli.
- `save0/1`, due schede private vuote e `mc_save.txt` senza salto automatico
  dell'introduzione. A vb2600, 51 hash e 15 scene **IDENTICO**, uguali i tre
  file creati, incluse le opzioni da 1.191.936 byte. `savereload0/1` legge
  tutti i 1.191.936 byte al riavvio e coincide su 35 hash e 15 scene a vb1800.
  Con la selezione PAL automatica, lo stesso script controlla solo la presenza
  delle schede.
- `viewer0/1`, stesso pad CPU e clock di `longEE`, senza salto del replay,
  fino a vb23250. **IDENTICO** per tutti i 464 hash, le 26 scene e i 72
  cambi della parola a `0xCBBDE0`. L'ultimo ingresso nel visore (4,12,2)
  è a vb21951 e lo stato rimane tale fino alla fine della prova. 259.909
  passaggi con le continuazioni attive e 0 eccezioni.

[F] `PS2X_BENCH`, ordine 0, 1, 1, 0, 0, 1. Mediane di tre run per modalità.
Istruzioni e cicli del thread di gioco per vblank. Ogni gruppo di sei dà gli
stessi hash finali EE, SPR e IOP. Eccezioni contate dall'avvio.

| Prova | Eccezioni 0 → 1 | Milioni di istruzioni | Milioni di cicli | Secondi |
|---|---:|---:|---:|---:|
| GPU ×2, vb4400–5100 | 101.789 → 0 | 83,954 → 78,061 (−7,02%) | 25,563 → 28,958 | 11,5 → 12,3 |
| LOGIC, vb6500–20000 | 233.921 → 0 | 38,289 → 31,856 (−16,80%) | 8,850 → 7,410 (−16,27%) | 37,0 → 29,3 |

[F] Istruzioni dell'intero processo −6,28% e −16,66%. Tempi con GPU
10,9–12,7 e 9,0–15,4 s, LOGIC 32,5–41,5 e 29,0–31,5 s.
[I] Con carico concorrente variabile, il guadagno in tempo è visibile nella
sola prova di logica. Restano da esercitare le invocazioni multiple e i siti
non riconosciuti, per i quali rimane il percorso a eccezioni.

**Proposta [I]**. Attivare `PS2X_EE_CONTINUATIONS` per default conservando
la possibilità di spegnerlo e i percorsi a eccezioni per i casi non coperti.
I controlli finali coincidono (§7.27), le istruzioni diminuiscono in entrambi
i carichi e la prova LOGIC richiede meno cicli. Il default resta invariato.

### 7.25 Worker audio e telecronaca

[F] `PES6_AUDIO_WORKER=1` col provider AOT rigenerato sposta in C++ le fasi
degli upload e le conferme, la ricerca e sostituzione delle voci, il ciclo
delle tracce KDT1 e la selezione degli eventi. **IDENTICO** in 1.532 casi
sintetici e nelle quattro prove di §14 di `IOP_AUDIO.md` a parità di moduli
e CRI, compresi registri SPU2, posizione delle scritture, clip, PCM e hash.
Nella prova standard, 50 invii, 41 completamenti, 44 assegnazioni di voci e
975 eventi sul nuovo percorso. In 84.976 intervalli brevi riprende il codice
AOT. Restano necessari AUDIO.IRX, import, helper delle note e kernel IOP.

[F] Isolamento dei tempi in `IOP_AUDIO.md` §14.3. Con moduli minimi, ritardare
di un vblank il solo stato di fine lettura numero 265 (indici da zero) ripristina
tutte le 1.294 variazioni osservate del generatore casuale e le richieste 32
e 41. **DIVERSO** dalla richiesta 59. Prova inversa con CRI emulato e moduli
completi, ritardando di un vblank le sole letture 174 e 180 della scena 5.
Si riproducono esattamente i 59 eventi del CRI nativo, inclusa la scelta
8392 a vb4824. [I] La tempistica basta a spiegare le due divergenze. Le prove
dipendono da tempi registrati e restano fuori dal runtime. Nessun cambio
di default per CRI, moduli o worker.

[F] `PES6_IOP_MODULES=min+usb` conserva USBD, USBKEYBD e le RPC della
tastiera. Evita altri 11 moduli. A vb4180 lo stream 3 usa lo slot disco
prima di 4/35, che termina a vb4182. Togliendo solo la coppia USB l'ordine
si inverte e 4/35 termina a vb4181. In entrambi i casi 276 letture verificate
byte per byte senza errori. Con `min+usb` e CRI emulato, **IDENTICO**
per le 77 clip a tolleranza zero e le 26 scene del controllo. **DIVERSO**
per stato e campioni. A parità di `min+usb` anche stato, SPU2 e file audio
sono identici fra i due worker. Con CRI nativo resta la differenza all'evento
41. Dettagli in `IOP_AUDIO.md` §14.4.

### 7.26 Scadenze IOP e CD, vblank dal Mac

[F] `PS2X_GUEST_DEADLINES=1` esegue un istante guest per gruppo di eventi.
Il thread inattivo sceglie la prossima scadenza fra timer ed eventi per ciclo
EE, attende il tempo reale solo ai bordi del vblank e disattiva il recupero
di `PS2X_REALTIME`. Gli sforamenti delle interruzioni IOP vengono sottratti
agli intervalli successivi. La copia dei dati CD è ancora immediata. Il segnale
di fine lettura e il polling seguono i 128 cicli IOP del callback esistente,
1.024 cicli EE. È un modello del runtime, senza simulazione meccanica del disco.
Gli RPC sincroni conservano il proprio budget. `PS2X_IOP_FRAME_CLOCK` resta
una prova separata.

[F] `g2/cd.cpp` verifica il polling EE a 1.023 e 1.024 cicli, attesa bloccante,
annullamento e seek IOP senza callback. Nella prima versione l'IOP inattivo
raggiungeva il ciclo 128 ma rendeva visibile il segnale solo al turno seguente.
Ora il segnale è assente a 127 e presente a 128 e 129, anche ripartendo
dallo stato salvato. Con l'opzione spenta è subito presente.

[F] `deadlinec` e `deadlined` a vb5400, deterministiche senza pacing, con
audio, continuazioni EE e scadenze guest. **IDENTICO** fra loro su tutti i
107 hash, 26 scene, 65 eventi clip, registri e tempi delle scritture, WAV e
flusso CRI. Al contatore di vb5000, 388 letture CD EE e 412 poll occupati,
0 attese bloccanti, 0 salti legati al Mac. Nessun callback CD IOP osservato
in partita. Rispetto ad `aud0`, **DIVERSO** già a vb150, 100 hash su 107,
clip diverse dall'evento 32 e stesse scene. Nessun cambio dei riferimenti.

[F] `PS2X_MAC_VBLANK=1` richiede le scadenze guest, con pacing attivo e
determinismo spento. Controlla l'orologio monotono ogni 1.024 checkpoint.
Quando è scaduto un bordo del vblank, può avanzare fino alla prima scadenza,
compresi i timer e il completamento CD EE. Recupero limitato per default a
100 ms di ritardo oltre il periodo. `g2/mac`, prova headless con
`match_cross_long`, `PES6_REWRITE=all`, continuazioni EE, moduli standard,
`PS2X_REALTIME=0 PES6_LOAD_TURBO=0`. Scena 8 a vb8664, vb10200 in 205 s.
Mediana 50,0 vb/s in 40 finestre da 5 s, intervallo 45,9–50,2. A vb10000,
641 richieste CD, 665 poll occupati e 13.923 tentativi di recupero. 125.827
passaggi EE, 0 eccezioni. Ultima misura a 180,7 s, audio 100%, 0 underrun,
0 frame persi, altoparlanti spenti. [I] La prova verifica il ritmo della
partita. I salti dipendono dal tempo dell'host e non garantiscono hash
ripetibili. Le due opzioni restano spente.

### 7.27 Verifica finale del secondo giro

[F] `work/harness-build/bGuest` e `bReplay`, esiti in `work/codex/g2/off.log` e
`on.log`. Stessa procedura isolata di §7.22, controlli originali. **IDENTICO**
con i nuovi interruttori spenti e di nuovo con la sola opzione
`PS2X_EE_CONTINUATIONS=1` per `base user wide hud menus menushd native replay
audio noraster gsoff`. Confronto byte per byte fra `offB2` e `onB2` superato
per tutti i file controllati, inclusi 489 hash del replay GS. Con le
continuazioni attive, 9 × 102.589 più 104.189 passaggi del profilo audio,
1.027.490 in tutto, 0 eccezioni.

[F] Dopo l'aggiunta di `min+usb` al selettore dei moduli, ultimo controllo
con `bFinal` e opzioni spente (`off3.log`). **IDENTICO** per tutti gli 11
profili, inclusi i file confrontati direttamente con `onB2` e `offB2`.

[F] Controllo `patch` separato per evitare il checkout. `patchsanity.py`
ricostruisce 111 file da `e5636981`, 107 nella patch locale e 7 in quella
audio, con sovrapposizioni. **IDENTICO** anche il file della patch locale
rigenerato, 1.733.133 byte. `env_switches.py --check` 465/465.
Nessuna modifica ai riferimenti, ai default o all'app.

### 7.28 Materiali, profondità e VRAM (15/12, terzo giro)

[F] `work/codex/g3`, `cpu_vs_cpu` a vb23250 con Metal ×2. Il controllo
fissa `PES6_OT_STRICT_DEPTH=1 PES6_WIDE_CULL_RESUME=1 PS2X_VU1_THREAD=0`.
Rispetto a `g2/camera0` con VU1 su un thread separato, 339 PNG, 26 scene e
464 hash EE, SPR e IOP identici. Dodici hash `more` diversi da vb2300.

[F] `PES6_NATIVE_DRAW=exact` legge il materiale dal modello e conserva le
scritture nel buffer circolare EE, in SPR e nei registri, i ritorni e i
punti di sospensione. Restano gli aggiornamenti LRU e le code speciali e DMA.
Con `PES6_TEX_PAGES=check` e `all`, `exactcheck` ed `exactall` coincidono
con `control` su tutti i 464 hash completi, 26 scene e 339 PNG byte per byte.
4.642.838 parti, 0 scarti, 421 riprese, 0 sospese a fine prova. Con
`textures` le differenze nei pacchetti di §7.23 restano reali.

[F] Nella versione integrata `fullall` anche `PS2X_VIF1_DIRECT=1` e
`PS2X_GS_HI_LAZY=sync` sono attivi. Ancora **IDENTICO** sui tre confronti
e su tutte le righe raster, pagine omesse e target. A 1.380.000 blocchi,
0 upload ordinari. Con la lettura diretta delle palette, 37.152 pagine
copiate in VRAM per CLUT contro 1.390.531 prima (−97,33%). Restano 35.480
pagine per la lettura di stato e 48.797 inizializzazioni di pagine parziali.
Almeno 10,9 milioni di pacchetti PATH2 usati senza la copia nell'arbitro
GIF. La copia DMA del worker rimane. Confrontando copia e vista sincrona
nel replay ×2, 489/489 coppie di hash identiche. Entrambe le prove coincidono
solo in 2/489 casi con la registrazione incorporata. Vedi GS_OFF §14.

[F] Isolando la profondità, `oldDepth` contro `control` (VU1 sincrona,
stesse riprese del culling), cambiano 4.426 pixel RGB su 78/339 immagini,
massimo 26 livelli. Cambiano solo 262 hash `more` da vb10150. **IDENTICO**
su EE, SPR, IOP e scene. La coppia storica di §7.23 usava anche impostazioni
diverse per le continuazioni. Con profondità già corretta su entrambi i lati,
`g2/camera0` contro `cameratextures` cambia 339 hash EE e SPR da vb6300,
329 IOP da vb6350 e 343 `more` da vb2300. [I] Gli scarti del buffer circolare
sono dovuti al pacchetto compatto. La correzione della profondità da sola
non riproduce questi scarti.

### 7.29 Telecronaca e servizio AUDIO.IRX

[F] Con moduli standard, `PES6_AUDIO_CRI=native PES6_AUDIO_CRI_SYNC=guest`
mantiene il mixer 3:0, restituisce lo spazio della musica allo scambio
successivo e limita la risposta di completamento ADXF in base ai vblank
guest. La folla usa il credito corrente. In `g3/guest` contro `g3/orig`,
276/276 completamenti identici per vblank, stato, quantità e FNV. La prima
richiesta parte a vb125 invece di 126. Entrambe terminano a vb128. 11.130
settori verificati, 0 errori. La folla prende il turno disco a vb4180,
4/35 termina a vb4182. Coincidono 1.294 variazioni osservate di `376A98`,
26 scene e **77/77 eventi senza tolleranza**, inclusi 10970 a vb4911 e
7223 a vb5071. Anche senza sonde, tutti i tempi coincidono nel log clip.

[F] Rispetto al CRI emulato, **DIVERSO** su 107/107 hash completi, 10/477
record RPC, tempi e registri SPU2, WAV e flusso CRI. La seconda esecuzione
nativa `unprobed` riproduce esattamente hash, registri e audio di `guest`.
[I] La stima del primo turno e la fase dello scambio della musica sono
empiriche. La prova copre il pad breve con il servizio ADXF originale e
l'orologio storico. Dettagli e limiti in IOP_AUDIO §15.

[F] `PES6_AUDIO_WORKER=service` con il provider rigenerato include transazioni
delle banche, allocazione, selezione del core e della voce per ENVX, tick a
budget ridotto, programma, note e rilascio KDT1. 3.772 verifiche differenziali
e 30.176 prove a budget variabile, nessun errore. Con RPC nativo, tutte e sei
le coppie di IOP_AUDIO §15.1.1 sono **IDENTICHE** al proprio provider di
controllo per stato, scene, RPC, FIFO, SPU2, eventi e file audio. Nel caso
standard 603.325 letture ENVX e 975 eventi KDT1. Da 84.976 a 1.471 riprese
brevi AOT. Con `min+usb` resta anche un RPC delegato. Restano necessari
il modulo, gli import e LIBSD.

### 7.30 Integrazione e proposte del terzo giro

[F] Con `PES6_REWRITE=all` e `PES6_WIDE_CULL_RESUME=1` il wrapper del
giro 2 richiamava il prologo riscritto di 142B80 anche dalle due riprese.
Il gioco restava ai loghi, 154.553.200 chiamate entro vb10400. Ora
`pes6_camera.cpp` conserva la funzione originale di ciascun ritorno
e distingue le riprese di 12A110 dal suo ingresso. In `g3/longCtl` e
`longOn`, stesso eseguibile b3resume, tutte le riscritture attive su entrambi
i lati e VU1 sincrona, **IDENTICO** fino a vb23250 su 464 hash completi,
26 scene, 339 PNG e tutti i rapporti di rasterizzazione, culling, target,
pagine omesse e riscritture. Coincidono anche con il controllo corretto
di §7.28 per stato, scene e PNG. 4.642.838 parti completate, nessuno
scarto e nessun materiale pendente. Durate 853 e 838 s con carico variabile.

[F] In tempo reale con VU1 su thread separato, continuazioni EE,
`PES6_REWRITE=all`, tutti i percorsi grafici in prova e servizio audio,
`fieldGuest` e `fieldService` hanno giocato rispettivamente 1.657 e 2.270
tick effettivi. 180 s al 100%, 0 underrun e 0 frame audio persi in entrambe.
Pad `full_match_entrance`, turbo spento e ingresso saltato. Le due prove
con il turbo e `match_cross_long` non erano arrivate al calcio d'inizio
a vb12200. Con il CRI nativo, una delle 542.330 parti costruite era ancora
in corso all'uscita a vb9000. Con il CRI emulato, completate 832.708 su
832.708. Picchi della presentazione 113,2 e 129,0 ms sotto carico.
La modalità diagnostica `PS2X_HEADLESS_PRESENT=join` ordina l'uscita
prima dei distruttori, 10/10 uscite regolari dopo un arresto anomalo
con la vecchia modalità. Vedi GS_OFF §14.5 e IOP_AUDIO §15.3.

[F] `g3/postOff.log` e `postOn.log` con `b3resume` e `b3Replay`.
La copia isolata di `port_check` usa i riferimenti esistenti, con controllo
di spazio, app e timeout. **IDENTICO** per base, user, wide, hud, menus,
menushd, native, replay, audio, noraster e gsoff sia a opzioni spente sia
con `PES6_NATIVE_DRAW=exact PES6_TEX_PAGES=all PS2X_VIF1_DIRECT=1
PS2X_GS_HI_LAZY=sync`. Profondità e culling storici, continuazioni spente,
CRI e provider storici nelle due serie. I profili che forzano le texture
native a zero non esercitano la cache delle pagine. In gsoff, 310.302
parti e 0 upload ordinari.

[F] Con VU1 su thread separato, `threaded` e `threadCtl` differiscono
solo in 9 hash `more`. Fra i due controlli `threadCtl` e `g2/camera0`
ne cambiano 13. **DIVERSO** senza attesa. La nuova diagnostica
`PS2X_STATE_HASH_SYNC=1` aspetta i lavori VIF1 già inviati prima di
leggere lo stato. Nessuna esclusione. In `snapCtl` e `snapOn` 133 e 174
campioni trovano VIF1 occupata. **IDENTICO** fra loro e rispetto alla VU1
sincrona su 464 hash completi, 26 scene e 339 PNG. Coincide con
`g2/camera0` anche il file di visibilità del gol, 390 fotogrammi,
11.140 chiamate e 129.354 parti. Vedi GS_OFF §14.6.

[F] Dopo l'aggiunta della diagnostica, `b3snapshot`, `snapshotOff.log` e
`snapshotOn.log`. Di nuovo **IDENTICO** per tutti gli 11 profili in entrambe
le serie. La seconda ripete `postOn` con `PS2X_STATE_HASH_SYNC=1`.
In user 15 campioni con VIF1 occupata, 102/102 hash identici. Verifica
patch separata per rispettare il vincolo Git, `patchlast.log` **IDENTICO**
su 111 file e 1.743.852 byte rigenerati, catalogo 467/467.

[I] Proposte al coordinatore. Nessun default cambiato.

| Opzione | Proposta | Prova o limite |
|---|---|---|
| `PS2X_EE_CONTINUATIONS=1` | Confermare la candidatura del giro 2 | §7.24, istruzioni host −7,02% GPU e −16,80% LOGIC. Nessuna nuova misura di costo |
| `PES6_NATIVE_DRAW=exact` e `PES6_TEX_PAGES=all` | Candidati per la configurazione GPU verificata | Coppie lunghe, 3.066.457 verifiche di pagina, nessuno scarto. Resta il traffico VIF dei pacchetti originali |
| `PES6_OT_STRICT_DEPTH=1` e `PES6_WIDE_CULL_RESUME=1` | Decisione visiva separata | Il controllo cambia. La profondità da sola cambia 78 immagini. La ripresa del culling corregge la visibilità e ora convive con le riscritture |
| `PS2X_VIF1_DIRECT=1` e `PS2X_GS_HI_LAZY=sync` | Candidati per equivalenza, misurare il costo prima della promozione | Prove integrate e replay ×2 a coppie. Restano copie e picchi della presentazione |
| `PES6_AUDIO_WORKER=service` | Solo con provider rigenerato e ricaduta AOT | Sei coppie identiche. 1.471 riprese brevi nel controllo standard e un RPC delegato con min+usb |
| CRI nativo con `PES6_AUDIO_CRI_SYNC=guest` | Tenere sperimentale | 77/77 eventi, ma stato, RPC e PCM diversi dal CRI emulato |
| `PES6_NATIVE_DRAW=textures` | Lasciare spento | Scarti EE e SPR da vb6300 |
| `PS2X_STATE_HASH_SYNC=1` e `PS2X_HEADLESS_PRESENT=join` | Solo per le prove pertinenti | Lettura dello stato a worker fermo e uscita ordinata del presentatore |

### 7.31 EE continuations by default and headless shutdown (15/12, round 4)

[F] The app and the headless harness share `EeScheduler::run`. With
`PS2X_EE_CONTINUATIONS` unset, both now use the continuations described
in §7.20. Set `PS2X_EE_CONTINUATIONS=0` to restore the previous dispatcher
and SDK stubs. Unrecognized transfers still have the exception fallback.
No other switch default changed.

[F] The installed binary from §7.18, copied to `work/codex/g4b/old`,
reproduced the profiling crash with rewrites off. In `oldGame`, scene 8
started at vb9282. The game reached vb14000 with 2,328 ticks in play,
then aborted during exit. The log reports `mutex lock failed: Invalid
argument`. Both this crash and the track A `f14` report show the main
thread in `encodePresentHi +160` at `mutex::lock` while the EE thread
is running static destructors via `EeScheduler::processEvent → exit`.

[I] The last presentation can outlive the function-local `planMutex`.
[F] With headless presentation enabled and `PS2X_EXIT_AT_VB` reached,
the EE now requests a stop. The main thread finishes its latch, joins
the EE and waits for pending VIF1 work before running exit handlers.
This covers both `PS2X_HEADLESS_PRESENT=1` and the earlier `=join` test
mode. Window shutdown and runs without the headless presenter are unchanged.

[F] Private build in `work/codex/g4b`. The game sources and CMake list
match `e11bb6f`, excluding track A work in progress. The runtime includes
the track B patches. Release, FFmpeg and aggressive logs off, main
plus 22 offline overlays. The clean build matched the preliminary link byte for
byte on all 836 objects and both executables. Both passed code signature
verification. The 17 compiler warnings came from unchanged code. The local
patch regenerated identically (1,743,924 bytes), both patches reproduced
111 files at zero fuzz, and the switch catalogue passed 467/467.

[F] `port_check` with isolated output as in §7.27 and explicit process
exit status checks. **11/11 IDENTICO** with the variable unset and
**11/11 IDENTICO** with `=0`. Profiles were base, user, wide, hud, menus,
menushd, native, replay, audio, noraster and gsoff. All 22 processes exited
0. All 30 compared files per series matched both the existing references
and each other by `cmp`, including 412 state hashes, 260 scene records,
64 image checksums and 489 GS replay hashes. With the new default, the
ten EE profiles recorded 1,027,490 transfers and zero transfer exceptions.
The GS replay does not run the EE. See `default.log`, `legacy.log` and
`compared.txt` in the build directory's parent.

#### Real-time controls

[F] Byte-identical copy of the installed game and the new build, one
process at a time. Both used the installed disc and AOT libraries, the
user's read-only settings including fast loading, a fresh copy of the
card and the saved camera choice. Headless Metal presentation at ×2,
50 Hz, no speakers. `toward_goal_usercard` played through vb14000.
The menu pad alternated up and down every 500 vblanks until vb19000.
The first menu probe lasted only 102 s in scene 4 and was extended.

[F] Whole-process counters from `perf_procstat`, sampled about twice
per second and matched to logged pad events. Mc/img means millions of
CPU cycles per game vblank. Cores are CPU seconds divided by wall time.
The menu samples span vb8000–17500 and the match samples vb11068–13950.

| Run | Scene | Time in scene (s) | Mc/img | Cores | Ticks in play | Exit |
|---|---|---:|---:|---:|---:|---|
| oldMenuLong | 4 | 319.5 | 18.63 | 0.502 | — | 0 |
| newMenu | 4 | 327.6 | 19.05 | 0.486 | — | 0 |
| oldGame | 8 | 94.6 | 33.44 | 0.858 | 2,328 | SIGABRT after vb14000 |
| oldGameRepeat | 8 | 92.9 | 27.61 | 0.722 | 2,320 | 0 |
| newGame | 8 | 97.4 | 29.66 | 0.754 | 2,473 | 0 |

[F] All five runs reported 100% audio, zero underruns and zero dropped
audio frames. The candidate joined the EE before final reports in both
controls, with 177,572 menu and 102,843 match transfers, zero throws.
No stall observed. Complete 5 s windows in the new menu and match had
median 50.0 vb/s, ranges 49.3–50.6 and 49.7–50.3. Peak presentation
latches were 89.9 and 60.7 ms. The candidate built 1,110,804 player
parts versus 787,864 in oldGameRepeat. At the hard stop 11 built player
parts had no draw recorded, with zero material or build failures.
[I] The cutoff can interrupt a frame as in GS_OFF §14.5. The matches and
concurrent host loads differed. These values do not isolate the cost of
EE continuations.

#### Shutdown stress and repeatability

[F] With `PES6_REWRITE=all`, the main thread reported the join before
all 622 final counters in **16/16** runs (14 with `=1`, two with `=join`,
split evenly between the EE modes). The exit callback wrote 32 MiB to
a pipe with a 250 ms delay on the reader. Each run finished the write
and exited 0. Four controls without presentation also exited 0.

[F] The extra unpaced tests use a wall-clock presentation loop during
state sampling, unlike `port_check`. With presentation off, the pairs
at vb1450 and vb5200 were **IDENTICO** on 28 and 103 complete hashes,
15 and 26 scene entries, and the final RAM. With presentation on, both
vb5200 pairs were **DIVERSO** on `more`. One legacy run also differed
on 22 EE samples from vb4100 and on the final RAM. The same 22 changes
appeared between two runs **both with `=0`**. Both default runs and the
other legacy run matched the RAM from the controls. At fixed EE mode
the repetitions differed on 38 and 37 `more` samples respectively.
No SPR, IOP or scene differences. See `variance5200.txt`.

[I] Waiting for VIF1 before the hash does not synchronize the separate
host presentation loop. The origin of the differing RAM bytes in the
one legacy run remains open. These stress runs verify shutdown ordering.
The deterministic comparisons above use the original reference profiles.

[F] `profileEnd` exercised the reported vb13500 cutoff in real time with
`PES6_REWRITE=all` and ordinary headless presentation. The clean build
has 622 registered rewrites, so the count differs from track A's later
snapshot. The join preceded all 622 final counters. Exit 0 after 223.8 s,
2,954 ticks in play, 123,219 EE transfers, zero throws. All seven audio
reports showed 100%, zero underruns and zero drops. Peak latch 171 ms.

#### Release decision

**Installation withheld.** The first old-binary match failed the requested
crash-free control at shutdown. The repeat and the candidate both passed,
but the initial SIGABRT remains a failed control. The separate asynchronous
test also has the unresolved variance described above. No backup rotation
or installation was performed. The installed game still matches §7.18,
and the settings, original card and AOT libraries passed their initial
checksum checks. The verified candidate is `work/codex/g4b/build/pes6_headless`,
SHA-256 `1a7d69b9f7d7d170046106613fb857358e20f3350e6fdb16188d198254285716`.

### 7.32 Native materials and texture pages by default (15/12, round 5)

[F] The app and headless build share the GPU configuration tested in
§§7.28–30. The fast renderer must be selected, with `PES6_NATIVE=all`,
`PES6_NATIVE_SKIN=all`, `PES6_NATIVE_GPU=all`, `PES6_OWN_TARGET=1`,
`PES6_WIDE=1` and `PS2X_GS_SCALE=2`. Outside that combination the two
switches still require explicit opt-in. The launcher expands the user's
own renderer setting to both GPU switches.

| Unset on this configuration | Additional conditions | Restore the previous path |
|---|---|---|
| `PES6_NATIVE_DRAW=exact` | Native objects, GPU transform, NOPACKET, no native verification | `PES6_NATIVE_DRAW=0` |
| `PES6_TEX_PAGES=all` | Native textures, deduplication off, uploads enabled, GPU plane mirroring at ×2 | `PES6_TEX_PAGES=0` |

The overrides are independent. Exact mode preserves EE packet writes
and resumptions. Unsupported transfers retain the ordinary uploader.
EE continuations stay at the §7.31 default. Strict depth and the culling
resume fix remain opt-in.

[F] Local review in `work/codex/depth_review/`. The 12 before/after
pairs are byte copies of the §7.28 depth-only comparison. Verified all
678 source checksums and compared the 24 selected PNGs with `cmp`.
The 12 pairs contain 523 changed pixels. The largest change is 26/255
at vb11900 where the net crosses the bar. The README lists coordinates
and the offline viewer shows both 17×17 details with their RGB values.

#### Pilot and headless shutdown

[F] All 36 configuration cases in `work/codex/g5b/guards.py` selected
the expected paths. The first pilot passed 11/11 profiles with the new
defaults. Two rollback series each had one failure. First, the timeout
stopped `wide` at vb4268 after a one-hour gap also seen in an independent
build. Then `wide` passed, but `gsoff` reached vb5200 and died with
SIGSEGV. Its pictures, counters and scenes matched. One extra `more`
sample at vb2350 differed between the two runs with both options at 0.
This field is outside the `gsoff` reference set, see §7.30.

[F] On that crash, VIF1 was in `dispatchTag` while the EE ran static
destructors via `exit`. The final counters showed 54 built parts still
undrawn. [I] Native records could be destroyed while VIF1 consumed them.
The §7.31 shutdown sequence now covers headless vblank limits even
without a presenter. The main thread joins the EE and drains VIF1 before
exit. This leaves windowed play and in-game scheduling unchanged.

#### Deterministic checks after the fix (16/12)

[F] Repeated both complete series using isolated `port_check` output
and the original profiles, locks and references. All processes exited 0.
The join preceded the exit reports in all 20 EE runs. In `wide` and
`menushd` with both switches at 0, VIF1 still had work at the drain.

| Graphics options | Profiles | EE transfers | Exceptions |
|---|---:|---:|---:|
| Both unset | 11/11 IDENTICO | 1,027,490 | 0 |
| Both explicitly 0 | 11/11 IDENTICO | 1,027,490 | 0 |

[F] All 30 reference files also matched between the two runs of each
profile. This covers 412 state hashes, 260 scene rows, 64 PNG hashes,
489 GS replay entries, counters and the native output hash. See
`work/codex/g5b/{doneOn.log,doneOff.log,compared.txt}`.

[F] Exact mode ran in `user`, `wide`, `hud`, `menus`, `menushd`,
`noraster` and `gsoff`. It handled 2,208,038 parts, 1,847,744 materials
and 758 resumptions with zero rejections or pending parts. Only `gsoff`
also used pages. Its last periodic report counted 155,237 merges,
486,890 palette loads and zero ordinary chunks. Neither path ran with
both switches at 0.

#### App build and controls

[F] Built the game executable using the §7.31 source snapshot and the
round 5 runtime changes. This excludes concurrent rewrite work. All 836
fresh objects matched the pilot. The first link differed in Mach-O
stubs, UUID and signature. Repeating the link from the fresh objects
reproduced both tested binaries byte for byte. Verified their signatures
and used only the matching build for real-time controls. The game is
`work/codex/g5b/build/pes6_headless`, SHA-256
`77c66f97af59d3382ef401694a9c0cdd758a8279856ea579c27d86283c6d1715`.

[F] Compared with a byte copy of §7.18 using the same procedure as
§7.31. Settings read only, load turbo on, fresh card per run, installed
disc and AOT libraries, headless Metal with sound processing and no
speakers. Match pad `toward_goal_usercard` through vb14000. Menu with
alternating up/down through vb19000. Whole-process CPU cycles per game
vblank, matched to the pad log, sampled at about 2 Hz.

[F] On the first attempt the old game stayed in scene 2/3 from vb2580.
It logged the end of logo 0 at vb2613, then no further scene transition.
The host kept presenting at about 300 vb/s under load turbo and reached
vb14000 in 53.12 s, exit 0. No tick in play. This attempt failed the
control and supplies no match timing. [I] Apparent startup stall on the
installed version. The underlying cause is unknown.

[F] Measured in scene 8 at vb11068–13950 (vb11069 start on the aborted
run) and in scene 4 at vb8000–17500. Duration covers the entire scene.

| Run | Scene | Seconds | Mc/img | Cores | Ticks in play | Exit |
|---|---:|---:|---:|---:|---:|---|
| oldGameRepeat | 8 | 109.32 | 38.58 | 0.936 | 2,765 | SIGABRT after vb14000 |
| newGame | 8 | 93.99 | 39.65 | 0.961 | 2,767 | 0 |
| oldGameThird | 8 | 107.38 | 37.90 | 0.911 | 4,409 | 0 |
| newGameRepeat | 8 | 107.55 | 33.63 | 0.804 | 3,059 | 0 |
| oldMenu | 4 | 334.29 | 23.47 | 0.585 | — | 0 |
| newMenu | 4 | 344.53 | 18.50 | 0.410 | — | 0 |

[F] The second attempt on the old binary reached vb14000, then aborted
with `mutex lock failed: Invalid argument`. macOS report
`old-2026-12-16-015051.ips` shows the main thread in
`PlanPlanesInterleaved` under `encodePresentHi` while the EE was in
`__cxa_finalize_ranges` under `exit`. [I] Same shutdown race as §7.31.

[F] The last match pair and both menu runs passed the complete checks
in `g5b/final_verify.log`, including all 38 audio reports at 100%, zero
underruns and drops. Both candidate matches and its menu exited 0 with
no observed stalls. The median was 50.0 vb/s in each. Complete 5 s
windows ranged from 49.7 to 50.2 vb/s, peak latch 98.2 ms across these
three runs. All 25 candidate audio reports were at 100% with no loss.
Both matches drew all built parts (1,578,532 and 2,169,250), with no
rejections or pending templates. [I] Different play and concurrent CPU
loads prevent assigning a speedup to the new defaults.

#### Release decision

**Installation withheld.** The crash-free and stall-free condition
applies to the whole comparison, as in §7.31. The old binary failed
twice before the successful pair. The verified build remains available
locally. The installed binary still matches §7.18. Verified settings,
original card, AOT libraries, launcher, configuration panel and plist
against the initial SHA-256 manifest.

### 7.33 Repeated texture uploads on Metal (16/12, round 6)

[F] Rechecked the §7.32 candidate with four fresh private copies of the
user card. Both logos completed each time. Scene 4 started at vb1604,
1747, 1882 and 2203. All four runs joined the EE and exited normally at
vb5200. [I] The old startup stall remains unexplained. These controls
do not establish a fix for it.

`PES6_TEX_MIRROR_REUSE=1` reuses a complete, byte-checked texture when
all destination pages still own their previous high-resolution copies.
`=verify` compares the actual Metal planes at the same queue position.
See GS_OFF §15 for guards, invalidation and the discarded CPU verifier.

[F] Isolated §7.32 sources with the new runtime. A second build matched
all 836 objects and both signed executables byte for byte. Test outputs
under `work/codex/g6b`. Installed app and settings unchanged.

| Mirror reuse | port_check | EE transfers | Exceptions |
|---|---:|---:|---:|
| Unset | 11/11 IDENTICO | 1,027,490 | 0 |
| 1 | 11/11 IDENTICO | 1,027,490 | 0 |

[F] Each series matched all 30 files in both the official references
and `g5b/doneOn`. All 20 EE runs joined with VIF1 drained. Only `gsoff`
used the page cache. At its last report `=1` avoided 23,041 of 119,999
copies (19.2%) and 1,294,606,336 bytes of staging. Both modes reported
155,237 merges, 486,890 palette loads and zero ordinary upload chunks.

[F] Three threaded runs to vb23250 with `PES6_REWRITE=all` and
`PS2X_STATE_HASH_SYNC=1`. Strict depth and resumed culling held at 1 for
this comparison only, as in GS_OFF §14.6. `long0`, `long1` and
`longVerify` matched on 464 full hashes, 26 scene entries, 339 PNGs
compared byte for byte, 328 renderer reports, 11,475 rewrite messages and
34 culling messages. Each completed 4,642,838 parts with zero rejections
and zero outstanding templates. No GS picture fallbacks through frame
22,500. The same stale-page diagnostics counted 5 texture reads from
omitted raster pages and 480 from omitted scene copies in all three runs.

[F] The last report counted 227,991 of 1,379,999 copies avoided (16.52%),
saving 7,450,378,240 bytes of cumulative staging. The verifier checked
2,728,365 plane pages with zero differing words. At that sample 45 more
page comparisons were queued. These are periodic counts, excluding work
after the last report. See `long.log` and `long.cmp`.

[F] Eight runs over vb4400–6100 in order 01/10/10/01 with the same
final EE, SPR and IOP hashes. Median process Mcycles per vblank were
32.95 disabled and 33.13 enabled. Median process Minstr per vblank were
113.595 and 113.005. Wall time ranged from 16.5 to 29.4 s disabled
and 20.4 to 30.3 s enabled. Each mode won two pairs. [I] Concurrent
load makes the speed effect inconclusive.

[F] Three real-time headless matches with private copies of the user
card reached vb14000, stopped presentation and joined the EE. All 24
audio reports showed 100%, speakers off, zero underruns and zero drops.
No rejected or pending parts. Median vblank rate during play was 50.0/s.

| Run | Reuse | Ticks in play | Peak in-game latch |
|---|---:|---:|---:|
| live1 | 1 | 3,284 | 750.4 ms |
| repeat0 | 0 | 3,973 | 134.4 ms |
| repeat1 | 1 | 2,729 | 50.8 ms |

[I] The first long latch did not recur. Play differed across these runs
and its cause remains open. **Keep reuse off by default.** The measured
benefit is less staging and fewer GPU dispatches. Keep the §7.32 defaults
and the existing depth and culling settings. Candidate in
`work/codex/g6b/build/pes6_headless`. No installation.

### 7.34 Native texture lookup and binding (16/12, round 7)

`PES6_TEX_LRU=1` moves eight functions to C++ in exact draw mode.
The new code searches both pools, promotes images and palettes, reads
mipmap and TEX0 fields, binds textures and builds transfer headers.
It preserves guest-visible writes, split transfers, scheduler costs and
the original allocators. See GS_OFF §16 for guards and differential tests.

[F] Isolated §7.32 game sources, 622 rewrites. The pilot and clean build
matched on 836 objects and both signed executables. Logs under
`work/codex/g7b`. Both series matched all 30 files against the reference
and `g5b/doneOn`. Each includes 412 state hashes, 260 scene entries,
64 picture hashes, 396 counters, the native part digest and 489 replay
frames. All 20 EE runs joined with VIF1 drained.

| LRU | port_check | EE transfers | Exceptions |
|---|---:|---:|---:|
| Unset | 11/11 IDENTICO | 1,027,490 | 0 |
| 1 | 11/11 IDENTICO | 1,027,490 | 0 |

[F] Across the seven exact profiles with the switch on, 1,349,289
image hits in 2,912,995 searches, 401,752 palette hits in 1,787,297,
671,534 promotions, 3,380 resumed walks, no guarded handbacks and
358,684 upload headers. No parts rejected or left pending. The first
active series also matched. Its shell wrapper failed after the verdict
when edited during execution. The table uses the clean rerun.

[F] All 1,034 raw EE, SPR and IOP hashes matched. Outside the scored
files the `more` field at vb2350 differed in `noraster` and `gsoff`.
The repeat also differed in `menus` and `menushd`. With
`PS2X_STATE_HASH_SYNC=1` on both sides those four profiles matched
on all 412 full hashes, 104 scenes, 75 counters, 148 renderer reports
and 56 PNG files. [I] Consistent with GS_OFF §14.6. No reference changes.

[F] Four runs to vb23250 with strict depth, resumed culling, threaded
VU1, synchronized hashes and `PES6_REWRITE=all`. `drainLong` adds the
final Metal check to §7.33. `longCtl`, `longLru` and `longBoth` use the
new executable with both trials off, native lookup alone and native
lookup plus mirror verification. Each matched §7.33 on all 464 full
hashes, 26 scenes, 339 PNGs, 328 renderer reports, 11,475 rewrite messages
and 34 culling messages. Each had 259,913 EE transfers, zero throws and
4,642,838 parts with none rejected or pending. No GS picture fallbacks
through frame 22,500. The stale-page counters still show 5 texture
reads from omitted raster pages and 480 from omitted scene copies.

The two enabled runs matched on 9,416,413 searches, 1,287,648 promotions,
921 resumed walks, zero handbacks, 2,312,530 binds and 990,389 uploads.
No transfer split occurred in the match. Both Metal checks compared
all 2,733,615 expected plane pages with zero word differences, including
the outstanding work from §7.33. See GS_OFF §16.1.

#### Active CPU samples [F]

Two 60 s samples at 1 ms, starting 20 s into scene 8. Same binary, user settings,
`match_cross_long.txt` and `PES6_REWRITE=all`. Raw samples, options, logs
and tables under `work/codex/prof/b70` and `b71`. The catalog in each
directory is the registration list for this build. Two registrations
share game address `0x9E1C90`. Tail calls still hide some wrapper PCs.

| LRU | Active samples | Native | Recompiled | Emulated | Common |
|---|---:|---:|---:|---:|---:|
| 0 | 33,315 | 26.09% | 33.59% | 24.69% | 15.64% |
| 1 | 33,784 | 28.73% | 31.56% | 24.62% | 15.09% |

On the game thread, the eight generated functions had 771 self samples
off and four on. The four were in the binder and two mipmap getters.
Their native implementations had 399 self samples on. The generated
search alone went from 617 to zero, with 326 in the native search.
[I] This measures coverage. The real-time matches differed in play.

#### Deterministic timing [F]

Eight `PS2X_BENCH=4400:6100` runs in order 01/10/10/01. All 26
scene entries, scheduler totals and final EE, SPR and IOP hashes matched.

| Median per vblank | 0 | 1 |
|---|---:|---:|
| Game thread, million instructions | 76.7310 | 75.8315 |
| Game thread, million cycles | 27.2570 | 27.2485 |
| Process, million instructions | 112.845 | 110.465 |
| Process, million cycles | 43.945 | 42.940 |

The game thread retired fewer instructions in all four pairs, a 1.17%
reduction between medians. Wall time ranged from 14.5 to 30.8 seconds
off and 24.6 to 46.7 seconds on. Medians were 28.75 and 28.35 seconds.
Each mode was faster twice. [I] No reliable elapsed-time gain.

#### Real-time checks [F]

Six headless runs with fresh private copies of the user card, presentation
and silent SPU2 reached vb14000. All passed both logos, stopped presentation,
joined the EE and exited 0. No rejected or pending parts, delegated cache
requests or EE exceptions. Median 50.0 vb/s in each match. All 48 audio
reports at 100%, zero underruns and drops. The mirror pair used
`toward_goal_usercard.txt` with §7.33 reuse enabled. The other four used
`match_cross_long.txt` and all rewrites. The repeat pair ran without sampling.

| Run | LRU | Menu vb | Match vb | Ticks in play | Peak in-game latch |
|---|---:|---:|---:|---:|---:|
| sample0 | 0 | 1,596 | 8,507 | 3,356 | 31.5 ms |
| sample1 | 1 | 1,592 | 8,726 | 3,303 | 328.6 ms |
| mirror1 | 1 | 1,666 | 8,636 | 3,019 | 77.7 ms |
| mirror0 | 0 | 1,576 | 8,349 | 4,100 | 111.3 ms |
| repeat1 | 1 | 1,646 | 8,631 | 4,337 | 113.8 ms |
| repeat0 | 0 | 1,756 | 8,418 | 4,461 | 81.9 ms |

The 328.6 ms maximum occurred in the last five-second report of
`sample1` after profiling ended. That window had 50.1 vb/s and 46.3
latches/s. [I] No cause established for this peak, the §7.33 peak or
the old startup stall. **Keep both trials off by default.** Next, time
the individual waits inside the presentation latch when a long frame
occurs. Candidate in `work/codex/g7b/build/pes6_headless`. No installation.

### 7.35 Native frame wait and presentation timing (16/12, round 8)

[F] In §7.34 sample b71, the frame packet function and vblank reader
accounted for 2,226 and 717 generated self samples out of 33,784 active
samples (8.71%). This includes the rest of the packet function.
`PES6_FRAME_WAIT=1` replaces repeated polling between scheduler boundaries
with a single cycle and clock update. See SPEED §4.1. GS_OFF §17 describes
the separate `PS2X_PRESENT_STATS=detail` diagnostics.

[F] The ASan and UBSan fixture in `work/codex/g8b` ran the generated
loops, counter reader and inline dispatcher, stopping at the first slow
checkpoint or loop exit. All 300,000 cases matched the full CPU context,
dispatch history, cycles, probe and stop point. 61,985 stopped on a call,
161,073 on a back edge and 76,942 exited. Of 37,427,404 combined trips,
14,723,542 used real-time accounting.
A further 20,000 guarded entries left all state unchanged. These tests
used no asynchronous producer.

[F] Headless `cross1` used the §7.34 game objects, user options, a
private card, `match_cross_long`, all 622 rewrites, LRU on and mirror
reuse off. Both logos ended at vb950 and 952, menu at 1581, scene 8 at
8474. Exit 0 at vb14000 with presenter and EE joined. 3,787 ticks in play,
145,511 EE transfers without throws, 1,982,737 parts with none rejected
or pending. Audio 8/8 at 100% with no speakers, underruns or drops.
The hook charged 49,117,203,680 cycles for 1,227,930,092 trips across
6,150,384 groups. All used real-time accounting.

[F] 60 s CPU sample at 1 ms starting 20 s into scene 8, archived in
`work/codex/prof/b81`. The two generated PCs had 34 and 5 self samples
out of 30,398 active. The native wait had 15. Dispatcher self samples
went from 3,645 in b71 to 999 here. [I] This measures coverage. The
matches and host load differed, so no speedup is inferred.

[F] In 21 full play windows, median 50.0 vb/s and 48.4 latches/s.
The outer latch peak was 37.9 ms. Of 15 in-game traces over the 20 ms
threshold, 10 spent the longest interval entering the GS state lock,
three in Present and two reacquiring the state lock for debug history.
At vb10267 the first lock took 32.960 of 37.481 ms. Before play it took
54.312 of 54.413 ms at vb4188. [I] No recurrence or established cause
for the older 328.6 ms and 750.4 ms peaks or the §7.32 logo stall.

[F] The private harness used the reference comparisons from port_check.
Only the `user` profile ran. With the wait on, IDENTICO, 1,949,398
groups and 636,763,051 trips. With the option unset the first check was
DIVERSO at vb4200 in `more` only. All EE, SPR and IOP hashes, 26 scenes
and eight picture hashes matched. The unchanged retry was IDENTICO.

[F] With `PS2X_STATE_HASH_SYNC=1`, both off and on were IDENTICO to
the reference. The two runs also matched byte for byte on all 102
complete hashes, 26 scenes and eight PNG files. VIF1 was still working
at 17 and 56 snapshots respectively, including vb4200 in both. All five
checks completed 102,589 EE transfers each with zero throws.

[I] The first difference is consistent with the sampling race in
GS_OFF §14.6. The synchronized checks do not replace the ordinary
comparison. Keep the wait off. Repeat the ordinary control and run
the full 11-profile suite in both modes before considering promotion.

### 7.36 Combined builds and app controls (16 Dec, Giro M)

[F] Merged the verified C5 cumulative patch onto A10 and B8 at `908a2bf`.
Regenerated SWITCHES from 472 entries. Clean builds of PS2Recomp, the
runtime, both harnesses, the Swift panels and the VU1 and IOP libraries.
Generated 27 images, compiled the 23 offline images (25,216 functions).
Both apps use the same launcher and AOT providers. The standard app keeps
the existing defaults, including the conditional B5 drawing and texture
paths. Only the second bundle enables the Turbo profile.

**Turbo build.** Pass `--ee-ram-pc-all --ee-gpr-low` to
`recomp/tools/postprocess.py` for `main` and `game` (SPEED §C5).
For `main` also pass the C2 register list
`--ee-reg-cache 1493f0,1435b0,144470,143ea0,149530,145d70,1530d0,142090,1d2f90,144200`.
Leave all other images at stock settings. Give the app a separate
`.turbo` bundle ID. Giro M used these `LSEnvironment` entries for Finder
launches. For current packaging use the profile in §7.39.

```sh
PES6_REWRITE=all
PES6_TEX_MIRROR_REUSE=1
PES6_TEX_LRU=1
PES6_FRAME_WAIT=1
PS2X_DMA_BUFFER=1
PS2X_VIF1_DIRECT=1
PES6_AUDIO_RPC=1
PES6_AUDIO_WORKER=service
```

[F] In 12 audio checks, WAV, CRI, counters, state and scenes matched
byte for byte. With both services, median cycles per run fell from
95.763 to 95.407 billion while instructions rose from 439.780 to
440.200 billion. Across three observations per texture configuration,
median Mcycles/vblank went from 37.20 with both switches off to 37.00
with both on. [I] These small differences under concurrent load are
uncertain. Keep standard CRI and the full IOP module list because
alternatives changed state or PCM (§§7.25, 7.29). Omit `--ee-fpu` due to
instruction cost and `PS2X_GS_HI_LAZY=sync` because both instructions
and cycles rose in the direct VIF1 comparison.

[F] With `PES6_REWRITE=all` and replay skip, both builds matched both LOGIC
references byte for byte. CPU `wz_default3` reached vb62000 (1,239 hashes
and 35 scenes). Human pad `c2_crossref` reached vb32000 (639 and 26).
All four runs recorded 804 final rewrite counters each.

[F] Final `port_check` with rebuilt VU1 and ordinary pacing, IDENTICO
11/11 and 30/30 reference files on each build. Used isolated output
directories and the original comparisons. Three Turbo tests interrupted
by the disk guard (audio, noraster, gsoff) ran again in full, serially.
Both final `user` runs passed on the first attempt without hash sync.
In preliminary stock checks with the previous VU1 library, `user`
intermittently reported DIVERSO in `more` only. All 102 EE, SPR and IOP
hashes, 26 scenes and eight pictures matched. An unchanged retry and a
separate synchronized diagnostic passed. [I] Consistent with §7.35.
The change of library has not been shown to fix this.

[F] Signed both apps ad hoc. Ran their exact executables and bundled
libraries headlessly from the SSD, applying the launch environment and
the existing Metal ×2 settings with private card copies. Both matches
reached vb14000 in scene 8, exited normally and reported 8/8 audio
samples at 100%, zero underruns and zero drops with speakers disabled.
Both menu runs reached vb12000 with 7/7 clean samples each. Installed
the byte-identical bundles beside the repository sources and verified
both signatures with `codesign --verify --deep --strict`. The GUI launch
and audible output were outside the headless test.

### 7.37 Mac widescreen and full screen (16 Dec, Giro W)

[F] The app logs show a 1280×832 main display, a 640×448 window and
`k = 0.8667`. The camera correctly used `(4/3)/(1280/832)`. Neither
`PES6_INTERP` nor `PES6_LOWLAT` was active. Metal rendered the GS frame
and raylib presented it at the launcher's `PS2X_ASPECT_43=1`, including
the anamorphic match. Resizing only changed the size of that 4:3 box.
The Metal display link already fitted a wide target with black bars.
It also needed to recognize a wide GS frame when the target was unavailable.
Material selection, texture pages and the Turbo profile do not select
the presentation rectangle.

[F] The camera, startup window and both presenters now share one cached
aspect. With `PES6_WIDE=1`, the window starts at 960×540 for 16:9 or
831×540 for `auto` on this display. Resizing, moving to another display
and native full screen (⌘F or F11) keep that aspect. The camera signals
when the GS frame needs expansion. Original menus keep their TV aspect.
The Metal layer also preserves the last drawable's aspect during resize.

[F] Both builds passed `port_check base wide` against the original
references. All 412 state records (vb50 through vb5150, including
those printed after other messages on the same line) matched Giro M.
This includes the EE hashes omitted by the wide profile. With `auto`
and both display-link modes off, the previous standard app with
`PES6_NATIVE_DRAW=0 PES6_TEX_PAGES=0` and the new Turbo with `exact`
and `all` matched on 103 states, 26 scenes and 21 camera probe reports.
Standard also passed `user`, `hud`, `menus`, `menushd`, `noraster`
and `gsoff`. All 10 profile runs were IDENTICO (28 reference files,
including hashes of 68 pictures).

[F] Offscreen Metal at 1024×768 with `auto` and 1600×720 with 16:9 gave the
expected black bars in 10/10 interpolated target frames and 10/10
low-latency GS frames respectively. A headless fixture checked 2,970
rectangles and the shortcut dispatch with a mock Cocoa receiver.
Physical keys and the on-screen AppKit transition remain untested.

[F] Rebuilt the runtime and both apps using the two §7.36 sets of
generated objects and AOT libraries. The signed binaries ran headlessly
with the saved Giro M launch environment and private test cards.
Both reached vb14000 in scene 8 (3,922 ticks in play on standard,
4,152 on Turbo). Each reported 8/8 audio samples at 100%, no underruns
or dropped frames, speakers disabled. Both exited with the EE joined.

### 7.38 PAL disc at 60 Hz (16 Dec, Giro H)

[F] The old app forced the scheduler to 50 Hz. The user's 60 Hz log names
`PES6NTSC.PSS` but reports 50 vblanks/s. The PAL control names
`PES6PAL.PSS`. In a manual boot probe, selecting row 2 at `0x8FAA78`
advanced `0x8FA9E8` through 2, 8 and 9. The video flag at `0x529AA8`
changed from 1 to 0. Start committed 60 at `0x591BE4` and `0x591DF0`.
The tick scale at `*0x3E74CC` was 1.0. The game sets it to 60 / Hz
(`0x27CE20`). [I] The user's game had switched to NTSC and was running
at 5/6 speed. Its 18,000 ticks would have taken 360 seconds of play.

[F] **Frequenza del gioco** sets `PES6_HZ`. The standard profile starts
at 50. With 60, scene 1 at boot stage 4 enters bootset step 9 once,
before building the dialog. The game's own code at `0x8F85EC` calls
`0x2DB190` and resets the GS. Start accepts the current choice, including
with intro skip. The dialog still allows both directions. Auto selects
60 at 59–61 Hz and falls back to 50. Leave `PS2X_VBLANK_HZ=auto` for play.
SetGsCrt modes 3 and 2 give 20,000 and 16,667 µs respectively. The
temporary loading rate does not change the selected mode. NTSC caps the
frame interval at one by default. `PES6_FRAME_INTERVAL_MAX=2` restores
console intervals. Camera input and smoothing use the selected frequency.
The HUD already uses the game's ticks per half. Widescreen fitting is
unchanged from §7.37.

[F] The first log's zero interpolation was low latency alone. The newer
PAL log showed 93–97% interpolation with mean alpha 1.00 and the governor
at 1,000/s in steady play. [I] Sampling at the future presentation time
often selected the endpoint. PAL on a 60 Hz display now samples at encode
time. Only the displayed pose changes. The governor still backs off when
game ticks run late. At native 60 on 60, Metal shows completed images
directly even when interpolation is selected. On a repeated image it can
wait for GPU completion within one refresh, reserving 5 ms for the final pass.
The window and its headless equivalent allow 3 ms for a late vblank.

[F] The mixer still runs at 48 kHz. A native CRI stream without SPU2
consumes 800 samples per tick at 60 Hz or 960 at 50. The default speaker
queue targets 180 ms at 60 Hz and 100 ms at 50. Movie lead uses the same
target. Intentional mute during fast loads and movie preparation ends the
previous stream and primes the next. `PES6_AUDIO_NULL=1` runs the real
ring and resampler silently in 10 ms blocks for headless tests.

[F] **Checks.** All 12 isolated `port_check` profiles were IDENTICO
(30/30 reference files and the patch check). Repeated standard user/base
and Turbo base/wide at 50 Hz, 10/10 files identical. The panel and mock
launcher passed 10/10 save, profile and override cases. The signed Turbo
dialog switched 60 → 50 → 60, with SetGsCrt and the Metal presenter following.
All runs used private cards. No physical display or audio device was used.

[F] The final single-emulator runs used the signed binaries at normal
priority, Metal 2×, 2560×1664 offscreen at 60 Hz, wide auto, an own target,
HUD and menus, title skip, replay skip and the same long Cross input.
Rates below are means of complete log windows between the first clock
decrement and zero, including breaks. Different plays produce different
breaks. The 60 Hz test used the direct low-latency path. All 18,000
decrements were single steps. The clock reached zero after 318.67 s
including breaks. The GS averaged 59.97 frames/s, presentation latches
and vblanks both 60.00/s, Metal 59.95 new images/s. The second half
started at vb28128. At vb36900 the EE and offscreen presenter joined
and the process exited normally. Audio was 588.4 s in 588.4 s, zero
underruns and zero dropped samples.

[F] The 50 Hz control with interpolation counted 15,000 single steps.
Both clocks therefore consumed **300 s of active play**. The PAL run
took 350.94 s with breaks to zero, entered period 1 at vb29018 and
exited cleanly at vb29500. GS averaged 49.94 frames/s. Metal averaged
57.77 images/s at alpha 0.48. In windows with the clock running ≥95%
of the time, Metal averaged 58.81 images/s at 50 Hz and 59.99 at 60 Hz.
Mean content age was 35.1 and 28.0 ms respectively. PAL audio was
556.7 s in 556.7 s with one underrun and no dropped samples.
An earlier PAL run hit a destroyed mutex during teardown. Headless
exit now joins the offscreen presenter and drains its Metal queue before
static destruction. Both final runs confirmed the join.

[I] **MacBook Air at 60 Hz.** Prefer native 60 Hz and low latency.
Turbo supplies `PES6_HZ_DEFAULT=60` in the bundle environment. An explicit
`PES6_HZ` in shared settings takes precedence. Use interpolation as an
alternative when keeping PAL. A second emulator or a concurrent build
can stall presentation and exhaust the audio queue. Earlier stress tests
recorded 9 and 3 underruns respectively at 60 Hz.

### 7.39 Launcher presets (16 Dec, Giro P)

The two apps share `presets/<name>.txt` beside `settings.txt`. A selection
replaces all active game options, including keys without a control. Play
stores the selection as a comment in the same write as the edited settings.
Reload reads the saved preset again. Save as preset writes only game options.

Keep the §7.36 build flags and bundle IDs. With a `.turbo` ID, `step_app`
copies `recomp/app/turbo.txt` to `Contents/Resources/profile.txt`. Omit
`LSEnvironment`. The launcher applies terminal overrides first, then
settings, then profile defaults. An explicit zero disables a Turbo option.
The frequency control sets `PES6_HZ` ahead of the 50/60 Hz fallback.

[F] Private base checks on the previous standard and both rebuilt binaries
at 50 Hz were IDENTICO through vb5200 (102 state lines and 26 scene lines
each). The launcher passed 20/20 tests using the signed panels with private
settings and a mock game. The supplied preset retained all 40 active keys.
With that configuration and private cards, the signed games reached scene 8
at vb4485 (standard) and vb4483 (Turbo). Both stopped at vb5600 with the
silent audio callback at 100%, zero underruns and zero drops. Both panel
localizations passed offscreen layout checks. Interactive use remains untested.

## 8. Partita con pad umano e PES6_REWRITE=all (15/12)

[F] Campione macOS di 60 s a intervallo nominale 1 ms, dalle 11:27:24, circa vb9700–12750.
`match_cross_long.txt`, ingresso in scena 8 a vb8705, squadra 0 col pad e squadra 1 con
`PES6_AIAPI_VS=basic`. Nessun cambio scena nella finestra. In tutta la run 3.916 tick in gioco
su 4.574, possesso 1.173 / 789. Fine regolare a vb13500 in 237 s, audio a 210 s al 100%,
0 underrun e 0 frame persi. Headless con presentazione, audio senza altoparlanti, carta di test copiata.
Impostazioni utente lette il 15/12, ×2, MSAA 2 sul target, wide, HUD e menu nostri, VU1 worker fast,
skin e GPU all, IOP AOT, CRI emulato. Rispetto alla misura di §1 il file di configurazione
non imposta più `PES6_INTERP=1`. Nessuno dei nuovi interruttori della traccia B attivo.

[F] Harness in `work/harness-build`, con `-fno-optimize-sibling-calls` sul solo oggetto di
`rewrite.cpp` per conservare i frame `slot<N>`. La build è quella disponibile durante il lavoro
contemporaneo sulla traccia A. Campione grezzo, opzioni e log in `work/codex/prof/clean/`.
La prima prova in `work/codex/prof/` aveva il logging DMA dettagliato ed è esclusa.
Per riprodurre le tabelle dalla radice del progetto si usa

```sh
p=work/codex/prof
python3 tools/port_sample.py "$p/clean/sample.txt" --log "$p/clean/log" --catalog "$p/catalog2.tsv" --details
```

### 8.1 CPU attiva di tutti i thread

[F] 34.816 campioni attivi su 172.702, esclusi 137.886 in attesa, sonno o yield.
GameThread attivo per 24.983/29.890 (83,6%). [I] Classificazione per simbolo della foglia,
con lo stack per l'unwind. Copie e servizi generici sono separati per non imputarli arbitrariamente
a un sottosistema. Le chiamate al driver includono tempo in kernel. Il polling EE resta attivo
come in §7.4. Nessuna conversione in cicli basata su misure di altre build.

[F] Ricalcolo del 16/12 sui campioni originali. Il classificatore ora riconosce le funzioni
di `pes6::native` anche quando la firma contiene `PS2Runtime*`. Dal dispatch EE passano
agli oggetti nativi 48 campioni qui e 93 in §8.3. La copertura in §8.2 è invariata.

| Area e dettaglio | Self | % attivo |
|---|---:|---:|
| **Comune** | 4416 | 12.68% |
| · memoria e contenitori | 2772 | 7.96% |
| · altro | 1406 | 4.04% |
| · log e scritture | 238 | 0.68% |
| **Emulato** | 10627 | 30.52% |
| · EE / dispatch | 4528 | 13.01% |
| · memoria GS | 2051 | 5.89% |
| · EE unwind | 1691 | 4.86% |
| · IOP / kernel | 806 | 2.32% |
| · VIF / DMA | 689 | 1.98% |
| · SPU2 | 553 | 1.59% |
| · GS frontend | 300 | 0.86% |
| · VU0/VU1 | 9 | 0.03% |
| **Nativo** | 7672 | 22.04% |
| · riscritture e wrapper | 2814 | 8.08% |
| · Metal / driver | 2303 | 6.61% |
| · renderer | 1672 | 4.80% |
| · oggetti nativi | 840 | 2.41% |
| · altro codice host del gioco | 42 | 0.12% |
| · presentazione | 1 | 0.00% |
| **Ricompilato** | 12101 | 34.76% |
| · EE | 10843 | 31.14% |
| · IOP AOT | 1228 | 3.53% |
| · VU1 AOT | 30 | 0.09% |

[F] `dispatchGuestBranch` da solo pesa 3.522 campioni (10,12% dell'attivo).
`0x13E310` e `0x14AAA0` insieme pesano 3.220 campioni self (9,25% dell'attivo, 23,58% del guest).
[I] Gran parte di questo tempo è l'attesa attiva del frame, sensibile al carico della macchina.
Ridurre i cicli host di questa attesa non implica lo stesso guadagno di tempo per frame.

### 8.2 Copertura del catalogo e priorità della traccia A

[F] Catalogo congelato in `catalog2.tsv`, 584 PC attivi tutti registrati. Per 17 funzioni
del modulo `training_free` catalogate sotto `game` coincidono indirizzo e nome. Il log registra
630 slot, 629 PC distinti, inclusi 45 fuori dal catalogo. Non li conto né tra gli attivi del
catalogo né tra i PC da riscrivere. Il guest qui comprende le foglie `img_*` e il codice C++
`pes6::rewrite` sul GameThread. Self attribuisce la foglia a un solo PC, inclusivo conta
una volta ogni stack con almeno un PC attivo, anche se annidato o rientrato nell'originale.

| Denominatore | Campioni | Self attivi | Inclusivi attivi |
|---|---:|---:|---:|
| Guest, comprese le riscritture e i wrapper | 13.657 | 2.664 (19,51%) | 6.938 (50,80%) |
| Solo foglie di codice EE ricompilato | 10.843 | 89 (0,82%) | 4.183 (38,58%) |
| Tutto il tempo attivo sotto il guest, runtime incluso | 24.688 | — | 8.714 (35,30%) |

[F] Altri 314 campioni guest self sono su PC registrati fuori catalogo. Ne restano 10.679 su
PC privi di riscrittura installata. [I] Copertura inclusiva e guadagno di una nuova riscrittura
sono grandezze diverse. Una ripresa dopo checkpoint può aver perso i chiamanti dallo stack.

Prime 30 funzioni senza riscrittura per self. La colonna inclusiva comprende anche il lavoro
host sotto il PC, quindi non si somma tra righe. Nomi da `function_names.tsv` e dalle mappe del progetto.

| Modulo | PC | Funzione | Self | % guest | Inclusivi |
|---|---|---|---:|---:|---:|
| main | `0x13E310` | Pes6Display_SendFramePacket | 2481 | 18.17% | 7703 |
| main | `0x14AAA0` | Vblank poll | 739 | 5.41% | 739 |
| main | `0x1493F0` | Texture LRU lookup | 402 | 2.94% | 581 |
| main | `0x1435B0` | Model part packet | 247 | 1.81% | 1750 |
| main | `0x103BB8` | — | 145 | 1.06% | 216 |
| main | `0x144470` | Model part loop | 114 | 0.83% | 3057 |
| main | `0x143EA0` | Material | 95 | 0.70% | 1213 |
| main | `0x149530` | Texture cache | 76 | 0.56% | 178 |
| main | `0x17B6B0` | World and model draw | 73 | 0.53% | 3240 |
| main | `0x144920` | VIF packet copy | 69 | 0.51% | 162 |
| main | `0x145D70` | Texture cache | 68 | 0.50% | 291 |
| main | `0x15B028` | ADX stereo | 54 | 0.40% | 59 |
| main | `0x105CF0` | _InvalidDCache | 53 | 0.39% | 77 |
| main | `0x149E40` | Pes6TexCache_EnsureImageResident | 47 | 0.34% | 68 |
| main | `0x142030` | — | 45 | 0.33% | 45 |
| main | `0x1454C0` | Texture cache | 43 | 0.31% | 51 |
| main | `0x146CF0` | Texture bind | 42 | 0.31% | 828 |
| main | `0x142090` | Model culling | 42 | 0.31% | 184 |
| game | `0x936BC0` | Pes6Player_SampleMotionMovement | 41 | 0.30% | 183 |
| main | `0x1D2F90` | Pes6Draw_ProjectPrimitiveVertices | 41 | 0.30% | 117 |
| main | `0x1530D0` | atanf | 38 | 0.28% | 38 |
| main | `0x1C48E8` | — | 37 | 0.27% | 46 |
| main | `0x1ED030` | — | 36 | 0.26% | 59 |
| main | `0x1D2030` | Pes6Draw_EmitTexturedQuads | 36 | 0.26% | 85 |
| main | `0x144200` | Pes6Model_BuildLightingPacket | 33 | 0.24% | 186 |
| main | `0x1040A0` | — | 33 | 0.24% | 48 |
| main | `0x1EFBE0` | Pes6Draw_UpdatePrimList | 33 | 0.24% | 145 |
| main | `0x105BB0` | _SyncDCache | 32 | 0.23% | 46 |
| main | `0x146E90` | Texture transfer | 31 | 0.23% | 41 |
| main | `0x144CA0` | DMA queue | 31 | 0.23% | 844 |

### 8.3 Campione di controllo con i tre interruttori accesi

[F] `work/codex/prof/on/sample.txt`, 60 s di `liveB2` da 20 s dopo l'ingresso in scena 8.
31.810 campioni attivi su 165.578. Nativo 25,34%, ricompilato 33,21%, emulato 27,46%,
comune 13,99%. Nessun campione con `__cxa_throw` o `_Unwind_` nello stack, contro
1.691 in §8.1. Nessuna occorrenza di `0x1435B0` e `0x143EA0` negli stack attivi.
Restano 5 campioni self in `0x144920`, 23 in `0x146CF0` e 406 in `0x1493F0`.

[I] Prova di copertura, non una stima del guadagno. Il verificatore VU è acceso,
le azioni in partita e il carico della macchina variano. La build ordinaria contiene
632 registrazioni e ottimizza le chiamate in coda. Per 2.002 campioni di riscrittura
non si ricostruisce il PC dal frame del wrapper. Per la copertura del catalogo usare §8.2.

### 8.4 Native wait sample (16 Dec, B8)

[F] See §7.35 for the live setup. The raw sample, frozen B7 catalog,
log and report are in `work/codex/prof/b81`. The classifier counted
30,398 active samples and excluded 162,742 waiting samples.

| CPU class | Self | Active share |
|---|---:|---:|
| Native | 10,140 | 33.36% |
| Recompiled | 9,320 | 30.66% |
| Emulated | 5,349 | 17.60% |
| Common | 5,589 | 18.39% |

[F] 621 active catalog entries, 622 registered hooks. Of 10,814 guest
samples, 438 (4.05%) could be attributed directly to an active PC and
5,315 (49.15%) included at least one such frame. Among 8,234 recompiled
EE leaves the corresponding counts were 260 (3.16%) and 4,010 (48.70%).
Of 18,918 active samples under guest code including runtime calls,
10,029 (53.01%) included an active PC. The optimized build left 2,402
rewrite leaves without a recoverable PC. [I] Treat catalog attribution
as a lower bound. The next table ranks unregistered PCs by self samples.
Inclusive counts overlap.

| Module | PC | Function | Self | % guest self | Inclusive (active stack) |
|---|---|---|---:|---:|---:|
| main | `0x103BB8` | — | 180 | 1.66% | 269 |
| main | `0x144470` | Model part loop | 159 | 1.47% | 4243 |
| main | `0x149530` | Texture cache | 127 | 1.17% | 335 |
| main | `0x17B6B0` | World and model draw | 95 | 0.88% | 3393 |
| main | `0x144920` | VIF packet copy | 92 | 0.85% | 220 |
| main | `0x145D70` | Texture cache | 83 | 0.77% | 286 |
| main | `0x105CF0` | _InvalidDCache | 82 | 0.76% | 91 |
| main | `0x142030` | — | 77 | 0.71% | 77 |
| main | `0x142090` | Model culling | 59 | 0.55% | 284 |
| main | `0x1435B0` | Model part packet | 54 | 0.50% | 396 |
| main | `0x1530D0` | atanf | 51 | 0.47% | 52 |
| main | `0x1D2030` | Pes6Draw_EmitTexturedQuads | 51 | 0.47% | 126 |
| main | `0x1D2F90` | Pes6Draw_ProjectPrimitiveVertices | 51 | 0.47% | 109 |
| main | `0x144200` | Pes6Model_BuildLightingPacket | 48 | 0.44% | 258 |
| main | `0x1454C0` | Texture cache | 47 | 0.43% | 110 |
| main | `0x149E40` | Pes6TexCache_EnsureImageResident | 45 | 0.42% | 84 |
| main | `0x17B2C0` | — | 45 | 0.42% | 962 |
| main | `0x103ED8` | sceVu0SinCos | 43 | 0.40% | 46 |
| main | `0x105BB0` | _SyncDCache | 41 | 0.38% | 54 |
| main | `0x144CA0` | DMA queue | 39 | 0.36% | 1139 |
| main | `0x1040A0` | — | 39 | 0.36% | 67 |
| main | `0x152EA0` | Pes6Math_Atan2 | 38 | 0.35% | 123 |
| main | `0x139C70` | — | 36 | 0.33% | 36 |
| main | `0x139220` | Pes6Dma_AllocPacketBlock | 36 | 0.33% | 56 |
| main | `0x145050` | Pes6DmaQueue_OnTransferEnd | 36 | 0.33% | 46 |
| main | `0x1C48E8` | — | 35 | 0.32% | 67 |
| main | `0x142320` | — | 34 | 0.31% | 118 |
| main | `0x1EFBE0` | Pes6Draw_UpdatePrimList | 34 | 0.31% | 139 |
| main | `0x13E310` | Pes6Display_SendFramePacket | 34 | 0.31% | 1083 |
| main | `0x1C6158` | qsort | 33 | 0.31% | 39 |
