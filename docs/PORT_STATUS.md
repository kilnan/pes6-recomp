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
