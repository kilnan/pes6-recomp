# Verso il nativo: indagine e piano (25 novembre 2026)

Questa è un'indagine con un piano. Non è stata riscritta nessuna parte del runtime. Obiettivi a lungo termine:
1. avere più controllo sul codice e un rendering più efficiente, togliendo la "finta PS2": l'EE è ricompilato, il VU1 è
   interpretato o compilato AOT, e DMA/VIF/GIF e GS sono emulati (il GS su Metal);
2. permettere 11 giocatori umani per squadra;
3. giocare online.

Legenda: **[F]** verificato qui; **[D]** preso da `ext/pes6decomp`; **[I]** dedotto; **[?]** aperto.
Indirizzi: quelli sotto 0x900000 sono del ELF residente, quelli tra 0x930000 e 0xCCD980 sono di `game.ovl`.

## 0. In breve

- **Il collo di bottiglia è il VU1, non il GS.** In partita il thread di gioco è quasi saturo e il **VU1 ne prende il 61%**
  [F, profilo di oggi, §1]. Di quel 61%, circa un quinto è la contabilità dei cicli (commit, flag, stall). Il GPU in
  partita costa circa 8 ms per frame in replay, su un budget di 40 ms.
- **La pipeline grafica del gioco è stretta e si può intercettare.** Tutto il 3D passa da `Pes6Model_Draw` (0x142ED0)
  → `0x1435B0`, una parte di modello alla volta, con 9 programmi VU1 [F]. Tutto il 2D passa dalle draw list
  (0x1EC140) [D]. Le matrici delle ossa sono già calcolate dall'EE (`Pes6BonePalette_Build` 0x141C90) [D].
- **Ci sono due tagli diversi, da non confondere:**
  - **A. "Davanti"**: oggetti costruiti dall'host, che saltano EE-packet/VIF/VU1 ma passano ancora dal GS emulato.
    Il compositing con il resto della scena resta esatto, ed è possibile da subito.
  - **B. "Dietro"**: oggetti disegnati direttamente in Metal. Richiede il fast renderer
    (`docs/GS_FAST_RENDERER.md`), perché solo lì esistono target e depth come texture GPU.
- **11 contro 11.** PES6 ha già un "controller virtuale" per pad e un intento per giocatore, condiviso tra umano e AI
  (§4). Il limite di 8 è in poche tabelle di `game.ovl`. La via pulita è sostituire 2-4 funzioni piccole, non
  allargare la libpad.
- **Online.** Riusare il netcode originale costa troppo: DNAS, lobby Konami spente, protocollo ignoto, overlay
  cifrati. La strada consigliata è un **netplay a input deterministico**, prima in lockstep, che si appoggia sul lavoro
  di determinismo già pianificato (`NEURAL_UPSCALE.md` §7).

**I 3 passi più promettenti** (dettagli in §6):
1. **VU1 "funzionale"** al posto dell'emulazione ciclo per ciclo, verificato con il confronto differenziale
   (`PS2X_VU1_VERIFY`). Libera la metà del thread di gioco.
   **Aggiornamento (sera del 25/11, §2.5):** fatto il primo pezzo, `PS2X_VU1_MODE=fast`, 0 differenze con
   `PS2X_VU1_VERIFY`, ma solo ~10% di tempo VU in meno. Un VU1 *senza orologio* non è esatto per PES6: il microcodice è
   software-pipelined e legge Q e flag contando sulle latenze [F]. Il guadagno grosso richiede la schedulazione statica
   per blocco nel codice AOT (§2.5).
2. **Attribuzione delle primitive GS all'oggetto del gioco**. È la base di tutto il rendering nativo e si confronta con
   `gs_replay`.
3. **Determinismo + lockstep locale** (due istanze headless, hash dello stato a ogni frame). Sblocca il netplay ed è la
   prova del nove per ogni sostituzione nativa.

---

## 1. Dove si spende il tempo oggi

### 1.1 Profilo nuovo (oggi, partita, tempo reale)

- **Condizioni:** `work/optsave/run.sh native_prof 270 match_noent.txt`, con `PS2X_REALTIME=1 PS2X_HEADLESS_PRESENT=1`,
  Metal ×1 e VU1 AOT, cioè le condizioni di `play.sh` senza finestra.
- **Campione:** `sample` di 20 s, 40 s dopo l'inizio della scena 8 (vblank ~9100–10100).
- **Carico:** load average 2.2–2.7, con un'altra istanza headless di un altro agente attiva in parallelo.
- **File:** campione `/private/tmp/claude-502/-Users-claudio/d820bb92-7207-47f8-818b-35aa534caf8e/scratchpad/prof/match.sample.txt` (temporaneo, non copiato nel repo); analisi `work/vu/selfprof.py`.

Self time del thread di gioco (15.377 campioni) [F]:

| Area | % | Funzioni principali (self) |
|---|---|---|
| **VU1** | **60.6** | codice AOT `VU1AotGenerated::run1` 39.2; `VU1Fast::commit` 7.7 (`ps2_vu1_fast.h:303`); `runFast` 5.1 (`ps2_vu1_fast.cpp:909`); `pushFlag` 2.4; `progressXgkick` 1.6; `exactFix` 1.3; interprete di riserva `execLower` 0.8 |
| GS (frontend + encoder Metal sul thread di gioco) | 8.3 | `GSHwRenderer::Submit` 2.4 (`gs_hw_renderer.cpp:500`); `LoadClut` 1.6 (`:765`); `hazardLocked` 1.0; `GS::vertexKick` 0.9 (`gs_frontend.cpp:1596`) |
| EE ricompilato (`img_*`) | 7.7 | |
| runtime EE (VIF1, DMA, scheduler, dispatch) | 6.5 | `processVIF1Data` 2.4 (`ps2_vif1_interpreter.cpp:369`); `advanceEeTimers` 1.3 (`ps2_memory.cpp:469`); `checkpointDue` 0.8; `dispatchGuestBranch` 0.4 |
| IOP (interprete) | 5.9 | `IopCpuCore::executeInstruction` 1.6 |
| memset/memcpy/malloc e simili ("other") | 9.1 | `__bzero` 1.8 e `memmove` 1.3, probabilmente buffer VU/GS azzerati e copiati [I] |
| attese (mutex, semafori) | 1.9 | |

Altri thread:
- il thread principale dorme per l'88% (`sleep_for` nella presentazione headless);
- latch della presentazione: 1.8–2.6 ms per vblank (`[present]`);
- coda Metal: 836 campioni su 15.377;
- audio: 100% del tempo reale, 0 underrun.

**Lettura.**
- **Il thread di gioco non ha margine.** Durante il campione non c'è sonno di pacing: dopo il vblank 7220 non
  compaiono più righe `[sched] paced sleep`, mentre nell'entrance erano al 13–37% [I].
  - Nella sessione 36 (modalità deterministica) il VU1 era al 34% e il margine al 19–29%. Le scene e le condizioni
    sono diverse, ma la conclusione non cambia: **il VU1 è il primo costo, e di molto**.
- **La parte "esatta" del VU1 costa circa 13 punti di thread** (commit, flag, stall, xgkick, exactFix), oltre al codice
  delle istruzioni. È il prezzo di emulare la pipeline VU ciclo per ciclo, una cosa di cui i programmi di PES6 non hanno
  bisogno per dare il risultato giusto [I] (§2.3).
- **Il resto è distribuito:** GS front-end 8%, EE ricompilato 8%, runtime EE 6.5%, IOP 6%, memset/memcpy 9%. Nessuno di
  questi da solo cambia il quadro.

