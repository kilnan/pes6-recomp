# Il servizio file nativo: progetto (12/12)

Prossimo confine della pista A dopo il pad (`PORT_PLAN.md` §5). Analisi statica fatta da Codex (gpt-6.3-astra,
sforzo alto, sola lettura) su richiesta, poi verificata a campione da me sul disassemblato: le firme di
`1810C0` (prende il semaforo `155A10`, chiama `15D668` ReadNw, rilascia con `155A00`), i due soli siti di `15D668`
nel codice, il ritorno `-3` di `15D4D8` per handle o buffer nulli e conteggio negativo. Il resto è come lo ha
scritto Codex, con le sue etichette [F]/[I]/[?]; il testo è in inglese come `BOUNDARY_CENSUS.md`.

In breve: il disco è già veloce (`sceCdRead` copia subito); quello che resta della PS2 è la macchina dei file della
CRI (ADXF/AFS/ADXSTM/CVFS) e i suoi tempi. Il taglio consigliato è sotto i nove wrapper del gioco
(`180FE0`–`181290`), alle nove funzioni ADXF, partendo dalle letture in blocco e lasciando com'è lo streaming audio
(`ADXT_StartAfs`) e dei filmati. Le completazioni vanno consegnate sul thread dell'EE al passo del server file della
CRI, mai dall'host, e verificate col muro dei tempi (`WALL=1`).

## Misura (passo 1 del piano, 12/12) [F]

`PES6_FILE_PROBE=1` (`recomp/runtime/pes6_fileprobe.cpp`) avvolge `ADXF_OpenAfs`, `ADXF_Open`, `ADXF_ReadNw`,
`ADXF_GetStat` e `ADXF_Close` e registra ogni lettura: file (partizione/voce), settori, destinazione, vblank della
richiesta e del primo `GetStat` che risponde «completo», e un checksum dei byte caricati. Non cambia lo stato del gioco
(137 impronte identiche con e senza, fino a vb7.000). Le aperture e le letture si registrano all'ingresso: entrambe
possono essere interrotte dallo scheduler e finire in un altro dispatch.

Partita intera CPU contro CPU (`cpu_vs_cpu.txt`, `LOGIC`, `WALL=1`, `PES6_REPLAY_SKIP`, fino a vb62.000):
- **453 letture, 16.624 settori (32,5 MiB)**: 273 prima del calcio d'inizio, 183 durante e dopo la partita. Per
  partizione: 375 da `0_TEXT` (1), 46 da `E_TEXT` (3), 23 da `OVER` (4, gli overlay), 9 da `E_SOUND` (2). La più
  grande è di 1.803 settori (3,5 MiB); molte sono di 1–2 settori.
- **Tempo di completamento**: 437 letture in 2 vblank dalla richiesta al primo «completo» visto dal gioco, 15 in 3,
  una in 5. Il disco HLE copia subito; i 2 vblank sono il passo del server file della CRI e il ritmo con cui il
  gioco interroga lo stato. Un servizio nativo che vuole lasciare la partita identica deve rispettare questo ritmo
  (completamento visibile allo stesso vblank), non essere più veloce.
- **Pad nativo contro originale, col muro**: il log delle letture è **identico riga per riga** (file, vblank,
  checksum). È il riferimento con cui confrontare il servizio nativo.

## Backend, ombra e letture native (passi 2–4, 12/12) [F]

`recomp/runtime/pes6_fileservice.cpp`, interruttore `PES6_FILE_SERVICE` (spento di default).

**Il backend.** Vede il disco come un file di settori da 2048 byte, trova i file nella directory ISO9660
(`isoLocate`) e le voci degli archivi AFS dalla tabella dell'archivio stesso. Su questo disco, in tutti e cinque gli
archivi, l'offset di ogni voce è un settore intero e coincide con la disposizione cumulativa arrotondata che costruisce
`ADXF_GetPtStat`: il dubbio del §2 sul padding non si pone.

**Ombra (`=shadow`).** Il percorso della CRI fa il lavoro vero; quando il gioco vede una lettura completa, il backend
rilegge gli stessi settori e li confronta con la RAM dell'EE. Partita intera col muro: **453 letture su 453
identiche** (32,5 MiB), nessuna dimensione diversa; impronte, scene e registro della sonda uguali alla run di
riferimento.

