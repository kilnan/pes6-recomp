# IOP e audio: cosa c'è sotto, e come toglierlo (fase 3, «Niente PS2 sotto»)

Data: 30/11. Analisi per preparare la fase 3: audio e IOP nativi. Nessuna modifica al comportamento del gioco.

Legenda: **[F]** verificato (codice letto, sonda dal vivo, misura), **[I]** dedotto, **[?]** aperto, **[D]** nome da
`ext/pes6decomp` (`config/symbol_addrs.txt`, `include/pes6/sound_*.h`).

Strumento nuovo: `PES6_IOP_PROBE=1` (`recomp/runtime/pes6_iopprobe.cpp`, spento di default; `PES6_IOP_PROBE_LOG=<n>`
chiamate loggate per tipo, default 3). Avvolge 14 funzioni EE sopra i binding già presenti e non scrive mai lo stato del
gioco. Stampa le prime chiamate di ogni tipo e, a fine run, una tabella per scena: chiamate, chiamate per vblank, byte
inviati e ricevuti, chiamante. La tabella esce con la fine normale e con `PS2X_EXIT_AT_VB`, non con `PS2X_BENCH`, che
esce con `_Exit`.

**Le run** sono headless, deterministiche (`PS2X_DETERMINISTIC=1`), con lo script `mc_to_match_noentrance.txt`, intro
ed entrata saltate, SPU2 emulato con uscita solo su WAV:

| run | cosa | finestra |
|---|---|---|
| `r3` | sonda, avvio → partita | fino a vb5400 |
| `r1` | `PS2X_IOP_PROF` in partita | vb4400–4900 |
| `r2` | `PS2X_IOP_PROF` nei menu (scena 4) | vb2500–3000 |
| `p1` | `sample` di 7 s in partita | vb4400–4900 |
| `r4` | come `r3` ma senza sonda | fino a vb5400 |

- Cartelle: `work/iopaudio/` (build privata, `build.sh`, `run.sh`, `prof.sh`, log in `runs/`). I WAV erano nello
  scratchpad e sono stati cancellati.
- Linea del tempo delle scene, uguale in tutte le run: 0 vb12–187, 1 vb188, 2 vb222, 3 vb925, 4 vb2065, 5 vb3503,
  9 vb3918, 8 (partita) vb4179.

## 1. Sintesi

- **Cosa gira davvero nell'IOP:** solo tre moduli lavorano, CRI_ADXI.IRX, AUDIO.IRX (Konami) e LIBSD.IRX [F]:
  - in partita: CRI 70%, AUDIO 26%, LIBSD 3% delle istruzioni IOP, ~105.000 istruzioni per vblank;
  - nei menu: ~84.000 istruzioni per vblank con le stesse quote.
  - Gli altri 14 moduli sono caricati ma fermi: pad, multitap, memory card, CD e file sono già HLE lato EE.
- **Correzione a PHASE2_STATUS (sessione 49):** il lavoro di CRI sull'IOP **non è decodifica ADX** [F].
  - L'ADX si decodifica sull'EE: 1 chiamata per vblank in partita, ~40 µs host per vblank, 0,3% dei campioni del
    thread di gioco.
  - Sull'IOP girano il mixer PSM di CRI (a 32 slot) e un raddoppio di frequenza 24 → 48 kHz per interpolazione lineare.
- **Costo oggi** (partita, ×1, `sample`):
  - IOP + SPU2 = **15% del tempo attivo del thread di gioco** (≈3 Mcicli/vblank su 21,5);
  - di cui interprete IOP 8,8% (≈6% è CRI), SPU2 4,8%, kernel e scheduler IOP ~1,5%.
- **Il punto di taglio migliore per CRI è sull'EE, non sull'IOP** [I]:
  - la libreria CRI dell'EE ha già uno strato «renderer» stretto: ~24 funzioni `ADXRNA_*`, ognuna rimanda a una
    `PS2RNA_*`;
  - sotto quello strato tutto il traffico verso l'IOP (DTX/DTR/SJX su SIF DMA) è un protocollo a memoria condivisa,
    senza RPC durante il suono.