### 1.2 GPU e presentazione (dati esistenti)

| Misura | Valore | Fonte |
|---|---|---|
| GPU per frame in partita, ×1, replay senza gioco (`match_wide`) | 8.0 ms mediana / 14.9 p95 | `GS_RECORD_REPLAY.md` |
| GPU per frame in partita, ×1, nel gioco (macchina carica) | 23.8 / 41.2 | sessione 39 |
| GPU, entrance | ~42 ms per frame (il caso peggiore) | sessione 36 |
| GPU, ×2 in partita | 27–43 ms, non sostenibile a 25 frame/s | sessione 42 |
| Finestra stamattina (`work/runs/perf.csv`, 11:36–11:41) | CPU 130%, GPU 82% busy (mediana), 47 frame GS/s, 8.2k primitive/frame | `recomp/perf/perf_monitor.py` |

### 1.3 Sincronizzazioni tra thread

- **Il VU1 gira in modo sincrono sul thread di gioco.** `PS2X_VU1_THREAD=1` (`ps2_vif1_async.cpp:21`) lo sposta su un
  worker ed è esatto, ma rende poco: il thread di gioco aspetta comunque su `GIF_STAT`, perché i pacchetti contengono
  parole che sembrano `MSKPATH3` (sessione 36).
- **GS Metal:** i punti di sincronizzazione sono in `GS_METAL.md` ("Sync points"). In partita il thread di gioco non
  aspetta più il GPU: le attese sono all'1.9%.
- **IOP:** gira interpretato sullo stesso thread del gioco, e ne è il 6%. Le sue completion avvengono in tempo host:
  questa è la fonte principale di non-determinismo (§5).

### 1.4 Cosa fare per la velocità, in ordine di resa

1. **Programmi VU1 come codice funzionale** (§2.3, passo R2): il guadagno atteso è 5–10× sul 61% [I].
   Primo pezzo fatto (`PS2X_VU1_MODE=fast`, §2.5): −10% di tempo VU [F]; il resto passa dalla schedulazione statica.
2. Spostare l'encoding Metal (`Submit`/`LoadClut`, 4%) fuori dal thread di gioco. Riguarda l'altro agente.
3. Togliere `bzero`/`memmove` superflui (2–3%): prima bisogna trovare chi li chiama.
4. IOP: HLE dei moduli usati in partita (CRI ADX, `AUDIO.IRX`). Vale il 6% e richiede molto lavoro: rimandare.

---

## 2. Pipeline di rendering del gioco, risalendo a monte

### 2.1 Dal task di frame al GS

```
Pes6Task_RunFrame 0x120E80 (lista 0x3FAE50, nodi +8 funzione, +0xD flag "draw")        [D]
├─ Pes6World_DrawTask 0x17B2C0 (prio 0x0B; solo se Pes6World_Active)                  [D]
│   ├─ stadio: func_0017B6B0 → 0x142EC0 / 0x1428B0 → Pes6Model_Draw                   [D]
│   └─ per ogni voce di Pes6World_ModelList 0x510FF4 (next +304, modello +52):
│        Pes6Model_DrawSkinned 0x142E10                                                [D]
│          ├─ Pes6BonePalette_Build 0x141C90: palette = view × bone (64 B/matrice,
│          │   nel ring grafico; stato 0x3E97EC/0x3E97F0/0x3E7434)                     [D]
│          └─ Pes6Model_Draw 0x142ED0 → 0x144470 → per parte 0x1435B0                  [D,F]
│               ├─ pacchetto VIF nello scratchpad 0x70000000 (helper 0x1440E0)         [F s.31]
│               ├─ MSCAL scelto dal tipo di parte (byte +0x40) e dal palette attivo     [F, sotto]
│               ├─ 0x143EA0: variante di clipping → MSCAL 0x140 / 0xD0 / 0xE0           [F]
│               └─ morph di volti/mani su VU0: 0x141470 → 0x141660 (VIF0 MSCAL)         [F s.38]
├─ altri task 3D legati al mondo: 0x2B88D0, 0x20A950                                   [D]
├─ 2D: Pes6DrawList_RenderLayer0..3 0x1EC100–0x1EC130 → Pes6DrawList_Render 0x1EC140
│      (4 layer a 0x52B170, ogni item ha la sua funzione di draw a +8)
│      → Pes6VifPacket_EndAndSend 0x1F5040: GIF via VIF DIRECT (PATH2), senza VU1      [D, I]
├─ texture: Pes6TexCache_Bind 0x146040 (slot VRAM a 0x507A90, 24 B) → upload
│      Pes6GsPacket_AppendImageUpload 0x138F00; header texture 0x145440–0x145490        [D]
└─ ring di pacchetti: Pes6GfxRing_Alloc/Commit/Reset 0x1398B0/0x139C70/0x139E40,
       ring a 0x43C880, sincronizzato su VIF1_MARK                                     [D]
Display: Pes6Display_SendFramePacket 0x13E310, Pes6Vblank_Handler 0x134750 (swap),
       copia frame→display in 16 sprite (sessione 39)                                 [D,F]
Camera: world→view 0x3FB230, view→screen 0x3FB1B0, world→screen 0x3FB2B0 (MEMORY_MAP §4)
```

**Il programma VU1 dipende dal tipo di parte.** Lo si ricava dai codici MSCAL nel C sollevato di 0x1435B0/0x143EA0
(`ext/pes6decomp/nonmatching/main/func_001435B0.c`: righe 100–102, 168, 310, 350; `func_00143EA0.c`: 48–55). L'immediato
×8 è l'indirizzo VU:

| Pacchetto | Programma | Quando |
|---|---|---|
| intestazione della parte | **0x150** se `Pes6BonePalette_IsActive`, altrimenti **0x10** | skinned / rigido |
| tipo 2 / 3 / 4 | 0x60 (tipo 2, 4) o 0x70 (tipo 3) | matrice locale per la parte [I] |
| batch | 0x90, 0x130 | 0x130 compare sempre in coppia con 0x150 (statistiche) |
| clipping (0x143EA0) | 0x140 (clipping completo), 0xD0, 0xE0 | |

Frequenze in partita, ogni 20.000 programmi (`PS2X_VU1_PROGSTATS`, `work/runs/*.log`):
- 0x10 ~5–9k
- 0x140 ~3–8k
- 0x130 = 0x150 ~0.5–4k
- 0xD0 0.4–2.8k
- 0x70 0.1–1k
- 0xE0 0–2k
- 0x60 e 0x90 rari

### 2.2 Cosa calcolano i microprogrammi

Strumento nuovo: `tools/vu1_progmap.py` (sotto). Ricostruisce la memoria codice VU1 dallo stream MPG del ELF: blob a
0x3BF698, 15.816 byte, 15 blocchi MPG. Stampa per ogni segmento e per ogni entry l'istogramma delle operazioni
"rivelatrici". Lettura [I, dalla forma del codice]:

