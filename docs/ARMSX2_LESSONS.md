# Cosa imparare da ARMSX2 (PCSX2 ARM64) — studio del 25-26/11/2026

Solo lettura del codice: nessuna build, nessuno script e nessun emulatore lanciati, nessun file del runtime toccato.
Sorgente: `~/Projects/_esterni/armsx2-src` (clone shallow di github.com/ARMSX2/ARMSX2, commit `d4fe08fa`, 25/11/2026).
I percorsi sotto sono relativi a `armsx2-src/pcsx2/` se non indicato altrimenti; i nostri sono relativi a
`ext/PS2Recomp/ps2xRuntime/`. Legenda: **[E]** esatto (stesso comportamento visibile al guest, verificabile con
`PS2X_VU1_VERIFY`/`gs_replay`); **[H]** hack di timing o approssimazione (solo opzionale).

## 0. Classifica (guadagno atteso sul thread di gioco × facilità)

| # | Idea | Tipo | Guadagno atteso | Costo |
|---|---|---|---|---|
| 1 | **Togliere le attese `gif-reg` di `PS2X_VU1_THREAD`** (§1.3): niente sync sulle scritture a GIF_STAT, GIF_MODE/CTRL accodati, M3P calcolato sull'EE con una scansione esatta dei VIFcode | E | il più alto: oggi l'EE aspetta il worker per il 65-77% del tempo | 0,5-1 giorno |
| 2 | **PATH3 (GIF DMA) accodato al worker** invece di `sync(R_GIF_DMA)` (§1.4) | E | medio, dipende da quanti upload texture per frame | 1-2 giorni |
| 3 | **VU1 AOT "a regioni"** in stile vu-aot di ARMSX2, più i blocchi specializzati per stato della pipeline di microVU (§2) | E | alto (è il 61% del thread), si somma alle tappe 1-4 | 1-2 settimane |
| 4 | **Flag MAC in NEON con un solo ADDV** (§2.3) | E | qualche punto di VU1 | 1 giorno |
| 5 | GS front end: TEX0 mascherato, decisione CLUT anticipata, vertex kick NEON TBL, coda "back thread" (§4) | E | fino all'8% (quel lavoro va sul worker se THREAD=1) | 2-5 giorni |
| 6 | Contatore di cicli "delta al prossimo evento" e test degli eventi con guardia (§3.1) | E | 1-2% (`advanceEeTimers` + `checkpointDue`) | 1 giorno |
| 7 | IOP su un thread separato con watermark (§3.2) | H (non deterministico) | ~6% | settimane; va contro determinismo e netplay |
| 8 | Wait loop, `INTC_STAT` hack, EE cycle rate, cycle stealing di MTVU (§3.3) | H | ~0 per noi: il thread è saturo e non fa polling a vuoto | — |

PES6 non ha **nessun game fix** nel GameIndex (§5). Quindi PCSX2 non conosce trucchi specifici per questo gioco.

---

## 1. MTVU (VU1 su un thread separato)

