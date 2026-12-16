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

Fatti il 30/11: 3.0, 3a e 3b, dietro interruttori (§9).

Per ogni passo: dove si taglia, come si verifica, quanta CPU libera (stime da `p1`: thread di gioco 21,5 Mcicli/vblank,
attivo ~40%).

**3.0 Strumenti di confronto, prima di toccare qualcosa.**
- Riferimenti: WAV completo, AutoDMA del core 1 (`PS2X_SPU2_ADMA_DUMP`: esattamente lo stream che CRI produce) e
  sequenza di `ADXT_StartAfs`/`ADXT_Stop` con i vblank (`PES6_IOP_PROBE`).
- Profilo `audio` in `tools/port_check.sh`: deterministico, avvio → menu → partita fino a vb5400. Confronta la
  sequenza delle scene, la sequenza delle clip (voce e vblank), l'hash dello stream CRI e la RMS per secondo del WAV.
- La sonda non tocca lo stato [F]: `r3` (con sonda) e `r4` (senza) hanno gli stessi hash EE/SPR/IOP in tutti i 53 punti
  da vb100 a vb5300 e la stessa sequenza di scene (confronto rifatto per intero il 30/11, §9.1).
- Fatto il 30/11: §9.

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

- Fase 3 (§9): `work/iopaudio/build.sh` compila anche `pes6_audio.cpp`, `pes6_audio_cri.cpp`, `pes6_iopmods.cpp` e
  prende header, librerie e gli altri oggetti da una copia (`work/iopaudio/snap/`, presa all'inizio: ext e il runtime
  cambiano sotto per l'altro lavoro). Run: `e0` emulata di riferimento, `n4` nostra, `m2` moduli minimi, `nm`/`nm2`
  entrambi, `u1`–`u9` taratura dei tempi, `be*`/`bc*`/`bm*`/`bn*` bench; script `tune.sh`, `batch*.sh`.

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
- Sonda e stato: `r4` (stessa run senza sonda) contro `r3`, hash ogni 100 vblank: identici in tutti i 53 punti fino a
  vb5300 (rifatta per intero il 30/11).

## 9. Fase 3, passi 1–3: cosa è stato fatto (30/11)

Tutto dietro interruttori opt-in; spenti, il comportamento è quello di prima [F: `e0`, build con i file nuovi e
`PES6_AUDIO_CLIPS=1`, ha gli stessi hash di `r4` in tutti i 53 punti e le stesse scene].

| interruttore | cosa | file |
|---|---|---|
| `PES6_AUDIO_CLIPS=1` | righe `[pes6:clip]`: ogni `ADXT_StartAfs`/`ADXT_Stop` e ogni cambio di stato dei 4 talk, con il vblank | `pes6_audio_cri.cpp` |
| `PES6_IOP_MODULES=min` | 13 moduli non caricati, «nessuna tastiera USB» lato EE | `pes6_iopmods.cpp` |
| `PES6_AUDIO_CRI=native` | renderer CRI nostro sulle `ADXRNA_*`; CRI_ADXI.IRX non caricato | `pes6_audio_cri.cpp` |
| `PES6_AUDIO_CRI_DUMP=<file>` | il nostro flusso CRI nel formato di `PS2X_SPU2_ADMA_DUMP` | |
| `PES6_AUDIO_CRI_SYNC`, `_LEAD`, `_VOL` | tempi dello scambio, anticipo del mixer, volumi del core 1 (§9.3) | |

### 9.1 Strumenti di confronto

- **Riferimenti:** WAV (`PS2X_WAV_OUT`), flusso CRI (`PS2X_SPU2_ADMA_DUMP` sulla via emulata, `PES6_AUDIO_CRI_DUMP` sulla
  nostra, stesso formato: blocchi di 256 campioni sinistri + 256 destri a 48 kHz), sequenza delle clip
  (`PES6_AUDIO_CLIPS=1`).
- **`tools/audio_compare.py`:** `summary` (RMS per secondo di WAV e flusso, sha del flusso), `wav` (ritardo stimato, poi
  correlazione e differenza per secondo), `stream` (tratti non silenziosi appaiati, campioni uguali), `clips` (stessi
  eventi nello stesso ordine, vblank entro una tolleranza).
- **Profilo `audio` di port_check:** `tools/port_check_audio.sh`, da agganciare a mano a `tools/port_check.sh` (tre righe,
  scritte in testa al file). Run deterministica fino a vb5400 con SPU2 acceso e uscita solo su WAV nella cartella della
  run (`PS2X_HEADLESS`); confronta hash di stato, scene e `counters.txt` = clip + sha del flusso CRI + RMS per secondo.
  `AUDIO_ENV="PES6_AUDIO_CRI=native ..."` per farne un riferimento della via nostra. Usabile anche da solo:
  `BIN=... tools/port_check_audio.sh <cartella>`.
- **Sonda e stato:** confronto `r3`/`r4` rifatto per intero: hash identici in 53 punti su 53 (vb100–vb5300), scene
  identiche [F].
- **Risposta di USBKEYBD senza tastiera** (catturata con la sonda, che ora la stampa): `max_connect = 1`, `now_connect = 0`,
  il resto zero (32 byte).

Sequenza delle clip della run di riferimento (`e0`, via emulata): musica 58 (vb2131, talk1), musica 68 (vb3547),
folla 185 (vb4087, talk3), poi la telecronaca: 6665 (vb4367, PLAYING vb4373, fine decodifica vb4571, fine vb4587),
6768 (vb4679), 10970 (vb4911), 8394 (vb5018), 7223 (vb5071), 8394 (vb5219).

### 9.2 Moduli inutili non caricati (`PES6_IOP_MODULES=min`)

Aggiornamento del 15/12 in §14.3–4. La durata della prima frase da sola non spiega la scelta della seconda.
La prova `min+usb` mantiene gli stessi 77 eventi del controllo con tutti i moduli.

- `_sceSifLoadModule` (0x10E338) risponde «caricato» (id ≥ 0, risultato di avvio 0) senza caricare SIO2MAN, MTAPMAN,
  PADMAN, MCMAN, MCSERV, USBD, USBKEYBD, CDVDSTM, DEV9, AVETCP, DEVGLUE, AVEPPP, AVEDHCP. Restano LIBSD, SDRDRV, AUDIO e
  CRI_ADXI (questo solo se il renderer è quello emulato).
- Tastiera USB: il bind a 0x80000211 riesce (la libreria `sceUsbKbInit` 0x12E650 ripete il bind finché il server non
  c'è) e `sceUsbKbGetInfo` (0x12E590) scrive la risposta catturata e restituisce 0, senza RPC e senza toccare il
  semaforo della libreria. Le altre due funzioni con RPC nowait (0x12E4B0, 0x12E520) rispondono 0 senza dati e lo
  scrivono nel log: senza tastiera il gioco non le chiama [F nelle run].
- Verifica (`m2` contro `e0`, run intere fino a vb5400) [F]:
  - scene identiche, vblank compresi;
  - clip: i primi 35 eventi (musiche, folla, prima frase della telecronaca) agli stessi vblank, salvo la fine della
    decodifica della prima frase (vb4572 invece di 4571). La seconda frase è un'altra (6764 invece di 6768, stesso
    vblank), e da lì la telecronaca prende un'altra strada;
  - flusso CRI: musica dei menu uguale campione per campione all'85,8% (le differenze: §9.4), folla e telecronaca 61,6%;
    WAV allineati a meno di 22 campioni, differenza 4,6 dB sotto il segnale (effetti e telecronaca diversa).
- La telecronaca è sensibile a qualsiasi spostamento dei tempi dell'IOP [F]: con il solo cambio dei moduli la scelta
  della seconda frase cambia. La scelta segue il vblank in cui la clip precedente finisce di decodificare (tre run di
  taratura, §9.3: fine decodifica a vb4570 o 4572 → 6764, a vb4571 → 6768, ripartenza un vblank dopo → 6767) [I: un
  numero casuale avanzato una volta per frame].
- CPU: da sola, misurata nei bench (tabella in §9.5).

### 9.3 Renderer CRI nostro (`PES6_AUDIO_CRI=native`)

**Nomi delle `ADXRNA_*`** [F: thunk letti nel disassemblato, nomi dall'ordine del sorgente CRI di recvx-decomp
`adx_rnap.c` e dai nomi PS2RNA di pes6decomp; I dove la versione PES6 ha funzioni in più]:

| indirizzo | nome | va a | qui |
|---|---|---|---|
| 0x161310 | ADXRNA_Init | PS2RNA_Init 0x174BA8 (SJRMT, SJX, DTX, bind 0x90000200) | nostra |
| 0x161328 | ADXRNA_Finish | PS2RNA_Finish 0x1752D0 | nostra |
| 0x161348 | ADXRNA_Create(sj[], maxnch) | PS2RNA_Create 0x175390 (DTR, urpc 0x408) | nostra: restituisce l'indirizzo dell'oggetto PS2RNA i-esimo (0x390030 + i·0x64) |
| 0x161360 | ADXRNA_Destroy | SetPlaySw 0, SetTransSw 0, PS2RNA_Destroy 0x175730 | nostra |
| 0x161398 | ADXRNA_Start | 0x175818: «non implementato» | lasciata |
| 0x1613B0 | ADXRNA_Stop | 0x175860 | nostra |
| 0x1613C8 | ADXRNA_SetTransSw | 0x1758C0 | nostra |
| 0x1613E0 | ADXRNA_SetPlaySw | 0x175958 | nostra |
| 0x1613F8 | ADXRNA_GetTime | 0x175AB0: sempre 0 / 48000 | lasciata |
| 0x161410 | ADXRNA_GetNumData | 0x175AE8: (0x4000 − libero) / 2 del canale 0 | nostra |
| 0x161428 | ADXRNA_GetNumRoom | 0x175B50 | nostra |
| 0x161440 | ADXRNA_GetStat | stampa e ciclo infinito, mai chiamata | lasciata |
| 0x161478 | ADXRNA_ExecServer | PS2RNA_ExecServer 0x175D70 (scambio DTX, DTR, SJX) | nostra |
| 0x161490 | ADXRNA_SetStartSmpl | 0x175E18: «non implementato» | lasciata |
| 0x1614A8 / 0x1614C0 | SetNumChan / SetSfreq | 0x175E60 / 0x175E90 | nostre |
| 0x1614D8 / 0x1614F0 | SetOutVol / SetOutPan | 0x175F08 / 0x175F48 | nostre |
| 0x161508 | SetOutBalance [I] | 0x175F98 (campo +0x5C) | nostra |
| 0x161520 | SetBitPerSmpl | 0x175FC8 | nostra |
| 0x161538–0x161598 | GetSfreq, GetOutVol, GetOutPan, GetOutBalance [I], GetBitPerSmpl | | nessun chiamante, lasciate |
| 0x1615B0 | ADXRNA_DiscardData | 0x1761E8: «non implementato» | lasciata |
| 0x1615C8, 0x1615D0, 0x161608, 0x161610 | ClearBuf, SetPcmType, SetTotalNumSmpl, SetWavFname | vuote | |
| 0x1615D8 / 0x1615F0 | SetOutputMode / GetOutputMode [I] | variabile EE `D_0038DC04` (0 = stereo in tutte le run) | lasciate |
| 0x161618 | ADXRNA_SetStmHdInfo | 0x176278 | lasciata |
| 0x1759F0 | PS2RNA_SetStopFlag | chiamata diretta da `adxt_Stop` (0x1658F8) e 0x169824 | nostra |

Le funzioni 0x161280–0x1612F8 (wrapper a livello ADXT di SetAuxSw, SetDualSw, OpenPort, ClosePort) non hanno chiamanti.

**Correzione a §4.1** [F, disassemblato di CRI_ADXI e confronto bit a bit]: il raddoppio 24 → 48 kHz non è dopo il mix.
IOPRNA porta **ogni canale** a 48 kHz per conto suo (0x597BC: `(prec + s) >> 1`, poi `s`, uno stato per canale) e il PSM
mescola a 48 kHz blocchi di 256 campioni (512 byte per slot). Con il raddoppio dopo il mix i campioni interpolati della
musica dei menu (volume −7,3 dB) differivano di ±1 nel 19% dei casi; con il raddoppio per canale sono uguali.

**Il mixer, come il PSM** (0x524A4):
- uno slot è un canale di un renderer; partecipa a un blocco solo se ha un blocco intero e il suo play è acceso;
- volume per slot e uscita: 0 = muto, ≥ 255 = copia, altrimenti `(s · v) >> 8`; somma a 32 bit; clamp a ±32767;
- volumi come IOPRNA (0x27E4, 0x2998, 0x5274): `v = round(vol · A[pan + 15] · B[bal + 15] / 65025)` per la sinistra,
  `A[15 − pan]`, `B[15 − bal]` per la destra (arrotondamento al decimo come il codice IOP), `vol` = tabella dB dell'EE
  `D_0038CC30[−outvol]` (256 = 0 dB) limitata a 255. Tabelle A (pan) e B (bilanciamento) dai dati di CRI_ADXI
  (0xD310, 0xD38C).

**Dati in ingresso.** ExecServer prende il PCM dagli anelli `adxt->sjo[ch]` (SJRBF dell'EE: vtbl 0x391448) agendo
direttamente sui campi (dati → libero, come GetChunk/PutChunk 0x177318/0x177508), fino a 0x4000 byte per canale come
l'anello IOP che l'EE conta.

**Tempo.** Il mixer consuma quando l'uscita SPU2 chiede campioni (il sink di `pes6_audio.cpp`, in tempo guest), con 512
campioni a 48 kHz mescolati in anticipo (`PES6_AUDIO_CRI_LEAD`). Senza SPU2 (`PS2X_AUDIO=0`) consuma 960 campioni per
vblank. Lo scambio DTX della via emulata è imitato: le impostazioni dell'EE (play, stop, volume, pan, canali) arrivano al
mixer dopo 3 chiamate di ExecServer (lo scambio è all'inizio di ognuna), l'EE vede il consumo subito
(`PES6_AUDIO_CRI_SYNC=3:0`). Valori tarati sulla prima frase della telecronaca (run brevi fino a vb4700, emulata: PLAYING
4373, fine decodifica 4571, fine 4587, frase successiva 6768 a vb4679). Provata anche la variante con il ritardo solo
sull'avvio e tutto il resto allo scambio successivo: stesse clip e stesse scene, ma le dissolvenze di scena 5 meno
allineate (50% di campioni uguali invece di 68%); tenuto il ritardo per tutto.

| `SYNC` (ritardo:lag), anticipo | fine decodifica | fine | frase dopo |
|---|---|---|---|
| nessuno scambio (prima versione), 512 | 4569 | 4585 | 6764 a vb4677 |
| 1:1, 512 | 4569 | 4586 | 6764 a vb4678 |
| 2:1, 512 | 4570 | 4587 | 6764 a vb4679 |
| 3:1, 512 | 4571 | 4588 | 6768 a vb4680 |
| 3:1, 0 | 4571 | 4588 | 6767 a vb4680 |
| **3:0, 512** | **4571** | **4587** | **6768 a vb4679** (come la via emulata) |

**Uscita.** Il nostro flusso si somma all'uscita della SPU2 sull'host con i due volumi che la SPU2 applica all'ingresso
AutoDMA del core 1, `((s · 0x7FFF) >> 15) · 0x7FFE >> 15` (misurati: dove non suonano effetti il WAV emulato è uguale al
flusso AutoDMA passato da quei due volumi). Non è identico alla via emulata quando la somma satura o se il gioco cambia
quei volumi; per l'esattezza serve l'aggancio in ext di §9.6.

### 9.4 Verifica del renderer nostro

Run intere fino a vb5400 (`n4`: renderer nostro; `nm2`: renderer nostro + moduli minimi, la build finale), contro `e0`:

- **Scene:** stessa sequenza; il pre-partita arriva 2 vblank dopo (vb3920 invece di 3918) e il resto slitta di 2 [F].
  Lo spostamento segue il ritardo d'avvio: 1 → vb3918, 2 → 3919, 3 → 3920 [F, tre run]. Non c'è un'attesa del gioco
  sull'audio in quel punto (nessun evento di clip tra vb3658 e 4087) [I: con `PS2X_DETERMINISTIC` il tempo viene dalle
  istruzioni eseguite, e spostare il lavoro del decoder ADX tra i frame sposta il caricamento]. Con i soli moduli minimi
  le scene sono identiche, vblank compresi [F].
- **Clip:** i primi 41 eventi sono gli stessi: musiche agli stessi vblank, la folla 2 vblank dopo (come il pre-partita),
  le prime due frasi della telecronaca (6665 e 6768) con avvio, PLAYING, fine decodifica, fine e stop agli stessi vblank
  della via emulata. La terza frase è un'altra (8392 a vb4824 invece di 10970 a vb4911) [F, `n4`, `nm2`]. Con i soli
  moduli minimi (renderer emulato) la deviazione arriva già alla seconda frase (§9.2): la catena della telecronaca
  dipende dai tempi dell'IOP in generale, non dal nostro renderer in particolare.
- **Flusso CRI, campione per campione** (`audio_compare.py stream`, sui tratti appaiati):
  - musica dei menu (58): canale sinistro uguale al 100% fino alla dissolvenza finale; il destro diverge per ~193
    campioni ogni 16.384 (ogni giro dell'anello SJ da 0x4000 byte). Dove diverge, la via **emulata** ha un salto
    all'inizio e alla fine del tratto (es. 70 → −156 → −381) mentre la nostra è continua con i campioni intorno [I: dato
    vecchio letto nella zona «extra» dell'anello del canale destro sulla via emulata; da verificare su hardware];
  - dissolvenze (`ADXT_SetOutVol` in scena 5): stesse curve, applicate qualche blocco prima o dopo;
  - folla in partita (185, da sola): uguale al 100%;
  - folla + telecronaca: 37% dei campioni uguali (i tratti con la sola folla); dove parla il telecronista la somma
    differisce [I: la frase cade qualche centinaio di campioni più in là rispetto alla folla, non misurato a parte].
- **WAV** (40–96 s, `audio_compare.py wav`): la nostra uscita è 370 campioni (7,7 ms) dopo quella emulata; dopo
  l'allineamento le differenze vengono da effetti (core 0, non spostati) e dalla telecronaca.
- **Costo del nostro mixer:** 7,8 µs host per blocco di 256 campioni, 0,16 s in 108 s di gioco (0,15%).

### 9.5 CPU liberata (bench in partita, vb4400–4900)

`PS2X_BENCH=4400:4900`, audio acceso, contatori del runtime (`[bench] game thread` e totale del processo). Le misure sono
**rumorose**: nella stessa ora l'altro lavoro faceva girare fino a due emulatori; le run con la macchina carica scendono
a ~30 vblank/s e contano più istruzioni (attese attive). Divise per regime:

| run | macchina | thread di gioco Mcicli/vb | thread di gioco Minstr/vb | processo Minstr/vb | vblank/s |
|---|---|---|---|---|---|
| emulato (`be3`, `be4`) | scarica | 20,4 / 21,6 | 82,1 / 82,3 | 261,8 / 262,5 | 50 |
| nostro (`bc1`) | scarica | 20,0 | 73,0 | 225,2 | 50 |
| nostro + moduli minimi (`bn3`, `bn4`) | scarica | 18,5 / 21,2 | 70,0 / 74,2 | 223,0 / 225,2 | 50 / 51 |
| emulato (`be1`, `be2`, `be5`) | carica | 29,7 / 31,1 / 32,2 | 91,0 / 90,9 / 91,0 | 268,6 / 268,1 / 268,1 | 30–32 |
| moduli minimi (`bm1`, `bm4`, `bm5`) | carica | 32,8 / 32,4 / 33,8 | 88,9 / 89,3 / 87,2 | 252,4 / 253,0 / 250,1 | 28–31 |
| nostro (`bc4`, `bc5`) | carica | 27,1 / 26,4 | 75,5 / 78,1 | 224,2 / 228,3 | 30 / 38 |
| nostro + moduli minimi (`bn1`, `bn2`, `bn5`) | mista | 21,9 / 21,5 / 31,7 | 76,3 / 77,5 / 77,4 | 227,2 / 228,0 / 227,2 | 52 / 49 / 30 |

- [F] Istruzioni del thread di gioco: −11% (scarica: 82,2 → 72–73) e −15% (carica: 91 → 76–78) con il renderer nostro.
  Istruzioni dell'intero processo: −14% (262 → 225).
- [F] I moduli minimi da soli tolgono ~2–4 Minstr/vb al thread di gioco e ~15 al processo; sopra il renderer nostro non
  aggiungono niente di misurabile (i thread IOP che restano sono quelli di AUDIO.IRX).
- [I] Cicli del thread di gioco: −5% a macchina scarica (21,0 → 19,9, entro il rumore), −14% a macchina carica. Le
  stime di §6 (≈6% per CRI più la parte core 1 di `serviceSpu2`) stanno in mezzo. Da rimisurare a macchina ferma con
  `work/iopaudio/prof.sh` (`sample`).

**Rimisura (30/11 sera), macchina il più ferma possibile** (al massimo un altro emulatore acceso, carico < 3,5; tenute
solo le run a 50 vblank/s; script `work/iopaudio/bench_idle.sh`, run `q*`):

| run | thread di gioco Mcicli/vb | thread di gioco Minstr/vb | processo Mcicli/vb | processo Minstr/vb | mJ/vb |
|---|---|---|---|---|---|
| emulato (`qe1`, `qe2`, `qe3`) | 20,2 / 21,9 / 19,5 | 82,3 / 82,1 / 82,3 | 52,8 / 55,0 / 52,2 | 261,9 / 262,1 / 261,9 | 60,9 / 64,3 / 58,1 |
| nostro (`qc1`, `qc3`) | 18,5 / 17,1 | 70,2 / 70,2 | 46,8 / 45,1 | 223,0 / 222,6 | 50,6 / 44,5 |
| nostro + moduli minimi (`qn1`, `qn3`) | 18,3 / 16,9 | 70,0 / 70,0 | 46,6 / 44,8 | 222,8 / 222,2 | 49,5 / 43,0 |

- [F] Thread di gioco: cicli −13% (20,6 → 17,8) con il renderer nostro, −14% (→ 17,6) con anche i moduli minimi;
  istruzioni −15% (82,2 → 70,1). Processo intero: cicli −14%, istruzioni −15%, energia per vblank −20% circa.
- Le istruzioni sono stabili tra run uguali (±0,2%); i cicli variano del ±6% (`qc2`, `qn2` scartate: la macchina si è
  caricata a metà, 29–38 vblank/s).
- Il guadagno è più alto della stima di §6 (≈6% per CRI più la parte core 1 della SPU2) [I: con meno thread IOP attivi
  si riducono anche scheduler e attese dell'IOP].

### 9.6 Aggancio in ext che servirebbe (non fatto: ext è dell'altro lavoro)

Per avere la via nostra uguale a quella emulata anche dopo la SPU2 (volumi del core 1, MMIX, riverbero, saturazione),
il flusso CRI deve entrare come ingresso AutoDMA del core 1 invece di sommarsi all'uscita. `pes6_audio_cri.cpp` usa già
questo aggancio se l'header lo dichiara (`#ifdef PS2X_SPU2_HAS_INPUT`): appena c'è, la somma sull'host si spegne da sola.

`ext/PS2Recomp/ps2xIOP/include/ps2x/iop/spu2_output.h`, prima della chiusura di `extern "C"`:

```c
    // pes6-recomp phase 3b: a host source for a core's AutoDMA input (core 1 = CRI's PCM). When set, the SPU2 takes
    // that core's input from fn (frames on demand, on the IOP thread, in guest time) instead of the DMA'd blocks;
    // input volume, MMIX routing, reverb and master volume apply as for AutoDMA. fn = NULL goes back to AutoDMA.
#define PS2X_SPU2_HAS_INPUT 1
    typedef void (*ps2x_spu2_input_fn)(int16_t *stereo, size_t frames, void *user);
    void ps2x_spu2_set_input(int core, ps2x_spu2_input_fn fn, void *user);
```

`ext/PS2Recomp/ps2xIOP/src/emulator/spu2/spu2.cpp`:

```diff
@@ namespace (in alto, dopo g_sinkUser)
     ps2x_spu2_sink_fn g_sink = nullptr;
     void *g_sinkUser = nullptr;
+    ps2x_spu2_input_fn g_input[2] = {nullptr, nullptr};
+    void *g_inputUser[2] = {nullptr, nullptr};
@@ dopo ps2x_spu2_set_sink
+extern "C" void ps2x_spu2_set_input(int core, ps2x_spu2_input_fn fn, void *user)
+{
+    std::lock_guard lock(g_sinkMutex);
+    g_input[core & 1] = fn;
+    g_inputUser[core & 1] = user;
+}
@@ void Spu2::readInput(int core, int32_t &l, int32_t &r)
     {
         Core &c = m_cores[core];
         l = r = 0;
+        if (g_input[core] != nullptr) // a host source in place of AutoDMA (pes6-recomp phase 3b)
+        {
+            int16_t frame[2];
+            g_input[core](frame, 1, g_inputUser[core]);
+            l = frame[0];
+            r = frame[1];
+            return;
+        }
         if (c.adma.size() < kAdmaBlock)
```

Una chiamata per campione (48.000/s) costa poco; se serve, la si porta a blocchi dentro `advanceTo`. Poi va rigenerata
`recomp/patches/ps2recomp-local.patch` e ricostruito il runtime (lo fa chi lavora su ext).

### 9.7 Cosa non è verificato

- Una partita giocata (più effetti, più telecronaca, gol): le run sono 24 s di partita senza tasti.
- L'ascolto: nessun suono dagli altoparlanti in queste sessioni; giudizio solo su numeri e campioni.
- Il salto nel canale destro della via emulata a ogni giro dell'anello (§9.4): se c'è anche su PS2 vera.
- `PES6_AUDIO_CRI=native` con `PES6_LOAD_TURBO` e nel build con finestra (l'app non è stata ricostruita qui).
- Frequenze diverse da 24 kHz (tutte le clip viste sono a 24 kHz; il mixer le suonerebbe come 24 kHz e lo scrive nel
  log), il bilanciamento −128 di IOPRNA, il modo d'uscita mono (`D_0038DC04` ≠ 0).
- Il profilo `audio` non è agganciato a `tools/port_check.sh` (lo fa l'utente) e non è stato fatto girare dentro
  port_check: provato da solo (`work/iopaudio/runs/pc-audio`, build di default), stessi hash di stato (53 punti), scene
  e clip di `e0`.

## 10. Fase 3, passo 4: AUDIO.IRX (effetti, jingle) — analisi (30/11)

Strumenti nuovi: con `PES6_IOP_PROBE=1`, `PES6_IOP_PROBE_SND=1` logga **tutti** i comandi del driver (non solo i primi) e
`PES6_IOP_PROBE_DUMP=<dir>` salva ogni trasferimento di dati sonori verso l'IOP (SIF DMA di SoundUpload da 0x255BF8),
un file per trasferimento con vblank e indirizzo IOP nel nome. `tools/konami_sound.py` li legge. Run di riferimento
`a0` (emulata, fino a vb5400, con `PS2X_SPU2_TRACE`/`_REGS`): 477 comandi, 49 diversi, 60 trasferimenti (1,8 MB).

### 10.1 Il modulo

- ELF IRX rilocabile (`.rel.text`, `.rel.data`), segmento di 0xA760 byte (testo 0x9730, poi i dati), caricato a 0xC7400
  nelle run normali; ~62 funzioni, «MW MIPS C Compiler 2.4.1.01» [F].
- Import [F, tabella degli stub]: sysmem 6/7/8 (AllocSysMemory, FreeSysMemory, …), intrman 17/18 (CpuSuspendIntr,
  CpuResumeIntr), sifcmd 14/17/19/22 (sceSifInitRpc, sceSifRegisterRpc, sceSifSetRpcQueue, sceSifRpcLoop), stdio 4
  (printf), thbase 4/6/20/24/26/33/34/39 (thread, sleep/wakeup, attese), thsemap 4/6/8 (semafori), timrman 4/20/22/23
  (un timer hardware: il sequencer va a tick), libsd 4/5/6/7/9/11/12/17/19/23 (sceSdInit, Set/GetParam, SetSwitch,
  SetAddr, Set/GetCoreAttr, VoiceTrans, VoiceTransStatus, SetEffectAttr).
- Server RPC 0x770, funzione 0x6378 [F]. Un pacchetto porta più comandi: `fno >> 21 & 0xF` = quanti, 16 byte l'uno
  (parola di comando + 3 argomenti). Parola: tipo nei bit 29–31, **classe** nei bit 25–28, codice nei bit 0–9.
  - Classe 1 (`0x22…`, `0x82…`): 48 codici sono eseguiti subito nel thread RPC (0x6970, catena di confronti): 0x0B,
    0x1B–0x1F, 0x21, 0x23–0x27, 0x2B, 0x2C, 0x2E–0x39, 0x64–0x66, 0x102–0x106, 0x108–0x10E, 0x110, 0x112–0x116, 0x11A,
    0x11B. Quasi tutti si limitano a scrivere un valore (3–5 istruzioni); fanno di più 0x116 (8 × sceSdSetParam),
    0x10B (284 istruzioni), 0x10C, 0x10A, 0x31, 0x33/0x34, 0x2C, 0x23 (avvio del trasferimento: semaforo), 0x102–0x106
    (Get/SetParam e Get/SetCoreAttr diretti, con printf), 0x38, 0x39, 0x0B. Gli altri codici di classe 1 vanno in coda
    al thread del suono (0x680C, flag 1).
  - Classi 2–9 (`0x84…`, `0x86…`, `0x8C…`, `0x8E…`): suoni da far partire; bit 16–24 e 0–15 della parola = banca e
    suono [I], gli argomenti si spezzano in metà da 16 bit (volume, pan, …) e vanno in coda (0x680C, flag 0) dopo
    un'allocazione (0x1BA0).
  - Classi 0 e 10–15: ignorate.
- Caricamento di una banca (sequenza vista in `a0`) [F]: 0x1E = numero della banca, 0x1F = sotto-tipo, 0x24/0x25/0x26 =
  indirizzo IOP di destinazione (0x14AF80 HD, 0x16AF80 buffer di passaggio del BD, 0x14F180 tabella SdDt), 0x30 =
  dimensione totale; poi per ogni pezzo da 32 KB: SIF DMA nel buffer, 0x21 = dimensione del pezzo, 0x23 = trasferisci
  (sceSdVoiceTrans nella RAM SPU2), 0x1B/0x1C = stato e conferma. All'avvio 0x27 viene interrogato 101 volte finché il
  driver è pronto.

### 10.2 Formato dei dati

Tre tipi di dati [F, `tools/konami_sound.py` sui file di `a0`]:

1. **HD, il formato standard Sony delle banche** (non Konami): chunk «SCEI» (letti come parole little-endian appaiono come
   `IECSsreV`, `IECSdaeH`, …): Vers, Head (dimensioni di HD e BD, posizione degli altri chunk), Vagi (per campione:
   offset nel BD, frequenza, loop), Smpl (parametri per campione), Sset (gruppi), Prog (programmi/strumenti). Due banche
   viste: sistema (10 campioni, BD 127.440 byte, frequenze 4–44,1 kHz) e partita (102 campioni, 128 Smpl, 131 Sset,
   87 Prog, BD 1.628.736 byte). È lo stesso formato che leggono gli strumenti pubblici per PS2 (HD/BD): il reverse
   delle banche **non serve**.
2. **BD**: i campioni PS-ADPCM, in pezzi da 32 KB verso la RAM della SPU2.
3. **SdDt, la tabella dei suoni di Konami**: chunk `sdtr` con una voce di 32 byte per suono, di due tipi:
   - `tvag`: un campione suonato direttamente, 3 byte di parametri [I: campione, nota base, volume];
   - `tmid`: una sequenza **KDT1** (formato Konami simile allo SMF): «KDT1», dimensione, 480 tick per semiminima,
     numero di tracce, una lunghezza a 16 bit per traccia, poi le tracce (le dimensioni tornano in tutte le 64 sequenze
     viste). La traccia 0 è sempre `00 f6 90 cc f8 ff ff` [I: tempo e fine traccia]; le altre sono «delta, evento» con
     codici di un byte (0x87, 0x8A, 0x8B, 0xC6, 0xC8, 0xC9, 0xCA, 0xCB, note sotto 0x80, `ff ff` fine) [?: significato
     dei singoli eventi, da leggere nell'interprete].
   - Tabelle viste: sistema (4 tmid + 5 tvag), menu e partita (29 tmid + 62 tvag; 27; 31 voci). Anche gli effetti
     brevi sono sequenze di 2–3 tracce; i jingle sono sequenze fino a 9 tracce e ~1,3 KB.
   - La stringa «MIDI DATA FORMAT ERROR! SMF format0:NG format1:OK» dice che il driver sa leggere anche SMF formato 1 [I:
     non usato da PES6, nessun «MThd» nei dati].
- Lookup [F, 0x638]: la funzione cerca nella tabella la voce col numero chiesto; per `tvag` copia i 3 byte di parametri,
  per `tmid` restituisce il puntatore alla sequenza.

### 10.3 Il sequencer e le voci

- Thread del suono (prio 40/41) svegliato dal timer hardware; la coda dei comandi arriva dal thread RPC [I].
- Allocazione delle voci a gruppi con indice circolare (0x2F80–0x3300: tabelle di 48 byte per gruppo a 0x162F8 e di
  124 byte per voce a 0x171F8) [I].
- Uscita sulla SPU2 solo via libsd: key on/off, pitch, ADSR, volumi per voce, indirizzi; riverbero e mix per core con
  SetCoreAttr/SetEffectAttr («MIX_SET», «REV_ENABLE_SET»). `PS2X_SPU2_TRACE` in `a0`: 122 key-on fino a vb5400.

### 10.4 Servizio nativo sul sid 0x770: fattibile?

Non in questo giro, e non con i vincoli di adesso (niente modifiche a ext) [valutazione]:

1. **Dove suonare.** Il servizio nativo deve far suonare le voci. La SPU2 sta dentro l'emulatore IOP in ext e da
   `recomp/runtime` non c'è modo di scriverne i registri o le voci. Restano due strade, tutte e due con ext:
   a. un aggancio che dia all'host le operazioni di libsd sulla SPU2 emulata (SetParam/SetSwitch/SetAddr/VoiceTrans/
      CoreAttr): il driver nativo pilota la stessa SPU2, il confronto è sui registri (`PS2X_SPU2_TRACE_REGS`) e sul WAV;
   b. un sintetizzatore sull'host (copia del codice voci/ADSR/riverbero della SPU2) che somma come il renderer CRI;
      più lavoro e confronto meno diretto.
2. **Cosa scrivere.** HD/BD è standard (giorni). Restano senza documentazione l'interprete KDT1 (eventi, tempo,
   controlli), l'allocazione delle voci con le priorità, i 48 comandi immediati e quelli in coda, i volumi di gruppo:
   reverse di ~60 funzioni e ~38 KB di codice. Per il confronto bit a bit con la via interpretata serve replicare anche
   l'ordine delle scritture sulla SPU2 e i tick del timer. Stima: settimane, non ore.
3. **Guadagno.** AUDIO + LIBSD = ~2,6% del thread di gioco attivo (§6); con la SPU2 tolta del tutto, altri ~4,8%.

### 10.5 Alternativa: ricompilazione statica di AUDIO.IRX (e LIBSD)

Toglie l'interprete senza capire il driver; la SPU2 resta quella emulata. Come si farebbe:

1. **Traduzione.** MIPS-I (R3000) → C++, una funzione C per funzione IOP, come per l'EE (stessa pipeline di PS2Recomp,
   con un back-end R3000: niente istruzioni a 128 bit, delay slot di load). 62 funzioni, 3 tabelle di salto nei dati
   (0x9730, 16 voci: classi del server RPC; 0x9770, 10 voci verso 0x84EC–0x8534; 0x9798, 6 voci verso 0x9520–0x9708), puntatori a funzione noti dagli argomenti di
   CreateThread, sceSifRegisterRpc e del timer. LIBSD.IRX allo stesso modo (o un libsd HLE che scrive i registri SPU2).
2. **Rilocazione.** Il modulo è rilocabile e la base cambia con l'ordine di caricamento (con `PES6_IOP_MODULES=min` non
   è più 0xC7400). Le coppie HI16/LO16 di `.rel.text` diventano `base + costante` nel codice generato; la base si legge
   quando loadcore carica il modulo.
3. **Aggancio nell'IOP (ext).** Oggi l'emulatore IOP smista in C++ solo gli import (sysmem, intrman, timrman, …
   `dispatchImport`). Serve in più: «quando il PC IOP entra nel testo di AUDIO.IRX, esegui la funzione ricompilata con lo
   stato della CPU IOP» (come `replaceFunction` dell'EE), con ritorno all'interprete per i salti fuori dal modulo e per
   gli import, che restano HLE. I thread e il timer del driver restano quelli del kernel IOP emulato: nessun cambio di
   tempi, quindi confronto diretto con la via interpretata (registri SPU2, key-on, WAV; deterministico).
4. **Verifica.** Stessi `PS2X_SPU2_TRACE_REGS` e stessi hash IOP della via interpretata, vblank per vblank; poi WAV.
5. **Guadagno.** Il codice IOP passa da interpretato a nativo: ~2,6% del thread di gioco (le istruzioni AUDIO+LIBSD),
   meno il costo del codice tradotto. La SPU2 (4,8%) resta.

Raccomandazione: (1) ricompilazione statica di AUDIO.IRX + LIBSD con l'aggancio IOP in ext (lavoro meccanico, verifica
esatta), oppure (2) driver nativo sopra l'aggancio libsd di 10.4a, partendo dal parser HD e da `konami_sound.py` per
le sequenze. In tutti e due i casi il lavoro in ext è di chi lavora su ext.

## 11. Fase 3, passo 4: i moduli audio dell'IOP ricompilati staticamente (1/12)

Fatto il §10.5, esteso a tutti i moduli audio: AUDIO.IRX, LIBSD.IRX, SDRDRV.IRX e CRI_ADXI.IRX (quest'ultimo gira solo con
il renderer CRI emulato) sono tradotti da MIPS R3000 a C++ e girano nativi dentro l'IOP emulato, con gli stessi
risultati dell'interprete istruzione per istruzione. Interruttore `PES6_IOP_AUDIO_AOT=1` (o il percorso della dylib),
spento di default.

| pezzo | dove |
|---|---|
| generatore (IRX → C++) | `tools/iop_aot.py` |
| build della dylib (genera e compila, ~4,5 min) | `tools/iop_aot.sh` → `work/iopaot/iop_aot.{cpp,dylib}` (derivati dal disco: restano in work/) |
| ABI tra emulatore IOP e dylib | `ext/.../ps2xIOP/include/ps2x/iop/iop_aot.h` |
| aggancio nell'interprete | `ext/.../ps2xIOP/src/emulator/iop_emulator.cpp` (`stepAot`, `aotAttach`), in `ps2recomp-local.patch` |
| caricamento della dylib, contatori a fine run | `recomp/runtime/pes6_iopmods.cpp` |
| app | `build_app.py` (passo `iopaot`, dylib in `Contents/Frameworks`), `launcher.sh` la accende se c'è (`PES6_IOP_AUDIO_AOT=0` in settings.txt la spegne) |

### 11.1 Come funziona

- **Traduzione** [F]. Il generatore legge l'ELF IRX, trova le tabelle degli stub d'import (magia 0x41E00000) e
  d'export, e segue il codice dalle radici: entry del modulo, puntatori `R_MIPS_32` (tabelle di salto, funzioni nei
  dati) e indirizzi costruiti con coppie HI16/LO16 che cadono nel testo (thread, server RPC, handler). Raggiunto: AUDIO
  98% del testo, LIBSD 97%, SDRDRV 85%, CRI_ADXI 87%; il resto (codice mai raggiunto dall'analisi) resta interpretato
  se mai ci si arriva.
- **Una funzione C++ per modulo**, con un'etichetta per ogni punto d'ingresso (bersagli di salto, indirizzi di
  ritorno dopo jal/jalr, radici) e uno `switch` su `pc − base` per i salti dinamici (`jr`, `jalr`, tabelle). I 31
  registri sono variabili locali, copiate da e verso lo stato della CPU IOP a ogni chiamata.
- **Semantica copiata dall'interprete** (`iop_cpu_exec.inl`), stranezze comprese: `jalr` con rd = 0 scrive ra; ra
  scritto prima di leggere il registro bersaglio; divisione per zero come l'interprete; condizione del salto valutata
  prima dello slot di ritardo.
- **Rilocazione** [F]. Il codice tiene gli offset dalla base. I salti `j`/`jal` con `R_MIPS_26` sono etichette; ra =
  base + offset. Gli immediati HI16/LO16 rilocati si leggono dalla RAM IOP al caricamento, dopo il loader: il codice
  usa esattamente quello che eseguirebbe l'interprete. Al caricamento `attach()` confronta ogni altra parola del testo
  con l'IRX (e le `R_MIPS_26`/`R_MIPS_32` con il valore atteso alla base data): una sola differenza e il modulo resta
  interpretato. Provato a due basi diverse: 0x47A00/0xC7400 (tutti i moduli) e 0x10000/0x17A00 (moduli minimi).
- **Riconoscimento del modulo**: dimensione e FNV-1a del file IRX, al caricamento (`loadImage`), prima dello start.
- **Tempi identici all'interprete** [F]. L'interprete può fermarsi fra due istruzioni qualsiasi: fine del budget del
  `runCpu` (slice da 256), completamento DMA dovuto, callback guest dovuta. Il codice ricompilato riceve il massimo di
  istruzioni eseguibili prima del primo di questi punti; ogni etichetta controlla che le istruzioni fino al prossimo
  punto di controllo (la prossima etichetta o il salto con il suo slot) ci stiano, se no torna all'interprete lì. Nei
  tratti diritti lunghi c'è un punto di controllo ogni 8 istruzioni (senza, un tratto più lungo del resto della slice
  non partiva mai: 57 M di istruzioni CRI restavano interpretate). Ogni istruzione conta un ciclo come
  nell'interprete.
- **Cosa resta all'interprete**: gli stub d'import (sysmem, thbase, libsd, … restano HLE come prima), `syscall`,
  `break` (i controlli di divisione per zero), `add`/`addi`/`sub` (eccezione di overflow: nessuno nei quattro moduli),
  cop0, lwl/lwr, una parola sconosciuta; l'ingresso in uno slot di ritardo o con un load ancora in sospeso.
- **Store fuori dalla RAM** (registri SPU2, DMA, INTC: LIBSD li scrive direttamente): passano per la write
  dell'emulatore con il contatore dei cicli a quell'istruzione (`schedulePendingDma` vede lo stesso ciclo), e il codice
  torna all'interprete subito dopo: una DMA avviata o un'interruzione cambiata sono viste al punto giusto.
- **Ritardo dei load** [F]. L'interprete applica il valore caricato dopo l'istruzione successiva; il codice
  ricompilato subito. Differiscono solo se l'istruzione dopo il load legge il registro caricato: il generatore cerca
  queste coppie (anche dopo un load nello slot di ritardo, sui bersagli) e si rifiuta se ne trova. Nei quattro moduli:
  zero.
- **Codice automodificante**: nessuno visto. `PS2X_IOP_AOT_CHECK=1` ricontrolla il testo in RAM ogni 4096 chiamate e,
  se cambia, stacca il modulo.
- **Salti calcolati non risolti**: non ce ne sono di bloccanti. Un `jr` verso un indirizzo che non è un'etichetta
  torna all'interprete, che prosegue fino alla prossima etichetta.

### 11.2 Verifica

Run deterministiche del profilo `audio` (fino a vb5400, avvio → menu → partita), con in più `PS2X_SPU2_TRACE=1` e
`PS2X_SPU2_TRACE_REGS=1`; build `work/harness-build-app` dal worktree pulito (cartelle `work/iopaot/runs/`):

| confronto | moduli ricompilati | stato EE/SPR/IOP (107 punti) | scene | clip + sha flusso CRI + RMS WAV | traccia SPU2 (15.056 accessi ai registri, key-on) |
|---|---|---|---|---|---|
| `e0` interpretato vs `a0` | AUDIO, LIBSD | identico | identiche | identici | identica |
| `e0` vs `a2` | i quattro | identico | identiche | identici | identica |
| `n0` (CRI nativo + moduli minimi) vs `na2` | AUDIO, LIBSD, SDRDRV | identico | identiche | identici | identica |

Lo stato IOP hashato è tutta la RAM IOP: thread, code, banche, buffer di CRI e di AUDIO sono uguali byte per byte ogni
50 vblank. Quote di istruzioni IOP eseguite dal codice ricompilato, run intere: `a2` 97,4% (338 M su 347 M), `na2` 97,3%
(126 M su 129 M); il resto sono stub d'import, kernel e codice non raggiunto o fuori dai punti di controllo.
`tools/port_check.sh` (interruttori spenti, stesso binario): base, user, wide, hud, menus, native, replay identici; il profilo
`patch` si è fermato su uno switch non ancora catalogato del lavoro di fase 4 in corso (`PES6_REWRITE_VERIFY_WINDOW`,
non committato), non su questo lavoro.

### 11.3 CPU

`PS2X_BENCH=4400:4900` (partita), audio acceso, `work/iopaot/bench.sh`/`bench2.sh`, run `b*`/`c*`. Per tutto il tempo l'altro
lavoro teneva acceso un emulatore: i cicli sono rumorosi (±6%), le istruzioni meno (ma ±2% tra run uguali con la
macchina carica: `cn1`/`cn2` a 45–48 vblank/s ne contano 78 invece di 70, scartate).

| run | IOP ricompilato | thread di gioco Minstr/vb | thread di gioco Mcicli/vb | processo Minstr/vb |
|---|---|---|---|---|
| CRI emulato, interpretato (`be1`, `be2`, `ce1`, `ce2`) | — | 83,9 / 82,9 / 87,1 / 85,7 | 21,7 / 23,1 / 22,8 / 22,0 | 265,1 / 263,2 / 265,7 / 264,5 |
| CRI emulato, solo AUDIO+LIBSD (`bea1`, `bea2`) | 28,6% | 83,3 / 83,6 | 22,9 / 21,8 | 265,0 / 264,7 |
| CRI emulato, i quattro moduli (`cea1`, `cea2`) | 97,6% | **75,4 / 77,2** | 22,0 / 21,6 | 255,4 / 256,0 |
| CRI nativo + moduli minimi, interpretato (`bn1`, `bn2`) | — | 70,4 / 70,3 | 20,7 / 20,1 | 223,5 / 223,4 |
| CRI nativo + minimi, AUDIO+LIBSD (`bna1`, `bna2`) | 95,3% | 68,1 / 68,0 | 20,7 / 19,6 | 221,2 / 221,1 |
| CRI nativo + minimi, i quattro (`cna1`, `cna2`) | 97,4% | **68,2 / 67,7** | 20,6 / 20,5 | 221,4 / 220,9 |

- [F] Istruzioni IOP interpretate nella finestra: CRI emulato 52,5 M → 1,3 M (−97,6%); CRI nativo + minimi 15,5 M → 0,4 M.
- [F] Istruzioni del thread di gioco: CRI emulato −9% circa (84,9 → 76,3 di media), CRI nativo + minimi −3,5% (70,4 →
  67,9). Processo: −3,4% e −1%.
- [I] Cicli del thread di gioco: entro il rumore di questa sessione (CRI nativo + minimi: 20,4 → 20,3 di media; CRI
  emulato 22,4 → 21,8). Va rimisurato a macchina ferma.
- Con il CRI emulato l'AOT toglie gran parte di quello che toglieva il renderer nostro (§9.5: 82 → 70), senza
  toccare il comportamento; con il renderer nostro resta il guadagno più piccolo di AUDIO (≈ 2,4 Minstr/vb).
- Costo: dylib 1,6 MB (4,5 min di compilazione); 6.100 etichette in quattro funzioni.

### 11.4 Limiti, e l'interprete IOP spento del tutto

- **Ancora interpretato** (2,4–2,6% delle istruzioni IOP): gli stub d'import (ogni import passa dall'interprete: una
  istruzione e il dispatch HLE), gli ingressi che non sono etichette (ritorni da import su un punto non etichettato non
  ce ne sono; restano i ritorni dopo un'uscita a metà tratto) e i tratti che non entrano nel resto della slice.
  `misses` (chiamate senza istruzioni eseguite) ~2.000 per vblank in partita: costano una chiamata ciascuna.
- **Non verificato**: una partita giocata (più effetti e telecronaca: le run sono 24 s senza tasti, ma il codice è lo
  stesso e il confronto è istruzione per istruzione); `PES6_LOAD_TURBO` e la finestra con i confronti di stato (la
  partita di controllo con la config dell'utente, turbo compreso, è arrivata in partita con audio al 99% del tempo reale
  e 0 underrun, ma senza confronto con la via interpretata: in tempo reale le run non sono ripetibili); i salvataggi di
  stato (`PS2X_SAVESTATE`): lo stato dell'AOT è la base del modulo, uguale dopo un ripristino, ma non provato.
- **Profilo IOP** (`PS2X_IOP_PROF`): l'istogramma per pc conta solo le istruzioni interpretate.
- **Spegnere l'interprete IOP del tutto** (valutazione, non fatto): con CRI nativo + moduli minimi + AOT, sotto restano
  da emulare solo gli stub d'import e il kernel (scheduler dei thread, semafori, timer, interruzioni DMA/SPU2), che sono
  già C++ (HLE). L'interprete esegue ~0,4 M istruzioni ogni 500 vblank in partita: costa ormai meno dello scheduler che
  lo chiama. Toglierlo davvero vuol dire che il codice ricompilato chiami gli import direttamente (senza tornare
  all'interprete per lo stub) e che i thread IOP diventino coroutine host con gli stessi punti di cambio; il guadagno
  in CPU sarebbe piccolo (il grosso, scheduler IOP e SPU2 a 4,8%, resta), il rischio sui tempi alto. Il passo che conta
  di più resta la SPU2 (§6, 3d) se si vuole il mixer host al posto dei registri.

## 12. Fase 3d: la SPU2 a blocchi, stessi numeri (1/12)

Strada scelta: **ottimizzare l'emulatore che c'è, al campione uguale**, non un mixer «funzionale» nuovo. La SPU2 di ext
è già C++ nativo (ADPCM, ADSR, Hermite, riverbero); il costo misurato non era l'aritmetica di per sé ma il farla un
campione alla volta, ~2,3 campioni per chiamata, con il sink chiamato ogni volta. Un mixer diverso avrebbe cambiato i
campioni e dato un confronto solo «inudibile»; questo dà un confronto esatto. `PS2X_SPU2=fast` (default), `=ref` il
codice per campione di prima, tenuto come riferimento. File: `ext/.../spu2/spu2.{h,cpp}` (in `ps2recomp-audio.patch`),
una riga in `iop_emulator.cpp` (in `ps2recomp-local.patch`).

### 12.1 Misura di partenza (ref)

- `sample` di 7 s in partita (vb4400–4900, CRI emulato + AOT come nell'app, WAV acceso): `Spu2::advanceTo` = 61 campioni
  su 1.566 attivi del thread di gioco (**3,9%**): `mixSample` 36 (voci 31, riverbero 10), sink 16 (scrittura del WAV a
  pezzi di 1–2 campioni), il resto chiamate.
- Contatori (`PS2X_SPU2_PROF`, run intere fino a vb5400, 107 s di suono): 2,22 M chiamate di `advanceTo` (20.800/s),
  5,18 M campioni, 9,69 M campioni-voce (in media 1,9 voci accese), 619.571 letture di registri (5.800/s, quasi tutte
  ENVX: AUDIO.IRX interroga le voci ~120 volte per vblank), 3.861 scritture, 0 voci con rumore o modulazione di pitch,
  interruzione SPU2 mai abilitata (ATTR & 0x40 mai scritto).
- Tempo host della SPU2 (run `R3`/`R4`, ref): 572–608 ms di calcolo + 197–389 ms di sink per 107 s di suono.

### 12.2 Come funziona `fast`

- `advanceTo` conta soltanto i campioni dovuti. Si fanno quando qualcuno può vedere la differenza:
  - scrittura di un registro o DMA: prima tutti i campioni in sospeso, poi l'accesso (come lo vede il riferimento);
  - lettura di ENVX/VOLXL/VOLXR/NAX di una voce: **solo quella voce** si mette in pari (le voci non dipendono l'una
    dall'altra senza rumore né modulazione di pitch); gli altri registri letti sono semplice memoria;
  - lettura di ENDX, MVOLX, IRQINFO; interruzione SPU2 abilitata (allora a ogni `advanceTo`, come prima); reset;
    256 campioni in sospeso;
  - fine di ogni giro dell'IOP solo se c'è una sorgente host dell'ingresso AutoDMA (il renderer CRI nostro legge la
    memoria EE mentre i campioni si fanno).
- Un blocco: voce per voce (stato nei registri della CPU, volumi fissi una volta sola), poi i mixer dei core campione
  per campione; gli offset del riverbero ridotti una volta per blocco invece di ~40 modulo per passo. Rumore o
  modulazione di pitch: il mixer per campione del riferimento per quel blocco (mai successo).
- Differenze dal riferimento, volute: il sink riceve pezzi più grandi (fino a 5 ms dopo); i campioni in sospeso quando
  il processo esce non si fanno (126 nelle run sotto); una voce che suonasse dall'area di lavoro del riverbero la
  leggerebbe prima delle scritture del riverbero di quel blocco (mai visto: contato e scritto nel log).
- `pes6_audio.cpp`: durante la run l'header del WAV dice i secondi interi (il conteggio esatto a `shutdownAudio`),
  così il file non dipende dalla grandezza dei pezzi.
- Bug trovato e corretto durante la verifica: `reset()` (riavvio dell'IOP all'avvio) buttava i campioni in sospeso; da
  lì in poi tutta l'uscita era spostata di 48 campioni. Ora li fa prima.

### 12.3 Verifica

`work/spu2/` (`pc.sh` = profilo `audio` di port_check da solo con `PS2X_SPU2_TRACE`, `_TRACE_REGS`, `_PROF` e AOT;
`cmp.sh`; `full.sh`): run deterministiche intere (avvio → menu → partita, vb5400), `ref` contro `fast` sullo stesso
binario:

| confronto | stato EE/SPR/IOP (107 punti) | scene | clip | flusso CRI | WAV | traccia registri | KON/DMA | letture dell'IOP (valore e campione) | uscita (hash per secondo) |
|---|---|---|---|---|---|---|---|---|---|
| CRI emulato + AOT (come l'app) | identico | identiche | 78 identiche | identico | identico al campione su 5.184.651 campioni | 15.055 identiche | identici | 619.571 identiche | 107 s identici |
| CRI nostro + moduli minimi | identico | identiche | 59 identiche | identico | identico al campione, stessa lunghezza | 5.668 identiche | identici | 605.806 identiche | 107 s identici |

- Il codice `ref` dopo il riordino (`emitSample`, Hermite in una funzione) contro il binario di prima: stato, scene,
  contatori, WAV e traccia identici.
- Le letture comprendono ENVX (escluse dalla traccia testuale): hash di (campione, registro, valore) per ogni lettura.
- `tools/port_check.sh` (build dal worktree pulito al commit, `fast` di default): base, user, wide, hud, menus, menushd,
  native, replay e **audio** IDENTICO (il riferimento di `audio` era stato registrato con la SPU2 per campione); `patch`
  fermo solo su uno switch non catalogato del lavoro di fase 4 in corso (`PES6_REWRITE_VERIFY_POKE`, non committato), il
  controllo della patch locale è ok. I profili tranne `audio` girano con `PS2X_AUDIO=0`: lì la SPU2 non c'è.
- Partita di controllo in tempo reale headless con `settings.txt` dell'utente (letto, non toccato), copia della carta,
  la dylib AOT dell'app, filmato del Mac, 240 s: arrivata in partita, suono al 99% del tempo reale, 0 underrun, 0 voci
  nell'area del riverbero, 0 blocchi per campione. `PES 6.app` aggiornata con lo stesso binario (il precedente in
  `work/app-backups/`).

### 12.4 CPU

- Tempo host della SPU2, run intere (107 s di suono, WAV acceso): calcolo **572–608 → 293–316 ms (−48%)** (run `R3`–`R5` e `F3`–`F5`); sink 197–389 →
  123–174 ms. Blocchi: 27.000 (≈190 campioni l'uno), messe in pari di una voce 606.000.
- `sample` in partita senza WAV (`pf1`): SPU2 **1,7%** del thread di gioco attivo (era 3,9% con il WAV): voci 14 campioni,
  mixer dei core 10 (riverbero 7), messe in pari 4.
- Bench in partita a coppie (`ref` e `fast` affiancati, stessa macchina, CRI emulato + AOT, senza WAV, `bench.sh`):
  thread di gioco **−1,4% / −2,0%** di istruzioni (78,0 → 76,5; 74,5 → 73,4 Minstr/vb) e di cicli (20,33 → 19,94; 19,83 →
  19,55 Mcicli/vb).
- Con il renderer CRI nostro (`PES6_AUDIO_CRI=native`) nessun guadagno: la sorgente host obbliga a fare i campioni alla
  fine di ogni giro dell'IOP (1,9 M blocchi). Per guadagnare anche lì il renderer dovrebbe dire alla SPU2 quando l'EE
  tocca gli anelli SJ (il decoder ADX li scrive direttamente): non fatto.
- Resta ~1% del thread di gioco: voci (envelope e Hermite per campione) e riverbero a 24 kHz del core 0, che gira anche
  in silenzio. Toglierlo del tutto vuol dire cambiare l'aritmetica (un mixer non esatto).

### 12.5 Cosa non è verificato

- Una partita giocata (più effetti, più voci); `PES6_LOAD_TURBO`; la finestra.
- Save state: un salvataggio con campioni in sospeso, dopo il caricamento, li rifà (≤5 ms ripetuti); non provato.
- I filmati del Mac (`PES6_MOVIES=mac`, `ps2x_spu2_emit` da un altro thread): i ≤5 ms in sospeso all'inizio del filmato
  escono dopo il suo audio invece che prima.
- Le vie mai esercitate da PES6: rumore, modulazione di pitch, interruzione SPU2, voce nell'area del riverbero.

## 13. Servizio dei comandi AUDIO.IRX, fase 3c (15/12)

`PES6_AUDIO_RPC=1` sostituisce il produttore RPC del sid `0x770` (tappa 4 di
`AUDIO_DRIVER.md` §7). Il bridge controlla la registrazione e l'indirizzo del buffer.
`IopEmulator::Impl::serveAudio` in `services/audio_rpc.inl` usa gli offset relativi alla
base del modulo. Sono condivisi con il worker i semafori, i parametri dei banchi e dei
gruppi, il latch dell'upload, la risposta persistente a `+15EC0` e la FIFO a `+164F8`.
Anche i setter lasciano visibili le parole precedenti della risposta. Le richieste
di riproduzione assegnano un numero progressivo e mettono in coda i parametri della voce.

[I] Il costo in istruzioni dei due selettori, degli import e degli handler serve a
conservare il punto in cui gli eventi IOP raggiungono il mixer. Il percorso nativo
lascia l'RPC al modulo se la finestra prima del prossimo evento è troppo stretta o la
firma non corrisponde. Per un comando sconosciuto riprende all'inizio del record.
Il comando `0x22000039` sostituisce anche l'helper effetti a `+85A0` e i due SetParam.
Controlla i puntatori dei due canali nella tabella LIBSD prima di aggiornare entrambi
i volumi, avanzando l'orologio al ciclo di ciascuna scrittura. Il produttore usa PollSema
prima di modificare la FIFO o il latch. Se il semaforo è occupato, torna al record originale
perché la sospensione avvenga nello stack del modulo.
Nessun nuovo default. **AUDIO.IRX resta caricato**. L'avanzamento delle DMA, l'allocazione
delle voci e il sequencer KDT1 dipendono ancora dal worker IOP. Non si può togliere il
worker al solo ricevimento dei comandi. I key-on di note generate a fine tick avvengono
al tick successivo e le attese dell'EE osservano il completamento degli upload.

### 13.1 Confronto a parità di moduli [F]

`work/codex/audioB.sh`, pad breve fino a vb5400, deterministico, AOT, audio su file,
`PES6_AUDIO_CLIPS=1 PES6_IOP_PROBE=1 PES6_IOP_PROBE_SND=1 PES6_AUDIO_RPC_TRACE=1`,
`PS2X_SPU2_TRACE=1 PS2X_SPU2_TRACE_REGS=1 PS2X_SPU2_PROF=1`.
`PS2X_SPU2_CORE0_OUT=<file>` cattura PCM s16 stereo 48 kHz subito prima dell'ingresso
nel core 1. Il WAV isolato è ottenuto aggiungendo l'intestazione a quel PCM. La traccia
`[audio:rpc]` comprende hash FNV-1a 32 bit dei byte inviati, dei 16 byte della
risposta e della FIFO occupata, profondità e numero progressivo. La traccia `[spu2:at]`
con PROF e TRACE_REGS riporta il ciclo SPU2 e l'indice del campione alla scrittura.
Si tratta del confine di campione raggiunto dal mixer, senza risoluzione sub-campione.

| Verifica spento / acceso | `aud0` / `aud2` | `audmin0` / `audmin2` |
|---|---:|---:|
| Moduli | standard | min + CRI nativo |
| Comandi, hash risposte e FIFO uguali | 477/477 | 473/473 |
| Immediati / in coda | 401 / 76 | 401 / 72 |
| Volumi effetti nativi tra gli immediati | 4 | 4 |
| Ritorni al modulo / semafori occupati | 0 / 0 | 0 / 0 |
| Accessi SPU2 tracciati uguali | 15.057 | 5.669 |
| Scritture uguali anche per campione | 3.866 | 4.583 |
| Eventi clip uguali | 77 | 59 |
| Hash completi / cambi scena uguali | 107 / 26 | 107 / 26 |
| WAV totale, byte identici | 20.738.648 | 20.737.024 |
| WAV core 0, byte identici | 20.738.648 | 20.737.024 |
| Flusso CRI, byte identici | 20.690.944 | 20.739.072 |

[F] `cmp` dà 0 su stato, scene e i tre file audio di ciascuna coppia. Identici anche i
sei hash periodici delle letture. Nelle prime due prove (`aud1`, `audmin1`) i quattro
comandi di volume passavano ancora dall'helper del modulo. Anche quelle prove davano
gli stessi file. Nessuno dei 477 RPC della prima prova raggruppava più comandi.
Non sono coperte la pausa, la contesa sui semafori e le forme di pacchetto assenti
da questa partita.

### 13.2 Verifica dei default [F]

Stesso binario e script di §13.1. `PES6_AUDIO_RPC` spento per isolare ciascun cambiamento.
`tools/audio_compare.py clips` con tolleranza 2 vb. Riferimento `aud0`, 77 eventi.

| Run | Opzioni | Eventi | Prima frase diversa | Scene |
|---|---|---:|---|---|
| `audcri` | `PES6_AUDIO_CRI=native` | 59 | evento 41, 8392 a vb4824 contro 10970 a vb4911 | diverse |
| `audmods` | `PES6_IOP_MODULES=min` | 65 | evento 32, 6764 contro 6768 a vb4679 | identiche |
| `audmin0` | entrambe | 59 | evento 41 come `audcri` | diverse |

**DIVERSO** in tutti e tre i confronti delle clip e dello stato. Contro `aud0`, il WAV di
`audmin0` è in ritardo di 2.418 campioni nella stima di `audio_compare.py wav` (50,38 ms).
[I] L'allineamento non può compensare la scelta di un'altra frase. Restano i default
CRI emulato e insieme completo dei moduli.

## 14. Worker AUDIO.IRX (15/12, opt-in)

`PES6_AUDIO_WORKER=1` requires a new provider built with `tools/iop_aot.sh`.
The generator embeds `recomp/runtime/pes6_audio_worker.inl` only for the matching
AUDIO image (size and FNV). The usual relocated-code check still applies at load.
The RPC producer (`PES6_AUDIO_RPC`) and worker switches are independent.

| Driver stage | Native work | Boundary retained |
|---|---|---|
| Upload, +94E8 | Bank registration, phase progression, retries, transfer address and acknowledgement | Wait/SignalSema, interrupt mask, VoiceTrans and status imports |
| Allocation, +2F80 | Class and group rules, rotating cursor, free and forced passes, class 6 replacement | ENVX read via LIBSD at the original sample |
| KDT1, +2DC4 and +23E4 | Pause rules, track scheduling, delta decoder, scaled tempo, opcode and parameter dispatch, same-tick and end flags | Note and controller helpers, loop effects, instrument lookup, hardware writes |

Each block accounts for the executed IOP instructions including delay slots.
A short budget, an unsupported class or an out-of-range track returns to the
original block before the first write. The IOP kernel schedules the thread.
The worker still needs the module, its shared state and the original imports.

[F] `work/codex/g2/test.cpp` uses an IOP snapshot and the original provider.
1,532 synthetic cases matched PC, instruction count, all integer registers,
HI/LO, RAM and ownership marks. These include retries, busy and exhausted
groups, note on/off, controller branches and track end. The test stops at the
next dispatcher boundary. Coverage of the live game is reported separately.

### 14.1 Game traces [F]

Same script and comparisons as §13.1. `work/codex/g2/audio.sh`, regenerated
AOT provider `aotB4`, RPC and worker on, watch on 376A98, ADXF probe on.
Each column compares against the original provider **with the same modules**.

| Measure | Standard | Native CRI | Minimal modules | Both |
|---|---:|---:|---:|---:|
| RPC calls | 477 | 473 | 469 | 473 |
| SPU2 accesses | 15,057 | 5,667 | 14,913 | 5,669 |
| Writes with sample position | 3,866 | 4,581 | 3,722 | 4,583 |
| Clip events | 77 | 59 | 65 | 59 |
| Native transfer submissions / completions | 50 / 41 | 46 / 46 | 48 / 48 | 46 / 49 |
| Native grants / KDT1 events | 44 / 975 | 39 / 1,344 | 33 / 1,022 | 45 / 1,316 |
| Short slices handed back to AOT | 84,976 | 86,800 | 84,560 | 87,278 |

All four comparisons **IDENTICO** on RPC and FIFO, registers, sample positions,
six read hashes, clips, 107 state hashes and 26 scenes. Byte comparisons returned
zero on mixed WAV, core 0 WAV and CRI stream in each pair. A submission and its
completion can run on different paths. No forced grant occurred in these games.

### 14.2 Commentary selection [F]

`24F15C` takes the low 16 bits of s1 as the AFS entry. The EE calls
`ADXT_StartAfs` at `24F168`. The clip probe logs the entry before this call.
The two different requests in §13.2 therefore predate decoding of the new clip.
`g2/probes.py` compares the ADXF completion log. `g2/rng.py` reconstructs
steps between successive observations of `376A98` using the shifts at
`151EB8..151EC4`, starting again after the seed change near vb925.

- **Minimal modules**. All 276 ADXF completions have identical object, status,
  size and FNV, 11 change vblank. The first is 4/35, 114 sectors, at vb4181
  instead of 4182. RNG state first moves a frame earlier at vb4215. At vb4570
  the two states are six steps apart. Talk 0 changes to status 4 at vb4570
  versus 4571. At vb4679 the states are 26 steps apart and the next requests
  select 6764 and 6768 respectively.
- **Native CRI**. The first 276 completed reads match in content. The extra
  read, 1/613, completes at vb5045, after the different request. Scene 8 starts
  at vb4181 instead of 4179. The RNG is two steps behind at vb4367 and 82
  behind at vb4809, before entry 8392 at vb4824 versus 10970 at vb4911.

[I] Timing has already changed before the first differing entry in both cases.
The file probe covers ADXF block reads. It cannot certify every streaming byte
or identify the precise RNG call responsible for the choice. Delaying only the
end of the preceding clip would leave earlier differences intact.

### 14.3 Guest timing and commentary, controlled trials [F]

`PS2X_GUEST_DEADLINES=1`, standard modules and EE continuations, twice to
vb5400 (`deadlinec`, `deadlined`). **IDENTICO** on 107 state hashes, 26 scenes,
469 calls, 65 events, 14,913 SPU2 accesses, 3,722 writes with sample positions,
six read hashes and the three audio files. Against `aud0`, **DIVERSO** on
100 hashes starting at vb150 and on the same request at index 32 as minimal
modules. With guest deadlines on both sides, switching to minimal modules
keeps all 276 read times and hashes, RNG observations and requests identical.
Four status or stop events move one vblank earlier. The two-vblank tolerance
passes for these 65 events. Native CRI still produces 59 events, all identical
to its own previous output in §13.2.

For a separate causal test, a private build of the file probe in `work/codex/g2`
held back the first observed ADXF status 3 until the operation had taken at
least the duration seen in another run. This was conditional on the same
read index, sector count and FNV. Data, RNG, clip requests and SPU2 output
were never supplied by the probe. No reference-dependent rule ships.

- `holdmods` (minimal modules) and `holdtime` (standard, guest deadlines),
  using `audbase` durations. Exactly one extra busy reply, read 265 at
  vb4181. Both restore all 1,294 observed RNG changes, entry 6768 at vb4679
  and entry 10970 at vb4911. The preceding status 4 in `holdmods` remains
  at vb4570. This rules out the single explanation proposed in §9.2 for
  event 32. Two later reads still complete a frame late. In both tests the
  previous talk stops at vb5066 versus 5065 and the first different request
  is now event 59, entry 9117 at vb5182 versus 7223 at vb5071. **DIVERSO**.
- `holdcri` (native CRI) with the same minimum durations delays read 88 by
  one vblank at vb2167. No change in the 59 clip events. This check can
  delay an early completion but cannot advance a late one.
- Reverse experiment `late`, emulated CRI, all modules, minimum durations
  from `audcri` during scene 5 only. This holds reads 174 and 180 at vb3580
  and 3611, one extra vblank each. Scene 8 moves from vb4179 to 4181.
  **All 59 clip events match native CRI exactly**, including 8392 at vb4824.
  All 277 read payloads and 1,285 RNG values in order match that run.
  Sixteen early RNG timestamps and 118 read timestamps still differ.
- `crifast`, native CRI with `PES6_AUDIO_CRI_SYNC=1:0`. Scene 8 starts at
  vb4179 again, but the first differing request is now event 32, 6764 at
  vb4677. Only 56 events remain. **DIVERSO**.

[I] Timing alone can reproduce the different requests in §13.2. A fixed
one-frame shift of the decoder is insufficient. The next comparison point
is the allocation of file-server slots to streams before scene 8, then
the stop and consumption times of the previous talk. Neither experimental
clock nor either audio configuration replaces the historical reference.

### 14.4 Keeping the keyboard RPC [F]

`PES6_IOP_MODULES=min+usb` skips 11 modules. It keeps USBD and USBKEYBD
and runs the original keyboard library and RPCs. The older `min` mode skips
13 and answers keyboard queries on the EE. The default still loads all
modules. With native CRI, CRI_ADXI is omitted independently in either mode.

Two private runs of a diagnostic module selector with
`PES6_FILE_SERVICE=shadow PES6_FILE_SERVICE_LOG=1`, separate the USB pair
from the other eleven. Both tests read 11,130 sectors through ADXF. The
independent disc comparison matched every byte of all 276 completed reads,
with zero failures or unresolved requests. Both submit AFS 4/35 in pass
5536. The next two disc requests trade places.

| Modules skipped | Pass 5537, vb4180 | Pass 5538, vb4181 | 4/35 complete | Event 32 |
|---|---|---|---:|---:|
| Eleven, retaining USB (`usbkeep2`) | Stream 3, 8 sectors | 4/35, 114 sectors | 4182 | 6768 |
| Only the USB pair (`usbskip`) | 4/35, 114 sectors | Stream 3, 8 sectors | 4181 | 6764 |

The latter run has 65 events. Talk 0 changes to status 4 at vb4572 versus
4570 in the original `min` run. Both choose 6764 at vb4679. Keeping USB
restores the original order of disc accesses without prerecorded delays.

`g2/plus`, final selector, standard CRI, without the shadow check. **IDENTICO**
to `usbkeep2` on all trace and file comparisons. Against `aud0`, 77/77 clip
events at exactly the same vblank, 26 identical scenes. The separate probe
comparison against `audbase` also gives identical times for 276 reads and
1,294 RNG samples. **DIVERSO** on all 107 full state hashes, 49 of 15,057
SPU2 register accesses, 3,249 of 3,866 sample positions, both WAVs and the
CRI stream. Keeping USB while enabling native CRI (`pluscri`) still gives
59 events, with entry 8392 at vb4824.

`g2/plusworker`, same reduced modules, regenerated AOT provider with RPC
and worker on. **IDENTICO** to `plus` on all 477 calls, 77 events, 15,057
accesses, 3,866 write positions, six read hashes, 107 state hashes, 26
scenes, both WAVs and the CRI stream. The service handled 400 immediate
and 76 queued calls and declined one. The worker handled 43 grants and
982 KDT1 events. It deferred 84,722 short slices. Full modules remain the
default. These tests cover the short match through vb5400.

## 15. Native driver operations and guest timing (15 Dec, opt-in)

### 15.1 AUDIO.IRX provider

`PES6_AUDIO_WORKER=service` adds the stages in `pes6_audio_service.inl` to
§14. Regenerate the provider with `tools/iop_aot.sh`. The generator checks
the entry points against labels of the matching module. The dispatch budget
is checked on entry and again for operations spanning multiple basic blocks.
A declined operation must leave registers, RAM and time untouched. The AOT
provider still supplies the original code and calling convention.

- Bank uploads now include the transaction frame, status and retry branches,
  semaphore and interrupt boundaries, and completion and cleanup. Semaphore
  waits and the actual transfer still enter the IOP kernel or LIBSD.
- The allocation frame includes the core and voice selection for ENVX and
  the return path. The hardware read is still made at the guest sample.
- A tick scans all 32 sequencer slots, including short slices, with track
  scheduling and KDT1 program changes, note initiation and release. A slice
  can end inside a scan. The shared cursor and the remaining work survive
  until the next dispatch. Instrument and hardware helpers remain.

[F] `work/codex/g3/test.cpp`, 3,772 differential cases including the 1,532
from §14. Zero errors on PC, cost, all integer registers, HI/LO, RAM and
ownership marks. The fixture supplies the caller's register state on internal
entries. The original provider is the oracle. These tests cover individual
operations independently of the trace comparisons below.

[F] `g3/budgets.cpp` uses eight budgets at and above each entry's generated
minimum. Of 30,176 calls, 22,656 returned a new PC and matched the original
provider with no budget overrun. 7,520 declined before changing registers,
RAM, ownership or time. `g3/provider.cpp` replayed the accepted cases with
the actual compiled provider `aotB7`, with the service on and off at the exact
accepted cost. Zero differences on either run. The compiled service declined
1,888 entries with this tighter limit, covered by the original blocks.

### 15.1.1 Driver comparisons [F]

`g3/worker7.log`, vb5400 with `PES6_AUDIO_RPC=1`,
`PES6_AUDIO_WORKER=service` and the regenerated provider. Each row compares
against the original provider **at the same CRI setting and module set**.
The two native rows without guest timing retain their original 59 events.

| Modules and CRI | RPCs | SPU2 accesses | Timed writes | Events | Uploads submitted / completed | Grants | KDT1 events | Short slices |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Standard, emulated | 477 | 15,057 | 3,866 | 77 | 54 / 54 | 44 | 975 | 1,471 |
| Standard, native guest timing | 477 | 4,943 | 3,857 | 77 | 54 / 52 | 42 | 979 | 1,462 |
| Standard, native 3:0 | 473 | 5,667 | 4,581 | 59 | 53 / 53 | 39 | 1,344 | 1,813 |
| min, emulated | 469 | 14,913 | 3,722 | 65 | 53 / 53 | 33 | 1,022 | 1,420 |
| min, native 3:0 | 473 | 5,669 | 4,583 | 59 | 54 / 53 | 45 | 1,316 | 1,925 |
| min+usb, emulated | 477 | 15,057 | 3,866 | 77 | 51 / 53 | 43 | 982 | 1,436 |

**IDENTICO** in all six pairs on RPC requests, replies and FIFO, registers,
sample positions, six read hashes, clip events, 107 full hashes and 26 scenes.
Mixed WAV, core 0 WAV and CRI are byte-identical within each pair. The SPU2
comparison takes records even after a prefix on the same line and excludes
only the host nanosecond counters. In the native guest timing row all 276
ADXF completions and all 77 events still match emulated CRI.

In the standard emulated row the service handles 12,406 transaction entries,
74 allocations, 603,325 ENVX calls, 12,213 ticks, 39 program changes, 90 notes
and 83 releases. 123,495 operations split at a guest deadline. The counted
short slices fell from 84,976 in §14 to 1,471. One RPC declines under
`min+usb`, none in the other five rows. Submission and completion counters
cover native stages only. A transaction can cross between native code and
the provider. This remains a hybrid service requiring the original module.

### 15.2 Commentary with native CRI

Use `PES6_AUDIO_CRI=native PES6_AUDIO_CRI_SYNC=guest`, standard modules,
guest ADXF and the original clock. This is separate from the global
`PS2X_GUEST_DEADLINES` experiment. Two effects are modelled in
`pes6_audio_cri.cpp`.

1. ADXF_GetStat can report a completed guest read no earlier than the
   request tick plus one tick per 512 sectors, a completion tick and one
   extra tick on the first nonempty request. Reads still wait for the real
   disc. The bound never promotes a busy or failed transfer to success.
   It covers the 16 handles in the SLES pool. Close discards the deadline.
2. The music renderer (RNA 2, talk 1 on this ELF) replenishes its stereo
   buffer using the preceding exchange's consumption. The crowd and speech
   use current credit. Playback, GetNumData and the 3:0 mixer clock stay
   unchanged. No clip or file number, payload, captured schedule or absolute
   vblank is used.

[F] `work/codex/g3`, same pad to vb5400. Completion ticks seen by the EE,
zero-based indices. Only the first row uses emulated CRI.

| Run | 0 | 88 | 174 | 180 | 265 | Scene 8 | Clip events |
|---|---:|---:|---:|---:|---:|---:|---:|
| orig, emulated CRI | 128 | 2168 | 3580 | 3610 | 4182 | 4179 | 77 |
| cri, existing 3:0 | 127 | 2167 | 3581 | 3612 | 4184 | 4181 | 59 |
| s1, late credit for both stereo streams | 128 | 2168 | 3580 | 3610 | 4181 | 4179 | 65 |
| guest, late credit for music | 128 | 2168 | 3580 | 3610 | 4182 | 4179 | 77 |

[F] In `s1` the crowd reads at vb4181. In `guest` it takes pass 5537 at
vb4180, ahead of the 114 sectors for 4/35. All 276 ADXF completions have
identical tick, status, size and FNV. Shadow comparison of 11,130 sectors
found zero differences and zero unresolved files. Issue ticks match on
275/276 requests. The first is submitted at vb125 instead of 126. All 1,294
observed RNG changes and 26 scene lines coincide. Clip logs are byte-identical.
`tools/audio_compare.py clips` with `--tol 0` reports 77/77 and maximum shift
zero, including entry 10970 at vb4911 (index 41) and 7223 at vb5071 (59).

[F] Against emulated CRI, **DIVERSO** on all 107 full hashes, 10/477 RPC
records, SPU2 accesses, sample positions, six read hashes and the three
audio files. The music and crowd disc streams still show one-tick shifts
outside the conflicting passes. [I] The cold tick and the music receipt are
empirical models of missing work and DTX phase. The probe observes completion
at the public API, not the instant the drive finishes. This result is limited
to the tested script, guest file backend, clock and module set.

[F] `g3/unprobed` repeats the native run without the file probe, file
service or RNG watch. **IDENTICO** to `guest` on all 107 state hashes, 26
scenes, 477 RPCs, 4,943 SPU2 accesses, 3,857 sample positions, six read hashes
and the three audio files. Still 77/77 events at zero tolerance.

### 15.3 Real-time runs with the integrated renderer [F]

`g3/fieldGuest` and `fieldService` used `full_match_entrance` with the
entrance skipped, turbo off, standard modules, RPC and the service enabled,
all game rewrites and EE continuations, Metal ×2 and headless presentation.
Both reached vb9000 and exited normally. Speakers off, all six 30-second
reports per run at 100%, 0 underruns and 0 dropped audio frames.

| CRI | Scene 8 | In-play ticks | RPCs | Declined / busy RPCs | Short slices | Native ENVX calls |
|---|---:|---:|---:|---:|---:|---:|
| Native guest timing | 4256 | 1,657 | 522 | 0 / 0 | 3,526 | 1,030,740 |
| Emulated | 4456 | 2,270 | 520 | 0 / 0 | 3,967 | 1,016,643 |

These runs measure throughput. The deterministic checks in §15.1 and §15.2
supply the equivalence tests. With turbo and the timed directional input
of `match_cross_long`, `liveGuest` ended in scene 5/2 and `liveService` in
scene 9/5 at vb12200. Neither counts as play. The earlier projection loop
and the headless exit race are described in GS_OFF §14.5.