| Codice VU1 | Dimensione | Contenuto | Funzione |
|---|---|---|---|
| 0x10 | 22 coppie + JALR | legge l'header (ILW), 4 righe di matrice (LQ), salta a una routine di formato | setup per mesh rigida |
| 0x150 | 45 coppie + 2 JALR | MULA/MADDA con matrici indicizzate dall'header (vi8) | **skinning**: palette di ossa (già view×bone dall'EE) |
| 0x0350–0x1458 | 545 coppie, 11 JR | 120 MADDA, 99 MULA, 60 ITOF, 1 RSQRT | libreria di routine per formato di vertice: decodifica (V4-16/V3-32 → float) e trasformazione; chiamata via JALR |
| 0x60 / 0x70 | 36 coppie | 17 LQ, 4 MADDA, 1 SQ | prodotto di matrici (locale × view) per la parte |
| 0x90 | 29 coppie | ITOF/FTOI, poche op | setup di colore o nebbia [?] |
| kernel 0x1BE8–0x2E38 | 6 varianti da 88–113 coppie | DIV + MULq (prospettiva), CLIP + FCAND (culling ADC), FTOI4 (coordinate in virgola fissa), MAX/MINIi (clamp 0..255), 2 XGKICK (doppio buffer) | proiezione, culling, colore, uscita GIF |
| 0x140 → 0x2AB8–0x3D28 | ~590 coppie, BAL a 0x3160–0x3858 | CLIP ×17, clipper Sutherland–Hodgman (0x3600, sessione 10) | geometria che attraversa il near plane: **campo/erba e stadio** (sessione 13: le strisce del campo passano da 0x140) |

- **Illuminazione:** in tutto il microcodice ci sono 3 RSQRT e nessun ERSQRT/ELENG. Non c'è normalizzazione per vertice;
  il colore è un prodotto scalare con clamp (MAX/MINI) oppure è precalcolato nei vertici [I].
- ~~Niente nel VU1 dipende dal timing~~ **Corretto (sera del 25/11) [F]:** nessun loop di attesa e nessun registro
  hardware, ma il codice è *software-pipelined* e conta sulle latenze:
  - `MULq` a 1-2 coppie da un `DIV` (0x1408, 0x1ce8, 0x1d28) legge il Q del vertice precedente; `MADDq` a 7 coppie legge
    quello nuovo (latenza 7);
  - `FCAND` esattamente 4 coppie dopo `CLIP` (latenza dei flag 4); `FSAND` con FMAC nelle 3 coppie prima, che non vede.
  Con gli stalli (1-3% delle coppie) il valore letto dipende dal ciclo. Un modello senza orologio non è esatto;
  l'orologio va tenuto, e va reso economico (§2.5).

### 2.3 Dove intercettare, e come

| Livello | Si intercetta | Si salta | Prerequisiti | Compositing |
|---|---|---|---|---|
| **R2: VU1 funzionale** | i 9 programmi, come codice C++ NEON senza modello di pipeline | contabilità dei cicli | ingressi/uscite in memoria VU, GIF identico | invariato |
| **A: batch dall'host** | `0x1435B0` (una parte): record della parte (puntatori +8/+12, conteggi +20/+28/+36, tipo +0x40, matrice +0x60), palette 0x3E97F0, camera 0x3FB230/0x3FB1B0, TEX0 da `Pes6TexCache_Bind` | pacchetto EE, VIF, VU1 | formato dei vertici per tipo di parte; un ingresso "batch nativo" nel frontend GS (runtime, da concordare con l'agente GS) | esatto, stesso frame e stesso Z16 |
| **B: oggetto Metal** | `Pes6Model_DrawSkinned` (modello + 19 ossa) o lo stato (`MEMORY_MAP.md` §5) | anche il GS | fast renderer con target e depth come texture | stessa depth del fast renderer |
| **2D** | `Pes6DrawList_Render` per layer, o i singoli item | — | sapere quali layer e item sono HUD in partita [?] | layer separato dopo l'upscaling |

### 2.4 Percorso incrementale (un oggetto alla volta, sempre con fallback)

Ogni passo ha un interruttore (`PES6_NATIVE=<lista>`); senza interruttore il percorso resta quello emulato. Il
confronto si fa con `gs_replay` sulla stessa traccia: emulato contro nativo, come PNG e come GPU ms.

- **R0 – Attribuzione (2–3 giorni).** Si avvolgono in `pes6_overrides.cpp` le funzioni dei task di draw, `Pes6Model_Draw`
  e `Pes6DrawList_Render` (`replaceFunction`, come le sonde). Ognuna scrive un "oggetto corrente": task, modello, parte,
  MSCAL.
  - Un nuovo record `ORIGIN` nella traccia GS di `gs_record` collega ogni Submit all'oggetto. Richiede una riga nel
    recorder: va concordata con l'agente GS.
  - Risultato: un censimento per oggetto di primitive, pixel e GPU ms (giocatori, palla, erba, stadio, folla, HUD,
    radar).
  - **Rischio:** il ring 0x43C880 viene spedito più tardi del momento in cui è costruito. Il collegamento passa dal
    MARK del tag DMA, non dall'istante.
- **R1 – HUD su un layer separato (1 settimana, dopo il passo 2 del fast renderer).** Le primitive dei layer 2D della
  partita (individuati da R0) vanno su una texture overlay alla risoluzione della finestra.
  - Testi e radar diventano nitidi a qualsiasi scala.
  - È anche il prerequisito per l'upscaling temporale (`GS_FAST_RENDERER.md` §5b).
  - Fallback: lo stesso layer disegnato nel frame come oggi.
- **R2 – VU1 funzionale (1–2 settimane).** Si parte dal kernel di proiezione (0x1EF0) e dal setup 0x10, poi 0x150/0x130,
  infine 0x140 con il clipper.
  - Verifica: lo stesso confronto di `PS2X_VU1_VERIFY` (memoria VU + pacchetti GIF) con 0 differenze. L'aritmetica VU
    resta quella degli helper del fast executor (clamp, niente denormali).
  - Guadagno atteso: il 61% del thread di gioco scende a ~10%. Diventa possibile giocare a 50 immagini/s
    (`PES6_FRAME_INTERVAL_MAX=1`), insieme al GPU.
  - **Stato (sera del 25/11):** primo pezzo fatto, vedi §2.5.
- **R3 – Palla, livello A (1 settimana).** Il primo oggetto nativo: rigido, poche parti, posizione nota (`ball+0x10`) e
  interruttore del gioco (`Pes6Ball_SetVisible`).
  - L'host decodifica le parti e produce `GSPrimitiveBatch` con la stessa camera.
  - Confronto: traccia con palla emulata contro palla nativa, differenze solo sui pixel della palla, entro la
    tolleranza.
  - Questo passo fissa il formato dei vertici, che serve a tutti i passi successivi.
- **R4 – Giocatori, livello A poi B (2–3 settimane).** Skinning sull'host o sul GPU con la palette già calcolata.
  - Quando c'è il fast renderer, i giocatori passano in Metal (livello B), con interpolazione tra i passi di logica
    (MEMORY_MAP: la logica va a 50 Hz, il disegno a 25).
  - I volti morphati sul VU0 restano emulati finché il morph (0x141660) non è portato.
- **R5 – Campo ed erba, livello B (1–2 settimane).** Geometria statica che oggi passa dal clipper 0x140. In Metal il
  clipping lo fa la GPU, quindi conviene saltare direttamente il livello A.
  - Si vede subito il guadagno: filtro anisotropico e linee pulite a ×N.
- **R6 – Stadio, folla e reti (3+ settimane).** Poi il GS emulato si spegne in partita. Resta acceso nei menu, che si
  rifanno una schermata alla volta (TODO, "Long-term vision").

### 2.5 R2, passo 1 fatto: `PS2X_VU1_MODE=fast` (sera del 25/11)

Dettagli in `PHASE2_STATUS.md` (sezione "VU1 in modalità fast"). In breve:

