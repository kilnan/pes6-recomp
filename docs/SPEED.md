# Run headless veloci per i controlli (12/12)

Le run headless deterministiche (`tools/rewrite_run.sh`) sono lo strumento con cui si controlla ogni riscrittura
(stato del gioco identico, `[statehash]`) e con cui si studia il gioco (GAME_RULES.md, GAME_PLAYERS.md). Andavano in
tempo reale: un tempo di partita costava 14 minuti. Questo documento dice perché e cosa le rende veloci **senza
cambiare lo stato del gioco**.

Legenda: **[F]** verificato qui (statehash), **[I]** dedotto, **[?]** aperto.

## 0. In breve

| Run di 12.000 vblank (avvio → menu → ~7.800 vblank di partita) | Tempo | Stato del gioco |
|---|---|---|
| come prima (tempo reale) | ~260 s (46 vb/s; 5.200 vblank in 113 s) | riferimento |
| `PS2X_UNPACED=1` | 207 s | identico, tutto [F] |
| `PS2X_UNPACED=1 PES6_SPIN_SKIP=1` (senza orologio, salto dell'attesa, VU1 normale) | — | **identico al riferimento in tutto**, "more" compreso [F] |
| `FAST=1` (senza orologio, VU1 sul suo thread) | 120–168 s | ee/spr/iop identici [F] |
| `LOGIC=1` (senza orologio, senza VU1, salto dell'attesa) | **60 s** | ee/spr/iop identici, RAM intera, con le riletture dal GS a zero in entrambe (`XCMP=1`) [F] |
| 4 × `LOGIC=1` insieme (`JOBS=4`) | 152 s per tutte e 4 | identici [F] |

In throughput: da ~46 a ~315 vblank al secondo (4 run `LOGIC` in parallelo), circa **7 volte**; una run `LOGIC` sola
va a 200 vb/s (4× il tempo reale), e arriva al calcio d'inizio in 21 s.

Misure su un M3 (4 core veloci + 4 di efficienza), con lo sfondo animato di macOS acceso: i tempi assoluti variano
del 20–30% con il carico; i confronti sono stati fatti nelle stesse condizioni.

## 1. Dove andava il tempo [F, campionamento con `sample`]

- **Menu e caricamenti:** il thread di gioco aspettava il 65% del tempo in `EeScheduler::processDueDeadlines`: ogni
  evento (vblank, timer) scatta quando sono passati sia i suoi cicli EE sia il suo tempo dell'host. Anche senza
  finestra, la run non poteva andare più veloce del tempo reale.
- **Partita:** il VU1 (microcodice compilato `VU1AotGenerated::run1` e contabilità del VU1 veloce) prendeva il 52%
  del thread di gioco.
- **Dopo i primi due interventi:** l'attesa del frame del main loop (`0x13E310`, ciclo su `0x14AAA0`) 14%, lo
  smistamento dei salti 16%, la scrittura nella VRAM emulata 11%, lo spacchettamento VIF1 9,5%, l'IOP 8,5%.

## 2. Senza orologio: `PS2X_UNPACED=1` [F]

Solo con `PS2X_DETERMINISTIC=1`. Nello scheduler (`EeScheduler.cpp`, `ps2_deterministic.h`):
- un evento dovuto non aspetta più il suo tempo dell'host;
- un gioco senza thread pronti (`waitForEvent`) salta subito al ciclo del prossimo evento invece di dormire.

Gli eventi scattano agli stessi cicli EE di prima: run di 5.200 vblank da 113 a 56 s, 102 impronte su 102 identiche
(compreso "more").

## 3. Senza VU1: `PS2X_VU1_OFF=1`, `PS2X_GS_NO_UPLOAD=1` [F]

- `PS2X_VU1_OFF` (`ps2_runtime.cpp`): nessun microprogramma VU1 parte (MSCAL/MSCNT tornano subito) e lo
  spacchettamento VIF1 non scrive la memoria VU1 (`ps2_vif1_interpreter.cpp`). Niente 3D.
- `PS2X_GS_NO_UPLOAD` (`gs_cpu_backend.cpp`): i trasferimenti host→GS avanzano senza scrivere pixel.
- Il gioco calcola il proprio stato senza il VU1, tranne le immagini che rilegge dal GS. Confronto della RAM EE con e
  senza VU1, a vb4050..4150 e vb7000..11950: un'unica zona diversa, `0x14FB6C0` (0x2040E byte), scritta tra vb4081 e
  vb4090 (caricamento della partita). Nella partita intera (§8) compare una seconda zona, `0x14E8192` (~93 KB), dopo
  vb17550: l'immagine riletta cambia posto. Il gioco la rilegge **riga per riga** in un buffer di 1 KB
  (`0x151B6D0`, l'unica destinazione dei trasferimenti GS→EE) e la copia altrove con codice EE: quindi le zone diverse
  non si possono escludere seguendo i trasferimenti.
- Per questo i confronti tra profili diversi usano **`PS2X_GS_READBACK_ZERO=1` in entrambe le run** (`XCMP=1` nello
  script): ogni rilettura dal GS dà zeri, il gioco calcola tutto dagli stessi dati e la RAM si confronta **intera**,
  senza esclusioni. L'unica differenza dal gioco vero è il contenuto di quelle immagini (BOUNDARY_CENSUS.md §3.5: 5
  chiamate di `sceGsExecStoreImage` 0x1015E8, da 3 funzioni). Tra due run dello stesso profilo non serve.
- `PS2X_STATE_HASH_SKIP=<inizio>:<lunghezza>` resta come strumento generico (escludere a mano una zona dall'hash ee).

Per i controlli delle riscritture del gioco è la modalità giusta: confronta tutto quello che il gioco calcola, e lascia
fuori solo il disegno.

## 4. L'attesa del frame saltata: `PES6_SPIN_SKIP=1` [F]

Il main loop aspetta il prossimo frame girando a vuoto: `0x13E608` (`while (contatore == vecchio)`) e `0x13E628`,
`0x13E658` (`while (contatore − ultimo frame < intervallo)`), con il contatore dei vblank letto da `0x14AAA0`
(`lw v0, -0x5B40(gp)`). Senza orologio quei giri diventano il lavoro principale: ogni giro sono 40 cicli EE (8 della
chiamata, 32 del salto all'indietro) e un frame ne ha ~150.000.

Sostituzione di `0x14AAA0` (`pes6_pacing.cpp`, `installSpinSkip`, sopra quella dell'intervallo dei frame): un giro
cambia solo il contatore dei cicli finché tutti i suoi checkpoint prendono il percorso veloce
(`PS2Runtime::eeCheckpointDue`: sotto `fastLimit` = prossimo lavoro di timer/IOP, sotto il prossimo evento, sotto la
fine della fetta del thread, niente in sospeso). Quando lo stesso punto legge lo stesso contatore, con due giri
consecutivi uguali e percorsi interamente sotto il limite visto alla chiamata precedente, i giri che resterebbero
sotto il limite vengono aggiunti come cicli in blocco (meno uno di margine, `PES6_SPIN_MARGIN`); gli ultimi girano
normalmente e raggiungono il limite esattamente dove l'avrebbero raggiunto.

Un primo tentativo misurava il giro anche subito dopo un evento: lì il ciclo riparte dallo scheduler e il giro costa
48 cicli invece di 40; saltare con 48 spostava tutto di 16 cicli e l'IOP divergeva a vb150. Da qui la regola dei giri
"fidati". `PES6_SPIN_LOG=<vb>` logga ogni salto.

Dopo la revisione (§8) il salto richiede che i due giri misurati costino esattamente 40 cicli (un giro più lungo vuol
dire che in mezzo ha girato altro: un interrupt, un altro thread, lo scheduler), e non è più nel profilo `FAST`, dove il
thread del VU1 manda eventi al gioco a tempi dell'host.

Risultato: impronte identiche **compreso "more"** in `LOGIC` e senza orologio con il VU1 attivo, anche contro il
riferimento in tempo reale (§8). 1,17 miliardi di giri saltati in 10.000 vblank. `LOGIC` da 92 a 68 s.

### 4.1 Native frame wait (B8, opt-in)

`PES6_FRAME_WAIT=1` groups complete trips through the three wait loops
even with the host clock enabled. `PES6_SPIN_SKIP` takes precedence so
the existing LOGIC profiles keep their original diagnostics.

The hook runs after the original counter read, including the frame interval
cap. It checks the return PC, main executable GP and loop predicate. In
the interval tests the unsigned 32-bit difference can be compared directly
to the interval byte. A negative sign-extended value also fails that test.
A completed trip leaves the counter in v0 and updates a0 and v1 on the
interval paths. Only the EE vblank handler advances this counter.

Each trip costs 32 cycles on the back edge and 8 on the next call.
Require both checkpoints to stay strictly below the timer/IOP limit,
next event and end of slice. Preserve dispatch history. In real time
charge two probes per trip and leave probe 1024 to the scheduler.
Outside real time, cap a group at 512 trips even with the IOP frame clock.
Pending work, stop, busy GIF or disabled fast checkpoints prevent grouping.

[I] An asynchronous event can arrive during a group. Its observation
point and the number of cycles reached before a host deadline can vary.
The fast path does not promise identical wall-clock scheduling.
See PORT_STATUS §7.35 for measurements and test coverage.

## 5. In parallelo: `JOBS=N`

`tools/rewrite_run.sh` aveva un solo lucchetto (`work/portcheck-rewrite/.lock`); ora `JOBS=N` dà N posti
(`.lock`, `.lock2`, ...), default 1 come prima. Con 4 core veloci:
- `LOGIC` usa un thread pesante: 4 run insieme rendono ~1,6× una run sola;
- `FAST` ne usa due (gioco e VU1): oltre 2 run insieme non conviene.

## 6. Come si usa

```sh
# controllo di una riscrittura sulla logica del gioco: riferimento e prova, insieme
JOBS=2 LOGIC=1 EXIT_VB=32000 tools/rewrite_run.sh ref &
JOBS=2 LOGIC=1 EXIT_VB=32000 tools/rewrite_run.sh test PES6_REWRITE=<funzione> &
wait; cmp work/portcheck-rewrite/runs/{ref,test}/statehash.txt
# accettazione finale: con il VU1 (senza profilo, o PS2X_UNPACED=1 PES6_SPIN_SKIP=1), confronto senza esclusioni
# sostituzione di un confine lato EE (pad, card, file) che cambia i cicli: col muro dei tempi, in entrambe le run
JOBS=2 LOGIC=1 WALL=1 tools/rewrite_run.sh ref_w & JOBS=2 LOGIC=1 WALL=1 tools/rewrite_run.sh test_w PES6_PAD_NATIVE=1 &
```
`WALL=1` (`PS2X_IOP_FRAME_CLOCK`, `PORT_PLAN.md` §5) è un'altra linea temporale: le sue run si confrontano solo fra
loro. Non modificare `tools/rewrite_run.sh` mentre delle run lo stanno eseguendo: `sh` legge lo script a pezzi e le
run ripartono a metà (successo il 12/12).

Lo script ora prende le righe `[statehash]` ovunque siano nel log (una poteva seguire la riga non finita di un altro
thread e veniva persa) e fallisce se ne manca una o ce n'è una doppia. `FAST=0`/`LOGIC=0` valgono spento, e i due
insieme sono rifiutati.

Gli interruttori di sopra sono tutti spenti di default; nessuno cambia l'app né le run esistenti.

## 7. Cosa resta

- **Partire da uno stato salvato:** al calcio d'inizio si arriva in 21 s, quindi vale al massimo quelli per run. I
  salvataggi (`ps2_savestate.cpp`) esistono solo in memoria: lo scheduler tiene `std::function` che non si
  serializzano così; un formato su file è un lavoro a sé.
- **Eccezioni C++ ai cambi di thread:** ~5% della run `LOGIC` è svolgimento dello stack (`_Unwind_RaiseException`,
  ricerche di dyld) a ogni syscall che blocca. Cambio d'architettura del runtime.
- **IOP interpretato:** 8,5%. Diminuirà man mano che i servizi dell'IOP vengono sostituiti (BOUNDARY_CENSUS.md §14).
- **Smistamento dei salti** (`dispatchGuestBranch`): generico, riguarda tutto il codice generato.

## 8. Revisione indipendente (Codex, gpt-6.3-astra, sola lettura) e correzioni

Codex ha letto le modifiche e il codice intorno senza vedere le mie conclusioni. Cosa è stato corretto:

| Problema trovato | Correzione | Verifica |
|---|---|---|
| **[F] bug:** in attesa senza thread pronti (`waitForEvent`), il prossimo evento tra un timer e una scadenza si sceglieva confrontando **tempi dell'host**: senza orologio un timer più lontano in cicli poteva vincere | con `PS2X_UNPACED` si sceglie per ciclo; il percorso con orologio non cambia | run senza orologio identica al riferimento in tempo reale |
| **[F] bug:** lo script scartava una riga `[statehash]` attaccata alla riga di un altro thread (l'impronta "mancante" di vb4100) | estrazione dei record ovunque, controllo del numero | 239/239 |
| un'esclusione malformata nascondeva RAM in silenzio | parser rigido: una zona non valida ferma la run; le zone escluse sono scritte nel log | — |
| l'esclusione fissa poteva nascondere scritture estranee, e **la zona dell'immagine riletta non è fissa** (confermato: nella partita intera compare `0x14E8192` dopo vb17550) | niente esclusioni: con `XCMP=1` le riletture danno zeri in entrambe le run | `FAST` e `LOGIC` identiche sulla RAM intera, scratchpad e IOP su **tutta la partita** CPU contro CPU (62.000 vblank, 1.239 impronte, con replay, intervallo e fischio finale) |
| due giri uguali non provano che in mezzo non abbia girato altro | giro richiesto esattamente di 40 cicli | identico |
| il salto non vede gli eventi mandati da altri thread dell'host (thread del VU1) | tolto da `FAST` | — |

Verifica dopo le correzioni (stessa build, 12.000 vblank, con l'esclusione fissa allora in uso): riferimento in tempo reale 344 s;
senza orologio + salto 297 s, **identico in tutto**; `LOGIC` 111 s, ee/spr/iop identici (le tre insieme, quindi più
lente del solito).

Rischi segnalati e non risolti, da tenere presenti:
- `LOGIC` è equivalente **nei casi provati** (avvio, menu, partita intera CPU contro CPU): un VU1 che non gira non manda
  al GS i pacchetti che potrebbero contenere SIGNAL/FINISH/LABEL, non aggiorna VPU-STAT, e l'immagine riletta potrebbe
  cambiare posto in altre schermate (replay, Edit). Per questo l'accettazione finale resta una run con il VU1.
- `FAST`: l'hash di "more" legge la memoria del thread del VU1 senza sincronizzarsi; Codex segnala anche una lettura
  di `GIF_STAT.M3P` che può essere vecchia col thread del VU1 (preesistente, riguarda anche l'app) [?].
- `JOBS>1` occupa posti diversi dal lucchetto di `port_check`: le run possono sovrapporsi a un `port_check` (solo
  tempi, non risultati: le cartelle sono diverse).
- Dopo il caricamento di un salvataggio un secondo puntatore in cache a `GIF_STAT` resta vecchio (preesistente).

Il testo completo della revisione non è nel repository (è nel blocco note della sessione); i punti sopra sono quelli
verificati.

## 9. EE ricompilato, misure su finestre di partita (15/12)

`PES6_EE_BENCH=100` registra ogni 100 frame della scena 8 il vblank, il frame del ciclo
principale, il tick della partita (`0x591DC4`, FRAME_MAP §§2–3) e il tempo CPU. Su macOS
legge anche istruzioni e cicli host del processo con `proc_pid_rusage`. Negli altri casi
lo strumento mostra `n/a` per i contatori mancanti. Il costo include IOP, hashing,
renderer e tutti i thread. Un frame è un aggiornamento del gioco, indipendente da
quante volte il presentatore copia l'immagine. Usare una finestra continua fuori dai replay.

```sh
# Private harness, human pad, scene frames 400 through 2200
export BIN="$PWD/work/harness-build/pes6_headless" PAD=work/native/pads/match_cross_long.txt
export EXIT_VB=6700 PES6_REPLAY_SKIP=1 PS2X_HEADLESS=1
LOGIC=1 tools/rewrite_run.sh ee_logic PES6_REWRITE=all PES6_EE_BENCH=100
LOGIC=0 tools/rewrite_run.sh ee_metal PES6_REWRITE=all PES6_EE_BENCH=100 \
  PS2X_UNPACED=1 PES6_SPIN_SKIP=1 PES6_NATIVE=all PES6_NATIVE_SKIN=all PES6_NATIVE_GPU=all \
  PES6_RENDERER=own:players:msaa:scene:grain PES6_OWN_TARGET=1 PS2X_GS_SCALE=2 PES6_OT_MSAA=2
python3 tools/ee_bench.py work/portcheck-rewrite/runs/ee_logic/log.txt
python3 tools/ee_bench.py work/portcheck-rewrite/runs/ee_metal/log.txt
```

Per ripetere, cambiare nome alla run. Più log dello stesso profilo danno anche la
mediana se coincidono gli estremi in tutti e tre gli orologi. Il confronto dello stato
resta separato (`cmp` di statehash e scene). Con `PS2X_HEADLESS_PRESENT=1` si aggiunge
la copia sul thread di presentazione, regolata dall'orologio dell'host.

Per il profilo eseguire `sample PID 15 1 -fullPaths -file work/ee-sample.txt` durante
la partita, in una run a parte. `python3 tools/ee_bench.py --sample work/ee-sample.txt`
conta le foglie del GameThread sul totale dei campioni attivi di tutti i thread.
Aggiungere `--gen work/gen` se la build ha le righe sorgente (`-gline-tables-only`,
`dsymutil`) e il generato corrisponde ancora a quel binario. La ripartizione delle
operazioni in linea è indicativa. Il compilatore sposta le istruzioni e `sample` può
raggruppare più indirizzi sulla stessa riga. Non estenderla ai campioni senza riga.

### Accessi alla RAM principale

Interruttore di **generazione** per immagine, spento normalmente. In una build privata
già configurata, dopo la generazione ordinaria, attivarlo per il solo residente con
`python3 recomp/tools/postprocess.py . main --ee-ram` e ricompilare l'harness.
Ripetere senza `--ee-ram` per spegnerlo. Anche `regen_full.sh` ripristina il percorso
normale. Le altre piattaforme compilano gli stessi sorgenti generati.

`pes6_ee_ram.h` verifica con un confronto unsigned che **tutti** i byte siano
nei 32 MiB bassi. Usa `memcpy` a dimensione costante anche per accessi disallineati.
Per indirizzi speculari, fine RAM attraversata, scratchpad, VU e registri rimangono
le macro originali. Restano invariati gli accessi già `FAST_*`, i checkpoint, le
sostituzioni e la gestione delle eccezioni. Il percorso diretto presuppone che
`ps2TraceGuestWrite` rimanga vuota e che la RAM bassa non contenga regioni speciali.
Ricontrollare entrambi i punti quando si aggiorna PS2Recomp.

[F] Apple M3, Clang -O1, 154.512 siti in 157 unità del main. Mediane per binario
con le ricette sopra. Da vb 4580 a 6380 avanzano sia
i tick (364–2164) sia i frame (400–2200) di 1.800, perciò i due divisori coincidono.

| Profilo | M istruzioni per tick e per frame, base → RAM | M cicli per tick e per frame, base → RAM |
|---|---:|---:|
| LOGIC, prime 3 prove | 50,299 → 48,027 (−4,52%) | 14,381 → 19,667 |
| LOGIC, altre 2 in ordine base/RAM/RAM/base | 50,453 → 48,061 (−4,74%) | 21,496 → 20,659 |
| LOGIC, tutte e 5 | 50,401 → 48,056 (−4,65%) | 21,018 → 20,121 |
| Metal ×2, 3 prove | 69,759 → 67,302 (−3,52%) | 28,741 → 24,522 |

[F] Tutte le esecuzioni di ciascun profilo hanno gli stessi 133 hash completi
e le stesse 26 scene. Con presentazione aggiuntiva due controlli sullo
stesso binario differiscono in 45 campi `more`. RAM contro i riferimenti LOGIC
a 32.000 e 62.000 vblank **IDENTICO** per 1.878 hash e 61 scene complessivi.
Anche gli 11 profili di gioco, audio e replay di `port_check.sh` sono **IDENTICO**.

[I] Lasciare l'opzione spenta. Le istruzioni diminuiscono in entrambi i casi.
I cicli sono sensibili al carico concorrente, già tra controlli LOGIC variano
da 12,242 a 24,043 milioni. Prima di scegliere il default ripetere a macchina
scarica e sulle piattaforme di destinazione.

### EE code generation experiments, second pass

The switches below are independent. With no flags the postprocessor produces the
same main sources as before. Regenerate and relink after changing a generation flag.
A runtime-only test of DMA buffer allocation uses the same binary on both sides.

```sh
python3 recomp/tools/test_ee_cache.py
python3 recomp/tools/postprocess.py . main --ee-reg-cache 1493f0,1435b0,144470,143ea0,149530,145d70,1530d0,142090,1d2f90,144200
python3 recomp/tools/postprocess.py . main --ee-reg-cache all
python3 recomp/tools/postprocess.py . main --ee-fpu
python3 recomp/tools/postprocess.py . main --ee-ram
python3 recomp/tools/postprocess.py . main
```

* `--ee-reg-cache` only accepts straight-line scalar assignments. It forwards a
  dirty low GPR lane or FPR to later consumers, and commits each destination once
  through the stock low-lane setter or a float assignment. It keeps PC stores.
  Both U32 and S32 sign-extend, only ZE32 zero-extends. GPR 0 is never a cached
  destination. FPR 0 is writable. Labels, branches, calls, checkpoints, all memory
  accesses, vector operations and unknown statements end the scope. A resumed
  entry therefore reads the live context. A PC list selects whole function starts.
* `--ee-fpu` keeps the pinned runtime's existing normal-result fast path. For scalar
  ADD, SUB and MUL it also returns the host's signed zero if both inputs pass the
  slow helper's ordinary-input test. No change to subnormal or exponent-255
  handling, division flags, vector arithmetic, rounding mode or contraction flags.
* `PS2X_DMA_BUFFER=1` uses the last chain length per DMA channel as a reserve hint
  capped at 256 KiB. It avoids zeroing the payload before copying GIF packets and
  IMAGE continuations. A continuation can use the existing synchronous PATH2
  callback after synchronization if the queue is empty. The queue retains its
  normal priority rules and the worker still owns the DMA snapshot. This is
  independent of `PS2X_VIF1_DIRECT`. The two options overlap on immediate PATH2.

For source attribution, use `tools/ee_bench.py --sample FILE --gen work/gen
--catalog docs/rewrite_catalog.tsv` with the matching line-table binary, source
and catalog. The catalog filter applies only to the per-PC and inline tables.
Memory takes priority on lines that also use a GPR, FPR or vector. These counts
measure samples attributed to whole source lines. They cannot isolate the cost
of a clamp, a lane insert or an arithmetic instruction on the same line.

[F] In a 12 s LOGIC sample on the M3, 5,989 active samples included 1,995
generated GameThread leaves. After excluding active catalog entries 1,122
mapped to lines in the 25 profiled main chunks, 772 were unmapped. Of those
1,122, guest loads/stores accounted for 351/201, scalar GPR lines 175, PC stores
119, checkpoints 84, VU0 41, dispatch 16, scalar FPU 4, FPR/control 3, MMI 1
and other lines 127. At PC 0x1493F0 there were 64 loads and 26 checkpoint
samples out of 117 self. At 0x1435B0 there were 24 loads, 19 stores and 24
scalar GPR samples out of 103 self. At 0x103BB8, 17 of 30 were VU0.
The separate PORT_STATUS §8.1 sample contains 1,550 copy/fill leaves out of
34,816 active samples. That includes 177 under writeIORegister, 146 under
processVIF1Data and 63 under GifArbiter::submit.

[F] Same scene window as above with the 15 December evening sources, all
rewrites, no headless presentation, synchronous Metal ×2. Per-process medians
in millions per tick and per scene frame (1,800 of each). Each row uses fresh
runs of the indicated binary. The control has stock generated code and the
DMA experiment off. Only the main image was regenerated.

| Variant | Trials per mode | LOGIC instructions | LOGIC cycles | Metal instructions | Metal cycles |
|---|---:|---:|---:|---:|---:|
| Control | 8 | 43.967 | 20.188 | 63.169 | 28.630 |
| Register pilot | 3 | 43.715 | 11.610 | 62.933 | 20.805 |
| Register cache, all | 3 | 43.916 | 24.509 | 63.103 | 37.492 |
| Scalar FPU | 3 | 43.997 | 22.588 | 63.202 | 34.432 |
| Direct RAM | 8 | 41.498 | 16.892 | 60.712 | 29.581 |
| DMA buffers | 3 | 43.525 | 14.116 | 63.013 | 29.255 |
| All four | 3 | 40.799 | 12.166 | 60.117 | 19.377 |

[F] Each of the six experiments matched both full LOGIC references with
`cmp` on all 1,878 hashes and 61 scene records. The 62 short runs matched
their own mode's reference on 133 hashes and 26 scenes. The pilot selected
10 function starts and changed 7. After its two long matches passed, the
full pass changed 5,045 of 10,132 functions, replacing 88,483 scalar GPR
writes by 57,662 commits and 1,720 FPR writes by 1,261 commits in source.

[I] Keep all experiments opt-in. The full register pass did little to the
optimized instruction count. Direct RAM reduced instructions by 5.62% in
LOGIC and 3.89% in Metal. Control cycles ranged from 11.285 to 25.623 and
19.641 to 34.398 respectively. RAM used fewer cycles in 4 of 8 LOGIC
comparisons and 3 of 8 Metal comparisons by repetition number. Machine load
varied, especially across the separately scheduled three-run blocks. The
combined cycle deltas are not reliable estimates of a speedup.

[F] All 11 game, replay and audio profiles matched the 30 reference files
on the first attempt with the experiments off. With all four enabled the
first threaded user run differed only in the more field at vb4150. The
unchanged rerun and a separate PS2X_STATE_HASH_SYNC=1 run matched all
102 hashes, 26 scenes and 8 pictures. The other ten profiles matched on
the first attempt. No fields were removed from the comparisons.

### EE scalar GPR stores and core counters (16 December)

In the generated main, `--ee-gpr-low` replaces standalone scalar writes to
GPRs 1 through 31 with a constant-size copy of the low eight bytes on
little-endian targets. A vector write still replaces 128 bits. The stock
setter handles other byte orders, compound statements and register zero,
including the latter's suppression of operand evaluation. Both U32 and S32
sign-extend as in PS2Recomp. ZE32 zero-extends. The pass runs after
`--ee-reg-cache` when requested. It needs no cached state or flushes at
dispatch, checkpoint or exception boundaries. The default is off.

Regenerate the main separately for each configuration, then rebuild the
private harness and use the LOGIC and Metal commands in §9.

```sh
python3 -B recomp/tools/postprocess.py . main
python3 -B recomp/tools/postprocess.py . main --ee-ram
python3 -B recomp/tools/postprocess.py . main --ee-gpr-low
python3 -B recomp/tools/postprocess.py . main --ee-gpr-low --ee-ram
```

With `PES6_EE_BENCH=100`, desktop macOS records cumulative
`ri_pinstructions` and `ri_pcycles` in the same process snapshot as total
instructions and cycles. `tools/ee_bench.py` reports the share of instructions
executed on performance cores and cycles per instruction for each core
class. Efficiency-core counts are the residual after subtracting performance
counts. These are aggregate process counters across threads. Scheduling and
the work assigned to each class can both change between samples. No core
affinity is assumed. The tool shows `n/a` for missing or inconsistent splits
and can read logs from the previous probe.

```sh
python3 -B recomp/tools/test_ee_cache.py
python3 -B tools/test_ee_bench.py
# From the project root on Apple silicon, using the local PS2Runtime build
rt=work/ps2runtime-build
clang++ -O1 -std=c++20 -fsanitize=address,undefined -fno-sanitize-recover=all \
  -DUSE_SSE2NEON -Irecomp/runtime -Iext/PS2Recomp/ps2xRuntime/include \
  -Iext/PS2Recomp/ps2xIOP/include -I"$rt/_deps/sse2neon-src" \
  -I"$rt/_deps/raylib-src/src" recomp/tools/test_ee_gpr.cpp -o work/test_ee_gpr
work/test_ee_gpr
```

[F] Native ASan/UBSan and WebAssembly SIMD in Node each matched all 327,680
register-file comparisons with the original five setters. The test seeds both
lanes, covers every GPR and checks the entire array after each write. Main
generation changes 376,046 standalone setters. In the native `-O1` object at
`0x1493f0`, the distance to the next function fell from 5,656 to 5,316 bytes.
[I] This static size difference alone gives no execution-time estimate.

#### Third pass results

[F] Apple M3, private headless build, main generated at `-O1`, rewrites
enabled for timing. No register cache, FPU experiment or DMA buffer switch.
Eight runs per mode and build. Each block used all four builds, one at a
time. Orders were ABCD, BDAC, DCBA and CADB for A stock, B RAM, C both and
D GPR. The first four blocks ran LOGIC then Metal. The remaining four
reversed the block order and ran Metal first. Each run advanced both ticks
and scene frames by 1,800, from vb4580 to vb6380. Medians in millions of
process instructions and cycles per tick or per frame. Percentages compare
each median to the corresponding stock median.

| Main generation | LOGIC instructions / cycles | Change | Metal ×2 instructions / cycles | Change | Binary __TEXT bytes |
|---|---:|---:|---:|---:|---:|
| Stock | 43.796 / 11.762 | – | 62.947 / 15.409 | – | 184,287,232 |
| RAM | 41.330 / 11.153 | −5.63% / −5.18% | 60.518 / 16.423 | −3.86% / +6.58% | 171,671,552 |
| GPR | 42.754 / 9.737 | −2.38% / −17.21% | 62.007 / 16.248 | −1.49% / +5.44% | 179,421,184 |
| Both | 40.323 / 9.327 | −7.93% / −20.70% | 59.586 / 16.052 | −5.34% / +4.17% | 166,887,424 |

[F] All three variants used fewer instructions than stock in every block.
With both switches, cycles fell in 8/8 LOGIC blocks and 6/8 Metal blocks.
The median of the individual changes was −14.80% and −8.31% respectively.
On Metal the median share of instructions on performance cores fell from
98.02% to 86.45%. In the two slower blocks it fell from 97.92% to 53.78%
and from 98.97% to 52.41%. In the exploratory subset with a gap of at
most five percentage points, cycles fell in 7/7 LOGIC and 6/6 Metal pairs
(median change −13.53% and −9.89%). This criterion was chosen after the
first block. All 64 trials remain in the table above.

[F] All short comparisons matched 133 full hashes and 26 scenes per run
against the LOGIC reference prefix or the first Metal control. All Metal
runs processed 553,430 parts on the GPU path. GPR alone and with RAM each
matched both long LOGIC references, including `more`, on 1,878 hashes and
61 scenes. Stock, GPR and both passed all 11 port profiles on first attempts
and the additional synchronized user run. Rebuilding the previous combined
experiment and repeating user with and without synchronization did not
reproduce the earlier discrepancy at vb4150.

[I] Keep both switches opt-in. The instruction savings repeat across
blocks. The Metal cycle result depends on the comparison, and the shared
host cannot isolate a change in latency. Recheck on an idle machine before
promoting. Both GPR configurations built as wasm32 SIMD and iOS arm64
objects for main chunks 52 and 54. Device timings and Android remain open.

[F] A separate integration test used a 04:33 CET snapshot of the main
tree with the concurrent rewrite and renderer changes. Applying the patch
in a private copy, rebuilding the runtime and generating the main with
both flags passed both long LOGIC matches and the 11 port profiles.
The same snapshot relinked with stock generated objects supplied a new
Metal control. Four alternating pairs (AB, BA, BA, AB) matched 133 hashes
and 26 scenes per run. Both flags reduced instructions in all four pairs.
Median instructions went from 61.661 to 58.417 million per frame (−5.26%),
cycles from 17.283 to 17.823 million (+3.12%). The fourth pair had 96.67%
versus 37.39% of instructions on performance cores. These runs are separate
from the table. Subsequent changes to the main tree were checked at the
source level only.

### EE RAM fallback and fault PC (16 December, C4)

The existing opt-in `--ee-ram` now calls the original macros in separate
helpers for addresses outside contiguous low RAM. Where supported,
`[[gnu::noinline]]` keeps those helpers out of the hot path. The ordinary
C++20 implementation also works without this attribute. The previous
Clang -O1 listing at 0x1493F0 saved four values for a READ lambda with
three stack stores before the address check. Those stores disappear
from the inner loop. Aliases, crossing accesses and devices still use
the stock handling. The assumptions about low RAM and tracing above apply.

`--ee-ram-pc` includes the revised `--ee-ram`. It defers a literal nonzero
PC only for a single recognized GPR load or store immediately followed by
another literal PC assignment in the same straight-line sequence. Only
an instruction comment can intervene. The address and value expressions
read registers and constants. Main RAM and the context must be disjoint.
On a fallback the helper publishes the original PC before the stock macro
can call the runtime or fault. In a chain, each fallback carries its own
PC and the last assignment stays in place. The pass skips delay-slot
setup, read-modify-write sequences, FPR accesses, unknown expressions,
r0 destinations and control-flow boundaries. It changes no checkpoint.
Keep it off for instruction-by-instruction tracing.

```sh
python3 -B recomp/tools/test_ee_cache.py
python3 -B tools/test_ee_bench.py
# Pick one generation command, then rebuild the private harness.
python3 -B recomp/tools/postprocess.py . main --ee-ram
python3 -B recomp/tools/postprocess.py . main --ee-ram --ee-gpr-low
python3 -B recomp/tools/postprocess.py . main --ee-ram-pc --ee-gpr-low
# Restore ordinary generation and rebuild to turn the options off.
python3 -B recomp/tools/postprocess.py . main
```

[F] Regeneration selected 99,497 PCs, preserving the order and widths
of 154,512 generic memory operations in 157 main chunks. The ordered
memory list and counts of dispatches, checkpoints, scalar GPR stores,
branch PCs and delay-slot updates were checked per file. With the harness
include paths and SIMD flags, build `recomp/tools/test_ee_ram.cpp` as a
standalone C++20 program. Native ASan/UBSan and wasm32 SIMD under Node
each passed 10,240 write/read pairs against a byte oracle with a mock
device, including wrapped, unaligned, mirrored and faulting accesses.
The GPR test passed 327,680 comparisons per platform. The tests, main
chunks 52/54 with deferred PCs and low GPR stores, and the benchmark
probe also compiled for iOS arm64. No Android NDK or device timings.

[F] The following series uses one 05:48 CET source snapshot, including
the earlier A/B updates. Later changes on those tracks were checked for
patch compatibility only. Stock and all variants use the same runtime,
rewrites enabled for timing, no register cache, FPU or DMA experiment.
Original C3 uses the earlier RAM helper with GPR low stores. The three
C4 rows use the split fallback. Only main was regenerated. All other
images used the same cached objects. The same 1,800 scene updates and
ticks as above were measured per run. Three of five planned blocks
finished in both modes. The first order was stock, C3, RAM, PC + GPR,
RAM + GPR. Each new block advanced each entry one step in table order.
LOGIC ran first in odd blocks. Medians in millions per tick and per frame
over those three common blocks, with changes relative to stock.

| Main generation | LOGIC instructions / cycles | Change | Metal ×2 instructions / cycles | Change | __TEXT bytes |
|---|---:|---:|---:|---:|---:|
| Stock | 42.517 / 10.150 | – | 61.800 / 21.739 | – | 184,352,768 |
| C3 | 39.052 / 10.345 | −8.15% / +1.92% | 58.405 / 23.302 | −5.49% / +7.19% | 166,952,960 |
| RAM | 39.686 / 11.094 | −6.66% / +9.31% | 58.960 / 20.668 | −4.60% / −4.93% | 164,986,880 |
| RAM + GPR | 38.657 / 8.336 | −9.08% / −17.87% | 58.108 / 24.744 | −5.97% / +13.82% | 160,186,368 |
| PC + GPR | 38.567 / 8.308 | −9.29% / −18.15% | 57.937 / 21.180 | −6.25% / −2.57% | 160,464,896 |

[F] PC + GPR saved 1.24% / 0.80% instructions vs C3. Against split
RAM + GPR the additional PC change saved 0.23% / 0.29%. PC + GPR used
fewer cycles than stock in 3/3 LOGIC and 2/3 Metal comparisons. No Metal
pair had performance-core instruction shares within five points. A Metal
control in block 3 took 208 s. The fourth block finished only Metal.
Three elapsed times there were 1,611, 7,520 and 350 s, versus 51.9,
104.04 and 37.1 s on the process guard clock. Testing stopped after
the overnight window. Including all four Metal blocks gives −6.17%
instructions and −2.51% cycles for PC + GPR vs stock.

[F] All 35 completed short runs matched 133 full hashes and 26 scenes
each, with 553,430 GPU parts in all 20 Metal runs. C3, RAM + GPR and
PC + GPR matched both full LOGIC references, including `more`. Stock,
C3 and PC + GPR passed 11/11 regular port profiles each, plus separate
synchronized user checks for C3 and PC + GPR. No separate port suite
for RAM + GPR. RAM alone had only the short comparisons in this round.

[I] Keep all generation options off by default. The fallback split
accounts for most of the additional LOGIC instruction reduction.
Scheduling, clock discontinuities and limited repeats preclude a stable
latency claim. Recheck the remaining configurations on an idle host.

### EE PC stores on FPR and VU0 transfers (16 December, C5)

`--ee-ram-pc-all` includes the C4 `--ee-ram-pc` optimization and also
recognizes the exact generated forms of
`lwc1`, `swc1`, `lqc2` and `sqc2`. A full statement match identifies
the memory call inside the existing casts and bit copies. Only its last
argument changes. The same adjacent PC overwrite and fallback rules as
in C4 apply. No floating-point arithmetic, VU scheduling or register-zero
semantics change. Regenerate **both** images to try this combination.

```sh
for image in main game
do
    python3 -B recomp/tools/postprocess.py . "$image" --ee-ram-pc-all --ee-gpr-low
done
```

Rebuild the harness after generation. To measure C4 on both images,
substitute `--ee-ram-pc` for `--ee-ram-pc-all`. To return to stock,
regenerate both without flags and rebuild. These are generation options
only. Neither enables `--ee-fpu` or any runtime environment switch.

[F] Checked the extra matches against C4 in all 369 chunks. Each removed
PC matched the instruction address. The transfer text outside the added
argument and all other statements matched. Counts are static sites.

| Image | GPR in C4 | lwc1 | swc1 | lqc2 | sqc2 | C5 total |
|---|---:|---:|---:|---:|---:|---:|
| main | 99,497 | 9,015 | 6,301 | 1,178 | 484 | 116,475 |
| game | 111,979 | 16,056 | 4,467 | 43 | 15 | 132,560 |

[F] The generator passed 13 tests, the counter parser 3. A temporary
differential test compared stock macros with the four transformed forms
on f0, f31, vf0 and vf31. Each of macOS ASan/UBSan and wasm32 SIMD Node
matched 25,600 transfers including 7,168 injected faults. The checks
covered PC at fault, memory, registers, device traffic and special bit
patterns. RAM and GPR helpers passed 10,240 write/read pairs and 327,680
register checks per target. Selected generated chunks compiled for
wasm32 SIMD and iOS arm64. No iOS execution or Android build.

[I] Keep off for instruction tracing or any runtime that exposes the PC
during ordinary RAM access. The change uses the same portable C++20
helpers, with no new dependence on host address space or JIT support.

#### Closing C4

[F] The extra series uses a frozen copy of e11bb6f plus the 10:30 CET
working changes on 16 December (including A9 and B8). Later A10 changes
received source compatibility checks only. The runtime, game rewrites and
harness were rebuilt in the clone. The inactive phone interface was
stubbed in this private build. The stock control used the same saved list
of 660 generated objects as the normal build. The other binaries rebuilt
only the images under test. Without generation flags the main output
matched byte for byte. The game source differed only in nine SQRT comments.

[F] All 15 missing C4 measurements matched the reference hashes and
scenes. Keep them separate from the earlier 35 because the sources
changed. The CSV identifies each snapshot. C4 main-only PC + GPR
used 38.329 vs 42.240 million instructions and 10.083 vs 11.532 million
cycles in the two LOGIC blocks (4 and 5, medians). The single new Metal
block (5) gave 57.784 vs 62.571 million instructions and 21.826 vs
28.874 million cycles. The performance-core shares were 52.0% and 40.3%.
These are process counts per tick and per frame on the same 1,800 updates.

[F] RAM alone matched both full LOGIC references and 11/11 regular port
profiles. Its first user check differed only in `more` at vb2550. The
unchanged repeat and a separate synchronized check both matched. All
completed matches include `more`. Incomplete runs stopped by the disk
guard were discarded and restarted from boot.
RAM + GPR on main also matched all 11 profiles. The two suites matched
60/60 files against the primary port references. The patch check was
performed separately by reversing and reapplying local and audio patches
and verifying the 111 affected runtime paths and base blob IDs. The
standard patch script requires a Git checkout and index operations.

#### C5 comparison

[F] The final CLI keeps C4 reproducible and adds a separate opt-in for
the extra transfer forms. After separating the options, SHA-256 matched
all 369 chunks plus both headers and entry tables in each of three
configurations against the original generators used in this experiment
(stock, C4 GPR, C5 GPR plus FPR/VU0). The additional regression test
checks a mixed chain and its final, observable PC store.

[F] One complete four-build block, alternating LOGIC and synchronous
Metal ×2 within each build. Order was stock, C4 main, C5 both, C4 both.
Every row with optimizations also uses `--ee-gpr-low`. Both images means
`main` and `game`. The control and all three variants use the same runtime.
Counts are millions of process instructions and cycles per tick and per
frame, followed by the percentage of instructions on performance cores.
All eight runs matched 133 hashes and 26 scenes per run. Each Metal
run also processed 553,430 GPU parts.

| CSV build | Generation | LOGIC instructions / cycles | P % | Metal ×2 instructions / cycles | P % | __TEXT bytes |
|---|---|---:|---:|---:|---:|---:|
| base | Stock | 42.962 / 11.914 | 95.3 | 62.219 / 29.790 | 30.5 | 184,369,152 |
| pc | C4 main | 39.150 / 19.335 | 18.3 | 58.412 / 28.817 | 14.2 | 160,481,280 |
| both | C4 both | 38.641 / 18.033 | 21.4 | 58.535 / 29.281 | 4.2 | 130,039,808 |
| fp | C5 both | 38.641 / 19.522 | 7.8 | 57.986 / 27.663 | 17.8 | 130,121,728 |

[F] C5 vs stock used 10.06% / 6.80% fewer instructions in LOGIC / Metal.
Cycles changed by +63.85% / −7.14%. Against C4 main the instruction
change was −1.30% / −0.73%. Extending C4 to both images alone gave
−1.30% / +0.21%. Adding the four transfers to that control then changed
LOGIC by fewer than eight instructions per tick and Metal by −0.94%.
The 37,559 additional static sites do not measure dynamic savings.

[F] The final C5 combination matched both primary LOGIC references with
all rewrites and replay skip. Direct `cmp` covered 639 hashes and 26
scenes for the human pad and 1,239 hashes and 35 scenes for CPU vs CPU.

[F] C5 passed all 11 regular port profiles, with 30/30 files matching
the primary references. Its first user run matched in full. The
synchronized user check also matched. Stock passed that check as well.

[I] Default readiness and remaining work

| Variant | Default | Evidence still needed |
|---|---|---|
| C4 main and RAM variants | No | Recheck the intermittent user field and repeat cycles at similar core shares. |
| C4 both | No | This is an intermediate control with two short comparisons only. |
| C5 both | No | Repeat paired blocks on an idle host. Check the latest A10 rewrites and execute on mobile. |

[I] With only one balanced set of builds and a change of 87.5 percentage
points in LOGIC performance-core share, the measurements cannot establish
a latency or FPS gain. Retest the separate flags before considering any
default. The earlier opt-in experiments remain off.