- **AUDIO.IRX è il pezzo caro da sostituire.**
  - Il protocollo è semplice: RPC 0x770, un comando di 16 byte per chiamata, 45 comandi diversi visti.
  - Dietro però c'è un driver completo: banche di campioni, voci SPU2 con ADSR, riverbero, un sequencer MIDI.
  - Va fatto per ultimo. Fino ad allora resta interpretato con l'SPU2 emulato.

## 2. Moduli IRX caricati

`_sceSifLoadModule` (0x10E338), 17 moduli, tutti chiamati da 0x10E574. Indirizzi e thread da `PS2X_IOP_TRACE` e
`PS2X_IOP_PROF` [F].

| # | modulo | base IOP | argomenti | server RPC | thread (prio) | chi lo usa davvero |
|---|---|---|---|---|---|---|
| 1 | SIO2MAN | 0x10000 | | | 1 (16) | nessuno: pad e card sono HLE lato EE |
| 2 | MTAPMAN | 0x11000 | | 0x80000900 | 2 (46), 3 (20) | nessuno: libmtap è legata al runtime (`pes6_mtap.cpp`) |
| 3 | PADMAN | 0x12F00 | | 0x80000100, 0x80000101 | 4, 5 (46) | nessuno: libpad è legata al runtime |
| 4 | MCMAN | 0x1CE00 | | | | nessuno |
| 5 | MCSERV | 0x44200 | | 0x80000400 | 6 (104) | nessuno: libmc è legata al runtime (cartella host `mc0/`) |
| 6 | LIBSD | 0x47A00 | | | | CRI e AUDIO (import) |
| 7 | SDRDRV | 0x4D700 | | 0x80000701 | 7 (24) | EE `sceSdRemote`: ~30 comandi all'avvio e al titolo |
| 8 | CRI_ADXI | 0x4F400 | `thpri=39 sdinit=0 spucore=1` | 0x90000200 (DTX) | 8 (39), 12 (48), 13 (39, PSM) | flussi ADX (musica, folla, telecronaca) |
| 9 | USBD | 0x65600 | `dev=10` | | | |
| 10 | USBKEYBD | 0x6BD00 | | 0x80000211 | 11 (21) | l'EE la interroga 0,4–0,9 volte per vblank nelle scene 2/4/5 |
| 11 | CDVDSTM | 0x6E300 | | | | nessuno: `sceCdSt*` sono HLE lato EE |
| 12–16 | DEV9, AVETCP, DEVGLUE, AVEPPP (`debug=0`), AVEDHCP | 0x72F00–0xC3100 | | | | nessuno: l'override 0x10E1C8 risponde «dev9 non trovato» |
| 17 | AUDIO (Konami) | 0xC7400 | | 0x770 | 14 (41), 15 (40) | effetti, jingle, banche SPU2 |

- I moduli 1–16 si caricano a vb12, AUDIO.IRX a vb23. Nessun modulo si carica dopo l'avvio [F].
- Istruzioni per vblank in partita: thread 13 (PSM di CRI) ~70.000, thread 15 (AUDIO) ~31.000, thread 8 (CRI
  principale) ~3.200. Gli altri thread sono a 0 [F].
- AUDIO.IRX è un ELF IRX la cui tabella dei simboli è vuota. objdump non lo riconosce: lo si disassembla dal segmento
  LOAD (offset 0x90, 0xA760 byte). Le stringhe parlano di MIX/REV per core, di trasferimenti di banche («(IOP) = %d
  byte») e di un lettore MIDI («SMF format0:NG format1:OK»).
  - Compilatore: «MW MIPS C Compiler (2.4.1.01)».
  - [I] i jingle sono sequenze MIDI suonate con voci SPU2.

## 3. RPC e DMA tra EE e IOP, per scena

**Come funziona qui una RPC [F]** (`ps2xRuntime/.../Syscalls/RPC.cpp`, `ps2xIOP/.../services/iop_rpc.cpp`):
- `sceSifCallRpc` dall'EE esegue la funzione del server IOP **in modo sincrono**, dentro la chiamata EE
  (`executeGuestFunction`). Copia il buffer di invio nel buffer del server e quello di risposta indietro.
- Dal lato IOP, `sceSifBindRpc`, `sceSifCallRpc` e `sceSifGetOtherData` sono stub che restituiscono 0. Nessun modulo
  del gioco li usa in partita: zero import sifcmd nella finestra.