- **Cosa toglie** (stesso modello di macchina, stessi cicli): commit dei flag ciclo per ciclo (FIFO pigra), copia PATH1
  ciclo per ciclo (recuperata solo prima di store/attese/fine), copia della tabella di readiness a ogni MSCAL; nel
  codice AOT, FMAC in NEON e le letture di readiness che non possono stallare (2.072 su 3.704).
- **Verifica:** `PS2X_VU1_VERIFY=1 PS2X_VU1_MODE=fast`, 0 differenze (registri, flag, Q/P, cicli, memoria VU, pacchetti
  GIF) su pre-partita, partita e ingresso. Nei menu il VU1 non gira.
- **Guadagno:** A/B nello stesso processo (`PS2X_VU1_MODE=ab`): fast/accurato 0,90-0,91 in partita, 0,85-0,88 in
  pre-partita. Con il VU1 al 52% del thread: ~5 punti di thread, ~+5% frame/s a thread saturo.
- **Traduzione AOT senza contabilità per programma:** valutata sui 9 programmi. Non è esatta (punto sopra sulle
  latenze), salvo calcolare la contabilità *a compile time*. Questa è la strada:

**Passo 1b proposto: schedulazione statica per blocco base nel codice AOT** (stima 3-5 giorni, rischio medio).
- Per ogni blocco base (teste come in `emitFastUnit`), il generatore simula a compile time issue, stalli e latenze
  (stesse regole di `pairReady`/marcature) supponendo che all'ingresso le lane lette siano pronte entro il loro primo
  uso. Un solo controllo all'ingresso del blocco verifica questa ipotesi sulle lane "esposte" (lette prima di essere
  scritte nel blocco); se fallisce si usa la copia attuale.
- Dentro il blocco: niente `c.ready`, niente `retirePair`/`step` per coppia; il ciclo avanza di una costante per blocco;
  flag e Q con cicli noti a compile time (la FIFO diventa un registro per flag con il ciclo di visibilità noto); vf0/vi0
  azzerati solo se scritti; parola di codice verificata una volta per generazione del codice VU, non per coppia.
- `DIV`/`RSQRT`/lettori di flag specializzati (oggi passano da `execLower`).
- Le uscite dal blocco (branch, XGKICK, budget) scrivono lo stato che serve al resto (tabella di readiness delle sole
  lane ancora in volo).
- Atteso: da ~220 a ~40-60 istruzioni per coppia, cioè il VU1 da ~50% a ~15-20% del thread [I]. Verifica con lo
  stesso `PS2X_VU1_VERIFY`, che confronta anche i cicli.

**Perché non partire dall'erba come primo oggetto.** È il primo strato disegnato e scrive Z. Sostituirla al livello A
richiede anche il clipping al near plane fatto dall'host, quindi tutto il lavoro di 0x140. Al livello B invece è
semplice, ma richiede il fast renderer. Con la palla si fissa il formato dei vertici al costo minimo. L'HUD è il primo
candidato appena c'è il fast renderer.

---

## 3. Codice da ripulire

Strumento nuovo: `tools/env_switches.py`. Elenca ogni switch `PS2X_*`/`PES6_*` con il primo punto di lettura e quante
volte lo citano docs, README e script. **Oggi: 139 switch letti nel codice; 57 citati al più una volta, 8 mai.**
Elenco aggiornato al 26/11, con le righe attuali: `docs/PHASE2_STATUS.md`, "Pulizia a basso rischio" (152 switch).
Nessun file di runtime o GS è stato modificato.

**Fase 0 «Mettere ordine» (30/11) [F].** Ogni passo verificato con `tools/port_check.sh` (IDENTICO: run
deterministiche base/user/native, replay `heavy`, patch e catalogo switch; vedi README, "Did a change alter the game?").
- Tolti: `PES6_CHECK_PART`, `PES6_WATCH_S2`, il log "differs sp/ra" delle sonde, il log `BindRpc`, l'hook
  `PES6_SKIP_ENTRANCE=flag` su 0x1210E0 (resta solo quello in `pes6_state.cpp`), `PES6_WATCH_LOOP`, la build subset
  (`iterate.sh`, `regen_subset.sh`, `select_subset.py`, `seeds_main.txt`, `PES6_SUBSET`) e 7 script pad dell'epoca del
  blocco nel boot.
- `pes6_overrides.cpp` diviso per argomento (indice in `pes6_overrides.h`): `pes6_hle.cpp` (HLE di piattaforma, binding
  SDK), `pes6_pacing.cpp` (intervallo di frame, turbo dei caricamenti), `pes6_camera.cpp` (culling 16:9),
  `pes6_scene.cpp` (dispatcher 0x17A3C0 con abbonati: inizio frame del presenter, log, turbo, registrazione GS, skip
  intro), `pes6_input.cpp` (skip intro, `PES6_LOCK`), `pes6_probes.cpp` (`PES6_PROBE`). L'HUD non ha codice qui (è nel
  renderer, `ext/`). L'ordine di installazione è quello di prima.
- Interruttori: `docs/SWITCHES.md`, generato da `tools/switches.tsv` con `tools/env_switches.py --write-doc`;
  `--check` (anche in `port_check.sh`) vuole una riga per ogni switch del codice e degli script.
- **Non toccati, segnati "da rimuovere"** in `SWITCHES.md`: gli A/B VU1/VIF in `ext/` (`PS2X_VU1_JR_HAZARD`,
  `_NO_BRANCH_HAZARD`, `_BUDGET_CUT`, `_XGKICK_ABORT`, `PS2X_VIF_V3_FILLW`, `PS2X_VU1_TRACE_PREV`, `PS2X_VU1_FAST`) e
  `PS2X_GS_FAST_RTT/HOIST/RASTER`, `PS2X_WINDOW_PAD_SCRIPT`. Motivo: due flag (`jrHazard`, `noBranchHazard`) sono campi
  del `Ctx` letto anche da `vu1_aot.dylib` già compilata (togliere i campi cambia l'ABI della dylib dell'app), e i tre GS
  hanno dietro percorsi interi del renderer. Vanno tolti con una ricompilazione della dylib (`recomp/vu1_aot.sh`) e
  del runtime, poi `port_check.sh`.

### 3.1 `recomp/runtime/pes6_overrides.cpp`

| Righe | Cosa | Verdetto |
|---|---|---|
| 46–51 | 0x10F5C8 scan del kernel BIOS → 0; 0x10E1C8 `dev9` non trovato | **permanenti**: diventano la lista "HLE di piattaforma"; il secondo cade solo con l'online A (§5) |
| 54–58, 457–466 | binding SDK generati (`sdk_bindings.inc`) | permanenti |
| 63–101 | thunk SDK: contatori + echo di `printf` (0x108048) + log dei retry di `sceSifBindRpc` | tenere i contatori; l'echo di printf come opzione esplicita; il log `BindRpc` (debug delle sessioni 2–5) **da togliere** |
| 104–268 | sonde `PES6_PROBE` | tenere (strumento generale). **Da togliere:** `PES6_WATCH_S2` (riga 144, mai documentato, bug della sessione 5) e il log "differs sp/ra" sempre attivo (164–172) |
| 220–245 | `PES6_CHECK_PART` (contatori delle parti 0x1435B0, sessione 31) | **morto**: il bug (toSPR dalla memoria VU0) è chiuso; togliere |
| 284–293 | loop dei filmati 0x135840 → finito | temporaneo, finché non c'è IPU/MPEG |
| 294–322 | `PES6_SKIP_ENTRANCE=flag` su 0x1210E0 | **morto** (il commento stesso dice "kept for reference"; lo skip vero è `pes6_images.cpp:286`). Togliere: hook duplicato sullo stesso indirizzo di `pes6_state.cpp:349` |
| 323–349 | limite all'intervallo di frame (0x14AAA0, byte 0x4FDC11) | funzione da tenere. Bug noto: con `PES6_SKIP_ENTRANCE=1` l'intervallo resta a 1 |
| 350–456 | dispatcher di scena 0x17A3C0: log, skip intro, avvio della registrazione GS in una sola lambda | **da consolidare** in un modulo "eventi di scena" con abbonati (serve anche a netplay, HUD e registrazioni) |
| 468, 470 | `sceCdSearchFile` dall'ISO; multitap | permanenti |