### 1.1 Com'è fatto
- **Il ring** è di 16 MB, lock-free, con un produttore (l'EE) e un consumatore (`MTVU.h:19-31`, `MTVU.cpp:133-208`).
  - Contiene solo 7 tipi di evento (`MTVU.cpp:22-32`): esecuzione di un programma VU, scrittura in micro-memoria e in
    memoria dati, ROW/COL, `UNPACK`, pacchetto nullo (wrap) e reset.
  - **Il parsing dei VIFcode resta sull'EE**: `Vif_Codes.cpp`, `Vif1_Dma.cpp`. Al worker vanno solo gli unpack
    (`Vif_Unpack.cpp:356-364`) e gli MSCAL (`VU1micro.cpp:49-63` → `ExecuteVU`, `MTVU.cpp:448-472`).
- **Quando l'EE aspetta** (`WaitVU`, `MTVU.cpp:440-446`):
  - letture della memoria VU1 (`Memory.cpp:1000-1027` e `1107-1131`; le scritture invece si accodano, `1038-1094`);
  - letture di ROW/COL del VIF1 (`Vif.cpp:300-335`);
  - `vu1Finish` solo con `INSTANT_VU1` (`VU1micro.cpp:24-33`);
  - ring pieno (`WaitOnSize`, `MTVU.cpp:212-245`, con yield e senza mutex);
  - savestate e pausa (`VMManager.cpp:1113`, `1141`, `2498`).
- **I registri GIF/VIF non aspettano mai MTVU.**
  - GIF_STAT è letto direttamente dalla mappa dell'EE.
  - `MSKPATH3` imposta `gifRegs.stat.M3P` sul thread EE nel momento in cui il VIFcode è parsato (`Vif_Codes.cpp:515-521`).
  - Le scritture a GIF_CTRL/GIF_MODE sono gestite sull'EE (`HwWrite.cpp:94-120`).
  - FLUSH/FLUSHA guardano lo stato dei path sull'EE (`Vif_Codes.cpp:199-245`).
- **PATH1 con "pacchetti finti"** (`Gif_Unit.h:216-232`, `686-699`). A ogni MSCAL l'EE incrementa
  `path1.mtvu.fakePackets` e l'arbitro GIF dell'EE lo consuma subito come pacchetto completo (`Gif_Unit.h:373-381`).
  - Il pacchetto vero lo costruisce il thread VU (`ExecuteGSPacketMTVU`/`FinishGSPacketMTVU`, `Gif_Unit.h:479-534`).
  - **L'ordine PATH1/PATH2/PATH3 lo fa rispettare il thread GS, non l'EE.** Nel ring MTGS c'è un segnaposto
    `MTVUGSPacket` e MTGS si blocca su `semaXGkick` finché il VU non ha finito quel programma (`MTGS.cpp:556-563`).
    L'EE non aspetta mai per l'ordine.
- **SIGNAL/FINISH/LABEL** emessi da PATH1 sul thread VU diventano bit atomici (`Gif_Unit.cpp:99-136`). L'EE li applica
  al suo prossimo event test (`Get_MTVUChanges`, `MTVU.h:82-92`, `MTVU.cpp:361-428`), quindi in ritardo [H].
- **VPU-STAT "busy"** è stimato con la media dei cicli degli ultimi 4 programmi (`MTVU.cpp:350-359`, `461-471`) [H].
  C'è anche lo "stealing" di cicli EE (`EECycleSkip`, `MTVU.cpp:461-464`) [H].

### 1.2 Cosa rompe
67 voci del GameIndex hanno `mtvu: 0` (`bin/resources/GameIndex.yaml`).
- Il motivo più comune (22) è il **T-bit**: la stop/interrupt arriva in ritardo, e `vu1ExecMicro` dice esplicitamente
  "let games YOLO it" (`VU1micro.cpp:52-61`).
- Seguono il frame rate dimezzato (5 voci, VPU-STAT stimato) e texture o grafica corrotte (letture della memoria VU,
  ordine dei path).

Il nostro `PS2X_VU1_THREAD` è più conservativo e **esatto per costruzione**:
- il VU1 gira a tempo guest zero;
- ogni punto di osservazione fa sync;
- con D/T attivi in FBRST il kick è sincrono (`ps2_vif1_async.h:14-15`).

Il prezzo è che i sync sono troppi.

### 1.3 Perché noi aspettiamo su `gif-reg`, e come toglierlo [E]

Differenza chiave: **noi mettiamo sul worker anche il parsing VIF1 e l'arbitro GIF.** Quindi lo stato che PCSX2
tiene sull'EE (M3P, GIF_MODE/CTRL) da noi è "del worker". Le cause, in `src/lib/ps2_memory.cpp:748-770`:

1. **Ogni scrittura nel range 0x10003000-0x100030FF fa sync** (`if (write || ...)`, riga 755). PES6 fa
   read-modify-write di **GIF_STAT** (`*(s32*)0x10003020 |= 4` e `&= ~4`) nella coda DMA delle texture:
   - `ext/pes6decomp/src/game/graphics/texture/unit_00140F40/func_00144B50.c:16`;
   - `ext/pes6decomp/nonmatching/main/func_00144A90.c:38`.

   In hardware GIF_STAT è di sola lettura. Da noi i bit 0-3 si ricompongono comunque in lettura (`ps2_memory.cpp:2595-2609`).
   Con 2 chiamate per frame a 25 frame/s si ha ~50 sync/s, cioè le **80-100 attese ogni 2 s** misurate. Ogni attesa
   svuota la coda del frame (~15 ms). **Ipotesi forte, da confermare** con un contatore per indirizzo e direzione in
   `[vif1:async]`.
   - **Fix:** una scrittura a 0x10003020 non fa sync. Va scartata (hardware) oppure, per restare identici al runtime
     attuale, salvata in un'ombra lato EE. Prima va controllato che il worker non scriva `m_ioRegisters[GIF_STAT]`
     (righe 476 e 1872: slot di GIF_STAT in cache per `advanceEeTimers`).
2. **GIF_MODE/GIF_CTRL scritti:** invece del sync, si accoda un job "scrittura registro GIF" nello stesso ordine dei
   kick. Le letture rispondono già dalla mappa EE. Il risultato è esatto, perché l'unico osservatore dello stato del
   worker è il worker stesso.
3. **Lettura di GIF_STAT con `g_maskPending`:** l'euristica `ps2_vif1_async.cpp:229-233` segna come MSKPATH3
   **qualsiasi parola** con byte alto 0x06/0x86, dati di UNPACK compresi, quindi ha molti falsi positivi. Al suo posto
   va fatto quello che fa PCSX2: **percorrere i VIFcode sull'EE in `enqueue`**, saltando i payload di
   UNPACK/MPG/DIRECT/DIRECTHL/STMASK/STROW/STCOL, e calcolare il valore **finale** di M3P del kick.
   - Siccome il kick si completa a tempo guest zero, quel valore è esattamente ciò che il guest vedrà dopo lo store su
     D1_CHCR.
   - GIF_STAT.M3P risponde dall'ombra EE senza attese.
   - Fallback al sync attuale se la scansione incontra un VIFcode con bit i (stallo e interrupt), un comando
     sconosciuto o un kick spezzato su più job.
   - Il costo è una passata sui soli header, trascurabile rispetto al `memcpy` del job.

Verifica: `PS2X_VU1_VERIFY=1` + `PS2X_GS_VERIFY` + `gs_replay` con THREAD=1, e `[vif1:async]` prima e dopo.
Atteso: le attese EE dal 65-77% a pochi punti, e il thread di gioco libero di sovrapporsi davvero al worker.

### 1.4 PATH3 senza sync [E]
Oggi `tryProcessNativeGifImageUploadChain`/`...PackedChain` fanno `sync(R_GIF_DMA)` (`ps2_memory.cpp:2255`, `2448`),
perché PATH3 deve seguire i PATH1/2 in coda. PCSX2 risolve l'ordine nel consumatore (segnaposto + `semaXGkick`,
§1.1).