**Il ritmo della CRI, misurato.** Il server file (`0x15E3C8`, fasi 1–8 nella parola `0x37AC70`) fa al più **una
richiesta al disco per passaggio**, alla fase 8 (server dvci/srd `0x16D138`); uno stream chiede al più 512 settori per
volta (il limite della handle, `+0x2C`). Una lettura chiesta fra due passaggi prende il disco alla fase 8 del passaggio
successivo, uno slot ogni 512 settori, e diventa completa alla fase 5 (`adxf_ExecServer`) dopo l'ultimo slot:
`1 + ceil(n/512)` passaggi. Se in quel passaggio il disco serve già uno stream audio (`0_SOUND`, la musica), la lettura
aspetta un passaggio: sono le 10 letture su 453 che prendevano un passaggio in più. Questa regola, applicata alle
letture dal disco registrate (`PES6_FILE_SERVICE_LOG`), prevede **tutte le 453 letture** al passaggio esatto. Le
aperture non leggono il disco e partono sempre col server fermo (fase 0).

**Letture native (`=native`).** `ADXF_ReadNw` su una handle il cui file è noto all'host: la handle riceve gli stessi
campi che le dà `adxf_ReadNw32`, ma nessuno stream joint e nessuna richiesta ad ADXSTM. `adxf_ExecOne` su quella handle
aspetta gli slot del disco con la regola sopra (gli stream audio restano sul percorso della CRI e il servizio vede le
loro letture), poi copia i settori nella RAM dell'EE e porta la handle a «completa» con il cursore avanzato. Le
aperture tornano quasi sempre in un altro dispatch (pompano il server), quindi una handle si abbina alla sua apertura
per ordine e si conferma sui suoi campi (`+0x30` offset della voce nell'archivio, `+0x0C` dimensione); se non
coincidono la lettura resta alla CRI.

Partita intera CPU contro CPU col muro, contro l'ombra e contro la run di riferimento:
- **453 letture servite dall'host su 453**, nessuna lasciata alla CRI; 10 slot ceduti agli stream.
- **Ogni lettura completa allo stesso passaggio e allo stesso vblank** del riferimento.
- **Scene, scratchpad e IOP identici in tutte le 1.239 impronte.**
- La RAM dell'EE differisce solo nella contabilità della CRI, circa 50 parole stabili (dump a vb3.000, 8.000,
  30.000): le globali di ADXF `0x3789E0`–`0x378B04`, i contatori delle richieste SRD `0x3850F0` (scritti da
  `16C6D0`…`16D05C`), lo stato del lock SVM `0x396E10`, una parola di stack morto. Nessun dato del gioco.

Revisione di Codex (sola lettura, sforzo medio), correzioni applicate e partita rifatta con lo stesso risultato:
ogni lettura nativa ha una generazione (una handle chiusa, fermata o riusata non consuma slot), lo stop sincrono
`0x15D738` (da `Seek`, `Close` e dal caricatore delle partizioni) annulla la lettura nativa come fa con lo stream,
l'abbinamento controlla anche il nome del file nella handle (`+0x38`), le destinazioni devono essere RAM principale
allineata a 64 byte (lo scratchpad non viene più ripiegato nella RAM dalla maschera), `+0x20` cresce di 512 settori a
ogni slot come il cursore dello stream, il backend legge tutto o niente e azzera lo stato d'errore del file, e i
passaggi si contano all'ingresso del server. Lo stop asincrono `0x15D860` è gestito ma il gioco non lo usa (la sua
funzione pubblica `0x15D828` non ha chiamanti). Con l'interruttore spento l'hash finale resta `45f4b3a4a4379e93`.

Restano sul percorso della CRI: aperture, seek, chiusure, montaggio delle partizioni, gli stream audio (`ADXT`) e il
caricatore audio `253B80`. Prossimi passi: le aperture e le partizioni native (passo 6), poi uno strato sotto gli
stream audio, dove la regola degli slot va rovesciata (sarà il servizio a decidere quando legge lo stream).

## Aperture, chiusure, montaggio: misura e decisione (13/12) [F]

Misura (`PES6_FILE_SERVICE_LOG` registra anche il passaggio del server all'apertura e alla lettura; partita fino a
vb7.000, 283 aperture): **ogni apertura fa girare il server esattamente una volta** prima della lettura, nello stesso
vblank, e in quel passaggio il disco non legge mai; **nessuna apertura torna in un pezzo solo** (dentro c'è un cambio
di thread).

Analisi statica di Codex (sola lettura, sforzo medio), verificata a campione da me sul disassemblato (`163340`, la
chiusura):
- `163340` apre lo stream ADXSTM e chiama il server `15E3A0` finché il byte `+0x45` dello stream (richiesta di
  apertura) non torna a zero: normalmente una volta. In quel passaggio un altro stream può leggere il disco.
- La chiusura di una handle con uno stream aperto fa girare il server **quattro volte** (stop, chiusura, liberazione,
  stop ripetuto); con `+04` nullo nessuna.
- `ADXF_GetFsizeSct` interroga lo stream (`164170`) anche per le dimensioni ordinarie; `Seek` su una handle ferma
  tocca solo `+0x14`.
