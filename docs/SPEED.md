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