Da noi `Job::gifBuffers` esiste già (`ps2_vif1_async.h`). Basta accodare la catena GIF come job e calcolare sull'EE
gli effetti visibili (D_STAT.CIS2, CHCR.STR, MADR/TADR), come si fa già nel percorso sincrono. Unica condizione: che
lo stato che decide l'accettazione di PATH3 (M3P/M3R) sia l'ombra EE del §1.3, punto 3.

### 1.5 Da non copiare
VPU-STAT stimato, cycle stealing, SIGNAL/FINISH in ritardo, T-bit "YOLO": sono tutti [H]. Il nostro modello a tempo
guest zero non ne ha bisogno.

---

## 2. microVU ARM64 e vu-aot: il timing della pipeline senza un modello per ciclo

### 2.1 Come fa microVU
- **Lo stato della pipeline è una chiave di compilazione.** `microRegInfo` (`x86/microVU_IR.h:22-56`, 96 byte) contiene:
  - i cicli residui di ogni lane VF (4 bit) e di ogni VI;
  - `q`, `p`, `xgkick`, `flagInfo`, `viBackUp`, `blockType`.

  Il compilatore simula issue, stalli e latenze **a compile time**: `analyzeQreg/Preg` (`x86/microVU_Analyze.inl:131-151`),
  `mVUincCycles` e `mVUsetCycles` (`arm64/microVU_Compile-arm64.inl:155-260`). Q e P sono doppi registri che si
  scambiano (`incQ`/`incP`, righe 129-130).