- I dati IOP → EE passano solo per `sceSifSetDma` lato IOP (sifman:7), 2 volte per vblank.

**Server usati dall'EE** (tabella di `r3`; «/vb» = chiamate per vblank nella scena):

| sid | modulo | funzioni (fno) | quando | frequenza |
|---|---|---|---|---|
| 0x770 | AUDIO.IRX | `fno = comando \| 0x00200000`; invio 16 byte (comando, 3 argomenti), risposta 16 byte | sempre | avvio 169 chiamate (0,96/vb), scena 2 238, menu 18, partita 30 in 1221 vb |
| 0x90000200 | CRI_ADXI (DTX) | 2 = crea remoto (16 B), 3 = distruggi; `0x400 + id` = «urpc» (`DTX_CallUrpc` [D]): 0x400, 0x403, 0x408 (uno per `ADXT_Create`, argomento = canali), 0x40A, 0x40C (48000 = frequenza di uscita), 0x422 | solo all'avvio (vb13) | 21 chiamate in tutto, **0 durante il suono** |
| 0x80000701 | SDRDRV | 0x8000 init; 0x8010 ×16, 0x8030 ×4, 0x8070 ×4, 0x8130 ×2, 0x8131 ×2 (64 byte) | vb13 e scena 3 (vb927) | 31 chiamate in tutto |
| 0x80000211 | USBKEYBD | 1, nowait, 32 byte avanti e indietro | scene 2, 4, 5 | 0,39 / 0,91 / 0,15 per vb |