### 3.2 Altri file di `recomp/`

- **`pes6_images.cpp`:**
  - `PES6_WATCH_LOOP` (righe 93–103: indirizzi fissi 0x1807D0–0x180894, sp 0x1FFFC20) è **morto**;
  - `PES6_WATCH_MEM` (70) e `PES6_RANGE_TRACE` (241) restano strumenti utili;
  - l'override in `enter.ovl` (286–291) è l'unico esempio di "override dentro un overlay all'attivazione". Va
    **generalizzato in una tabella** `{immagine, indirizzo, funzione}`: servirà per gli hook in `game.ovl` di §4.
- **Hook su 0x1210E0 (inizio frame):** due proprietari, `pes6_overrides.cpp:301` (morto) e `pes6_state.cpp:349`.
  L'ordine di installazione in `main.cpp:140–143` decide la catena. Serve un piccolo registro di hook concatenati.
- **Build "subset" della fase 1:** `recomp/iterate.sh`, `recomp/regen_subset.sh`, `recomp/tools/select_subset.py`,
  `recomp/harness/seeds_main.txt`, `PES6_SUBSET` in `setup.sh:79–85`.
  - Sono obsoleti da quando si linkano tutte le 22 immagini.
  - Da togliere insieme, aggiornando `setup.sh`.
- **`recomp/run_headless.sh`:** usa `mc0/` per default e ricompila a ogni giro (`setup.sh:93`, `README.md:152`). Va
  allineato a `work/optsave/run.sh`, che usa una copia privata della card. In alternativa si sposta `run.sh` in
  `recomp/`.
- **Script pad tracciati (23):** quelli dell'epoca del blocco nel boot (`to_title_a/b/c`, `to_menu_a`, `to_match_a`,
  `mc_probe`, `mc_freeze_probe`, `mc_kickoff_*`) non sono citati da nessuno script. Vanno potati dopo un `grep` nei doc
  delle sessioni.
- **`recomp/fix_options_save.py`:** rete di sicurezza per le card salvate prima del fix. Tenerlo finché `play.sh`
  la applica; si toglie quando non resta nessuna card vecchia.
- **`tools/funcmaps.py`:** accetta inizi di funzione presi da `jal` nei dati di un altro overlay (TODO, sessione 44).
  Correggerlo richiede una rigenerazione completa. È correttezza, non pulizia: va in alto nella lista.

### 3.3 `recomp/patches/ps2recomp-local.patch` (16.035 righe, 60 file). Solo elenco: è il territorio dell'altro agente

- **Struttura.** Un unico patch mescola cose diverse:
  - fix da mandare upstream (SQRT.S, CVT.W.S, MMI, hazard JR/JALR, VIF0 completo, delay slot in `function_emitter.cpp`);
  - funzioni di PES6 (neural, MetalFX, record/replay, pad host).
  - Proposta: una serie `01-fixes` (upstream), `02-vu1-fast`, `03-gs-metal`, `04-present-window`, `05-pad`,
    `06-diagnostics`, accanto ad audio e vulkan che sono già separati.
  - Nota: in `ext/PS2Recomp` c'è il file non tracciato `.pes6_patch_sha`.
- **Interruttori A/B di bug chiusi** (da togliere dopo una run di verifica):
  - `PS2X_VU1_JR_HAZARD` (`ps2_vu1_lower.cpp:290,303`);
  - `PS2X_VU1_NO_BRANCH_HAZARD` (`ps2_vu1_core.cpp:169`, `ps2_vu1_fast.cpp:535`);
  - `PS2X_VU1_BUDGET_CUT` (`ps2_vu1_core.cpp:1941`, `ps2_vu1_fast.cpp:939`);
  - `PS2X_VU1_XGKICK_ABORT` (`ps2_vu1_core.cpp:866`);
  - `PS2X_VIF_V3_FILLW` (`ps2_vif1_interpreter.cpp:967`, ipotesi smentita nella sessione 25).
- **Tracce dell'epoca "schermo nero"** (sessioni 5–25):
  - `PS2X_VU1_TRACE_PREV` (`ps2_vu1_core.cpp:1778`, ha 0xA00 scritto nel codice);
  - `PS2X_VU1_TRACE_HAZARD/HUGE/CLIP`, `PS2X_VU1_KICKDUMP`;
  - `PS2X_VIF_TRACE_DIRECT/ITOP/MPG`, `PS2X_VIF_WATCH_QW`, `PS2X_WATCH_DMA`;
  - `PS2X_IOP_BREAK*`, `PS2X_IOP_TRACE_HW*`, `PS2X_IOP_TRACE_WAKE`, `PS2X_SCHED_TRACE_*`.
  - Proposta: raccoglierle in un solo modulo di trace (una variabile `PS2X_TRACE=vu1,vif,...`) oppure toglierle.
- **Workaround opzionali da rivalutare:** `PS2X_EE_STARVATION_RELIEF` (`EeScheduler.cpp:486`) e
  `PS2X_IOP_STARVATION_RELIEF` (`iop_kernel.cpp:717`). Se una run completa senza di essi va bene, vanno tolti.
- **Statistiche:** `PS2X_VU1_PROGSTATS` viene contato all'avvio dei programmi (`ps2_vu1_core.cpp:1805`), prima della
  scelta dell'esecutore (`ps2_vu1_fast.cpp:1253`), quindi vale anche con il fast executor [I]. Serve per R0/R2:
  va tenuto e documentato insieme agli strumenti.
- **GS (solo segnalazione):**
  - `GSThreadedBackend` (bande CPU), ancora attivo per default in `play.sh:94` e `launcher.sh:71` per il renderer
    software;
  - `PS2X_GS_NODRAIN_FINISH`, `PS2X_GS_METAL_INPASS_BARRIER`, `PS2X_GS_HIRES_EXP`, `PS2X_GS_DISPLOG`,
    `PS2X_GS_TRACE_TRI`, `PS2X_GS_TEXDUMP`.
- **Switch non documentati:** `PS2X_HEADLESS_SECONDS` (`ps2_runtime.cpp:2720`); `PS2X_WINDOW_PAD_SCRIPT` è un alias,
  da documentare oppure togliere.

### 3.4 Pulizie fatte in questa sessione (solo `tools/` e `docs/`)

- `tools/vu1_progmap.py` (nuovo): mappa del microcodice VU1 (§2.2). Verificato: rigenera la tabella di §2.2 da
  `work/boot/SLES_542.03`.
- `tools/env_switches.py` (nuovo): censimento degli switch (§3). Verificato: 139 switch, i conteggi sono quelli citati
  sopra.
- Nessuna rimozione: le parti morte sono in file che compilano nel runtime. Vanno tolte con una build e una run di
  verifica, fuori dai file GS.