- **Un blocco per ogni stato d'ingresso.** Ogni PC ha una lista di blocchi e ognuno è compilato per un `pState`
  (`x86/microVU.h:175-249`). Per i branch diretti, lo stato di uscita del predecessore sceglie la variante del
  successore *a compile time*, quindi a runtime non c'è nessun controllo di readiness. Solo JR/JALR cercano per stato
  (`pStateEnd`, `arm64/microVU_Branch-arm64.inl:382`, `985`; `microVU_IR.h:70-76`).
- **Flag.** Ci sono 4 istanze di status/MAC/clip, assegnate al lettore a compile time. Un lookahead di 4 istruzioni nei
  successori (`_mVUflagPass`/`mVUsetFlagInfo`, `arm64/microVU_Compile-arm64.inl:270-430`) decide quali aggiornamenti
  di flag eliminare e quando serve un "exact match" dello stato.
- **Le approssimazioni [H]:**
  - la "quick search" confronta solo `quick64` e **ignora le latenze VF/VI** quando non serve l'exact match
    (`x86/microVU.h:232-248`);
  - con `mVUsFlagHack` ignora anche i MAC in ingresso;
  - `mVUoptimizePipeState` collassa 1→0 e azzera R (`microVU_Compile-arm64.inl:136-151`);
  - XGKICK e i gamefix `VUSyncHack`/`XGKickHack`.

  Per PES6 sono proprio i casi che contano (MULq a 1-2 coppie dal DIV, FCAND a 4 da CLIP, stalli nell'1-3% delle
  coppie). **microVU non è esatto per ciclo, e non va copiato così com'è.**

### 2.2 Cosa si può prendere restando esatti
1. **Varianti per stato invece della guardia** (§2.5 della roadmap, tappe 1-4).
   - Il nostro generatore sa già simulare i blocchi. Può propagare lo **stato esatto completo** (tutte le lane, la
     FIFO dei flag, Q/P con il ciclo) da un blocco al successore diretto e compilare il successore per quello stato.
   - Si usa la chiave piena di microVU (`compareState`), non la quick search.
   - Gli ingressi da JR/JALR o dall'inizio del programma restano guardati, con fallback a `P_`/`U_`.
   - Le varianti per PC sono poche (9 programmi; microVU lo dimostra su giochi molto più vari).
   - Toglie le guardie (oggi falliscono il 3%) e soprattutto permette il collegamento diretto tra blocchi.
2. **Regioni, come vu-aot di ARMSX2.**
   - `arm64/vuaot/VuAotRegion.h:6-27`: un insieme di blocchi collegati da branch diretti diventa una regione. VF/ACC
     più usati stanno in registri NEON, VI e flag in registri generali, contatore di cicli e base della memoria VU in
     registro. Lo stato si scrive solo alle uscite.
   - `VuAotPipe.h:6-15`: la loro analisi è un port fedele della prima passata di microVU, controllata contro microVU
     con `pcsx2-vurunner --vuaot-ir`. È la stessa filosofia del nostro `PS2X_VU1_VERIFY`.
   - Per noi, in C++ AOT: emettere ogni programma (o regione) come **una funzione** con variabili locali per
     VF/VI/flag/ciclo, `goto` tra le etichette dei blocchi, e scrittura nel `Ctx` solo a uscite, XGKICK e budget.
     clang alloca i registri. È la naturale continuazione della tappa 5 ("una sola copia del codice") e si verifica
     con lo stesso `PS2X_VU1_VERIFY`, cicli compresi.