- `sceSifBindRpc` a 0x770 si ripete 338 volte all'avvio: è il loop che aspetta che AUDIO.IRX registri il server.
- I comandi audio (`SoundDriver_Command` 0x24FA00 [D]) hanno il tipo nei bit 29–31.
  - Quelli in 0x22xxxxxx sono sincroni (mode 0, con risposta): impostazioni, upload delle banche (0x21 dimensione,
    0x23 avvio, 0x1B/0x1C stato e conferma [D]), stato (0x27 interrogato 101 volte all'avvio).
  - Quelli in 0x8xxxxxxx sono nowait: suona, ferma, parametri. Esempio in partita:
    `0x8C1C0173 a1=0x7D007F` [I: banco 0x1C, suono 0x173, volume 0x7D, pan 0x7F].
  - In partita, 24 s senza tasti premuti, ci sono 30 comandi: la frequenza reale dipende dagli eventi (tiri, fischi,
    gol) e va rimisurata in una partita giocata [?].

**SIF DMA da EE a IOP** (`sceSifSetDma` 0x105720) [F]:

| chiamante (ra) | cosa [D/I] | quando | quanto |
|---|---|---|---|
| 0x16E6BC | DTX: blocco di lavoro EE → IOP (2176 byte, a 0x12E640/0x147DC0) | **in ogni scena, anche in silenzio** | 2,0/vb, ~4,3 KB/vb |
| 0x16DCE4 | DTR (`func_0016DA08` [D]): PCM 16 bit dall'anello SJ dell'EE all'anello SJ dell'IOP | quando suona un flusso | partita 2,4/vb × ~980 B ≈ 2,4 KB/vb; menu 1,9/vb |
| 0x255BF8 | banche di campioni di AUDIO.IRX nello heap IOP (poi `sceSdVoiceTrans` nella RAM SPU2) | avvio (scena 0: 133 KB; scena 2: 1,68 MB), pre-partita (39 KB) | a blocchi |
| 0x136140 | un blocco da 2 KB a 0x178F80 | scena 3, una volta | [?] |

Nessuna `isceSifSetDma`.

## 4. Audio: chi fa cosa

### 4.1 Le quattro sorgenti

| suono | formato | dove si decodifica | come arriva all'uscita |
|---|---|---|---|
| musica dei menu | ADX stereo da `0_SOUND.AFS` (partizione 0): voce 58 (scena 4), 68 (scena 5) | EE (ADXB, decoder stereo 0x15B028, chiamato da ADXPD 0x16A230) | DTR → PSM (mixer CRI sull'IOP) → raddoppio 24→48 kHz → `sceSdBlockTrans` AutoDMA sul core 1 |
| atmosfera dello stadio [I: folla] | ADX stereo, voce 185, partita in scena 9 e attiva per tutta la partita (decoder stereo 1,0/vb) | EE | come sopra |
| telecronaca | ADX mono da `E_SOUND.AFS` (partizione 2), voci 6665–10970 (6 clip in 24 s) | EE (decoder mono 0x15AA80, 0,32/vb) | come sopra, due talk mono alternati [I] |
| effetti e jingle | banche ADPCM Konami (~1,8 MB nella RAM SPU2), MIDI per i jingle [I] | voci SPU2 del core 0 | AUDIO.IRX via LIBSD: key on/off, parametri, ENVX, riverbero |

- I talk sono 4 [F]: `ADXT_Create` ×4 a vb13, cioè 2 mono (57.636 byte di lavoro) e 2 stereo (143.844 byte), in
  `D_00583330` [D].
- `ADXT_StartAfs` (0x168378) è chiamata solo da 0x24F170 [F].
- Nella partita c'è sempre un flusso stereo attivo. La telecronaca aggiunge un flusso mono quando parla.

**Catena CRI [F per il codice IOP, D per i nomi EE].**
1. ADXT (EE) legge dal disco con ADXF/CVFS (`sceCdRead`, già HLE).
2. ADXPD/ADXB decodificano l'ADX in PCM 16 bit nell'anello SJ dell'EE.
3. PS2RNA (EE, 0x174240–0x1764A8) e DTR spostano il PCM con SIF DMA nell'anello SJRBF dell'IOP. DTX (sid 0x90000200)
   rispecchia ogni vblank i blocchi di controllo (posizioni, volumi, stato) in tutte e due le direzioni.
4. Sull'IOP, CRI_ADXI = «ADXI 9.44 + DTX 1.10 + IOPRNA 1.32 + PSM 1.10», compilato il 28/2/2005.
   - Il thread PSM (13) mescola fino a 32 slot a blocchi da 512 byte: funzione 0x524A4, 37,5% di tutte le istruzioni
     IOP.
   - Poi raddoppia la frequenza, (s[n-1]+s[n])>>1 e s[n]: funzione 0x597BC, 13,5%.
   - Infine accoda tutto all'AutoDMA del core 1 (`sceSdBlockTrans`, `sceSdBlockTransStatus` ~1,9/vb).
   - Il resto sono lock (`CpuSuspendIntr`/`CpuResumeIntr` ~128/vb: 0x559A8, 0x559F4) e gestione SJ.
5. L'SPU2 emulato somma il core 1 (CRI) e il core 0 (voci AUDIO), con il riverbero, e produce 48 kHz in tempo guest.

**Chi decide volumi e mix:**
- **[F] ADXT, volume per flusso:** `ADXT_SetOutVol` dall'EE. In decibel ×10: nei menu da −7,3 a −2,9 dB, in scena 5 fino
  a −96 dB (dissolvenze, 30 chiamate), in partita 0 dB.
- **[I] Mix interno a CRI:** volume e pan per slot li applica il PSM sull'IOP, con i valori arrivati via DTX.
- **[F] Effetti:** volume e pan nel primo argomento del comando (`(vol << 16) | pan`, 0x7F0040 = 127, centro). Valori
  globali dai comandi 0x2200002C, 0x22000031, 0x22000009, 0x22000039 all'avvio [I: master e gruppi].
- **[F] SPU2, core e riverbero:**
  - dall'EE con `sceSdRemote` → SDRDRV in scena 3, da 0x136B08–0x136D9C: SetParam ×16, SetSwitch ×4, SetCoreAttr ×4,
    0x8130/0x8131 ×2 [I: attributi del riverbero];
  - da AUDIO.IRX («REV_ENABLE_SET», «MIX_SET»).
- In partita: LIBSD GetParam ~120/vb (lettura di ENVX/stato delle voci), SetParam ~2,4/vb, SetSwitch ~0,1/vb [F].

### 4.2 Cosa serve per un mixer nativo

1. **Decoder ADX:** c'è già, è codice EE ricompilato e costa poco (0,3%). Si tiene. Si sostituisce solo da PS2RNA in
   giù.
2. **Renderer CRI nativo** al posto di PS2RNA/DTX/DTR e del modulo CRI_ADXI.
   - Per ogni talk legge il PCM dall'anello SJ dell'EE (`sjo[]` in `ADX_TALK` [D]) alla frequenza dell'header ADX.
   - Applica volume e pan con le tabelle di CRI.
   - Converte a 48 kHz e consegna al mixer host. Per l'esattezza si replica il raddoppio lineare di CRI; un resampler
     migliore sarebbe opzionale.
3. **Effetti** (fase successiva): o si tiene AUDIO.IRX interpretato, che pilota l'SPU2 emulato solo per il core 0,
   o si riscrive il driver Konami (§5, passo 3c).
4. **Mixer host:** somma CRI ed effetti, applica volumi master e riverbero, poi va al ring buffer di `pes6_audio.cpp`
   (oggi riceve l'uscita SPU2: 48 kHz, latenza 100 ms, ±2%).
5. **Tempo:** il renderer consuma in **tempo guest** (48.000 campioni per secondo guest, come oggi l'AutoDMA), non in
   tempo host. Lo stato di ADXT (fine clip, `ADXT_GetTime`, attese della telecronaca) dipende da quanto il renderer ha
   consumato. Solo così le run restano deterministiche.

## 5. Memory card, pad, CD: cosa passa già dall'host

| area | oggi | IOP coinvolto? |
|---|---|---|
| CD/DVD | `sceCd*` (N/S-command, stream `sceCdSt*`, `sceCdSearchFile` dall'ISO9660) legati al runtime (`sdk_extra_bindings.txt`, `pes6_hle.cpp`); letture dall'ISO immediate (LOADING_TIMES.md) | no: CDVDSTM caricato ma fermo |
| file | `sceFsInit` legato al runtime (nessun server 0x80000001) | no |
| heap IOP | `sceSifAllocIopHeap`/Free/AllocSysMemory legati (server 0x80000003 risposto dal runtime) | sì: indirizzi nello heap dell'IOP emulato (servono ad AUDIO e CRI) |
| pad | libpad (23 funzioni) e libmtap legate al runtime, input dall'host (GameController, tastiera, script) | no: PADMAN, MTAPMAN e SIO2MAN girano a vuoto |
| memory card | libmc (19 funzioni) legata al runtime, cartella host `mc0/` | no: MCMAN e MCSERV fermi |
| tastiera USB | **emulata**: l'EE chiama il server 0x80000211 di USBKEYBD, interpretato | sì, poco: ~1 RPC per vblank nei menu |
| rete | `sceSifSearchModuleByName("dev9")` → non trovato; i moduli AVE* sono caricati ma fermi | no |
| audio | **emulato**: CRI_ADXI, AUDIO, LIBSD e SDRDRV interpretati; SPU2 emulato a livello di registri | sì: tutto il lavoro IOP |
| moduli | `_sceSifLoadModule` legato: carica gli IRX veri dal disco nell'interprete | sì |

## 6. Piano della fase 3, in ordine

Per ogni passo: dove si taglia, come si verifica, quanta CPU libera (stime da `p1`: thread di gioco 21,5 Mcicli/vblank,
attivo ~40%).

**3.0 Strumenti di confronto, prima di toccare qualcosa.**
- Riferimenti: WAV completo, AutoDMA del core 1 (`PS2X_SPU2_ADMA_DUMP`: esattamente lo stream che CRI produce) e
  sequenza di `ADXT_StartAfs`/`ADXT_Stop` con i vblank (`PES6_IOP_PROBE`).
- Profilo `audio` in `tools/port_check.sh`: deterministico, avvio → menu → partita fino a vb5400. Confronta la
  sequenza delle scene, la sequenza delle clip (voce e vblank), l'hash dello stream CRI e la RMS per secondo del WAV.
- La sonda non tocca lo stato [F, parziale]: `r3` (con sonda) e `r4` (senza) hanno gli stessi hash EE/SPR/IOP da vb100 a
  vb800 (8 punti). `r4` è stata fermata lì perché l'utente ha iniziato a giocare: il resto del confronto è da rifare.

**3a. Moduli inutili non caricati** (basso rischio, poca CPU).
- Non caricare SIO2MAN, MTAPMAN, PADMAN, MCMAN, MCSERV, USBD, CDVDSTM, DEV9 e AVE*: override di `_sceSifLoadModule`
  per nome.
- USBKEYBD va sostituita da un servizio HLE «nessuna tastiera» sul sid 0x80000211.
  - Quale risposta dà oggi il modulo vero senza tastiera: [?], da catturare con la sonda (32 byte).
- Rischio: cambia la disposizione dello heap IOP, quindi gli indirizzi IOP di CRI e AUDIO, e con loro la RAM IOP
  hashata.
- Verifica: stessa sequenza di scene, stesso WAV (correlazione ≥0,999 per secondo), stato EE uguale tranne gli
  indirizzi IOP salvati.
- CPU: ~0 (i thread erano fermi). Serve a semplificare.

**3b. Renderer CRI nativo, tagliato lato EE sullo strato ADXRNA** (il passo che rende di più).
- Override delle ~24 funzioni `ADXRNA_*` (0x161478–0x1615C8, `adx_rnap` [D], ognuna chiama una `PS2RNA_*`).
  - Da mappare per prime: Create/Destroy, SetTransSw/SetPlaySw, GetNumData/GetStat, SetOutVol/SetOutPan,
    SetSfreq/SetNumChan, ExecServer. I nomi CRI standard vanno confermati sul codice [?].
- Con il taglio CRI non fa più `sceSifBindRpc(0x90000200)`, DTX e DTR. CRI_ADXI.IRX non serve più: non caricarlo.
- Alternativa scartata: HLE dentro l'IOP del server DTX.
  - L'interfaccia è la memoria condivisa rispecchiata ogni vblank (2176 byte per lato): non documentata, legata alle
    strutture di IOPRNA/PSM.
  - Richiederebbe di emulare comunque DTR e SJRBF.
- Verifica:
  1. Stream nativo contro AutoDMA del core 1 del riferimento: bit per bit se si replicano PSM (somma e saturazione) e
     raddoppio lineare, altrimenti correlazione ≥0,999.
  2. Stessa sequenza di `ADXT_StartAfs` e `ADXT_Stop`, con gli stessi vblank (deterministico).
  3. Stessa sequenza di scene.
  4. Hash EE uguali fuori dai buffer CRI/DTX [?: va fatta una maschera delle regioni CRI].
- CPU: tolto ~70% dell'interprete IOP (≈6% del thread di gioco attivo) più la parte core 1 di `serviceSpu2`. Il
  renderer nativo costa <0,1%.

**3c. Effetti: AUDIO.IRX** (il lavoro più lungo). Tre gradini:
1. **Subito:** resta interpretato, SPU2 emulato solo per il core 0. Il core 1 lo alimenta il renderer nativo, oppure
   il core 1 dell'SPU2 si spegne e il mixer host somma i due.
2. **Medio:** servizio nativo sul sid 0x770 (`IopService`, come `modules/mcserv.cpp`) che implementa i comandi:
   - quelli visti (0x22000009–0x2200003A, 0x22000107–0x2200011A, upload 0x1B/0x1C/0x1E/0x1F/0x21/0x23–0x26/0x30,
     suona e ferma 0x82/0x84/0x86/0x8C/0x8E);
   - le voci restano sintetizzate dal codice SPU2 già nativo in C++ (`spu2.cpp`: ADPCM, ADSR, riverbero), pilotato
     direttamente senza registri;
   - serve il reverse del formato delle banche (upload 0x255BF8) e della tabella dei suoni;
   - i jingle MIDI richiedono il sequencer.
3. **In alternativa al 2, se il reverse costa troppo:** ricompilare staticamente AUDIO.IRX e LIBSD (MIPS-I → C++, come
   il gioco). Non è «nativo», ma toglie l'interprete. Si tiene l'SPU2 emulato.

- Verifica: log dei key on/off e dei parametri per voce (`PS2X_SPU2_TRACE_REGS`) del driver vero contro il nativo,
  sugli stessi comandi; WAV del solo core 0 (con CRI muto); stessa risposta a 0x1B/0x27 (la macchina di upload dell'EE
  la aspetta).
- CPU: AUDIO + LIBSD ≈ 2,6% del thread di gioco attivo. Con l'SPU2 tolto, altri ~4,8%.

**3d. Niente PS2 sotto.** Quando 3b e 3c sono fatti:
- non si caricano più IRX;
- l'interprete IOP, lo scheduler IOP e l'SPU2 restano solo come percorso di confronto (`PS2X_AUDIO=emu`);
- SDRDRV (~31 comandi) diventa un servizio che imposta volumi master ed effetto del mixer host;
- lo heap IOP (`sceSifAllocIopHeap`) diventa un allocatore finto: gli indirizzi restituiti all'EE devono restare
  stabili tra le run.
- CPU liberata in totale: ≈15% del thread di gioco attivo in partita (≈3 Mcicli/vblank). Il mixer nativo ne costa
  <0,1%.

## 7. Rischi

1. **Tempi e sincronizzazione.**
   - Oggi CRI è a ritmo di AutoDMA, con il completamento quando la coda scende a 512 frame (PHASE2_STATUS, sessione
     34). ADXT decide fine clip e riempimenti da quanto è stato consumato.
   - Un renderer che consuma in tempo host cambierebbe il gioco a seconda della velocità della macchina, quindi va
     legato al tempo guest. Con turbo (`PES6_LOAD_TURBO`, 300 Hz) il tempo guest corre 6× e l'audio va muto o
     ricampionato, come oggi.
2. **Determinismo.** Con `PS2X_DETERMINISTIC` lo stato EE resta riproducibile solo se il consumo è a vblank fissi.
   Gli hash EE cambiano comunque rispetto all'emulazione: buffer DTX e campi IOPRNA spariscono. Il confronto va fatto
   su scene, clip e audio, non sull'hash completo.
3. **Telecronaca.** La catena delle clip (6 in 24 s) dipende dagli eventi della partita e dalla fine di ogni clip.
   Una differenza di pochi campioni sposta la clip successiva di un vblank: controllo «stessa voce, ±1 vblank».
4. **Commenti e volumi in dissolvenza** (scena 5: 30 `SetOutVol` fino a −96 dB). Le tabelle dB → lineare di PSM vanno
   replicate esattamente, se si vuole il confronto bit per bit.
5. **AUDIO.IRX.** Formato delle banche e sequencer non documentati; 45+ comandi; risposte di stato che l'EE interroga
   in loop (0x27 ×101 all'avvio). Una risposta sbagliata blocca l'avvio, come è già successo (sessione 2: upload mai
   finito).
6. **Heap IOP.** Togliere moduli sposta gli indirizzi IOP. Le banche e i buffer CRI vivono lì, e l'EE si salva gli
   indirizzi (`0x5843A0`/`0x5843A8`).
7. **Misure in partita:** fatte a 24 s dal calcio d'inizio senza tasti. Una partita giocata ha più effetti e più
   telecronaca. CRI però domina comunque, perché lavora a slot fissi.

## 8. Dati e riproduzione

- Build: `work/iopaudio/build.sh`. Compila `pes6_probes.cpp` e `pes6_iopprobe.cpp` e collega con gli altri oggetti di
  `work/harness-build`, che legge e basta.
- Run: `work/iopaudio/run.sh <nome> <s>`.
  - Lock, timeout con kill del gruppo, card privata.
  - WAV nello scratchpad della sessione: impostare `PS2X_WAV_OUT` o cambiare lo script.
- Sonda: `PS2X_DETERMINISTIC=1 PES6_IOP_PROBE=1 PS2X_EXIT_AT_VB=5400 work/iopaudio/run.sh r3 150`.
- Profilo IOP:
  - `PS2X_BENCH=4400:4900 PS2X_IOP_PROF=1` (partita) o `2500:3000` (menu);
  - per funzione: istogramma `iop_pchist.bin` aggregato sui moduli disassemblati (`work/disc/IOP/*.IRX`; AUDIO.IRX dal
    segmento LOAD).
- Le misure:
  - partita (`r1`): IOP 52,5 M istruzioni in 500 vb; CRI 70,0%, AUDIO 25–26%;
  - menu (`r2`): 42,1 M istruzioni, CRI 71,8%;
  - `p1` (`sample`): `runCycles` 282 campioni su ~1.894 attivi del thread di gioco, di cui `runCpu` 166,
    `serviceSpu2` 91 (`mixCoreVoices` 41, `reverb` 16), decoder ADX dell'EE 5.
- Sonda e stato: `r4` (stessa run senza sonda) contro `r3`, hash ogni 100 vblank: identici da vb100 a vb800, poi `r4`
  interrotta (l'utente giocava).