- Il montaggio (`15C038`) usa una handle privata con funzioni interne (`15CDC8`, `15C414 → 15D6C0`), non le
  pubbliche; `ADXF_GetPtStat` analizza l'intestazione AFS e pubblica il record nel registro `3785D8`, che
  `ADXT_StartAfs` usa per gli stream audio.
- Pool ADXSTM `383D20` (40 × `0x60`), CVFS `50E440`, DVD `3865D0` (40 × `0x48`); storico ADXF `3789E0` (è la
  contabilità che cambia già col modo nativo delle letture).

**Decisione.** Aperture e chiusure native ora non convengono: per lasciare la partita identica dovrebbero rifare
quei passaggi del server (1 all'apertura, 4 alla chiusura) e i cambi di thread che ci sono dentro, chiamando codice
della CRI da codice nativo con interruzioni a metà. Il rischio è alto e il guadagno piccolo finché la CRI serve agli
stream audio. Si riprendono insieme agli stream, quando il server file stesso diventa nativo.

**Per la versione web** non serve: tutte le letture del disco, stream compresi, arrivano già al `sceCdRead` dell'host
(`readCdSectors`, `Support.h`), che legge settori dall'immagine. Per partire senza copiare tutta l'ISO basta che quel
backend legga i settori a richiesta (OPFS o rete); il servizio file non cambia il quadro.

## Letture degli stream audio native (13/12, notte) [F]

**Analisi statica** di Codex (sola lettura), riassunta; le parti usate sono verificate dalla sonda qui sotto:
- ADXT apre i suoi stream in modo **asincrono** (`165700` → `1631E8`, niente `163340`): i primi 24 posti del pool
  ADXSTM (`383D20`) sono degli stream ADXT, gli ultimi 16 di ADXF. Il disco ha **un solo record di richiesta** (SRD,
  `385098`, allocato da `16C690`): chi lo prende per primo nel passaggio legge, gli altri vengono rifiutati e
  restituiscono il pezzo di anello (spiega la precedenza dell'audio vista nella regola degli slot).
- `163890` (ADXSTM, una per stream e per passaggio) controlla lo stato CVFS (`16B2A0`), poi, se la lettura
  precedente è finita, divide il pezzo riservato (Put sulla linea 1, Unget del resto sulla linea 0), avanza il
  cursore, chiama la callback del confine; poi riserva nell'anello SJ un pezzo nuovo (al più 512 settori, il confine
  e la fine del file) e lo chiede a CVFS (`16B0B0` seek, `16B118` read → device DVD tramite tabella).
- Record ADXSTM (`0x60` byte): stato `+01` (1 fermo, 2 legge, 3 finito, 4 errore), lettura in corso `+02`, CVFS `+08`,
  primo settore `+0C`, settori `+14`, accettati `+20`, pezzo riservato `+24/+28`, massimo per lettura `+2C`, confine
  `+30`, byte pubblicati `+34`, callback `+38/+3C`, richieste di apertura/chiusura/avvio/stop `+45`–`+48`, aperto `+49`,
  nome e directory `+50/+54`, cursore `+58`. Anello SJRBF: vtable `391448`, Get `177318`, Unget `1776D8`, Put `177508`.

**Sonda** (`PES6_FILE_SERVICE_LOG`: passaggi del server file `15E3C8` contati all'ingresso, e ogni cambiamento che
`163890` fa a un record di stream ADXT), partita CPU contro CPU fino a vb8.000, `LOGIC` + `WALL`: **207 letture su
207** seguono lo stesso calendario: la richiesta parte alla fase 4 del passaggio P, il disco la legge alla fase 8 dello
stesso passaggio (stesso numero di settori), lo stream la pubblica alla fase 4 di P+1.

**Il taglio** (`PES6_FILE_SERVICE_STREAMS=1`, con `PES6_FILE_SERVICE=native`): ADXSTM, l'anello SJ, le callback e la
fine del file restano il codice del gioco; cambia solo la lettura sotto. `16B118` su un handle CVFS di uno stream ADXT
prende uno slot virtuale del disco per il passaggio corrente (rifiutato con 0, come l'originale, se lo slot o il record
SRD sono occupati), l'host copia i settori alla fase 8 (`16D138`), `16B2A0` dice "finito" dal passaggio dopo; finché lo
slot è preso, `16C690` rifiuta il record agli altri come farebbe il record occupato. Lo slot preso conta anche per le
letture in blocco native (la regola degli slot).

**Risultato, partita intera** (`ws_streams` contro `wn_native2`, tutte e due `LOGIC` + `WALL` con le letture in blocco
native, cpu_vs_cpu, 62.000 vblank): **499 letture degli stream servite dall'host** (11,2 MiB), nessuna lasciata alla CRI,
nessuna completata in ritardo; **scene identiche (vblank compresi), scratchpad e IOP identici in tutte le 1.239
impronte**: i dati degli stream arrivano all'IOP byte per byte e nello stesso momento. La RAM dell'EE differisce dal
primo stream (vb2.150) e "more" in 75 impronte: è la contabilità della catena che non gira più (record SRD e DVD, cursore
del device, i lock del kernel), della stessa classe delle letture in blocco (28 impronte "more" là). **Confronto della
RAM parola per parola a vb5.000** (`PES6_REWRITE_EXITDUMP`, letture in blocco native con e senza gli stream): 25 parole
in 5 zone, tutte contabilità o pila morta: i contatori SRD `0x3850F0`, il record del device DVD `0x38708C` (cursore e
numero di settori), una zona temporanea `0x37EFF0`–`0x37F060` dove l'originale lascia il nome del file e i puntatori
della sua lettura, una parola di pila morta `0x1FDBF30` [F].

**Con l'audio nativo** (`PES6_AUDIO_CRI=native PES6_IOP_MODULES=min`, AOT; `wc_strm` contro `wc_bulk`, partita intera,
`LOGIC` + `WALL`): **1.948 letture degli stream servite dall'host** (32,5 MiB: il renderer CRI nativo tira gli anelli
più spesso), **10 rifiutate per disco occupato come l'originale**, scene identiche, scratchpad e IOP identici in tutte
le 1.239 impronte; RAM dell'EE e "more" diverse come sopra. Il ramo della contesa fra stream è quindi esercitato.