3. **Lookahead dei flag nei successori** (`_mVUflagPass`): estende la nostra tappa 3 (FlagSink) oltre la fine del
   blocco, eliminando gli aggiornamenti di flag che nessun lettore entro 4 coppie può vedere. È esatto se il lookahead
   segue tutti i successori possibili e tratta JR come "legge tutto" (`microVU_Compile-arm64.inl:285-291`).

### 2.3 Flag MAC in NEON con un solo ADDV [E]
`arm64/microVU_Flags-arm64.inl:9-19`, `94-101`: segno e zero vengono fusi con SLI in un solo registro, poi un AND con
un vettore di pesi scelto a compile time e un `ADDV` danno il MAC a 8 bit. Il vettore di pesi assorbe anche la
maschera xyzw e lo shift. Il commento misura il vecchio impacchettamento al **29% del tempo VU1** in God of War II.

Da noi si fa con gli intrinsics (`vcltzq_f32`, `vceqzq_f32`, `vsliq_n_u32`, `vandq_u32`, `vaddvq_u32`) in `upFmacV`
(`ps2_vu1_fast.cpp`). Va controllato bit per bit, anche U/O, che il codice ARMSX2 tratta come lane in più
(righe 29-32).

### 2.4 Altro
- `microVU_Divtrace.*` e `ee_divtrace.*` sono tracce di DIV/RSQRT usate per validare l'esattezza: utili come idea per
  i test dei nostri `loFdivDirect`.
- Il fast-forward degli spin del VU0 (`microVU_Compile-arm64.inl:462`) è [H] e non serve: PES usa il VU0 solo per il morph.

---

## 3. EE e IOP

### 3.1 Esatti e facili
- **Delta di cicli in un registro.** Il registro x25 contiene `cycle - nextEventCycle`. Ogni coda di blocco è una sola
  add con flag più `B.ge`, senza caricare `nextEventCycle` (`arm64/iR5900-arm64.h:31-45`).
  - Da noi `checkpointDue` (0,8%) e `advanceEeTimers` (1,3%) possono diventare un solo contatore "cicli al prossimo
    evento", ricalcolato solo quando cambia un timer o un evento.
- **Event test con guardia.**
  - `cpuIntcDmacCausePending` (`R5900.cpp:280-284`) chiama INTC/DMAC solo se esiste una causa non mascherata;
  - `cpuTestIntsAfterStatusChange` (`R5900.cpp:711-731`) fa il test dopo MTC0/EI/ERET solo se c'è qualcosa pendente.
- **BC0F/BC0T inline** (`arm64/iCOP0-arm64.cpp:20-46`), utile se i nostri `img_*` passano da un helper.

### 3.2 IOP su un thread [H]
Il codice sta in `IopThread/` (~6k righe), con `Speedhacks.iopThread` (`Config.h:1429`).
- L'EE pubblica un watermark e l'IOP gira fino a lì.
- L'EE aspetta solo se è avanti più di L cicli. L vale `8*3072` nel caso stretto e un frame di default
  (`IopThread/IopThreadMode.h:30-70`).
- Le code sono stampate col ciclo.
- Gli effetti IOP→EE arrivano in ritardo variabile, quindi è **non deterministico**: contrasta con il piano lockstep e
  netplay (`NATIVE_ROADMAP.md` §5).
- Una variante deterministica, con consegna sempre a stamp+L fisso, sarebbe ancora un cambio di timing [H]. Vale il 6%
  del thread: da tenere per dopo il VU1.

### 3.3 Hack che non servono a noi
- **WaitLoop** (`arm64/iR5900-arm64.cpp:2155-2171`, `5233-5300`) e loop di timeout (`4700-4768`): servono a saltare
  il polling a vuoto.
- **`INTC_STAT` hack** (`HwRead.cpp:16-22`, `Memory.cpp:1215`).
- **EE cycle rate**, statico e dinamico (`EECycleRate*.h`, `EECycleRateController.h:13-130`, `iR5900-arm64.cpp:1018-1040`).

Sono tutti [H], e il nostro thread in partita non fa attese a vuoto (nessun paced sleep). Il governor stesso rifiuta
di agire quando il limite è il VU.

---

## 4. GS hardware renderer