---

## 4. Undici giocatori umani per squadra

### 4.1 Come funziona oggi [D, F; analisi di questa sessione sul C sollevato di `ext/pes6decomp`]

```
libpad/libmtap (8 = 2 porte × 4 slot)
  └─ func_00154550: loop i<8 → record per pad 0x50D4B0 + i·0x58 (raw, edge, held, repeat, 24 byte analogici)
     stato per pad 0x50D8C0 + i·0x140; mappa logico→slot 0x3C73A0; maschera multitap 0x3E9838
game.ovl, ogni tick (chiamato da 0x271BA0):
  ├─ 0x99DCB0: loop <8 → "controller virtuale" per pad 0xCB62B0 + pad·0x18 (4 maschere di tasti dopo la
  │            configurazione dei tasti 0x2B9280, 6 byte analogici a +0x10)
  └─ 0x99EDE0: loop <8 → stick sinistro 0xCB6390 + pad·4 (angolo u16, intensità 0..8, ottante), destro 0xCB6370
per giocatore: 0xACFAB0 → 0xAD0720 (assegna il cursore, scrive +0x47) → salto in tabella 0xCAB3E0:
  modo 1..8 → 0x99E470 (umano sul pad modo−1)   modo 9/10 → 0x96F290 (AI)   0 → selezione AI/umano
0x99E470 / 0x99EAE0 / 0x2AE740 / 0xB2A080 scrivono l'INTENTO del giocatore:
  +0xB0/+0xB4/+0xB8 tasti e direzioni, +0xFC/+0xFE angoli degli stick, +0x100/+0x101 intensità
L'AI (0x96F290) azzera +0xB0/+0xB4 e scrive lo stesso intento al livello di azione [I].
```

- **Punto chiave:** umano e AI convergono sull'**intento per giocatore** (+0xB0…+0x101, nella tabella da 0x240 a
  0x58E5B0). Il resto del gioco (azioni, animazioni, fisica) non sa chi c'è dietro.
- **Dove sta il limite di 8:**
  - i loop `<8` in 0x154550, 0x99DCB0, 0x99EDE0, 0xAD0720 (righe ~38 e ~104 del C sollevato);
  - i controlli `+0x47 < 8` in 0x99E470, 0xA06F90, 0xA6FCB0, 0x9F2940, 0xB2A080;
  - le tabelle per pad 0xCB62B0/0xCB6370/0xCB6390, le impostazioni per pad 0x591970 (8 × 0x24) e i cursori 0x592800
    (8 × 0x28);
  - nei menu, `Pes6PadAssign` 0x3AA200 (8 × 0x34);
  - il valore 8 in +0x47 significa "AI".

### 4.2 Cosa servirebbe (piano)

1. **"Un giocatore fisso per pad", fino a 8 umani (1–2 giorni).**
   - Hook su 0xAD0720 (override in `game.ovl` all'attivazione, §3.2). Per i giocatori bloccati restituisce `pad+1`
     e scrive +0x47; per gli altri lascia fare al gioco.
   - Non cambia nessuna tabella. Verifica: script pad a 8 controller (`mp_ml_8pads.txt`) e dump dello stato
     (`PES6_STATE_DUMP`): +0x47 non cambia mai.
2. **Più di 8 umani (1–2 settimane).** Si sostituisce 0x99E470 (218 righe sollevate, il candidato perfetto per la
   "decompilazione graduale") e i suoi fratelli 0x99EAE0, 0x2AE740 e 0xB2A080 con versioni C++.
   - Le versioni nuove leggono l'input da una **tabella host di N controller virtuali** (N ≤ 22), indicizzata per id
     del giocatore, e scrivono lo stesso intento.
   - 0xAD0720 sostituita restituisce sempre il "modo umano" per i giocatori assegnati.
   - Ai lettori che richiedono `pad < 8` (0xA06F90, 0xA6FCB0, 0x9F2940: impostazioni per pad a 0x591970) si passa
     un indice ombra in 0..7 con impostazioni condivise [I: da controllare cosa contengono quelle impostazioni].
   - Verifica differenziale: con N ≤ 8 la versione C++ deve produrre lo stesso intento dell'originale, frame per frame.
3. **Regole di gioco per il "Pro Clubs":**
   - chi batte calci piazzati e rimesse (oggi il gioco sposta il cursore sul battitore);
   - il portiere;
   - le sostituzioni (il giocatore umano esce dal campo).
   - Servono decisioni di design e altri hook (gli altri valori di modo in 0xACFAB0, es. 11 = specchio di +0xB4).
4. **Assegnazione fuori dai menu del gioco:** il launcher o un pannello nostro scrive la mappa umano→giocatore. I menu
   di PES6 restano a 8 pad.
5. **Input fisici:** con l'online gli umani sono remoti (§5), quindi la tabella host la riempie il netplay e non
   servono 22 pad su una macchina. In locale `PS2X_PAD_SOURCE=gc` vede più di 8 controller [?].

**Rischi:**
- un AI che "riprende" un giocatore umano in situazioni speciali (rigori, esultanze, cutscene): il modo 14 passa da un
  puntatore indiretto 0x5E3944;
- la modalità 5 (online) ha già hook propri nel blocco 0x5E3810–0x5E3950;
- la stamina e il morale dei giocatori umani (AI tattica di squadra) non sono toccati.

---

## 5. Online

### 5.1 Strada A: il netcode originale ricompilato

Dati (analisi di questa sessione; `ext/pes6decomp/docs/overlays.md`, stringhe degli overlay):

| Immagine | Ruolo |
|---|---|
| `netlib.ovl` (0x802800, 540 KB, 2.249 funzioni) | client della lobby (`pes6gate-e2.winning-eleven.net`), trasporto, pacchetti da 0x480 B, chat |
| `lobby.ovl` (0x930000, **stessa base di `game.ovl`**) | UI e flusso di lobby, stanze, cup, ranking, client HTTP (`WinningEleven10/1.00 (KONAMI)`) |
| `connect.ovl` | DNAS2 (`sceDNAS2Init`), STUN `we9stun.winning-eleven.net`, `BWNETCNF` sulla memory card, lancia `NTGUI2EU.ELF` |
| `https.ovl` | SSL + DNAS2, **codice cifrato o generato a run time** (393 target errati), non ricompilabile |
| IOP | DEV9, SMAP, AVETCP, AVEPPP, AVEDHCP, NETCNF, BSDSOCKI, DNAS300.IMG |

In partita `netlib` resta residente: `game.ovl` fa 251 chiamate nel suo range. Il modo 5 aggancia 0x5E3810–0x5E3950
(input remoto [I]). Il modello di sincronizzazione (lockstep sugli input o stato) **non è noto** [?]; la presenza di
STUN suggerisce P2P [I].

**Cosa servirebbe:**
- emulare DEV9/SMAP o fare HLE dello strato socket;
- aggirare DNAS (codice non ricompilabile);
- riscrivere da zero un server di lobby per un protocollo binario non documentato;
- collegare 5 overlay;
- capire il protocollo di partita.

Anche fatto tutto questo resteremmo a 2 console, senza 22 umani e senza controllo sulla latenza. **Sconsigliata**;
l'unico valore è storico. Il codice di `netlib` resta utile come riferimento (es. come il gioco tratta la pausa online).

### 5.2 Strada B: netplay a input deterministico (consigliata)

**Principio:** il gioco ricompilato è una funzione di (stato iniziale, input per vblank). Ogni peer esegue tutta la
partita e la rete trasporta solo l'input: per oggi i pad 0..7, domani la tabella dei controller virtuali di §4.

**Determinismo, cosa si sa:**
- **[F]** Due run ×1 con `PS2X_LOCKSTEP=1` sono identiche bit per bit dai menu al calcio d'inizio (`NEURAL_UPSCALE.md`
  §7).