**Con il VU1** (`FAST` + `WALL`, fino a vb20.000, letture in blocco native con e senza gli stream): 279 letture degli
stream servite dall'host, scene identiche, scratchpad e IOP identici in tutte le 399 impronte; RAM dell'EE e "more"
(50 impronte, di cui circa 24 sono il rumore del profilo `FAST`) come sopra.

**Non coperto**: il rifiuto del record SRD a una lettura del gioco mentre lo slot è di uno stream (0 casi: con le
letture in blocco native il gioco non chiede quasi più il record). Errori di lettura e tentativi di ripetizione
non esistono sul percorso nativo (l'host legge sempre).

**Prossimo passo** verso il server file nativo: sostituire `163890` (la logica dello stream, con l'anello SJ fatto
dall'host e la callback del confine chiamata come oggi), poi `163CB8` (aperture, chiusure, stop), poi il giro del
server stesso; aperture e chiusure ADXF native vengono con quest'ultimo.

---


**[I] Recommendation:** replace the nine public ADXF operations, initially only for bulk loads originating from the game's file wrappers. Keep the game’s request queues, worker threads, decompression, overlay installation and ADX streaming unchanged. Deliver native read completions at the existing CRI file-server execution point.

**[F] The disc is already fast.** `sceCdRead` copies bytes immediately. The remaining boundary is the guest filesystem machinery and its asynchronous behaviour.

Evidence abbreviations used below

- `D` = `work/dis/main.dis`, `N` = `docs/function_names.tsv`
- `R` = `recomp/runtime/`, `K` = `ext/PS2Recomp/ps2xRuntime/src/lib/Kernel/`
- `C` = `ext/pes6decomp/src/middleware/cri/`, `G` = `work/gen/main/raw/`
- [F] Code or existing documented measurement. [I] Inference or proposed design. [?] Unverified.

## 1. The layers today

### Game requests and resource loading

| Guest address | Role | Evidence |
|---|---|---|
| `17F950`, `17F9A0` → `17FA50` | [F] Submit a request, store file ID, select handlers, enqueue in state 1 | D:129303–337,129360–470 |
| `17F900` | [F] Tests whether queues 1–4 are empty. Frequently used as a loading gate | D:129284–301 |
| `17F710` | [F] Selects read handler from table `396F94`, stride 12, with alternate-device selection | D:129168–209 |
| `180120` | [F] Read thread, takes state 1 → 2, invokes `+78`, advances to 3 or releases | D:129786–832 |
| `180620` | [F] Normal AFS read. Partition `(id >> 16) & 7`, entry `id & 0xFFFF` | D:130103–188 |
| `180D50` | [F] Alternate AFS path, adds 128 to partition except partition 4, supports fallback | D:130541–652 |
| `17E830` | [F] Filename-based ADXF read | D:128239–319 |
| `1802A0`, `17E9B0` | [F] Alternative byte-oriented FILEIO paths | D:128333–362,129886–925 |
| `17FEF0` → `180040` | [F] Process thread, copy or inflate the 32-byte-header resource | D:129654–690,129730–766 |
| `1812D0` | [F] Completion thread calls the original game callback and recycles the request | D:130874–900 |

[F] Normal archive IDs are `0 = 0_SOUND`, `1 = 0_TEXT`, `2 = E_SOUND`, `3 = E_TEXT`, `4 = OVER`. The language-dependent filenames have alternatives. `docs/GAME_MENUS.md:26–30`, D:131014–170.

[F] `0x17F900` is a poll, despite the shorthand in `docs/LOADING_TIMES.md:88–91`. The actual submission routines above are the useful interception landmarks.

### CRI filesystem

[F] The normal bulk read traverses the following guest code.

```text
180620 → 181160 OpenAfs → 15CF60 → 15CFA8 → 15CE88
       → 181020 GetFsizeSct
       → 1810C0 ReadNw → 15D668 → 15D6C0 → 15D4D8 → 15D228
       → 180FE0 GetStat (repeated) → 181120 Close
```

`G/func_00180620_0x180620.cpp:111,139,199,214,327,397,415,494`, D:94087–94123,94316–363,94525–615.

- [F] `15CE88` resolves the AFS entry through `15E080`, then opens an ADXSTM range through `1632D0`. `163340` pumps `15E3A0` until the open request clears. Open is effectively synchronous. D:94087–94123,100481–520.
- [F] `15D4D8` creates an SJ over the supplied buffer. `15D228` submits a bounded sector read to ADXSTM. D:94316–363,94525–568.
- [F] CRI worker `15F648`, SVM group 4, executes `15E5C0 → 15E3A0 → 15E3C8`. Its ordered passes are `16D138 → 163F40 → 163E98 → 15D9F0 → 163E98 → 163F40 → 16D138`. D:95434–472,95560–566,95626–632,96650; `docs/FRAME_MAP.md:35–44`.
- [F] `163E98` scans streams, `163CB8` handles open/close/start, `163890` reads and commits SJ chunks. CVFS functions are `16AC80` open, `16AFD0` close, `16B0B0` seek, `16B118` request read, `16B2A0` status, `16B240` device server. D:100848–101226,108524–658; N:111–115,122.
- [F] `164770` installs `MFS` and `CDV`, selecting CDV. `16E9B0` returns the DVD interface at `386568`. Its relevant methods are `16EB80` server, `16EE28` open, `16EFA0` close, `16EFF8` seek, `16F0C8` read and `16F358` status. D:101819–838,112128–139; `work/main_seg.bin` at `386568`.
- [F] DVD open uses cached file metadata `16FE58`, falling back to `16EA10 → 113868`. `16F0C8` queues SRD via `16C690/16C7B8`, using file LSN + current sector. `16EAB8` translates completed SRD status 3 to device status 1 and error 9 to 3. `C/dvci/func_0016EE28.c:43–87`, `func_0016F0C8.c:122–169`, `func_0016EAB8.c:112–139`.
- [F] `16D138 → 16CD70` issues `1147B0`, polls `113D78(1)` and checks `16CC20 → 114B20`. A separate file-cache loading path is `164870 → 16FF38 → 16F950`, which reads two sectors. D:110414–459,110614,101873–880,113196–213,113559.

### What the runtime already replaces

| Boundary | Current behaviour |
|---|---|
| `113868` SearchFile | [F] `R/pes6_iso.cpp:46–81,97–119` searches ISO9660 and writes LSN, byte size, name[16], zero date[8]. Overrides the generated binding in `R/pes6_hle.cpp:110–124`. |
| `1147B0` Read | [F] Immediate host read into masked EE RAM, sector count × 2048, returns 1/0. Also changes the global streaming LBN. `K/Stubs/CD.cpp:208–324`. |
| `113D78` Sync, `113E18` SyncS | [F] Always return 0, completed. `K/Stubs/CD.cpp:327–330,988–991`. |
| `114B20`, `114BB8`, `114990` | [F] Last error, successful break stub, seek updates streaming position. `K/Stubs/CD.cpp:332–335,352–355,664–668`. |
| `113718` Callback | [F] Returns 0 without registering or invoking a callback. `K/Stubs/CD.cpp:357–360`. |
| `114E20` Clock | [F] Host local time or fixed deterministic UTC, BCD output. `K/Stubs/CD.cpp:511–551`. |

[F] Actual sector backend is `K/Stubs/Helpers/Support.h:403–475`, trying registered host-file ranges then the configured ISO at `LBN × 2048`. It zeroes the destination before reading and does not check the final stream read count.

[F] The original `2CDF80` registers `2CE0B0`, whose semaphore wakes `2CE0C0` to set the disc-recovery flag. `2CDE30` services recovery. This callback is dormant under the current CD stub. D:467497–565; N:629.

[F] The 25 generated CD bindings are `work/gen/sdk_bindings.inc:62–86`. I found no bulk ADXF, AFS or game file-thread replacement in `recomp/runtime/*.cpp`.

### FILEIO is a separate path

[F] `10A6E8` open, `10A978` close, `10AAF0` seek, `10AD30` read issue RPC commands 0, 1, 4, 2 through `109B50 → 1092A8`. The inspected open/read calls use mode 0 and no end callback. D:10712–722,10828–835,10969–974,11119–130,9897–9906.

[F] CRI also has alternative host operations `16D7A0` seek, `16D858` ioctl, `16D8D0` open, `16D938` close and `16D990` read. D:111008–145.

[F] Only FILEIO init/reset (`10A1E8/10A480`) are individually bound here, returning success. The original init would bind `80000001`. `1092A8` is bound to the generic RPC transport. `work/gen/sdk_bindings.inc:15–24`; D:10338–342; `K/Stubs/FileIO.cpp:68–75`.

[F] Generic `sceOpen/sceRead` stubs do exist and lead to synchronous `fio* → PS2Vfs`, using host descriptors and mounted directories. `K/Stubs/FileIO.cpp:101–114`, `K/Syscalls/FileIO.cpp:6–9,40,117,228`, `ps2_vfs.cpp:160–235,285–304`.

[?] I cannot establish that these particular guest FILEIO calls reach the generic VFS. Generated code still dispatches the RPC client (`G/func_0010ad30_0x10ad30.cpp:571`), and the RPC transport has unhandled-request fallbacks (`K/Syscalls/RPC.cpp:533–606`). Keep this path separate until traced.

### Overlays

[F] `1FC840 → 1FCBE0 → 17F9A0` loads an `OVER.AFS` entry, callback `1FCDE0 → 1FCEE0`. Memory installation `1FCB10` converges there too. `docs/GAME_INTERNALS.md:458–466`, D:255774–781,255864–873,255923–936.

[F] `R/pes6_images.cpp:157–174,259–279` hooks post-load to activate the MWo3 image, then executes original BSS/initializer handling. Slot release is hooked separately. Preserve both.

## 2. Recommended cut and exact contract

### Public ADXF ABI and callers

[F] I repeated the §16 scan over **27 code images, 3,028,627 mapped words**. There are **15 direct calls to these nine entries**, all resident. The census’s 14 game-facing sites are correct. The additional site is internal CRI.

| ADXF | Signature, inferred C types [I], observed semantics [F] | All direct callers [F] |
|---|---|---|
| `15C038` LoadPartition | `int(id,path,dir,ptinfo,tmp,tmpBytes)` → 0 or negative | `181200` |
| `15C5A0` GetPtStat | `int(id)` → partition state, −3 wrong ID | `181290` |
| `15CBF8` Open | `Handle*(path,dir)` → pointer or 0 | `1811B0`, `253B80`, CRI `164AA0` |
| `15CF60` OpenAfs | `Handle*(partition,entry)` → pointer or 0 | `181160` |
| `15D0B8` Close | `void(Handle*)` | `181120`, `253B80` |
| `15D668` ReadNw | `int(Handle*,nSectors,dst)` → accepted sectors or error | `1810C0`, `253B80` |
| `15DA78` Seek | `int(Handle*,offset,origin)` → new sector position | `181060` |
| `15DC50` GetFsizeSct | `int(Handle*)` → sector count | `181020`, `253B80` |
| `15DE78` GetStat | `int(Handle*)` → signed status byte, −3 null | `180FE0`, `253B80` |

D:102017,130693–864,343749–771; `G/func_001810c0_0x1810c0.cpp:53–97`. All pointers are EE addresses. Six arguments use `a0–a3,t0,t1`, return in `v0`.

[F] The nine game wrappers themselves have **38 direct sites in ten resident functions**, no direct overlay calls.

| Wrapper | Callers, multiplicity |
|---|---|
| `180FE0` status | `17E830×2`, `180620×2`, `180D50×2` |
| `181020` size | `17E830`, `180620`, `180D50` |
| `181060` seek | `17E7A0`, `180230`, `1805A0`, `180C90` |
| `1810C0` read | `17E830`, `180620`, `180D50` |
| `181120` close | `17E7A0`, `17E830×2`, `180230`, `1805A0`, `180620×2`, `180C90`, `180D50` |
| `181160` open AFS | `1805A0`, `180620×2`, `180C90`, `180D50` |
| `1811B0` open | `17E7A0`, `17E830×2`, `180230` |
| `181200` mount | `180950` |
| `181290` partition status | `1807D0×2`, `1808A0` |

D:128203–319,129855–870,130067–320,130497–647. [?] Computed indirect targets cannot be excluded by this scan.

[F] Wrappers acquire `155A10` and release `155A00`, a shared semaphore also used by audio. D:86644–648,130746–761,339042–052. **[I] Preserve the wrappers and intercept beneath them.**

### ADXF handle layout

[F] Pool `378198`, 16 records of `0x44` bytes. First free slot, initial state 1, initial request limit 512. D:93808–862; `C/adx_errs/adxf_GetPtStat_0015C5D8.c:113–134`.

| Offset | Field |
|---|---|
| `00–03` | Four bytes, used, status, SJ ownership flag, pending stop |
| `04,08` | ADXSTM pointer, SJ pointer |
| `0C,10` | File size in sectors, bytes |
| `14,18` | Current relative sector, absolute requested sector within backing file |
| `1C,20` | Requested sectors, transferred sectors |
| `24,28,2C` | Destination EE address, buffer bytes, request limit |
| `30,34,38` | Entry sector offset, directory pointer, filename pointer |
| `3C,40` | Stream start sector and length |

- [F] Status `1` ready, `2` reading, `3` complete, `4` error. `15D928` updates transfer count, advances the cursor on terminal status and releases the owned SJ. `GetStat` simply reads `+1`. D:94757–798,95111–118.
- [F] Read requires **64-byte alignment**. Null handle/buffer, negative count or misalignment return −3, busy returns 0, existing SJ −1, allocation failure −2. Requested capacity is `n << 11`. Accepted count is `min(n,size-position)` and zero remaining completes immediately. `C/adx_errs/func_0015D4D8.c:31–78`, `func_0015D228.c:20–45`; D:94603–615.
- [F] Seek stops an outstanding read, supports origins 0/1/2, clamps to `[0,size]`, invalid origin returns −3. The four game sites use `(0,2)` for sizing. Close stops active work and clears all 68 bytes. D:94877–94923,94239–257,128213–219,129864–870,130076–082,130509–515.
- [F] `GetFsizeSct` rounds up bytes / 2048. AFS open initially reports `sectors << 11` bytes. D:94120–123,94972–984.

### Partition layout and AFS interpretation

[F] `180950` allocates a 64-byte-aligned temporary buffer of `roundUp((entryCount+1)*8,2048)` and calls `181200(id,path,0,ptinfo,tmp,size)`. D:130291–320.

[F] Registry `3785D8[256]` contains EE pointers. Single outstanding mount uses `378B04` entries processed, `378B08` handle, `378B0C` ID, `378B10` status, `378B18` scratch, `378B1C` scratch sectors. `C/adx_errs/func_0015C1D8.c:22–101`.

[F] Partition record fields are `+00 next`, `+04 size`, `+08 nfile`, `+0C u16 nentry`, `+0E type`, `+0F revision`, `+10 filename[256]`, `+110 dir`, `+114 base`, `+118 first sector`, `+11C sectorCounts[]` for revision 1. This load entry requests revision 1. D:93198–93210,93618–632; `C/adx_fs/func_0015E080.c:7–54`.

[F] **`GetPtStat` actively parses the archive.** It checks `AFS`, reads the count, derives the first sector from the first offset and builds rounded sector lengths. It can submit another header read. Entry `i` starts at `base + first + sum(counts[0..i))`. `C/adx_errs/adxf_GetPtStat_0015C5D8.c:169–262`, D:92674–683.

[I] Reproduce that cumulative layout exactly, including padding. Reading only the logical length in the AFS directory risks changing RAM.

### Completion and timing

[F] `180620` polls immediately after submission. While status is 2 it calls `1801F0`, which waits on semaphore 1 and signals semaphore 0. Status 3 succeeds, other terminal results cause close/reopen/retry. `+85` controls cancellation/retry, `+86` bypasses reading for cached data. D:130125–184,129786–842.

[F] Vblank callback `1800E0` conditionally releases semaphore 1. Main frame start `1210E0 → 1814C0 → 17E5F0 → 17FD60` waits on semaphore 0. Semaphore array `519E48[3]`. D:33626,129500–560,129712–721,129769–776; `docs/PHASE2_STATUS.md:1155–1159`.

[F] The partition wait `1807D0` separately calls VSync `1010F8`, CRI service `155A90`, then polls again. `1808A0` is the nonblocking variant. D:130202–283.

[F] Completion thread copies `+54/+64/+6C → +48/+4C/+50`, invokes `+80(request+8)` and releases the record. D:130881–895. The native service should never directly invoke this callback.

## 3. Streaming can remain on the existing path

- [F] Music and commentary use `24F030` at call site `24F168 → 168378 ADXT_StartAfs → 1683C8 → 15DFF8 → 15E080`. This resolves the shared partition range without calling public `ADXF_OpenAfs`. D:339042–052,105673,95212.
- [F] ADXSTM reads via CVFS/DVCI/SRD and ordinary `sceCdRead`. `163890` reserves SJ chunks, submits sector reads, splits completed chunks and publishes them. The EE ADXSJD decoder consumes compressed chunks and produces PCM. D:100856–906,100990–101082; N:106–115,130–133.
- [F] Existing measurements identify menu music as partition 0, entries 58/68, commentary as partition 2. `PES6_AUDIO_CRI=native` replaces the downstream renderer. `docs/IOP_AUDIO.md:127–138`, `R/pes6_audio_cri.cpp:3–16`.
- [F] `253B80` is a separate audio whole-file loader with its own poll state machine. D:343747–775. [I] Initially delegate its five public ADXF calls to the original code.
- [F] Movies use `136ED0` search/init/start, `136DC0` blocking `sceCdStRead(bytes>>11,dst,1,&error)`, `136E60` stop, with FILEIO alternatives. Stream initialization requests 80 sectors in five banks. D:55647–697,55786–55860.
- [F] CD streaming HLE models bank production against VSync ticks and suspends the EE reader with a continuation. `K/Stubs/CD.cpp:35–38,92–145,776–836,866–918`. Default movie loop `135840` returns immediately. `PES6_MOVIES=mac` replaces `135C40` and independently copies the PSS from the ISO. `R/pes6_hle.cpp:98–106`, `R/pes6_movies.cpp:130–157,290–298`.
- [F] `PES6_SKIP_INTRO` and `PES6_SKIP_ENTRANCE` affect input/movie/scene behaviour. Neither replaces archive loading. `R/pes6_input.cpp:17–27`, `pes6_movies.cpp:186–193`, `pes6_images.cpp:297–311`.

[I] Streaming can stay, provided native mounts populate compatible guest partition records and native handles cannot be serviced accidentally by the original ADXF scanner.

## 4. Implementation plan

1. **[I] Instrument first.** Trace ADXF submissions, actual CD sector writes, `15D928` transitions, polls, queue changes and game callbacks. Record vblank, thread, per-frame sequence, handle, file ID, LSN, count, destination and checksum. Establish a deterministic reference with the timing wall.
2. **[I] Build a shared read-only backend.** Reuse `pes6_iso.cpp` lookup, implement bounded positional sector reads, cache directory metadata. Add a directory backend mapping archive paths to files, retaining sector padding. Validate all EE ranges and archive arithmetic.
3. **[I] Shadow native reads.** Keep guest execution authoritative. Resolve each bulk request independently and compare the complete sector payload against EE RAM before processing, including trailing padding.
4. **[I] Replace bulk reads first.** Keep guest partition mounting and initially reuse guest open/close allocation. Intercept `15D668` for selected bulk handles and `15D928` for their execution. Preserve guest record fields and SJ lifecycle. Delegate every unowned handle. Introduce an opt-in switch documented in both switch inventories.
5. **[I] Make completion deterministic.** Stage host bytes privately. Publish chunks and status on the EE thread at the corresponding file-server pass, preserving request order and observed progress. If host data is late, block host execution at that point. Never let host-worker completion choose the guest frame.
6. **[I] Expand to all nine operations.** Implement native open/range resolution, seek, size, close and partition parsing. Retain the guest-visible pool, registry and shared synchronization. Remove native handles from original execution through explicit ownership checks. Preserve cancellation and invalidate stale pending reads when slots are reused.
7. **[I] Extend coverage separately.** Migrate `253B80` after audio parity. Investigate FILEIO execution coverage independently. Leave ADXT streams, movie timing, recovery, resource unpacking and overlay dispatch intact.
8. **[I] Verify each stage.** Compare payload bytes, handle fields, partition tables, status sequence, first-visible completion vblank, callback order, decompressed output and MWo3 activation. Exercise boot, language resources, menus, match loading, commentary, replay, cancellation, retry and large multi-chunk reads. Require `IDENTICO` on affected `port_check` profiles with the switch off.

**[F] Timing constraint:** `PS2X_IOP_FRAME_CLOCK=1` requires deterministic mode and no realtime. It advances IOP threads before the EE observes vblank. Ordinary CD HLE still writes synchronously. Compare wall against wall, with load turbo disabled. `K/EeScheduler.cpp:48–70,2814–2826`; `docs/PORT_PLAN.md:98–123`.

**[?] The exact number of server passes and vblanks per read is unmeasured here.** A universal one-frame delay is unjustified. The native pad previously moved a match load from vb6132 to vb6133 and changed subsequent gameplay (`docs/PAD.md:68–71`).

**[I] Expected benefit:** a cleaner native boundary and less guest filesystem execution. Instant loading is unlikely from this change alone. Existing measurements show 247 vblanks of pre-match loading at 50 Hz versus 269 at 120 Hz (`docs/LOADING_TIMES.md:20–40`).

---

**Read-only report [F]** No files modified, builds, game runs or emulator executions. Static scan covered 27 images and 3,028,627 mapped words. No new `IDENTICO/DIVERSO` result. Process inspection was sandbox-denied and escalation failed, so active game status could not be established.