Cosa c'è in ARMSX2 e non da noi (tutto [E] salvo dove indicato):
- **Coda front/back** (`GS/GSBackQueue.h`, `GSState.cpp:873-960`):
  - il front fa parse GIF, vertex kick e decisione di flush; il back fa local memory, texture cache e draw;
  - i record di draw portano solo i blocchi di env cambiati (delta) e scambiano i buffer di vertici senza copia.
  - È il modello per "togliere `Submit`/`LoadClut` dal thread che alimenta il GS" (roadmap §1.4 punto 2). Con THREAD=1
    diventerebbe un terzo thread: worker VIF1/VU1/front GS → back GS/Metal.
  - In ARMSX2 è spento di default e solo per Vulkan (`GS/Renderers/Common/GSBackThreadPolicy.h:55-62`).
- **TEX0 senza flush** se i campi mascherati non cambiano (`GSState.cpp:3202-3250`), più la decisione CLUT anticipata
  (`GSClut.cpp:159-211`, `WriteTest`). Va confrontata con `LoadClut` (1,6%) e `hazardLocked` (1,0%).
- **Vertex kick fuso NEON TBL** (`GS/GSVertexKick.h:67-155`): una sola TBL per qword STQ/RGBAQ/XYZF2, con le maschere
  Z24/F gratis. Il min/max dei vertici si accumula all'emissione e salta `FindMinMax`. Va confrontato con `GS::vertexKick` (0,9%).
- **Memo degli hash delle texture** legato a un contatore di scritture della local memory (`GS/Renderers/HW/GSTextureCache.h:633-645`).
- **Metal** (`GS/Renderers/Metal/GSDeviceMTL.mm`):
  - framebuffer fetch che ordina le sovrapposizioni (1379-1393), come facciamo già;
  - riuso dell'encoder se i target non cambiano (471-481);
  - upload su ring condiviso (127-210);
  - **"spin" del GPU per tenerne alta la frequenza** (330-400). Non tocca la CPU, ma può ridurre i GPU ms su M3 [E,
    da misurare].
- [H] Draw buffering (`UserHacks_DrawBuffering`) e readback asincrono con ombra vecchia di alcuni frame
  (`MTGS.cpp:~330`): non vanno presi.

---

## 5. Game fix per PES6 e Winning Eleven
- `SLES-54203` (PES6 PAL-E) è in `bin/resources/GameIndex.yaml:26046` **senza alcun fix**. Lo stesso vale per
  SLES-54204/54360/54361/54362/54447, la demo SLED-54445 e i Winning Eleven 10 J/K (SLPM, SLKA-25153).
  - Nessuna delle 115 voci PES/WE ha `gameFixes`, `speedHacks`, `clampModes` o `roundModes`, verificato con uno script.
- Altri giochi di calcio usano solo correzioni di upscaling (`halfPixelOffset`, `nativeScaling`), irrilevanti per noi.
- Conclusione: con PCSX2 PES6 funziona senza eccezioni, MTVU compreso. Il nostro problema non è di compatibilità ma
  di sincronizzazione (§1.3).

---

## 6. Licenza e dove copieremmo codice
- I file di PCSX2 e ARMSX2 sono `GPL-3.0+` (header SPDX; alcuni file ARM64 sono "yaps2 Dev Team" o "ARMSX2 Dev Team"
  2026, sempre GPL-3.0+). Il nostro patch PS2Recomp è GPL-3.0, quindi si può copiare.
- Se lo facciamo: tenere l'header SPDX e il copyright d'origine nel file e annotarlo in
  `recomp/patches/ps2recomp-local.patch` e nel README.
- Punti in cui copieremmo codice (per il resto si tratta di idee, non di codice):
  - impacchettamento dei flag NEON (`arm64/microVU_Flags-arm64.inl`, §2.3);
  - kernel TBL del vertex kick (`GS/GSVertexKick.h`, §4);
  - eventualmente la logica di `_mVUflagPass` adattata al nostro generatore (§2.2.3).
- Le idee 1, 2 e 6 sono solo di architettura e non richiedono codice copiato.