- **[F]** Le run lunghe divergono intorno al vblank 7200–8000 se non ci sono fermate frequenti (`GS_VULKAN.md`). Le run
  headless intere differiscono tra loro (`MEMORY_MAP.md`).
- **Causa [I, documentata]:** l'IOP (letture CD, completion SIF RPC, thread IOP) avanza in tempo host. Più lavoro IOP
  per vblank porta il gioco su un altro ramo. La correzione è pianificata: completion a scadenze in cicli guest
  nell'`EeScheduler` (`m_deadlines`).
- **Altre fonti da chiudere:**
  - `PS2X_REALTIME` (il tempo guest che segue l'orologio host) va **spento** in netplay: il tempo guest avanza solo a
    vblank confermati, e l'audio usa il resampling che esiste già;
  - l'SPU2 (IRQ) [?];
  - i read-back del GS: oggi riguardano solo il freeze frame; il CPU backend e Metal sono identici byte per byte;
  - il thread VU1 opzionale: esatto per costruzione.
- **Tra macchine diverse:** stesso binario e stessa architettura (arm64). Va controllato `-ffp-contract=off` sul codice
  generato, perché le FMA cambiano i bit. x86 contro arm64 ha già differenze documentate: all'inizio, netplay solo tra
  Mac.

**Lockstep o rollback:**

| | Lockstep con ritardo di input | Rollback |
|---|---|---|
| Requisito | determinismo | determinismo + **salvataggio e ripristino completo dello stato** (32 MB RDRAM, scratchpad, VU0/VU1, 4 MB GS, IOP 2 MB, SPU2 2 MB, stato degli oggetti emulati, code Metal) + **risimulazione più veloce del tempo reale** |
| Oggi | fattibile | il thread di gioco è già saturo in partita (§1): non c'è margine per risimulare 3–6 frame a vblank |
| Latenza | ritardo fisso di 2–4 vblank (40–80 ms) più metà RTT; accettabile per un calcio cooperativo su LAN o in regione | nascosta |
| Topologia | stella: host + client; l'host combina e ridistribuisce l'input per vblank | idem |

**Proposta:** prima il lockstep. Il rollback si rivaluta quando esiste una modalità "solo logica" (GS e VU1 spenti
durante la risimulazione), che però richiede di sapere che la logica non legge risultati di VU1/GS (`GIF_STAT`,
read-back) [?].

**Pezzi necessari:**
1. tempo guest guidato solo dai vblank confermati;
2. completion IOP/CD in tempo guest;
3. pacchetto di input per vblank: 8–22 controller × (16 bit di tasti + 4 byte di stick + pressioni), meno di
   100 B/vblank;
4. sincronizzazione di `mc0` all'avvio con verifica dell'hash (TODO "Shared Master League");
5. **rilevamento di desync**: hash dello stato della partita da `pes6::readState` (posizioni, palla, orologio) ogni N
   vblank, scambiato tra i peer, più l'hash dell'RDRAM a richiesta per localizzare la divergenza;
6. UDP con ritrasmissione dell'input (finestra scorrevole), poi NAT traversal o relay.

**Verifica senza rete (il primo passo):** due istanze headless sulla stessa macchina con lo stesso script pad, input
consegnato a vblank fissi e hash di stato a ogni frame. Una partita intera senza divergenze.

---

## 6. Roadmap ordinata

Passi piccoli e verificabili. Le stime sono per un agente-sviluppatore, su un M3 non carico. Nessun passo tocca il GS se
non dove è scritto; quelli marcati GS vanno concordati con l'agente che ci lavora.

| # | Passo | Verifica | Stima | Rischio |
|---|---|---|---|---|
| 1 | **Pulizia senza effetti**: togliere `CHECK_PART`, `SKIP_ENTRANCE=flag`, `WATCH_S2`, `WATCH_LOOP`, la build subset; registro degli hook concatenati e tabella degli override negli overlay (§3) | build + run fino alla partita, log `[pes6] override` invariati, hash dei frame menu uguali | 1–2 g | basso |
| 2 | **Determinismo**: completion IOP/CD a scadenze guest; modalità `PS2X_NETSIM` con tempo solo a vblank | 2 run headless della stessa partita intera: hash `readState` identici a ogni frame | 3–5 g | medio: tocca scheduler e IOP; possibili stalli del boot |
| 3 | **Lockstep locale**: 2 istanze, input scambiato via socket locale, hash scambiati | partita intera senza desync; desync provocato apposta e rilevato | 3–4 g | medio |
| 4 | **R0 attribuzione** (§2.4) | censimento per oggetto su `match_wide` / `closeup` | 2–3 g | basso (una riga nel recorder: concordare) |
| 5 | **R2 VU1 funzionale**, kernel per kernel. **5a fatto** (`PS2X_VU1_MODE=fast`, −10% tempo VU, 0 differenze); **5b**: schedulazione statica per blocco nel codice AOT (§2.5) | `PS2X_VU1_VERIFY` a 0 differenze su menu, entrance e partita; profilo: VU1 dal 61% a meno del 15% | 3–5 g (5b) | medio: il codice conta sulle latenze (Q, flag), l'orologio va calcolato esatto a compile time |
| 6 | **Giocatore fisso per pad** (fino a 8, §4.2.1) | dump `+0x47` costante per 2 tempi; partita giocabile | 1–2 g | basso |
| 7 | **Netplay LAN, 2 Mac**, lockstep, 8 pad | partita intera tra due Mac, ritardo 3 vblank, 0 desync | 1–2 sett. | medio: FP tra build diverse, NAT |
| 8 | **22 umani**: 0x99E470 & co. in C++ + tabella di controller virtuali | differenziale con N ≤ 8, poi 11 contro 11 con script pad | 1–2 sett. | medio-alto: calci piazzati, cutscene, modo 14 |
| 9 | **R3 palla nativa** (livello A) | `gs_replay` emulato contro nativo, differenze solo sulla palla | 1 sett. | medio: formato dei vertici, frontend GS (concordare) |
| 10 | **R1 HUD su layer** + **R4 giocatori** e **R5 campo** in Metal (dopo il fast renderer, passo 2) | oracolo del fast renderer + confronto per oggetto | 4–6 sett. | alto: compositing e depth, ordine con oggetti trasparenti (rete, folla) |
| 11 | **R6** stadio; GS spento in partita; interpolazione a 50/60 Hz dallo stato | partita completa senza GS emulato | 3+ sett. | alto |
| 12 | Rollback (eventuale) | risimulazione di 4 frame in meno di 10 ms | da valutare dopo il 5 | alto |

I passi 2–3 e 4–5 sono indipendenti tra loro e dal lavoro sul GS, quindi possono procedere in parallelo. Il 6 è un
risultato visibile subito. Il 7 e l'8 si sommano: l'host netplay riempie la tabella di controller virtuali del passo 8,
quindi "11 contro 11 online" è la composizione dei due, non un terzo progetto.

## 7. Piano efficienza: dimezzare i Mcicli per immagine (26/11)

**Obiettivo.** Meno lavoro per immagine, non un picco più alto.
- Dal vivo, dopo ~130 s macOS passa in "fair" e la CPU scende a ~2,5 GHz; la partita va a ~33 img/s.
- Per tenere 50 img/s a 2,5 GHz il thread più carico (il worker VIF1/VU1/GS) deve stare sotto ~50 Mcicli per immagine.
- ARMSX2 sta a ~17 Mcicli per immagine.

**Profilo di partenza.** Partita, nuovi default (thread, VU1 fast, renderer fast), al tetto di 50 img/s, `prof.sh`,
`runs/pr_x1` e `pr_x2`:

| | Mcicli/immagine | core | GHz | W |
|---|---|---|---|---|
| ×1 | 73 | 0,99 | 3,67 | 4,3 |
| ×2 | 78 | 1,07 | 3,68 | 4,75 |

**Ripartizione a ×1**, su 73 Mcicli. La quota di ogni thread è proporzionale ai campioni non in attesa; il worker vale
circa il 63% della CPU.

- **Worker ~46 Mcicli:**
  - VU1 ~27: codice AOT `runf1` 16, `settleAll` 3,9, `runFast` 2,1, `progressXgkick` 1,1, `exactFix` 0,7;
  - azzeramento di 64 KB (`m_xgkick = {}`) a ogni MSCAL e a ogni XGKICK: 1,8;
  - `fesetround` per disegno in `GS::vertexKick`: 1,2;
  - renderer fast lato CPU ~5: `FastRenderer::draw` 3,4, `newBufferWithBytes` a ogni submit 0,85;
  - upload in memoria locale ~3,8: `UploadImage` + `WriteP8`/`WriteP4`;
  - `processVIF1Data` 2.
- **Thread di gioco ~20 Mcicli:**
  - codice EE tradotto 6,2;
  - runtime EE 6, di cui `advanceEeTimers` + `checkpointDue` 3,2;
  - IOP interpretato 4,6;
  - altro 3.
- **Thread principale ~5 Mcicli:** la presentazione a ×1 è ancora sulla CPU (`CopyFrameToHostRgba`,
  `PresentFromLocalMemory`, `ReadCT16S`), anche dopo la composizione ×2 sul GPU.

**Interventi, in ordine di guadagno contro costo.** Ognuno ha A/B con `perf_procstat` a fps uguali e la sua verifica
di esattezza.

| # | Intervento | Guadagno stimato (Mcicli/img a ×1) | Costo | Esattezza |
|---|---|---|---|---|
| 1 | Non azzerare il buffer XGKICK da 64 KB (si legge solo fino a `copiedBytes`/`totalBytes`); azzerare solo i campi | 1,8 | ore | VERIFY |
| 2 | Presentazione ×1 sul GPU (stesso kernel `fast_present_hi` con N=1, più il merge) e niente composizione se la memoria del display non è cambiata | 4–5 | 1 giorno | gs_replay ×1 + hash, async |
| 3 | Buffer di vertici ad anello al posto di `newBufferWithBytes` a ogni submit | 0,8 | ore | gs_replay |
| 4 | `fesetround` una volta per pacchetto: conversione `float(z)` con troncamento esplicito quando il chiamante è in round-toward-zero, così il risultato non cambia | 1,2 | 1 giorno | gs_replay + registrazione dal vivo |
| 5 | Costo fisso VU1 per programma: concatenare i blocchi statici, `settleAll` solo all'uscita, meno lavoro in `runFast`/`exactFix` | 3–4 | 2–3 giorni | VERIFY |
| 6 | `FastRenderer::draw` lato CPU: profilo per riga, poi cache dello stato e meno copie | 1,5–2 | 2 giorni | gs_replay |
| 7 | Upload con swizzle a blocchi NEON (P8/P4/CT32/CT16), come `GSLocalMemory::WriteImage` di PCSX2 | 2–3 | 2–3 giorni | test casuale contro il percorso generico + gs_replay |
| 8 | Timer EE guidati da eventi (`advanceEeTimers`/`checkpointDue` solo alla scadenza) | ~2 | 1–2 giorni | run lunga + hash immagini |
| 9 | **Generatore NEON per i blocchi statici VU1** (vedi sotto) | 8–10 | 1–2 settimane | VERIFY |
| 10 | IOP: prima misurare quanto è attesa (loop di idle); poi idle skip, o HLE dei moduli caldi | 2–3 | da misurare | run lunga + audio |

Somma ~28–33 Mcicli su 73: dimezzare si può solo con quasi tutti gli interventi, compreso il 9. I punti 1–4 sono
economici e si fanno subito; dopo il 5 si rifà il profilo prima di scegliere tra 6, 7 e 9.

**Esito (26/11).** Per decisione dell'utente fatti solo i punti 1–5: il progetto passa al port del rendering nativo,
che rende inutile ottimizzare a fondo VU1 e GS. I risultati sono in `docs/PHASE2_STATUS.md`, sessione 48.
- Il punto 5 ha trovato la causa più grossa: il 20% delle coppie VU1 girava fuori dal codice AOT per copertura
  incompleta.
- I punti 6–10 e il generatore NEON restano qui come riferimento.
- Punti 8 e 10 fatti dopo, in modo esatto (sessione 49, `PHASE2_STATUS.md`):
  - timer EE pigri e cicli sommati per IOP e timer in `checkpointDue`;
  - interprete IOP più leggero: da 78 a 29 cicli per istruzione IOP;
  - thread di gioco −28% di cicli.
  - Idle skip dell'IOP: non c'è niente da saltare. L'85% dei cicli IOP era già saltato a eventi; il resto è
    decodifica ADX vera.

**Generatore NEON per i blocchi statici VU1 e alternative.**
- (a) Emettere i blocchi statici come C++ con registri VF in variabili `float32x4_t` locali. Si caricano all'ingresso
  del blocco e si salvano all'uscita solo quelli vivi. Ogni operazione è inline, senza handler; MAC, status e clip
  sono calcolati in NEON solo dove un'istruzione successiva li legge (analisi di vita dei flag, già nota dal
  `FlagSink`). Il compilatore alloca i registri.
  - Era il tentativo "regioni R1", scartato perché passava ancora dagli handler (più lento).
  - L'oracolo resta VERIFY.
  - Rischio: la semantica PS2 (niente denormali, inf e NaN, clamp) va riprodotta per operazione: c'è già in
    `upFmacV`, da portare inline.
- (b) JIT a runtime stile microVU: nessun vantaggio sull'AOT, i 9 programmi sono noti prima; costo più alto.
- (c) Memoizzazione per input uguali (stesso programma, stessa memoria dati): da misurare con un hash prima di
  scriverla. Probabilmente bassa per i vertici del campo, forse alta per HUD e menu.
- (d) Meno modello di cicli: escluso, il microcodice di PES6 è in software pipelining (§2.2).
- Scelta: (a), dopo il punto 5, che toglie il costo fisso intorno ai blocchi e rende misurabile quanto pesa il solo
  codice dei blocchi.

## Fonti di questa sessione

- **Profilo:** `work/optsave/native_prof/log.txt` (run privata con card copiata; la card dell'utente non è stata
  toccata) e il campione `sample` (scratchpad, non copiato).
- **Microcodice:** `python3 tools/vu1_progmap.py work/boot/SLES_542.03` (con `VU1_SHOW=<addr>,<n>` per il listato).
- **Controlli e rete:** il C sollevato in `ext/pes6decomp/nonmatching/{main,game,netlib}/` per le funzioni citate. I
  nomi `Pes6*` sono descrittivi di pes6decomp, non simboli originali.
