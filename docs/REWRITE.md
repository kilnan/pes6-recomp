# Fase 4: il codice riscritto, un pezzo alla volta (avviata 30/11)

Le funzioni tradotte automaticamente dal ricompilatore (`work/gen`, `func_XXXXXXXX`) vengono sostituite, una alla
volta, da C++ scritto a mano, con nomi e tipi veri (`recomp/runtime/pes6_game_types.h`). Ogni sostituzione è
opt-in e viene verificata contro l'originale sullo stesso stato. Questo documento è il metodo, da seguire in serie
nelle prossime sessioni, più lo stato del primo gruppo e la lista dei prossimi.

Codice:
- `recomp/game/rewrite.h`, `rewrite.cpp`: registro, interruttori, involucro di sostituzione, confronto differenziale;
- `recomp/game/ps2_math.h`: l'aritmetica della PS2 come la fa il codice ricompilato (FPU, VU0, routine SDK pure);
- `recomp/game/game_camera.cpp`: il primo gruppo (camera e proiezione);
- `recomp/game/game_hud.cpp` (+ `game_hud_marker.inc`): lo stato della partita letto dall'HUD, radar, cursori e
  segnalino (in `game.ovl`);
- `recomp/game/game_cull.cpp`: il culling dei modelli, delle parti e degli effetti, le matrici di disegno;
- logica di gioco: `game_ball.cpp` (§22), `game_players.cpp` (§24), `game_actions.cpp` e `game_motion.cpp` (§25),
  `game_ai.cpp` (§26), `game_switch.cpp` (§27);
- `tools/rewrite_check.sh`: `port_check` su una build e un riferimento privati;
- `tools/rewrite_run.sh`: una run headless con l'ambiente `base` (anche partite lunghe), con il lock comune (§11).

Interruttori (`docs/SWITCHES.md`): `PES6_REWRITE`, `PES6_REWRITE_VERIFY`, `PES6_REWRITE_VERIFY_FULL`,
`PES6_REWRITE_EVERY`, `PES6_REWRITE_DIFFS`, `PES6_REWRITE_EXITDUMP`. Tutti spenti di default: senza interruttori
il codice nuovo non installa niente (verificato: `[statehash]` della build con il modulo = riferimento di
`port_check`).

## 1. Il principio: stessa macchina, bit per bit

Una riscrittura deve lasciare la macchina emulata **esattamente** come l'originale, non solo "dare lo stesso
risultato". Solo così `port_check` (che confronta l'hash di tutta la RAM, scratchpad, IOP, VU, GS e del ciclo EE
ogni 50 vblank) resta un controllo valido, e le riscritture si possono accumulare senza che una differenza minuscola
sposti la partita (vedi `GAME_CAMERA.md` §4: ogni spostamento del tempo emulato fa divergere la run).

Cosa riproduce una riscrittura (il "contratto", controllato da `PES6_REWRITE_VERIFY`):

| Classe | Cosa | Perché conta |
|---|---|---|
| risultato | la RAM scritta sopra lo stack pointer, i registri di ritorno, i registri preservati (s0-s7, gp, sp, fp, ra, f20-f31), pc, FCR31 (flag di divisione per zero), flag CLIP del VU0 | è la funzione |
| pila | i byte che l'originale e le sue routine SDK lasciano **sotto** sp (frame, registri salvati, matrici locali) | morti per il gioco, ma sono RAM: l'hash e i salvataggi di stato li vedono |
| registri "scratch" | at, v0/v1, a0-a3, t0-t9, f0-f19, vf1-vf31, ACC del VU0, comprese le **metà alte a 128 bit** | **trovato in questa sessione**: una riscrittura che lasciava le metà alte di v1/a2/a3 diverse dava la RAM identica a ogni inizio frame ma l'hash diverso al vblank, poi la partita divergeva a vb300. I prologhi del gioco salvano i registri con `sq` (128 bit), così quello che una funzione lascia in un registro temporaneo finisce in RAM più tardi |
| tempo | i cicli emulati che l'originale addebita (8 per chiamata, 32 per salto all'indietro) e le chiamate che fa, in ordine (la cronologia dei dispatch) | il clock emulato decide quando arrivano vblank, IOP e timer |

`branch_pc` e `in_delay_slot` (stato interno del codice ricompilato, non visibile al gioco) **non** sono nel confronto
(`compareCtx` li azzera, insieme a `insn_count`); le riscritture li impostano comunque come l'originale dove costa una
riga (alle chiamate, ai salti all'indietro, al `jr ra`).

## 2. L'infrastruttura

### 2.1 Sostituzione (`PES6_REWRITE=<lista>`)

`installRewrites` (primo passo di `installOverrides`, `pes6_overrides.cpp`) sostituisce le funzioni scelte con
`runtime.replaceFunction`, tenendo l'originale da `lookupFunction`. Essendo installate per prime, tutti gli altri
involucri (16:9 di `pes6_camera.cpp`, sonde, HUD) stanno sopra e funzionano invariati. Lista: `all`, un gruppo
(`camera`) o indirizzi esadecimali (`PES6_REWRITE=12a110,143040`).

`all` includes the six native groups from §56, the moving ball
forecast in [§57](#57-moving-ball-forecasts-track-a-round-9) and the
player sort and realtime model limits in
[§58](#58-player-ordering-and-model-checks-track-a-round-10).
Use `nativeorder` or `nativemodel` for the individual selections.
`all,legacy` keeps the earlier 801 entries. See
[Native game logic](NATIVE_REWRITES.md#selection) for the first six groups.

Una riscrittura riceve un `Guest` (RAM, registri, clock) e restituisce:
- `Done`: finita, pc = ra;
- `Declined`: non la gestisce (prima di aver toccato qualcosa), gira l'originale; es. la camera in modo FOV;
- `Resumed`: si è fermata dove anche l'originale si ferma, e l'originale prosegue da `ctx->pc` (vedi sotto).

**Il tempo emulato.** Il codice ricompilato può fermarsi (tornare allo scheduler) a ogni chiamata e a ogni salto
all'indietro, quando scade una scadenza (vblank, timer, turno dell'IOP, fine del quanto). Una funzione C++ non si può
fermare a metà, quindi due modi:
- **atomica** (`Rewrite::atomic`): prima di partire si controlla che il percorso veloce dello scheduler
  (`EeScheduler::checkpointDue`) regga per tutti i cicli della chiamata (`maxCycles` o `cyclesFor`, il costo esatto
  dallo stato d'ingresso). Se regge, l'originale non si sarebbe fermato da nessuna parte: la riscrittura gira intera
  e addebita gli stessi cicli in blocco (`Guest::inlinedCall`, `backEdges`). Se non regge gira l'originale
  (contatore "gate": 7% delle chiamate della camera, 4% del pre-test dei nodi);
- **riprendibile**: ogni punto in cui l'originale può fermarsi è un checkpoint vero anche nella riscrittura
  (`Guest::call` per le chiamate, `Guest::backEdge(resumePc)` per i salti all'indietro). Quando lo scheduler dice
  "fermati", lo stato della macchina è quello che l'originale ha in quel punto, la riscrittura ritorna `Resumed` e il
  resto lo fa il codice originale da lì. Regola: **a ogni chiamata in uscita lo stato (frame scritto, sp, registri
  vivi dopo la chiamata) è quello dell'originale**.

**Chiamate in uscita.** Le routine SDK puramente aritmetiche (`sceVu0MulMatrix`, `sceVu0ViewScreenMatrix`,
`sceVu0UnitMatrix`, `sceVu0InversMatrix`, `memset`) si fanno in C++ (`ps2_math.h`) e si "addebitano" con
`inlinedCall` (8 cicli + voce nella cronologia dei dispatch). Le funzioni del gioco si chiamano **attraverso la
tabella** con `Guest::call(target, callSite)` (come JAL: ra = callSite + 8), così valgono anche per loro le
riscritture e gli involucri degli altri moduli (es. il getter riscritto chiama `0x12A110` attraverso la tabella, e
con `PES6_WIDE` passa dall'allargamento alla fonte).

### 2.2 Confronto differenziale (`PES6_REWRITE_VERIFY=<lista>`)

A ogni chiamata (stile `PS2X_VU1_VERIFY`):
1. controllo del percorso veloce per `maxCycles` (se non regge: gira solo l'originale, "skipped: gate");
2. si salvano contesto, RAM (le regioni dichiarate `Rewrite::writes` + la finestra di pila `stackBytes`, oppure
   **tutta la RAM** una chiamata ogni `PES6_REWRITE_VERIFY_FULL`, default 32), scratchpad, clock, cronologia dei dispatch;
3. gamba originale: gira l'originale; le funzioni riscritte annidate eseguono l'originale anche loro;
4. si salva il risultato, si ripristina lo stato di prima;
5. gamba riscrittura: gira la riscrittura (le annidate eseguono la riscrittura); le sue scritture vanno in un registro
   di annullamento (così una scrittura fuori dalle regioni dichiarate viene vista e tolta);
6. confronto: registri per classe (con i valori a 128 bit nelle righe `[rewrite:diff]`), RAM (pila / resto / fuori dalle
   regioni dichiarate), scratchpad, cicli e checkpoint, cronologia delle chiamate;
7. **il gioco prosegue con lo stato dell'originale**: una run con `PES6_REWRITE_VERIFY` è la stessa run senza
   (verificato: `[statehash]` identico al riferimento su 5.200 vblank).

Se l'originale si ferma a metà (un checkpoint, oppure un salto che il ricompilatore ha trasformato in uscita verso
un'altra "funzione"), si confrontano le due gambe **nel punto in cui si sono fermate** ("where both stopped"):
devono fermarsi allo stesso pc con lo stesso stato.

Righe di log:
- `[rewrite] vbN 0xADDR nome: calls ..., rewritten ..., declined ..., gate ..., resumed ...` (sostituzione);
- `[rewrite] ... | verify: compared N (whole RAM .., where both stopped ..), identical .., different .. (result ..,
  scratch registers .., stack .., time .., calls .., undeclared ..); skipped: gate ..; ns/call original .. rewrite ..`;
- `[rewrite:diff] vbN 0xADDR call K: ...` la prima differenza di ogni tipo (max `PES6_REWRITE_DIFFS`).
Ogni `PES6_REWRITE_EVERY` vblank e a fine run (`end`).

### 2.3 Quando l'hash è diverso ma il confronto dice identico

Il confronto vede solo l'effetto della chiamata. Se `port_check` dice DIVERSO con il confronto a zero differenze,
la causa è qualcosa che la riscrittura lascia e che il gioco usa dopo (è così che sono saltati fuori i registri
scratch). Strumento: `PES6_REWRITE_EXITDUMP=<file>` con `PS2X_EXIT_AT_VB=<vblank dell'hash>` scrive la RAM a fine run;
`cmp -l` fra le due run dà i byte (indirizzo, valore) e da lì la funzione che li scrive. `PES6_STATE_RAMDUMP` dà
invece la RAM a inizio frame, che può essere identica anche quando l'hash al vblank non lo è.

## 3. Come scegliere la prossima funzione

In ordine di peso:
1. **utilità per il port**: dati che il renderer nativo o l'HUD nostro leggono (camera, culling, stato della
   partita), o codice che oggi costa (funzioni chiamate migliaia di volte per immagine);
2. **confini chiari**: una funzione intera del disassemblato (`work/dis/main.dis`), con `ext/pes6decomp/src/`
   (funzione identica, C leggibile) o `nonmatching/` (C sollevato dalle istruzioni: utile per i rami, non per i nomi);
3. **dipendenze**: foglie, o chiamate solo a routine SDK pure e a funzioni del gioco da chiamare attraverso la tabella.
   Funzioni con I/O (registri hardware, DMA, GS) non sono confrontabili con il metodo: prima si riscrive chi prepara
   i dati, l'I/O resta all'originale;
4. **attenzione ai "salti spezzati"**: dove il ricompilatore ha diviso una funzione (es. logf a `0x1199C0`), il ritorno
   passa dallo scheduler e la funzione chiamante si ferma sempre lì (vedi `0x142B80`, §5): o si riscrive anche il pezzo
   spezzato, o si accetta che la riscrittura finisca in quel punto;
5. **overlay** (`0xC6xxxx`, `0x9xxxxx` ecc., es. l'HUD in `game.ovl`): le loro funzioni entrano nella tabella quando
   l'overlay viene attivato (`pes6_images.cpp`). Una riscrittura di overlay dichiara `Rewrite::image` (il nome
   dell'immagine, es. `"game"`): `installRewrites` le prepara e `onImageActivated` (chiamata da
   `activateFromHeader` subito dopo `writeEntries`, prima degli altri agganci dell'overlay) le installa a ogni
   attivazione, prendendo l'originale dalla tabella appena scritta. Quando l'overlay viene tolto, la voce sparisce con
   le altre;
6. **testa riscritta, coda all'originale**: quando la parte utile è l'inizio (calcolo dei dati) e il resto sono
   chiamate di disegno, `Guest::continueInOriginal(label)` passa il resto al codice originale da una delle sue etichette
   di ripresa (indirizzo di ritorno di una chiamata o testa di ciclo: i `case 0x...:` dello `switch` iniziale della
   funzione generata), con lo stato che l'originale ha lì. Queste riscritture si confrontano su tutta la RAM a ogni
   chiamata (`Rewrite::wholeRam`), perché la coda scrive fuori dalle regioni dichiarate.
7. **funzioni con chiamate al kernel o attese sull'hardware** (es. `0x142090`, che aspetta VIF1 con `0x1216F0` →
   `0x1024C8`): il confronto le eseguirebbe due volte, con effetti fuori dalla RAM salvata; si lasciano all'originale.

## 4. Come riscrivere

1. Leggere il disassemblato (`awk '/^  ADDR:/,/jr\tra/' work/dis/main.dis`), il codice generato
   (`grep -n "^void func_00ADDR" work/gen/main/src/*.cpp`: mostra le macro usate per ogni istruzione e i punti di
   ripresa `case 0x...: goto label_...`), i doc di fase 1 e `pes6decomp`.
2. Scrivere la logica con i tipi di `pes6_game_types.h` (aggiungere lì i campi nuovi, con `static_assert`) e i nomi
   del gioco (`config/symbol_addrs.txt` di pes6decomp quando ci sono).
3. Aritmetica: **solo** gli helper di `ps2_math.h` (`add/sub/mul`, `Guest::fdiv`, `vmul/vadd/vsub`, `mulMatrix`...)
   nello stesso ordine degli operandi dell'originale. Mai `a*b+c` in C++ diretto: la FPU della PS2 non ha denormali
   né infiniti (i macro del runtime lo emulano) e una moltiplicazione-somma fusa cambierebbe l'arrotondamento
   (`-ffp-contract=off` sui file di `recomp/game` è una cintura di sicurezza in più).
4. L'"impronta" (footprint), scritta a parte e commentata come tale:
   - pila: frame della funzione e delle routine SDK fatte in C++ (registri salvati, argomenti sullo stack, matrici
     locali);
   - registri all'uscita, compresi i temporanei e le metà alte (`SET_GPR_S32` mantiene la metà alta, `lq`/`pcpy*`/
     `qmfc2` la scrivono): seguire all'indietro l'ultimo scrittore di ogni registro;
   - tempo: `inlinedCall` per ogni JAL fatto in C++, `backEdges(n)` per i salti all'indietro presi, `call`/`backEdge`
     dove la funzione può fermarsi.
5. Registrare la funzione in `add...Rewrites()` con regioni scritte, profondità della pila, limiti di cicli.

## 5. Come verificare

1. Build privata (§6), poi `PES6_REWRITE_VERIFY=<funzione>` su una partita headless intera (lo stesso ambiente del
   profilo `base` di `port_check`, 5.200 vblank): **0 differenze** in tutte le classi.
2. `[statehash]` della run con `PES6_REWRITE=<funzione>` = riferimento (stessa build, interruttori spenti).
3. `tools/rewrite_check.sh ref base user wide` (una volta per build) e `tools/rewrite_check.sh check base user wide`:
   **IDENTICO**. È `tools/port_check.sh` copiato al volo con la cartella `work/portcheck-rewrite` e `BIN` privato.
4. Costo: `ns/call` del confronto (le due gambe nella stessa run) e il tempo delle run `base` con e senza.

## 6. Build privata e integrazione

Build privata senza ricompilare il gioco (≈ 470 MB clonati, APFS: spazio quasi nullo):
```
cp -cR work/harness-build work/harness-build-rewrite
cd work/harness-build-rewrite && rm -f *.log
for f in cmake_install.cmake build.ninja CMakeCache.txt CMakeFiles/VerifyGlobs.cmake CMakeFiles/InstallScripts.json \
         CMakeFiles/rules.ninja CMakeFiles/TargetDirectories.txt; do
  sed -i '' 's#pes6-recomp/work/harness-build\([/" ;:]\)#pes6-recomp/work/harness-build-rewrite\1#g; s#pes6-recomp/work/harness-build$#pes6-recomp/work/harness-build-rewrite#' $f
done
nice -n 10 ninja -j3 pes6_headless
```
Integrazione: i file di `recomp/game` sono nella build normale (`recomp/CMakeLists.txt`, una riga) e
`installOverrides` chiama `installRewrites` per prima. Una riscrittura diventa "di default" solo quando: confronto a
0 differenze su partite diverse (anche `cpu_vs_cpu`, supplementari, replay), `port_check` completo IDENTICO con la
sostituzione accesa, e un motivo per farlo (es. il renderer nativo legge i suoi dati senza passare dalla RAM).

## 7. Primo gruppo: camera e proiezione (30/11)

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x12A110` | `Pes6Camera_UpdateMatrices` | atomica | tutte le matrici del modulo camera (`GAME_CAMERA.md` §2); FOV (modi 1/2, `tan` della libm del gioco) lasciato all'originale; impronta: frame di 352 byte + quello di `sceVu0ViewScreenMatrix`, registri di `sceVu0InversMatrix`, a2/a3 con le righe della camera nella metà alta |
| `0x129B60` `0x129BA0` `0x129BE0` `0x129C20` `0x129C60` | getter clip / viewScreen / inversa / worldScreen / vista | riprendibile | ricostruzione attraverso la tabella (vale l'allargamento 16:9 alla fonte) |
| `0x142B80` | `Pes6Draw_BuildProjection` | riprendibile | costanti dei kernel, frustum, banda di guardia, matrice delle parti; si ferma sempre nella chiamata a logf (spezzata dal ricompilatore a `0x1199C0`), TEX1 lo finisce l'originale |
| `0x143040` | `Pes6Node_CullTest` | atomica | pre-test dei nodi con scheletro (giocatori), `M = locale × oggetto × vista × clip`, `vclipw` per gli 8 angoli; flag CLIP del VU0 riprodotti |

**Verifica.**
- `PES6_REWRITE_VERIFY=all`, base, 5.200 vblank (boot → menu → partita): confrontate 136.032 chiamate (4.254 su
  tutta la RAM, le 3.186 di `0x142B80` nel punto di fermata), **0 differenze** in tutte le classi; `[statehash]`
  identico al riferimento.
- `PES6_REWRITE=all`, stessa run: `[statehash]` identico su tutti i 102 campioni.
- `tools/rewrite_check.sh check base user wide`: vedi §7.1.

**Costo** (ns per chiamata, dal confronto, stessa run; la gamba riscrittura include il registro di annullamento):
`0x12A110` 3.785 → 3.896; getter 26-78 → 51-109 (sono 4 istruzioni: il costo è l'involucro); `0x143040` 586 → 556;
`0x142B80` 8.580 → 5.783 fino alla fermata. In totale meno di 10 ms su 5.200 vblank: irrilevante. Tempo delle run
`base`: 105 s senza, 104 s con `PES6_REWRITE=all`.

### 7.1 port_check con la sostituzione accesa

`tools/rewrite_check.sh ref base user wide` poi `check base user wide` (stessa build, riferimento con gli
interruttori spenti, `PES6_REWRITE=all` nella run di controllo): **IDENTICO** su tutti e tre i profili
(`base`: statehash e scene; `user`: statehash, scene e 8 immagini del nostro target; `wide`: immagini e contatori,
con l'allargamento 16:9 alla fonte sopra la camera riscritta). Run da 104-105 s, come il riferimento.

Contatori della run `base` (5.200 vblank): `0x12A110` 5.001 chiamate (4.641 riscritte, 360 all'originale per il
controllo del percorso veloce), getter 168.801 tutte riscritte, `0x143040` 22.294 (21.350 riscritte, 944 al gate),
`0x142B80` 4.831 tutte fermate nel logf come l'originale.

## 8. Secondo gruppo: stato della partita per l'HUD (30/11)

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x99FF80` | `Pes6Match_ClockShown` | foglia, senza checkpoint | minuti e secondi mostrati da tick rimasti, tick per tempo e scala (`GAME_HUD.md` §3); a tempo scaduto 44:59/89:59 o :00 nei supplementari; impronta: f0-f2, condizione di `c.le.s` in FCR31, HI/LO delle due `divu`, v0/v1/a2 secondo il ramo |
| `0xC70810` | `Pes6Hud_ScoreClockUpdate` | riprendibile, coda all'originale | gol a sinistra/destra secondo il lato `0x591DCC`, orologio con +45 nel secondo tempo e +15 nei supplementari, copiati in `0xCCBD04..14`; chiama `0x99FF80` e `0xC70A50` attraverso la tabella, poi il disegno resta all'originale da `0xC708F8` |

**Verifica** (run base, 5.200 vblank, la partita dura da vb4179):
- `PES6_REWRITE_VERIFY=hud`: `0xC70810` 628 chiamate confrontate su tutta la RAM (con dentro la gamba riscritta di
  `0x99FF80`), `0x99FF80` altre 355 chiamate dirette, **0 differenze**; `[statehash]` identico al riferimento.
  Il limite di cicli di `0xC70810` è 6.000 (la prima chiamata della partita ne fa 5.664): il 36% delle chiamate salta
  il confronto per il controllo del percorso veloce;
- `PES6_REWRITE=all` (camera + HUD): `[statehash]` identico; `tools/rewrite_check.sh check base user wide`: **IDENTICO**
  (riferimento: quello del primo gruppo, stessa build con gli interruttori spenti, invariata dal codice nuovo).
- Non coperto dalla partita di prova: punteggio diverso da 0-0, secondo tempo, supplementari, tempo scaduto. Con la
  partita lunga del §12 coperto il punteggio 0-1; secondo tempo e tempo scaduto restano da coprire (§12).

**Costo**: `0x99FF80` 470-670 ns per chiamata in entrambe le versioni (una per immagine), `0xC70810` 3,4-4,3 µs
contro 2,0-2,8 µs per la parte riscritta più la coda.

## 9. Terzo gruppo: culling dei modelli e delle parti (30/11)

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x134120` | `Pes6Part_BoxCullTest` | foglia, senza checkpoint | gli 8 angoli della scatola (min/max) per la matrice della parte (contesto +0x50), `vclipw`; 1 = tutti fuori dallo stesso piano |
| `0x1420F0` | `Pes6Model_CullTest` | atomica, costo dallo stato (`cyclesFor`: modello con scheletro → una matrice per osso) | per ogni matrice (osso × modello, fatta nel frame) gli 8 angoli, poi frustum "schermo" e banda di guardia del contesto (`p' = offset + scala·p`), due `vclipw` per angolo; verdetti in `0x4FDF0C..0F` (schermo tutti-fuori / qualcuno-fuori, guardia tutti-fuori / qualcuno-fuori) e nei bit del record +0x24 (spostati di 6 a ogni giudizio); si ferma alla prima matrice che mostra qualcosa |

`0x142090` (chi chiama `0x134120`) resta all'originale: prima aspetta VIF1 con una chiamata al kernel (§3, punto 7).

Trovato qui: la matrice del modello sta nello **scratchpad** (`0x70002000`) per i modelli con scheletro;
`Guest::read` ora legge anche lo scratchpad (le scritture restano solo in RAM).

**Verifica** (run base, 5.200 vblank): `0x134120` 192.368 chiamate confrontate, `0x1420F0` 26.599 (1.373 al gate,
5%), **0 differenze**; `[statehash]` identico con la verifica e con `PES6_REWRITE=all` (tre gruppi insieme);
`tools/rewrite_check.sh check base user wide` con i tre gruppi accesi: **IDENTICO**.

**Costo**: `0x134120` 143 → 89 ns, `0x1420F0` 425 → 616 ns (nella gamba riscritta del confronto pesa il registro
di annullamento delle scritture).

## 10. libm: perché si ferma, e cosa servirebbe

logf (`0x119770`, newlib `ef_log.c`, sorgente in `ext/pes6decomp/src/sdk/libcdvd/func_00119770.c`) è stata divisa
in due dalla mappa delle funzioni: `tools/funcmaps.py` (origine `ret`) apre una funzione nuova dopo ogni `jr ra`, e
logf ha un `jr ra` a metà (`0x1199B8`), quindi `0x1199C0` è una "funzione" a sé. Nel codice generato il ramo verso
`0x1199C0` diventa `ctx->pc = 0x1199C0; return`: la chiamata torna allo scheduler, che poi esegue il pezzo e risale
la pila con un dispatch (8 cicli) per ogni livello. Il costo dipende dalla profondità della pila, che una funzione
riscritta non conosce: riscrivere logf (o finire `0x142B80` in C++) cambierebbe il tempo emulato. Si può solo
riscriverne la testa fino al ramo, con lo stesso stato e la stessa fermata, ed è poco utile.

Cosa servirebbe (fuori dalla fase 4, cambia il codice generato e quindi i riferimenti di `port_check` per tutti):
- in `tools/funcmaps.py`, non accettare un inizio `ret` quando l'indirizzo è il bersaglio di un ramo condizionale
  della funzione precedente (o quando l'inventario di pes6decomp dà una funzione più lunga: `func_00119770` va fino
  a `0x119A4C`); lo stesso caso si ha in altre funzioni con più `jr ra` (da contare con la stessa regola);
- rigenerare `work/funcmaps` e `work/gen`, ricostruire e rifare i riferimenti di `port_check` (il tempo emulato cambia
  una volta: meno rimbalzi nello scheduler);
- poi logf/tanf si riscrivono come funzioni normali, `0x142B80` finisce in C++ e la camera copre anche i modi FOV.
Nessuna modifica in `ext` è necessaria per questo.

**Fatto il 1/12.** `tools/funcmaps.py` fonde le "continuazioni": un inizio la cui sola prova è "segue un `jr ra`"
(tenuto perché qualcosa ne contiene l'indirizzo, o perché l'immagine non ha inventario) non è una funzione se un ramo
condizionale del codice prima, dall'inizio precedente, arriva lì o dopo (fino all'inizio seguente); ripetuto finché
cambia qualcosa (`merged_continuations` in `validation.json`). Sul gioco: due fusioni nel main, logf
(`0x119770..0x119A4C`, il "puntatore" a `0x1199C0` era una costante per caso) e `0x102000` + `0x102080` (il
"puntatore" era l'istruzione `sll a0,s0,2` = `0x00102080`); 28 in `https` (rete, non compilata); nessuna negli altri
overlay. Applicate a `work/funcmaps/main.csv` così com'era: rigenerare tutta la mappa da `funcmaps.py` cambierebbe anche
due funzioni per l'inventario di pes6decomp aggiornato nel frattempo (`0x1AAF50`/`0x1AAF70` nel main, `0xB900A8` in
`https`), lasciate com'erano. Rigenerato solo `work/gen/main` (`ps2_recomp` con la mappa nuova: cambiano esattamente
`func_00102000`, `func_00119770`, le due funzioni sparite, l'header e la tabella), `postprocess.py main`, build di
gioco ricompilata (1,5 min). Copia di prima in `work/libm-backup/` (mappa e `gen/main`).

**Il tempo emulato cambia** (atteso: niente più rimbalzi nello scheduler a ogni logf, che il gioco chiama a ogni
immagine da `0x142B80`): `port_check` base sul vecchio riferimento dà DIVERSO da vb150, con la stessa sequenza di
scene agli stessi vblank (partita a vb4.179). Riferimenti di `port_check` rifatti (base, user, wide, hud, menus,
native, replay, patch, noraster, audio) e quelli privati di `rewrite_check`. Con l'albero pulito: build di gioco
ricompilata, `port_check` completo IDENTICO sui riferimenti nuovi; `PES 6.app` aggiornata (il binario di prima in
`work/app-backups/pes6-game.20261201-0328`), partita di controllo col binario dell'app (`BIN=`, base/user/hud):
IDENTICO.

`0x142B80` ora gira intera in C++ (prima si fermava sempre nel logf): base, 3.248 chiamate confrontate su 4.831,
**0 differenze**, massimo 1.160 cicli. L'impronta della coda (a0 = TEX1, a1 = campo K, v1, f0 = K troncato, f1, f2)
è riprodotta.

## 11. Strumenti e lezioni della seconda sessione (30/11)

- `tools/rewrite_run.sh <nome> [VAR=valore ...]`: una run headless della build privata con l'ambiente del profilo `base`
  di `port_check` (`PAD=` per un altro script, es. `work/native/pads/cpu_vs_cpu.txt`, `EXIT_VB=`, `T=`, `BIN=`); log,
  `statehash.txt`, `rewrite.txt` in `work/portcheck-rewrite/runs/<nome>/`. Prende lo stesso lock della copia di
  `port_check` (`work/portcheck-rewrite/.lock`) e lo aspetta: **un emulatore alla volta** anche con più agenti che
  lavorano a gruppi diversi, ognuno con la sua build privata (`BIN=`). Aspetta se l'utente gioca: un processo
  `pes6-game` che non sta sotto la guardia `perl` delle run scriptate dell'app (`pgrep -f` col percorso dell'app trova
  anche le shell che lo contengono nella riga di comando: falso allarme visto due volte).
- Più build private in parallelo: una cartella di build clonata per agente; il sorgente privato si compila a mano con
  il comando di `ninja -t commands` (percorso sostituito) e si **linka a mano** (l'ultimo comando di
  `ninja -t commands pes6_headless`). Un `ninja` dopo la compilazione a mano ricompila l'oggetto dal tree (trovato
  perdendo una run: controllare sempre con `strings <bin> | grep <NomeRewrite>`).
- `kSlots` (numero massimo di riscritture installate) da 32 a 64.
- **Il limite di cicli (`maxCycles`) è il gate del confronto**, non solo una stima: il confronto gira solo se il percorso
  veloce dello scheduler regge per tutto il limite. Un limite troppo alto manda **tutte** le chiamate al gate (il radar
  con 30.000: 984 su 984 saltate; la finestra tra due turni dell'IOP è di ~10-20 mila cicli); uno troppo basso fa
  girare il confronto anche quando l'originale passa il turno dell'IOP (riga "over the bound"). Si parte da una stima
  (8 cicli per chiamata + 32 per salto all'indietro + i chiamati), poi si fissa al massimo misurato con un po' di
  margine. **Alzare il limite non riduce le chiamate saltate, le aumenta**: per `0xC70810` (limite 6.000, massimo
  misurato 5.664, 36% al gate) il limite è già giusto; le chiamate saltate non sono legate allo stato della partita (è
  l'orologio dell'IOP), e la copertura dei rami viene dalla partita lunga (§12). Per ridurre davvero il gate servirebbe
  `cyclesFor` (costo dallo stato, come `0x1420F0`/`0x1423D0`), possibile solo per funzioni senza chiamate a funzioni
  del gioco dal costo variabile.
- **Le funzioni che costano più della finestra non sono confrontabili una chiamata per una.** L'IOP gira ogni ~16 mila
  cicli dell'EE (2048·8), quindi nessuna chiamata più lunga entra nel gate: il radar (14-17 mila cicli, 0 confrontate
  nella partita lunga con il limite giusto) e `0x1AFDD0` in partita (20-35 mila). Per loro la garanzia è lo
  `[statehash]`: `tools/rewrite_run.sh` con e senza `PES6_REWRITE` sulla stessa partita lunga, confrontati riga per
  riga, più `rewrite_check`. Per confrontarle davvero servirebbe un confronto "a finestre": abbassare per le due gambe
  la scadenza del prossimo evento (`m_nextDeadlineCycle`) alla fine della finestra, così entrambe si fermano allo stesso
  checkpoint senza far girare l'IOP, confrontarle lì e lasciar finire l'originale; la run di verifica non sarebbe più
  identica al riferimento (la fermata costa i rimbalzi nello scheduler), ma il confronto resterebbe valido. Da fare.
- Le funzioni lunghe fatte di chiamate a funzioni del gioco (HUD): modo riprendibile scritto con `Regs` e le macro
  `PES6_CALL` / `PES6_BACK` di `game_hud.cpp`: ogni riga è un registro come lo lascia l'originale (`s32` = risultato a
  32 bit esteso col segno, `u64` = risultato a 64 bit; entrambi tengono la metà alta), ogni chiamata passa dalla
  tabella con `branch_pc` = sito della chiamata, ogni salto all'indietro è un checkpoint vero. `wholeRam` sempre: i
  chiamati scrivono le liste dell'HUD, e senza il confronto su tutta la RAM la gamba riscritta vedrebbe le scritture
  della gamba originale (un chiamato non idempotente darebbe differenze finte o, peggio, nessuna).
- Una funzione che scrive nello scratchpad lo fa direttamente (`Guest::write` è solo RAM): il confronto salva,
  confronta e ripristina lo scratchpad intero. Le uscite in memoria allocata (il ring dei pacchetti `0x43C880`) si
  dichiarano come regione dell'intero ring (768 KB): costano poco e risparmiano il confronto su tutta la RAM.
- `c.lt.s`/`c.le.s` + `bc1t`/`bc1f`: basta riprodurre il bit 0x800000 di FCR31; `mula.s`/`madd.s` passano da `f_acc`.

## 12. Quarto gruppo: l'HUD, il resto (30/11)

Tutte in `game.ovl` (installate a ogni attivazione), riprendibili con `Regs`/`PES6_CALL`/`PES6_BACK` (§11), `wholeRam`.

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0xC916B0` | `Pes6Hud_RadarUpdate` | riprendibile, ~270 chiamate e ~110 salti all'indietro per chiamata | modo `0xCCD8B0` (0..3; 2 e 3 scambiano gli assi: x ← z, z ← −x); per i giocatori 1..22 `0xC77020(i)` (in campo), `0xC76FA0` posizione, `0xC76FF0`/`0xC76F80` stato e squadra; palla `0xC76E80`/`0xC76E60`. Origine (x0 + w/2, y0 + h) e scale c·(w/2)/a, d·h/b dalle tabelle `0xCA8990`/`0xCA89F0`/`0xCA8A10`; 24 punti in pila (+704, 32 byte: x, z, w, h, stato, elemento, squadra): la squadra disegnata sopra si alterna ogni 16 aggiornamenti (contatore gp−19152), palla elemento 32; 8 cursori dei pad (+128, 24 byte) da `0xC76CF0`/`0xC76BC0`/`0xC76900`/`0xC76C90`. Poi ogni elemento nascosto (`0xC897C0(e,0)`, `0xC896E0` a 0,0) o piazzato (`0xC896E0` origine, `0xC89590` il punto, `0xC897C0` visibile se non in dissolvenza, `0xC89450` alfa (`0xCCD8A4`·`0xCCD8A8`)/255 col moltiplicatore 0x80808081); all'accensione (`0xCCD8E0` bit 0) i punti extra `0xC90910`, altrimenti la lista `0xCCD8DC` nascosta una volta (bit 1) |
| `0xC82DB0` | `Pes6Hud_CursorRecords` | riprendibile | per gli 8 pad il record `0xCCCC30 + 44i`: +4 stato (255 = pad fuori), +16/+20 il nodo del giocatore controllato a schermo (`0xC76AE0`, +20 scalato per `0x1E5410()`/`*(s16*)0x3F7796`), +0/+8 da `0xC76890`/`0xC76A40`, +12 bit (0 `0xC76C90`, 1 `0xC76C10`, 2-3 `0xBBB1A0(+4) & 3`, azzerati se `0x591DB5`), +24 elemento del segnalino (10/11 da `0xC76950`), +28 `0xC76BC0`, +32 tipo (`0xC76850`: 0, 1, 2; oltre 2 → 0), +36/+40 secondo il tipo |
| `0xC82300` | `Pes6Hud_MarkerDraw` | riprendibile | per gli 8 pad dal record sopra allo stato `0xCCC200 + 320i`. Spento se pad fuori, st+300 = 0 o bit 0 di +12 spento (se `0x591C09` ≠ 7 e `0xBDA3E0()` ≠ 0 serve anche il bit 1). Elemento st+60, lampeggio dai bit 2-3 di +12 (conto alla rovescia st+304 dalla tabella `0xCB4D60`, elemento 11). Posizione: il nodo a schermo bloccato ai bordi (altezza `0x1E5410()`, larghezza `*(s16*)0x3F7794`); fuori schermo diventa una **freccia** sul bordo (1 alto, 2 basso, 3 sinistra, 4 destra) 16 px dentro, dimensione st+32 = 0,51·(500 − max(dx, dy)), minimo 44 (−1 a schermo); a schermo y −16. Cornice st+44 da `0xCB4DB0` o `0xCB4D70 + 8·bordo` (memcpy `0x1C4730` quando cambia il bordo). Disegnato se `0x2DCA30()`: tipo 2/3 (st+40), per la freccia lunghezza `0x1CD9E0` (sqrt) e angolo `0x1CD9D0` (atan2 − π/2 riportato in (−π, π]), a schermo le liste `0xCCCDB0/B4`, `0xCCCDA0/A4`; poi `0xC85CA0`/`0xC85E10`/`0xC85D60`; altrimenti `0xC85950` + `0xC855F0`; in coda `0xC85220`/`0xC84B60`/`0xC84740` (elementi 102+i / 94+i) o `0xC85480`. Liste azzerate con `0x1C48E8` (memset), 3 vettori locali azzerati a byte con un checkpoint a ogni giro. Scritta da un secondo agente nella stessa sessione (`game_hud_marker.inc`, incluso da `game_hud.cpp`) |

**Verifica, run base** (5.200 vblank): radar 287 chiamate confrontate su 984 (limite 12.000, poi portato al massimo
misurato), cursori 655 su 978, segnalino 468 su 978: **0 differenze** in tutte le classi, `[statehash]` identico al
riferimento. `tools/rewrite_check.sh check base user wide` con `PES6_REWRITE=all` (camera, culling e tutto l'HUD):
**IDENTICO** sui tre profili, e di nuovo IDENTICO con tutti e tre i gruppi nuovi accesi (una chiamata del radar si è fermata a metà a un checkpoint e l'originale ha ripreso da
lì: anche la ripresa è nel controllo).

**Limiti di cicli** (massimo misurato → limite): radar 16.664 → 17.500, cursori 7.952 → 8.500, segnalino 5.464 → 7.000.

**Costo** (ns per chiamata, stessa run, gamba riscritta con il registro di annullamento): radar 23.477 → 20.593,
cursori 8.269 → 5.806, segnalino 21.223 → 12.188.

**Partita lunga** (`tools/rewrite_run.sh` con `PAD=work/native/pads/cpu_vs_cpu.txt`, CPU contro CPU, 60.000 vblank,
partita da vb≈6.400 a fine gara; `PES6_REWRITE_VERIFY=hud,camframe,1423d0,1839a0`, `PES6_REWRITE_VERIFY_FULL=1000`,
~1h40 di run): **0 differenze in tutte le classi** per tutte le funzioni. `0xC70810` 33.762 confrontate su 53.571
(massimo 1.088 cicli in partita), `0x99FF80` 19.596, cursori 7.562 su 15.515, segnalino 8.727 su 15.515 (massimo
5.608). Il radar: 0 confrontate su 15.523 (§11: costa più della finestra); la sua garanzia sulla partita intera è lo
`[statehash]` qui sotto. Sulla stessa partita fino a vb56.000, `PES6_REWRITE=all` (tutti i
gruppi, 30 funzioni) contro la stessa build senza interruttori: **`[statehash]` identico su tutti i 1.118 campioni**
(radar 15.522 riscritte e 1 fermata a metà, `0x1AFDD0` 55.104 e 526 fermate, run da 1.288 s come il riferimento).
Stato a fine run: 0-1 (gol della CPU), 42:50 del primo tempo: con questo script la partita è lentissima (CROSS ogni
250 vblank, molte interruzioni). `cpu_vs_cpu.txt` si ferma dopo il gol (vb≈21.950): il
gioco apre il visore del replay e aspetta START. **`recomp/harness/pad/cpu_vs_cpu_second_half.txt`** (1/12) è lo
stesso script con, da vb21.000, START e CROSS ogni 250 vblank: la partita prosegue (a vb32.000: 1-0 visto dal lato
scambiato, 54:34, periodo 1). Con questo script, `PES6_REWRITE_VERIFY=c70810,99ff80` fino a vb64.000: `0xC70810`
36.480 confrontate, `0x99FF80` 20.788, **0 differenze**; coperti il secondo gol, la fine del primo tempo (tempo
scaduto: tick rimasti a 0 nel periodo 0), l'intervallo e il secondo tempo (periodo 1, +45, lati scambiati). A
vb≈49.000 la partita si ferma di nuovo sul 2-0, 75:33 (dopo il secondo gol: il replay non si chiude con lo stesso
ritmo): il fischio finale e i supplementari restano da coprire.

### 12.1 Fino al fischio finale (1/12)

**Perché `cpu_vs_cpu_second_half.txt` si fermava.** Lo script dava, da vb21.000, START e CROSS a 125 vblank l'uno
dall'altro, all'infinito. START in gioco apre il menu di pausa e CROSS lo chiude (prima voce, "riprendi"): metà del
tempo la partita era in pausa, e soprattutto **non arrivava mai un CROSS libero**. Il calcio d'inizio dopo ogni palla
ferma importante (macchina a stati `0xCBBDE0`: livello 1 = 14, livello 2 = 16, livello 3 = 2) aspetta un CROSS del
controller 1: con quel ritmo il CROSS cade sempre nel menu di pausa, e la partita resta ferma lì per sempre (orologio
fermo, l'HUD che lampeggia a ogni pausa). Con la mappa delle funzioni nuova (§10) il tempo emulato è cambiato e lo
script si blocca prima: 24', 0-3 (dal vivo, `PS2X_WATCH_CHANGES` su `0xCCBD04..0C`, `0xCBBDE0`, `0x591F24`). Niente save
state su file nel runtime (`PS2X_SAVESTATE` tiene un solo salvataggio in memoria): non servono, basta uno script giusto.
Trovato anche: `tools/rewrite_run.sh` lanciava l'emulatore dalla cartella della run, quindi un `PAD=` relativo non
veniva trovato e la run girava senza tasti (ora il percorso diventa assoluto).

**`recomp/harness/pad/cpu_vs_cpu_full.txt`**: `cpu_vs_cpu.txt` fino al calcio d'inizio (vb6.500), poi ogni 500 vblank
START, CROSS dopo 40 (chiude la pausa: 40 vblank di pausa ogni 500 invece di metà del tempo) e un CROSS libero dopo
250 (calci d'inizio e richieste). START chiude anche il visore del replay dopo un gol. Partita intera (base, 70.000
vblank, ~27 min): calcio d'inizio vb6.763, primo tempo scaduto vb28.482 (`0x591F13` = 1), fischio vb29.120, secondo
tempo vb31.818 (periodo 1, lati scambiati), scaduto vb59.355, fischio finale vb60.272, fine partita vb61.832 (macchina
a stati livello 0 = 1), 6-0; poi il menu riparte con una seconda partita (vb62.496). Un minuto di gioco ≈ 380 vblank.

**Verifica** (stesso script fino a vb63.000): `PES6_REWRITE_VERIFY=c70810,99ff80`: `0xC70810` 35.252 chiamate
confrontate su 55.767, `0x99FF80` 20.293, **0 differenze**; coperti i gol (fino a 6-0), il tempo scaduto e il recupero
di entrambi i tempi, l'intervallo, il secondo tempo, il fischio finale e la fine partita (89:59 mostrato). `[statehash]`
identico al riferimento (la run senza interruttori) su tutti i 1.256 campioni. Con **`PES6_REWRITE=all`** (tutti i gruppi, palla compresa) la stessa partita intera:
`[statehash]` identico al riferimento su tutti i 1.256 campioni.
**Supplementari** (stesso script fino a vb76.000, con `PES6_STATE_POKE` che azzera da vb58.000 a vb61.500 i gol delle
due squadre, i 4 per periodo e il totale a `0xCBD8E0`/`0xCBDBD4`: 0-0 al 90'): l'amichevole delle opzioni salvate
**li gioca**. Primo tempo supplementare da vb62.318 (periodo `0x591DCD` = 2, minuti da 0), gol vb66.201 (0-1, niente
golden goal), secondo tempo supplementare da vb75.763 (periodo 3, lati scambiati). `PES6_REWRITE_VERIFY=c70810,99ff80`
su tutta la run: `0xC70810` 43.939 chiamate confrontate, `0x99FF80` 25.109, **0 differenze**. Restano da coprire la
fine del secondo tempo supplementare e gli eventuali rigori (una run più lunga, ~86.000 vblank).

## 13. Quinto gruppo: la camera per frame (30/11)

Gruppo `camframe` (`game_camera.cpp`).

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x129DD0` | `Pes6Camera_SetAxisScale` | foglia | `lq`/`sq` di axisScale, non sporca la camera; impronta: a0 a 128 bit, v1 |
| `0x129DE0` / `0x129E30` / `0x129E90` | `SetClipSize` / `SetZRange` / `SetViewport` | foglia (template) | due s32, dirty = 1; a2/a3/v1 |
| `0x129E50` / `0x129E70` | `SetFar` / `SetNear` | foglia | f12, dirty = 1 |
| `0x129EB0` | `SetFocal` | foglia | f12, dirty = 1, modo focale 0 |
| `0x129E00` / `0x12A0B0` | `SetUnk030` (w = 1,0) / `SetUnk000` | foglia | tre float, non sporcano la camera |
| `0x12A0D0` | `SetMatrix` | foglia | 4 righe `lq`/`sq`, dirty = 1; t0-t2/a0 con le righe a 128 bit |
| `0x1A3940` | `Pes6Camera_ApplyWork` | riprendibile | il CameraWork più recente → i setter attraverso la tabella; `pitchDepth` (`0x520568`) = (near + lift)/focale, lift = 40t per pitch < 0 (t = 1 + p/(π/2)), altrimenti 90t + 40(1 − t) (t = p/(π/4) fino a 1); `mula`/`madd` con f_acc; il salto all'indietro verso `0x1A3A14` è un checkpoint |
| `0x1A4150` | `Pes6Camera_UpdateFrame` | riprendibile, `wholeRam` | `0x1A3C90` e `0x1A3AC0` (comportamento della camera, libm spezzata e `jalr`) attraverso la tabella; poi il doppio buffer (indice `0x5203B0`, puntatore `0x5203B4`), copia di 13 quadword con checkpoint a `0x1A41E0`, infine `0x1A3940` |
| `0x1AFDD0` | `Pes6Node_ScreenUpdate` | riprendibile, `wholeRam`, costo dallo stato (`cyclesFor` a scaglioni) | proiezione dei nodi con la copia di worldScreen (`0x3FB060`), VU0 (`vdiv`/`vmulq`/`vftoi4`/`vitof4`): +0x1CC/+0x1D0 (x, y − 2048, letti dal segnalino dell'HUD) e +0x1D4 (z·1/`0x1A5660`); visibilità, contatori per tipo, dissolvenza per profondità limitata da quella d'angolo (`0x1A3820`/`0x1A55A0`), interpolazione della tabella `*(gp−23196)+140`; secondo giro con angolo (s16 → rad), posizione ×0,2 e `0x1040A0`. Le 9 chiamate passano dalla tabella, i 4 cicli hanno checkpoint |

Restano all'originale: `0x129ED0`/`0x129FD0` (nebbia: min/inizio/fine con `adda`/`madd` e conversione a u8),
`0x1A3C90`/`0x1A3AC0`.

**Verifica, run base**: `0x1A3940` 1.823 chiamate dirette confrontate (più quelle annidate), `0x1A4150` 2.970 (38% al
gate), `0x1AFDD0` 3.066, i setter tutte le chiamate dirette (es. `0x129E00` 8.502): **0 differenze**; `[statehash]`
identico con la verifica e con `PES6_REWRITE=camera,camframe` (`0x1A4150` 4.828 riscritte e 3 fermate a metà,
`0x1AFDD0` 4.718 e 113 fermate).

**Il limite della finestra.** In partita `0x1AFDD0` costa 20-35 mila cicli (23 nodi, almeno 7 di tipo 2 vivi): più
della finestra del percorso veloce, quindi quelle chiamate vanno **sempre** al gate. Il confronto copre la proiezione
(fatta per ogni nodo con un oggetto) e i rami dei pochi nodi visibili prima della partita; la dissolvenza e il secondo
giro in partita sono garantiti dal `[statehash]` identico delle run con la sostituzione e da `rewrite_check`. Un limite
fisso sotto il costo vero (9.000 per `0x1AFDD0`, 3.000 per `0x1A4150`) dà differenze in RAM a `0x3965xx`: è l'IOP fatto
girare nella gamba originale. Limiti: `0x1A3940` 72 (esatto), `0x1A4150` 6.000 (massimo 5.560), `0x1AFDD0` dallo
stato (1.264 esatti senza nodi, 5.600 senza nodi attivi, 40.000 con i giocatori), setter 8.

**Costo** (ns per chiamata): setter 26-250 → 178-1.228 (3-10 istruzioni: pesa l'involucro), `0x1A3940` 1.820 →
1.828, `0x1A4150` 10.658 → 6.434, `0x1AFDD0` 3.164 → 4.871.

**Partita lunga** (la stessa del §12): **0 differenze**; `0x1A4150` 13.524 confrontate su 59.630, `0x1AFDD0` 4.423
(le chiamate fuori dalla partita, sotto la finestra), `0x1A3940` 45.272, `0x12A0D0` 123.818, `0x129E00` 201.779,
gli altri setter tutte meno qualche decina al gate.

## 14. Sesto gruppo: culling, il resto (30/11)

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x1423D0` | `Pes6Model_DrawMatrices` | atomica, costo dallo stato (`cyclesFor`: n = modello+0x0C, ricostruzione della camera se sporca) | la parte di calcolo di `Pes6Model_Draw` (`0x142ED0`/`0x1428B0`): LV = locale × vista (getter `0x129C60` dalla tabella), colonna z copiata in w; R = matrice del record (+0x1C) × LV; contesto+0x50 = R × contesto+0x90; poi le n matrici nell'array `*contesto`: con scheletro (gp−23428 ≠ 0) osso × locale, senza osso × LV. L'array è nel ring `0x43C880` o nello scratchpad `0x70002000`. Regioni: modulo camera + ring `0x43C880..0x4FC880`. Impronta di `sceVu0MulMatrix`: a0/a2 oltre le matrici, a3 = 0, vf4-vf9, ACC |
| `0x1839A0` | `Pes6Effect_BoxCullTest` | atomica, costo dallo stato | la scatola di un emettitore di effetti: 8 angoli (cubo unitario `0x3970B0` se a0 ≠ 0, altrimenti gli 8 punti dopo il punto) × S × vista (`0x129C60`) × clip (`0x129B60`); S = scala per modo (0: 0,2 con x specchiata, 1: 20 con x e y specchiate, 2: 1, altri: i valori già in pila) con la traslazione; fuori da un piano con `abs.s`/`c.le.s`/`c.lt.s` contro \|w\|; 1 = tutti gli angoli fuori dallo stesso piano. Impronta: f0, condizione di FCR31 dell'ultimo confronto, \|w\| in pila a +44 |

**Non fatte: `0x142ED0` e `0x1428B0` intere.** La coda manda pacchetti all'hardware anche nel ramo "scartato"
(`0x142630` → `0x144CA0`, l'allocatore del ring `0x1398B0` e `0x139C70` toccano i registri `0x1000xxxx`, `0x144470` →
`0x142090` aspetta VIF1): §3 punto 7, il confronto farebbe l'I/O due volte, quindi nemmeno "testa riscritta, coda
all'originale" si può verificare. La loro parte di calcolo è `0x1423D0`; la copia di `DrawProjection`
(`0x4FDFD0..0x4FE078` nel contesto +0x90..+0x140) sono 10 `lq`/`sq` e resta all'originale. Servirebbe nel confronto un
modo di fermare le due gambe a un'etichetta (es. `0x142FA0`) prima dell'I/O: modifica a `rewrite.cpp`, da fare.

**Verifica, run base**: `0x1423D0` 23.865 chiamate confrontate su 27.972 (15% al gate, 746 su tutta la RAM),
`0x1839A0` 7.650 su 7.906: **0 differenze**; `[statehash]` identico con la verifica e con `PES6_REWRITE=cull`. Massimo
misurato: 11.992 e 448 cicli (gate dal costo esatto). Costo: `0x1423D0` 3.119 → 2.768 ns, `0x1839A0` 3.237 → 3.023.

**Partita lunga** (la stessa del §12): **0 differenze**; `0x1423D0` 1.128.772 confrontate su 1.306.182,
`0x1839A0` 949.825 su 977.642.

## 16. Il confronto a finestre (`PES6_REWRITE_VERIFY_WINDOW=1`, 1/12)

Per le riscritture riprendibili che costano più della finestra del percorso veloce (il radar, `0x1AFDD0` in partita,
§11). Quando il controllo del percorso veloce non regge per tutto il limite di cicli, invece di saltare la chiamata:
1. la fine della finestra W = min(`fastLimit`, fine del quanto, prossima scadenza) − 512 cicli (0 = niente finestra:
   qualcosa è già dovuto, la chiamata si salta come prima);
2. per ognuna delle due gambe la prossima scadenza dello scheduler (`m_nextDeadlineCycle`, attraverso
   `g_ps2xCheckpointFast.nextDeadline`) viene spostata a W: il primo checkpoint oltre W prende il percorso completo, che
   aggiunge solo i cicli (è ancora sotto `fastLimit`: niente IOP, niente timer) e si ferma sulla scadenza (alza
   `m_checkpointPending`). Le due gambe si fermano allo stesso checkpoint e si confrontano lì ("where both stopped");
3. dopo ogni gamba la scadenza torna quella di prima (se la gamba non ne ha programmata un'altra) e `pending` torna
   falso; il gioco prosegue dalla fermata dell'originale, che finisce la chiamata dopo il giro nello scheduler;
4. nella gamba riscritta le riscritture **atomiche** annidate girano all'originale (non possono fermarsi a metà dove
   l'originale può).

Il prezzo: la run di verifica non è più identica al riferimento (la fermata costa i rimbalzi nello scheduler: nella
run base l'hash si separa da vb750); ogni confronto resta valido. Riga `[rewrite]`: `windowed N (stopped at the
window's end M)`.

Run base, `PES6_REWRITE_VERIFY=c916b0,1afdd0,1a4150,c82db0` con la finestra: radar **928 confrontate su 984** (prima
287 con un limite sbagliato, 0 con quello giusto), 789 fermate a fine finestra; `0x1AFDD0` 4.451 su 4.831 (1.412 a fine
finestra), `0x1A4150` 4.474, cursori 913: **0 differenze**. Le chiamate fermate a fine finestra confrontano la parte
fino alla fermata; la lunghezza della finestra dipende da dove cade la chiamata rispetto al turno dell'IOP, quindi la
parte confrontata va da poche istruzioni alla chiamata intera (le 139 del radar non fermate sono intere).

Partita con secondo tempo (`recomp/harness/pad/cpu_vs_cpu_second_half.txt`, §12), `PES6_REWRITE_VERIFY=hud,camframe`
con la finestra, fermata a vb25.000 perché lenta (~4 vblank/s: radar e `0x1AFDD0` confrontati su tutta la RAM a ogni
immagine): radar **14.873 confrontate su 15.911** (13.860 a fine finestra), `0x1AFDD0` 21.752 su 23.630, `0xC70810`
16.433: **0 differenze**.

## 17. Settimo gruppo: le liste 2D, gli elementi (1/12)

Gruppo `list2d` (`game_2d.cpp`). Il nome `2d` non va: `parse()` lo legge come l'indirizzo esadecimale 0x2D.

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x1EF900` | `PrimElement_SetVisible` | foglia | +0x11C = a1 se l'elemento non è nullo |
| `0x1EEDA0` | `PrimElement_SetAlpha` | foglia | se l'alfa (+0xA3) cambia: l'alfa dei 4 vertici (+0xA3/A7/AB/AF) e il bit 2 di +0x11E |
| `0x1EE5D0` | `PrimElement_GetOffset` | riprendibile | out = e+0x10 (`lq`/`sq`); il ramo col puntatore nullo torna indietro con un checkpoint |
| `0x1EF860` | `PrimElement_SetOffset` | riprendibile | scrive e+0x10 e il bit 1 di +0x11E solo se uno dei 4 float cambia (`c.eq.s`); i salti all'indietro sono checkpoint |
| `0x1EF370` | `PrimElement_SetRect` | riprendibile | i 4 angoli (x,y), (x+w,y), (x,y+h), (x+w,y+h) con z = w = 0 in un frame di 16 byte; ogni angolo si scrive (bit 1 di +0x11E) solo se cambia |
| `0xC897C0` / `0xC89450` | `Pes6Hud_ElementVisible` / `ElementAlpha` | riprendibile, `wholeRam`, `game` | id < 127 → elemento `*(0xCCCE4C + 4i)`, poi `0x1EF900` / `0x1EEDA0` dalla tabella |
| `0xC89590` | `Pes6Hud_ElementRect` | riprendibile, `wholeRam`, `game` | il rettangolo copiato nel frame, poi `0x1EF370` |
| `0xC896E0` | `Pes6Hud_ElementPosition` | riprendibile, `wholeRam`, `game` | `0x1EE5D0` legge l'offset, x e y diventano f12/f13, poi `0x1EF860` |

**Verifica**: base fino a vb4.500 con `PES6_REWRITE_VERIFY_FULL=1` (tutta la RAM a ogni chiamata, vedi sotto): da
1.178 (`0x1EE5D0`) a 34.899 (`0x1EF860`) chiamate confrontate per funzione, al gate al più l'1,8%, **0 differenze**;
`PES6_REWRITE=list2d` su 5.200 vblank: `[statehash]` identico (`0x1EF860` 74.811 chiamate riscritte). Costo: sono
funzioni di 4-140 istruzioni, pesa l'involucro (`0x1EF900` 24 → 324 ns, `0x1EF370` 431 → 1.717). Limiti: `0x1EF370`
160, `0x1EF860` 64, involucri 256, foglie 8.

Lezioni:
- gli elementi si scrivono oltre +0xFF (+0x11C/+0x11E) ma `argOutBytes` arriva a 255: col confronto per regioni la
  gamba riscritta vede le scritture dell'originale (differenze finte); per questi setter `PES6_REWRITE_VERIFY_FULL=1`
  (o `argOutBytes` a 16 bit, da fare);
- **una chiamata ricorsiva** di una funzione a sé stessa nel codice generato è un `goto` interno, senza dispatch e
  senza cicli, e il ritorno passa dallo scheduler: una riscrittura con `g.call` cambia il tempo emulato (la partita
  divergeva da vb750). Per questo `0x1EC650` (merge sort ricorsivo) resta all'originale.

Restano all'originale anche `0x1ECAA0` (la catena delle texture fa le syscall 0x42/0x44, semafori) e `0x1EC140` (chiama
`0x1F50A0` → `0x144CA0`, registri dell'hardware): §3 punto 7.

## 18. Ottavo gruppo: il dispatcher delle scene e i task del frame (1/12)

Gruppo `scene` (`game_scene.cpp`).

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x17A3C0` | `Pes6Scene_Dispatch` | riprendibile, `wholeRam` | l'id di scena `0x510FD0` → il gestore dalla tabella, negli stessi confronti dell'originale. Scena 0 (boot, `0x1B4850`) e 1 (`0x2CBE20`): a "fatto" passano a 1/2, azzerano `0x510FD4` e i 16 byte a `0x510FD8` (memset `0x1C48E8`). Gli altri: 2 `0x17AA60`, 3 `0x17A780`, 4 `0x2404C0`, 5 `0x2F79A0`, 6 `0x2D4D00`, 7 `0x210E70`, 8 `0x1F8860` (partita), 9 `0x237E90`, 10 `0x20B4D0`, 11 `0x2684E0`, 12 `0x3618F0`, 13 `0x23A910`, 14 `0x262BD0`, 15 `0x308410`, 100 `0x17AC60`, 101 `0x17AFE0`. Alla fine +1 ai contatori `0x510FD4`, `0x510FDC`, `0x510FE4` |
| `0x120E80` | `Pes6Task_RunFrame` | riprendibile, `wholeRam` | `0x1A4150` (camera per frame); se il frame disegna (gp−23532) ogni task della lista `0x3FAE50` (+4 seguente, +8 funzione) senza il bit 0 di +0xD, con le chiamate indirette come JALR del runtime (`dispatchGuestBranch` con `IndirectCall`); se non disegna `0x144B50`, tutti i task, `0x144A90`. Poi `0x153CD0`, `0x121500`, `0x101190(0,0)`, `0x147020` se non disegna, `0x260CB0` se gp−22372, `0x1523A0`; azzera il flag di disegno |

**Non confrontabili chiamata per chiamata**: i gestori di scena caricano file e mandano DMA, `0x101190` aspetta il
canale VIF1, i task mandano i pacchetti (§3 punto 7: il confronto farebbe l'I/O due volte, e la finestra non aiuta
perché l'I/O cade dentro). La garanzia è lo `[statehash]`: `PES6_REWRITE=scene`, base, identico su tutti i campioni
(`0x17A3C0` 2.835 chiamate finite nella riscrittura e 1.992 fermate in un gestore; `0x120E80` tutte e 4.831 fermate a
metà, quindi la sua parte dopo la prima fermata la fa sempre l'originale) e `rewrite_check` (sotto).

Lezioni: le chiamate e i salti con un `nop` nello slot di ritardo non toccano `branch_pc` nel codice generato (due
macro, `PES6_SCALL` e `PES6_SCALL_D`); le chiamate JALR passano da `dispatchGuestBranch` con `IndirectCall` dopo
`g.flush()` (`Guest::call` fa sempre `DirectCall`).

**`rewrite_check base user wide`** con tutti i gruppi (36 riscritture, `PES6_REWRITE=all`): **IDENTICO** sui tre
profili, dopo aver rifatto i riferimenti con la build corrente (il riferimento del 30/11 era diventato vecchio per
`user`: le modifiche del runtime fatte nel frattempo dagli altri agenti lo spostavano a vb4.100 anche senza
riscritture).

## 19. Nono gruppo: la libm (1/12)

Gruppo `libm` (`game_libm.cpp`), dopo la correzione della mappa (§10).

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x119770` | `Pes6Libm_logf` | foglia, senza checkpoint | newlib `ef_log.c` (niente denormali, esponente massimo normale): x = 2^k(1+f); f piccolo: k·ln2 − (f − f²(1/2 − f/3)); altrimenti s = f/(2+f) e il polinomio Lg1..Lg7, con la correzione f²/2 quando la mantissa supera 1,5. Zero e denormali: la parola a `0x3C49B4`; negativo: (x−x)/0 con il flag di divisione per zero. Impronta: v0, v1, a0-a2, at con l'ultima costante, f0-f12 (f12 diventa f), f9 = k, f10 = s, la condizione di FCR31 solo nel ramo `c.eq.s` |
| `0x11C2B8` | `Pes6Libm_kernel_tanf` | riprendibile (registrata il 1/12, §23) | `kf_tan.c`: piegatura a π/4 − \|x\| sopra 0,6744, polinomio T[0..12] dalla tabella `0x3C4FC0`, ramo −1/tan con la parte bassa |
| `0x11D550` | `Pes6Libm_tanf` | riprendibile, `wholeRam` (registrata il 1/12, §23) | \|x\| ≤ π/4: kernel(x, 0, 1); altrimenti `rem_pio2f` `0x11A318` (234 istruzioni, lasciata all'originale) e kernel(y0, y1, 1 − 2(n&1)) |

**Verifica**: logf, base, 5.195 chiamate confrontate su 5.197, **0 differenze** (anche il ramo oltre il vecchio
taglio a `0x1199C0`); `PES6_REWRITE=libm`: tutte riscritte, `[statehash]` identico al riferimento nuovo. Costo 721 →
558 ns. **tanf: 0 chiamate** nelle run che abbiamo: la chiamano solo i modi FOV della camera (`0x12A1E8`/`0x12A234`
in `0x12A110`) e `0x1A4304`; per questo è commentata in `addLibmRewrites` e i modi FOV di `0x12A110` restano
all'originale (Declined): da attivare e confrontare quando una run li usa (una scena di replay o di menu con la camera a
campo visivo).

**`rewrite_check base user wide`** con tutte le 37 riscritture sulla build con la mappa nuova (riferimenti privati
rifatti): **IDENTICO**.

## 20. Prossimi gruppi, in ordine

1. **Copertura dell'HUD**: fischio finale e supplementari fatti (§12.1); restano la fine dei supplementari e i rigori.
2. ~~Fermare le due gambe a un'etichetta~~: fatto come fermata a una chiamata (§21).
3. ~~tanf e i modi FOV~~ (§23); restano `rem_pio2f` (`0x11A318`) e `0x1A3C90`/`0x1A3AC0` (comportamento della camera),
   `0x1A4210` (il CameraWork con il campo visivo dell'ingresso).
4. **Liste 2D, il resto** (§17): `0x1EC650` (ricorsiva), `0x1ECAA0` e `0x1EC140` (semafori del kernel, registri).
5. Piccoli: la nebbia `0x129ED0`/`0x129FD0`.
6. **Logica di gioco**: la palla (§22, `docs/GAME_BALL.md`), il controllo dei giocatori (§24, `docs/GAME_PLAYERS.md`),
   la macchina a stati delle azioni e le primitive del movimento (§25), lo smistatore dell'AI (§26, `docs/GAME_AI.md`),
   il cambio giocatore (§27); poi i gestori delle classi d'azione (`0x97DF20`...), i comportamenti dell'AI, `0x999150`.

## 21. Il confronto fermato a una chiamata (`Rewrite::stopAt`, 1/12)

Per le funzioni la cui coda fa I/O (pacchetti DMA, attese sull'hardware) che il confronto non può eseguire due volte
(§3 punto 7): la riscrittura dichiara le funzioni dove fermarsi (`stopAt`, o `stopTargets` calcolate dallo stato
d'ingresso). Durante ciascuna gamba le loro voci nella tabella puntano a `stopHere`: il dispatch ha già addebitato la
chiamata (8 cicli, la cronologia) e messo pc = chiamato, ra = l'etichetta di ritorno, esattamente come li lascia un
checkpoint in quel dispatch; `stopHere` rende dispari il pc (mai un pc del gioco), così il dispatch dice "fermata" e
ogni chiamante ritorna a sua volta fino al confronto. Le due gambe si confrontano lì ("where both stopped"), poi il gioco
prosegue dalla fermata dell'originale con il pc del chiamato: lo scheduler lo esegue e risale la pila come dopo un
checkpoint. Come la finestra del §16 la run di verifica non è più quella di riferimento (i rimbalzi nello scheduler),
ma ogni confronto resta valido. Riga `[rewrite]`: `stopped at a call N`. Serve anche `Rewrite::regionsFor` (regioni
scritte calcolate dai registri d'ingresso, per i puntatori che `argOutBytes` non copre, es. t1).

Trovati facendolo: `lookupFunction` scrive nella cronologia dei dispatch (la sostituzione delle voci va fatta
salvandola); un'uscita non dichiarata e non ripristinata fa vedere alla gamba riscritta le scritture dell'originale
(il record del modello +0x24, OR dei bit del test: `v1` diverso "solo nei registri scratch").

| Indirizzo | Nome | Modo | Fermata del confronto |
|---|---|---|---|
| `0x142ED0` / `0x1428B0` | `Pes6Model_Draw_Head` / `Draw2_Head` (gruppo `drawhead`) | riprendibile, la coda all'originale (`continueInOriginal`) | `0x142630` (contesto chiuso, modello scartato) o `0x142320` (il disegno) |
| `0x17A3C0` | `Pes6Scene_Dispatch` (§18) | come prima | il gestore della scena: si confronta la scelta |
| `0x120E80` | `Pes6Task_RunFrame` (§18) | come prima | il primo task della lista (`stopTargets`: le funzioni dei nodi di `0x3FAE50`) o `0x144B50`: si confronta la camera per frame `0x1A4150` |

La testa di `0x142ED0`/`0x1428B0`: `0x1426C0` (il contesto di disegno dal ring, gp−23412; l'allocatore `0x1398B0` legge
solo `VIF1_MARK`, quindi si può eseguire due volte), la copia di `DrawProjection` (`0x4FDFD0..0x4FE078`, 10 quadword e
una doubleword, nello stesso ordine di `lq`/`sq`) nel contesto +0x90..+0x140, `0x1423D0` e `0x1420F0` attraverso la
tabella, poi il ramo; `0x1428B0` scrive gp−23408 = 1 prima di `0x142320`. gp di questo ELF = `0x3EF370`.

**Verifica, run base** (`PES6_REWRITE_VERIFY=drawhead,scene` con `PES6_REWRITE_VERIFY_WINDOW=1`): `0x142ED0` 19.013 chiamate
confrontate su 20.543 (16.918 fermate alla chiamata, 2.095 a fine finestra), `0x1428B0` 6.870 su 7.429, `0x17A3C0`
4.755 (prima del §21: non confrontabile), `0x120E80` 4.492: **0 differenze** in tutte le classi.
`PES6_REWRITE=drawhead`: `[statehash]` identico al riferimento su tutti i campioni (`0x1428B0` 7.369 finite nella
riscrittura e nella coda, `0x142ED0` tutte riprese dalla coda all'originale, che si ferma nell'attesa di VIF1 di
`0x144470` → `0x142090`). Limite di cicli 16.000 (massimo misurato 12.032: `0x1423D0` con un modello con scheletro);
senza la finestra il 98% delle chiamate andrebbe al gate.

## 22. Decimo gruppo: la fisica della palla (1/12)

Gruppo `ball` (`recomp/game/game_ball.cpp`, tipi in `recomp/game/game_types.h`; struttura della palla, flusso per tick e
stati in **`docs/GAME_BALL.md`**). Scritto da un secondo agente nella stessa sessione (commit `0b2dca9`).

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x286A60` | `Pes6Ball_Update` | riprendibile, `wholeRam` | posizione/direzione/stato precedenti, contatori, proprietario e ultimo tocco, poi `IntegratePhysics` e i callback (anche dell'overlay) attraverso la tabella |
| `0x285100` | `Pes6Ball_IntegratePhysics` | riprendibile, `wholeRam` | tutti gli stati: 0 ferma, 1 in aria (effetto, vento, portanza dello spin, rimbalzo, attrito quadratico), 2 rotola, 3 ai piedi del giocatore, 4 piazzata; il passo VU0 (`vmulax`/`vmadday`/`vmaddaz`/`vmaddw`) in C++, ogni chiamata attraverso la tabella, ogni salto all'indietro un checkpoint vero |

**Verifica.** Base, `PES6_REWRITE_VERIFY=ball` con la finestra: `0x285100` 149.700 chiamate confrontate su 162.218,
`0x286A60` 812 su 873, **0 differenze**. `PES6_REWRITE=ball`: `[statehash]` identico al riferimento sulla run base e
su `cpu_vs_cpu.txt` fino a vb22.000 (437 campioni, 499.562 integrazioni riscritte); con `PES6_REWRITE=all` sulla partita
intera del §12.1 identico su tutti i 1.256 campioni. **`rewrite_check base user wide` con `PES6_REWRITE=all`** (tutte le
riscritture, palla compresa; riferimenti privati rifatti con la stessa build): **IDENTICO**.

## 23. tanf e i modi FOV della camera (1/12)

**Chi chiama tanf.** Con l'ingresso dei giocatori (`tools/rewrite_run.sh` con `ENTRANCE=1 PAD=.../mc_to_match.txt`,
nuova opzione) `0x1A4210` (il costruttore del CameraWork con il campo visivo, chiamato da `0x2A7900` dentro
`0x2A7040`, e dal `game.ovl` a `0xB9F838`) chiama tanf a `0x1A4304`: focale = 320/tan(fov/2), almeno 200, in
`0x520578`, che poi `0x1A3940` passa a `SetFocal` (modo 0). I modi FOV di `0x12A110` (`focalMode` = 1/2) invece **non
li imposta nessuno**: l'unica scrittura di `0x3FB404` nel main è `SetFocal` con 0, nessuna negli overlay disassemblati;
sono codice morto per il gioco, completati comunque.

**`0x12A110` completa**: modo 1/2 = tanf attraverso la tabella (riprendibile dentro una riscrittura atomica: il gate
copre tanf con `kTanfCycles` = 2.008 cicli nel costo dallo stato `buildCycles`), con i registri dell'originale alla
chiamata (i campi della camera caricati in s0-s5, f24 = 1024 + far, f25 = near: il frame di tanf li può salvare), poi
f23 = 320/tan o 240/tan scritto come focale, e i registri preservati (s0-s5, f23-f25, ra) rimessi. I getter e
`0x142B80` hanno ora il costo dallo stato (`getterCycles`: con la ricostruzione, anche tanf), e `0x143040` usa
`buildCycles`.

**`PES6_REWRITE_VERIFY_POKE=<addr>:<1|2|4|f>:<valore>[;...]`** (nuovo, diagnostica): scrive nella RAM prima di ogni
confronto (prima del gate, che può leggere quei byte), così entrambe le gambe partono da lì: un test dei rami che
nessuna run raggiunge. La run non è più il gioco; ogni confronto resta valido. (`PES6_STATE_POKE` a inizio frame non
basta: `0x1A3940` rimette il modo 0 con `SetFocal` prima di ogni ricostruzione.)

**Verifica.**
- tanf e il kernel registrati (gruppo `libm`). Ingresso, `PES6_REWRITE_VERIFY=libm,camera` fino a vb7.000: tanf 643
  chiamate confrontate, kernel 217, logf 1.644, la camera intera: **0 differenze**; `PES6_REWRITE=libm,camera` sulla
  stessa run: `[statehash]` identico al riferimento su tutti i 135 campioni.
- Modi FOV, run base con `PES6_REWRITE_VERIFY_POKE="3fb404:1:1;3fb0f4:f:0.9;3fb402:1:1"` (modo 1, fov 0,9: il ramo
  |x| ≤ π/4 di tanf; il byte dirty a 1 fa ricostruire a ogni getter) e `"3fb404:1:2;3fb0f8:f:2.0;3fb402:1:1"` (modo 2,
  fov/2 = 1,0: il ramo di `rem_pio2f`): **0 differenze** in tutte le funzioni dei gruppi `camera` e `libm`. Modo 1:
  `0x12A110` 715 chiamate dirette confrontate (più le ricostruzioni dentro i 135 mila confronti dei getter), kernel di
  tanf 45.458; modo 2: `0x12A110` 91 dirette, getter 21.808, kernel 6.899, tanf 22 dirette (con `rem_pio2f`).
- **`rewrite_check base user wide`** con `PES6_REWRITE=camera,camframe,hud,cull,list2d,scene,libm,drawhead` (i modi FOV,
  tanf e la testa dei disegni compresi), riferimenti privati rifatti con la build corrente (il runtime condiviso era
  cambiato): **IDENTICO** sui tre profili.
- Trovati: f23 (preservato) va rimesso anche lui; con i limiti fissi dei getter (1.144 cicli) la ricostruzione con
  tanf andava oltre il gate e l'originale si fermava a metà ("over the bound"): da qui il costo dallo stato.

## 24. Undicesimo gruppo: chi controlla i giocatori (1/12)

Gruppo `players` (`recomp/game/game_players.cpp`, tipi `MatchPlayer`/`PadCursor` in `recomp/game/game_types.h`;
struttura, flusso per tick e regole in **`docs/GAME_PLAYERS.md`**). Tutte in `game.ovl`, riprendibili, `wholeRam`.

| Indirizzo | Nome | Note |
|---|---|---|
| `0xAD0A20` | `Pes6Players_ControlTick` | il tick: bersagli +0x48 → +0x49, preparazione (`0x973CA0`, `0x973EC0`, `0x96B4A0`), `0xACFAB0` per ogni giocatore attivo (info+0x2C), `0x9B37F0` per tutti, `0xAFBFD0`; C identico in pes6decomp |
| `0xAD0720` | `Pes6Player_ControlMode` | pad o CPU → modo 0..15 (+0x47, +0x24); la tabella di salto `0xCAB420` letta dalla RAM come l'originale, con `Declined` se contiene un bersaglio che lo `switch` ricompilato non conosce |
| `0x99E470` | `Pes6Player_PadCommands` | i comandi del pad nell'intento del giocatore: tasti +0xB0/+0xB4/+0xB8, levette +0xFC/+0xFE/+0x100/+0x101 ruotate del quarto della camera, direzioni in `0x591E7C` |

**Verifica, run base** (`PES6_REWRITE_VERIFY=players`, `PES6_REWRITE_VERIFY_WINDOW=1`): `0xAD0720` 17.704 chiamate
confrontate su 19.206, `0x99E470` 771 su 839, `0xAD0A20` 824 su 873 (tutte fermate a fine finestra: un tick dei 23
giocatori costa molto più della finestra), **0 differenze** al primo tentativo. `PES6_REWRITE=players`: `[statehash]`
identico al riferimento su tutti i 102 campioni.

**CPU contro CPU** (`cpu_vs_cpu_full.txt`, §12.1): verifica fino a vb32.000 (primo tempo intero e intervallo):
`0xAD0720` 426.185 chiamate confrontate, `0x99E470` 17.464, `0xAD0A20` 18.673 (a fine finestra), **0 differenze**.
`PES6_REWRITE=all` (tutti i gruppi, ora 45 riscritture) sulla partita intera fino a vb63.000: `[statehash]` identico
su tutti i 1.256 campioni in comune con il riferimento (`0xAD0720` 907.231 chiamate riscritte, `0x99E470` 35.471,
`0xAD0A20` 4.216 finite e 37.022 riprese dall'originale a un checkpoint). Il campione vb62.450 c'è solo nella run
riscritta: è il caricamento del dopopartita (i campioni attorno sono identici).

Limiti di cicli: `0xAD0720` 400 (massimo misurato 256), `0x99E470` 400 (32 nella run base), `0xAD0A20` senza gate
utile (verifica a finestre). Costo: `0xAD0720` 1.028 → 1.273 ns per chiamata nella gamba riscritta (pesa il registro
di annullamento), `0xAD0A20` 29.752 → 17.587 fino alla fine della finestra.
**`rewrite_check base user wide`** con `PES6_REWRITE=all` (giocatori compresi; riferimenti rifatti con la stessa build):
**IDENTICO**.

## 25. Dodicesimo gruppo: la macchina a stati delle azioni e le primitive del movimento (1/12)

Gruppi `actions` (`recomp/game/game_actions.cpp`) e `motion` (`recomp/game/game_motion.cpp`); mappa e flusso in
**`docs/GAME_PLAYERS.md` §7-§8**. Tutte in `game.ovl`.

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0xACFAB0` | `Pes6Player_ActionTick` | riprendibile, `wholeRam` | tre stadi come funzioni separate: chi guida (modo da `0xAD0720`, tabella `0xCAB3E0` letta dalla RAM con `Declined` all'ingresso se una voce non è nota: `ctlRestart`, `ctlPad`, AI, comandi tenuti, rete), il gestore della classe +0x16 (`kActions`: 72 confronti, 66 gestori, 14 via JALR dalla tabella `0x592310`; v1 = l'ultima costante confrontata), i 10 conti alla rovescia (ogni decremento è un salto all'indietro: checkpoint) |
| `0x9B3070` / `0x9B30B0` | `Pes6Heading_Distance` / `DistanceCoarse` | foglia | distanza sul cerchio, intera o /256 |
| `0x9B32D0` / `0x9B3220` | `Pes6Heading_TurnToward` / `TurnTowardRate` | foglia | gira verso il bersaglio di al più un passo (`TurnTowardRate`: passo·60/`0x591DF0`, `div` con HI/LO) |
| `0xB00970` | `Pes6Player_SlowDown` | foglia | +0x1C −= n, minimo 0 |
| `0xA13E50` | `Pes6_MinS32` | foglia | |
| `0x9B3480` | `Pes6Player_AngleTo` | riprendibile, `wholeRam` | `sub.s`/`trunc.w.s` con `ps2_math.h`, atan2 `0x1CD6B0` dalla tabella |
| `0xA70990` | `Pes6Player_StickTarget` | riprendibile, `wholeRam`, **scritta ma non registrata** | la direzione voluta +0x228 dalla levetta; 4 salti all'indietro come checkpoint |

**Verifica, run base** (`PES6_REWRITE_VERIFY=actions,motion,ai`, `PES6_REWRITE_VERIFY_WINDOW=1`): `0xACFAB0` 18.549
chiamate confrontate su 20.079 (tutte su tutta la RAM, 7.895 fermate a fine finestra), `0x9B3070` 116.581, `0x9B30B0`
161.910, `0x9B3220` 5.257, `0x9B32D0` 8.847, `0xA13E50` 7.701, `0xB00970` 548, `0x9B3480` 71.867: **0 differenze** in
tutte le classi, al primo tentativo. `0xA70990`: **0 chiamate** nella run base, nella partita CPU contro CPU intera e
con `work/native/pads/shoot_right.txt` fino a vb6.000 (l'umano corre e tira: lì `0x9B3480` 198.216 confrontate,
`0x9B30B0` 396.075, 0 differenze). La chiama solo `0xA020E0`, dai gestori delle classi 15/22/67: registrazione
commentata in `addMotionRewrites` (come tanf prima del §23), da attivare quando uno script di pad la raggiunge.

**Partita CPU contro CPU intera** (`cpu_vs_cpu_full.txt` fino a vb63.000, stessa build): `PES6_REWRITE=all` contro la
run senza interruttori: **`[statehash]` identico su tutti i 1.257 campioni**. Chiamate riscritte: `0xACFAB0` 948.474
(805.733 finite nella riscrittura, 142.741 riprese dall'originale a un checkpoint), `0x96F290` 167.415, `0x9B3480`
4.007.729, `0x9B3070` 6.991.341, `0x9B30B0` 7.606.401, `0x9B3220` 859.554, `0x9B32D0` 667.037, `0xA13E50` 447.131,
`0xB00970` 191.764.

**Il costo del confronto.** `0xACFAB0` e `0x96F290` si confrontano su tutta la RAM a ogni chiamata (i gestori scrivono
dappertutto), 23 + ~20 volte per tick: in partita la run di verifica va a ~1,5 vblank/s. Per questo la verifica
chiamata per chiamata copre un tratto di partita (sotto) e la partita intera è garantita dallo `[statehash]`.

**Verifica CPU contro CPU** (`cpu_vs_cpu_full.txt`, `PES6_REWRITE_VERIFY=actions,motion,ai` con la finestra, fermata a
vb13.046 per la lentezza: ~6.600 vblank di partita dal calcio d'inizio): `0xACFAB0` 106.391 chiamate confrontate su
115.069 (42.770 fermate a fine finestra), `0x96F290` 1.036 su 1.898, `0x9B3480` 338.816, `0x9B3070` 596.776, `0x9B30B0`
509.845, `0x9B32D0` 49.579, `0x9B3220` 26.159, `0xA13E50` 29.433, `0xB00970` 3.323: **0 differenze** in tutte le classi.

**`rewrite_check base user wide`** con `PES6_REWRITE=all` (55 riscritture: tutte le precedenti più azioni, movimento e
AI, `0xA70990` compresa), riferimenti privati del 1/12 (stessa build con gli interruttori spenti): **IDENTICO** sui tre profili.

Limiti di cicli: `0xACFAB0` senza gate utile (un tick con l'AI e il gestore costa più della finestra: verifica a
finestre), foglie 8, `0x9B3480` 2.000, `0xA70990` 4.000.

## 26. Tredicesimo gruppo: lo smistatore dell'AI (1/12)

Gruppo `ai` (`recomp/game/game_ai.cpp`); mappa in **`docs/GAME_AI.md`**.

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x96F290` | `Pes6Ai_PlayerTick` | riprendibile, `wholeRam` | palle ferme della coppia del lato, comandi azzerati, `0x96B070`, i tre canali `0x9143D0`, posizionamento a turno (`div`/`divu` con la semantica del codice generato), presa di controllo in classe 7, scelta e comportamento della decisione +0x1DD dalla tabella `0xCA9DF0` (56 voci, lette dalla RAM, `Declined` se una non è nota) |

**Verifica**: run base 185 chiamate confrontate su 327 (la partita comincia tardi), CPU contro CPU fino a vb13.046
1.036 su 1.898 (§25), **0 differenze**; partita CPU contro CPU intera con `PES6_REWRITE=all`: 167.415 chiamate
riscritte, `[statehash]` identico su tutti i 1.257 campioni (§25).

## 27. Quattordicesimo gruppo: il cambio giocatore per evento (1/12)

Gruppo `switch` (`recomp/game/game_switch.cpp`), scritto da un sub-agente nella stessa sessione con una build privata
sua; mappa in **`docs/GAME_PLAYERS.md` §9**.

| Indirizzo | Nome | Modo | Note |
|---|---|---|---|
| `0x9983C0` | `Pes6Player_SwitchByEvent` | riprendibile, `wholeRam` | 866 istruzioni, frame di 288 byte (s0-s8, ra, f20/f21); il motivo per la tabella `0xCAA230` (letta dalla RAM, `Declined` all'ingresso se una voce non è nota); memset `0x1C48E8` dalla tabella come l'originale |

**Verifica** (`PES6_REWRITE_VERIFY=switch` con la finestra): run base 38 chiamate confrontate su 44, CPU contro CPU fino
a vb20.000 930 su 1.032, **0 differenze**. Al primo giro una differenza di tempo (296 contro 264 cicli): mancava il
salto all'indietro `0x998DF8 → 0x998D40` (motivo 5 senza cursore). `PES6_REWRITE=switch` sulla run base: `[statehash]`
identico al riferimento. **`rewrite_check base user wide`** con `PES6_REWRITE=all` (55 riscritture registrate, il cambio
giocatore compreso; riferimenti rifatti con la stessa build): **IDENTICO**. **Partita CPU contro CPU intera** (fino a vb63.000) con `PES6_REWRITE=all`, tutte le 55 registrate (il cambio giocatore
2.577 chiamate riscritte): `[statehash]` identico al riferimento della stessa build su tutti i 1.256 campioni. Il
wrapper `PES6_LOCK` (`pes6_input.cpp`) resta sopra la riscrittura. Limite di cicli 400.000
(verifica a finestre). Costo ~3,7 µs per chiamata contro 3,8.

## 28. Quindicesimo gruppo: il posizionamento senza palla, riscritto leggibile (5/12)

Gruppo `aipos` (`recomp/game/ai_positioning.cpp`, `ai_positioning.h`); mappa e termini di gioco in **`docs/GAME_AI.md`
§6-§7**. Primo pezzo del "binario di studio" dell'AI: la logica è scritta con nomi, tipi e costanti con significato
(`OffBallTuning`, `FormationTuning`, `DefensiveTuning`), l'impronta dei registri a parte, marcata `footprint`.

| Indirizzo | Nome | Immagine | Note |
|---|---|---|---|
| `0x9E20D0` | `Pes6Ai_FormationPoint` | `game` | focus della squadra e punto di formazione (griglia 7 × 15); tabella `0xCAA950` letta dalla RAM; 2 checkpoint all'indietro |
| `0x912D50` | `Pes6Ai_OffBallPoint` | `training_free` | la squadra con la palla: linea avversaria, margine, fuorigioco; tabella dei ruoli `0x92E420`; 7 checkpoint all'indietro |
| `0x912530` | `Pes6Ai_DefensivePoint` | `training_free` | la squadra senza palla: stretta, linea che scende; tabelle `0x92E390`/`0x92E310`; 7 checkpoint all'indietro |

Tutte riprendibili, `wholeRam`, limite di cicli 400.000 (verifica a finestre). `training_free` è l'overlay dello slot
5 che resta caricato in partita (GAME_AI.md §6). Build privata senza ricompilare il gioco: oggetti di
`work/harness-build` clonati, solo i sorgenti di `recomp/` compilati con i comandi di `ninja -t commands` e il link a mano
(§11; un `ninja` dopo un cambio di `recomp/CMakeLists.txt` rigenera e ricompila tutto).

**Verifica** (`cpu_vs_cpu_full.txt` fino a vb63.000): `PES6_REWRITE_VERIFY=aipos` con la finestra: `0x912D50` 31.876
confrontate, `0x912530` 46.367, `0x9E20D0` 10.394 (esterne), **0 differenze** al primo tentativo; `PES6_REWRITE=aipos`:
`[statehash]` identico al riferimento su tutti i 1.257 campioni (34.451 + 95.717 + 50.024 chiamate riscritte);
`port_check check patch base` (interruttori spenti): IDENTICO. `PES6_RANGE_TRACE` stampa ora i conteggi anche quando la
run finisce con `PS2X_EXIT_AT_VB` (`std::exit`: un `atexit` in `pes6_images.cpp`).

## 29. Unit-level differential tests; group 16: the team tick, readable (6/12)

**New method (project lead, 6/12): no full match per piece.** Every rewrite is checked by replaying real inputs
offline, original vs rewrite, on the same state; one CPU-vs-CPU match only at a big milestone. `port_check patch base`
(default path) before each commit stays.

**Capture** (`recomp/game/unit_test.cpp`, switches `PES6_UNIT_*` in `docs/SWITCHES.md`): during a normal headless run
a wrapper on each function of `PES6_UNIT_CAPTURE` (resident, or an overlay's when its image is activated, on top of
every other wrapper) saves one call in `PES6_UNIT_EVERY` from `PES6_UNIT_FROM_VB`: the context at entry, the
scratchpad, the active overlays (their load addresses, read from the slot table `0x3E7300`) and the RAM as the 4 KB
pages that differ from `base.ram.gz` (the whole RAM at the first sample), gzip level 1. ~1 MB per sample. The capture
does not change the run (`unit_cap1`: `[statehash]` = `aiapi_ref_full` on all 317 samples to vb15.950). **The samples
are game data: they stay under `work/unit/`, never committed.**

**Replay**: `pes6_headless --unit <SLES_542.03> <dir> [<list>]` (`recomp/harness/main.cpp`) = `tools/ai_unit_test.sh
[<dir>] [<list>] [cases]`: the runtime is initialised and the resident image installed (as `--selftest`), the rewrites
of the list registered for the differential check with the whole RAM compared at every call, and the scheduler's fast
path held open (`g_ps2xCheckpointFast` on private counters, no deadline: no checkpoint ever stops, every call runs to the
end). For each sample: RAM = base + pages, scratchpad, the overlays re-activated from their headers in the RAM (which
installs the overlay's rewrites), context, then the function's table entry is called: the §2.2 check runs both legs and
compares every class (result, scratch registers, stack, time, calls, undeclared). Output: the usual `[rewrite]` line, a
coverage line per rewrite (`Coverage` in `rewrite.h`: the paths the rewrite counted and those never reached), exit 0 =
identical, 1 = different, 2 = nothing compared. ~10 s for 1.500 samples.

**Hand-made edge cases**: `tools/ai_unit_cases.txt` (`<name>|<rewrite list>|<pokes>`): the same samples with RAM poked
(`PES6_REWRITE_VERIFY_POKE`) before both legs, for the branches a match does not reach (dead ball, low fuel, mode 5...).

**Negative control**: one constant of the stamina step changed (walk recovery +11 instead of +10): 46 of 115 calls
DIFFERENT (the squads' fuel bytes, `undeclared`); reverted.

**What the method found on the first piece**: the scratch registers the original leaves are not only those written
after its last call: when the last callees are tiny getters (mode 5: `0xB29E50`/`0xB29350`/`0xB29310`) the original's
own writes to `at` and `a3` from the stamina loop and the facing check survive to the end; mirrored (`footprint`
lines), then identical.

Group **`aiteam`** (`recomp/game/ai_team.cpp`, `ai_team.h`); game terms in **`docs/GAME_AI.md` §11**.

| Address | Name | Image | Notes |
|---|---|---|---|
| `0x989920` | `Pes6Ai_TeamTick` | `game` | resumable, `wholeRam`; 65 call sites, 50 backward branches as checkpoints (with the registers live at their targets); the job lists as data (`kList1`/`kList2`); `StaminaTuning`, `setTeamJobHook` |

**Verification** (private build `work/harness-build-aistudy/pes6_headless_t`, samples `work/unit/s1`: capture
`unit_cap1`, `cpu_vs_cpu_full.txt` vb6.000-16.000, one call in 7): **250 of 250 calls identical** in every class, and
identical in all 11 edge cases; 51 of 52 paths reached over samples + cases (not reached: "a substitution happens",
`0xC301C0` != 0). `port_check check patch base` with the private binary (switches off): IDENTICO.

**The "Classic AI, deciphered" variant**: `PES6_REWRITE=aiclassic` selects every readable AI group (`aipos`, `aiteam`,
`aibhv`; `isClassicAi` in `rewrite.cpp`). The original stays the default.

## 30. Group 17: the behaviours, readable (6/12)

Group **`aibhv`** (`recomp/game/ai_behaviours.cpp`, `ai_behaviours.h`, part of `aiclassic`); game terms in
**`docs/GAME_AI.md` §13**. Same writing as §29; all resumable, `wholeRam`, image `game`.

| Address | Name | Decision | Notes |
|---|---|---|---|
| `0xC66F20` | `Pes6AiBhv_HoldAttackingShape` | 8 | 9 calls, 7 backward branches; can end in the empty `0x9045E0`, so every scratch write mirrored; `HoldShapeTuning` |
| `0x98BE90` | `Pes6AiBhv_GoToBall` | 37 | wrapper of the chase core `0x970590` |
| `0xC68B80` | `Pes6AiBhv_GoalKick` | 4 | restart 6 layout, then 3 ticks |
| `0x912460` | `Pes6AiMark_Spot` | 39 (marking) | image `training_free`; the smoothed distance +0x1D2 |
| `0x90CDF0` | `Pes6AiMark_Distance` | 39 (marking) | image `training_free`; `MarkingTuning`; verified nested in `0x912460` (both legs run their own version of it) |
| `0x970590` | `Pes6AiBhv_ChaseBall` | 37/41 (core) | `ai_chase.cpp` (sub-agent); `ChaseTuning`; 170/170 direct samples identical at the first build, 250/250 through the 37 wrapper, 29 edge cases (`chase_*`, `ground_*`) identical, all 31 paths |
| `0x970BE0` | `Pes6AiBhv_ChaseGround` | 37/41 (ground) | verified nested under `0x970590` and `0x98BE90` (no direct samples); `GroundChaseTuning`; all 21 paths |
| `0x98C460` | `Pes6AiBhv_ManMark` | 39 | `ai_marking.cpp` (sub-agent, 6/12); 17 call sites, 15 backward branches; `ManMarkTuning`; 219/219 samples identical at the first attempt, 25 edge cases (`mm_*`) identical, all 28 paths reached |
| `0x98B5B0` | `Pes6AiBhv_CloseDown` | 41 | `ai_behaviours2.cpp` (sub-agent); 37 samples x 17 runs = 629 comparisons identical, 26/26 paths; `CloseDownTuning` |
| `0xC661A0` | `Pes6AiBhv_CarryBall` | 12 | 201 samples x 6 runs identical, 30/31 paths (not: two pressure cones pressed and the third free); 21 of 201 calls stop inside callees (`0xC0DB40`, `0xC08520`): partial comparisons; `CarryTuning` |
| `0xC65990` | `Pes6AiBhv_KeeperHoldsShape` | 7 | 58 samples x 17 runs identical, 30/30 paths; negative control (`dropDeep` 4097): 8/58 DIFFERENT; `KeeperShapeTuning` |
| `0x98D350` | `Pes6AiBhv_HoldDefensiveShape` | 36 | 8 calls, 13 backward branches; the step-up block twice (sub-steps 2 and 3, own labels); t0-t2/a3/f-registers mirrored (they survive `0x9842D0`); `DefensiveRestTuning` |

**Verification** (samples `work/unit/s1`, `tools/ai_unit_test.sh work/unit/s1 aibhv cases`): 250 + 250 + 148 + 250
calls identical (36: at the first attempt); edge cases `bhv8_lost` (both teams "without the ball": the lost-ball branch), `bhv8_lost_owner0`,
`bhv8_lost_flag` (squad +0x7A bit 7 everywhere), `bhv8_mode5`, `bhv4_goalkick`: identical; coverage of `0xC66F20` 13 of
14 paths over samples + cases (not: the mode-5 clamp itself, `0xB29640` false in these states), `0x98BE90` and
`0xC68B80` all paths; `0x912460`/`0x90CDF0` (samples `work/unit/s3`, capture `unit_cap3`): 121 calls identical, the distance's 7 paths all
reached over samples + cases `mark_throwin`, `mark_freekick`, `mark_corner`, `mark_goalkick` (not: the man not taking
part); `0x98D350` 18 of 19 over samples + cases `bhv36_hasball_keep`, `bhv36_sub3`, `bhv36_sub3_busy`
(not: a sub-step above 3, never set). Comparisons "where both stopped" all stop at `0x9143D0` (a tail jump reached
through the decision's end `0xC6A440` -> `0x9832C0`), after the behaviour's own logic; the replay prints the stop pcs
(`stopped at 0x... xN` in the final `[rewrite]` line). Found by the test: the dice of decision 8 is `attack / 5` (`0x66666667` with `sra 1`), not
`/ 10` as first read.

## 31. Group 18: the per-player decision dispatcher, readable (6/12)

Group **`aidec`** (`recomp/game/ai_decision.cpp`, `ai_decision.h`, part of `aiclassic`); game terms in
**`docs/GAME_AI.md` §13.1**.

| Address | Name | Image | Notes |
|---|---|---|---|
| `0x96B070` | `Pes6Ai_DecisionDispatch` | `game` | returns 0 / 1 changed / 2 skipped; 25 call sites, 9 backward branches; leaf callees (`0x9142F0`, `0x914390`, `0xA0D0F0`) keep most registers, so every scratch write (with the two `div`/`divu` HI/LO of the turn test) is mirrored; `setDecisionHook` |

**Verification**: samples `work/unit/s2` (capture `unit_cap2`, one call in 53 from vb6.000; the capture of
`training_free` functions needed a fix: an overlay's capture wrapper is now installed by the image's own text range,
because the image enters `activeAt`'s list only after the rewrite hook): **all sampled calls identical**; edge cases
`dec_keeperholds`, `dec_d40`, `dec_restart_mark`, `dec_restart_nomark`, `dec_d45`, `dec_d55`, `dec_nobody_without`,
`dec_channels`, `dec_channel0`, `dec_channel3`: identical; 22 of 26 paths over samples + cases (not: the first man of
the defending team on the ball, the ball man's re-pick, channels 0 and 3, which run the channel-2 code with another argument).

**Milestone sanity match (6/12)**: `PES6_REWRITE=aiclassic` (aipos + aiteam + aidec + aibhv, 11 rewrites) over the full
CPU-vs-CPU match (`aiclassic_full`, `cpu_vs_cpu_full.txt` to vb63.000): **`[statehash]` identical to `aiapi_ref_full`
on all 1.257 samples**; calls rewritten: `0x96B070` 163.293, `0x9E20D0` 95.717, `0x912530` 50.024, `0x989920`
41.238, `0x912D50` 34.451, `0x98BE90` 20.073, `0x98D350` 17.051, `0x912460`/`0x90CDF0` 12.442, `0xC68B80` 11.613,
`0xC66F20` 10.842 (resumed from a checkpoint into the original: 0-16 %, as designed).

## 32. Group 16 continued: team jobs (6/12)

`recomp/game/ai_jobs.cpp` (`ai_jobs.h`, group `aiteam`, image `training_free`, written by a sub-agent and checked here):

| Address | Name | Notes |
|---|---|---|
| `0x918780` | `Pes6AiJob_OverlapRunner` | 65 samples (`s3`) |
| `0x91A380` | `Pes6AiJob_OverlapEligible` | role jump table `0x92E4E0` read from RAM (Declined if unknown); verified nested in `0x918780` and 43 direct calls through `0x915EA0`; `OverlapTuning` |
| `0x918D80` | `Pes6AiJob_MainPresser` | 65 samples; `PresserTuning` |

**Verification**: samples + 12 edge cases (`overlap_*`, `presser_*`): 443 comparisons per run, 0 different in every class;
coverage 7/7, 28/29 (not: the `0x905170` veto, an empty function), 26/26.

## 33. Group 15 continued: the role adjusters, readable (6/12)

`recomp/game/ai_roles.cpp` (`ai_roles.h`, group `aipos`, image `game`; `0x922120` image `training_free`; written by a
sub-agent and checked here): `0x978910` WideAttack, `0x976510` Striker, `0x9783E0` CentralMidfield, `0x975DE0`
FullBackOverlap, `0x975950` BackLine, `0x974B50` DefendLine, `0x977330` MidfieldScreen, `0x976280` ForwardOutlet,
`0x974510` FullBackCover, `0x9842D0` RunToPoint, `0x922120` ManualStrategies (names `Pes6AiRole_*`); every jump table
read from RAM (Declined if unknown). Samples `work/unit/s4` (capture `unit_cap4`, one call in 23, vb6.000-20.000):
58..150 per function, **all identical**, 54 edge cases identical, every path of every function reached (171 paths);
together 1.198 comparisons per run, 0 different; with the whole `aiclassic` on `s1` (team tick, behaviours, marking,
now with the adjusters nested) 1.568/1.568 identical. `0x9842D0` 15.9 -> 5.9 us per call.

## 34. The header machine and the goal-side marking spot (6/12)

`recomp/game/ai_air.cpp` (`ai_air.h`, sub-agent, checked here): `0x970F70` `Pes6AiBhv_ChaseAir` (image `game`, jump
tables `0xCA9EF0`/`0xCA9ED0` read from RAM) and `0x90BD80` `Pes6AiMark_GoalSideSpot` (image `training_free`).
Verification: `0x90BD80` 105 direct (`s4`) + 200 nested under `0x912460` (`s3`), 12 edge cases `gs_*`, all identical,
47/47 paths; `0x970F70` 24 direct + 170 nested under `0x970590` + 250 under `0x98BE90`, 30 edge cases `air_*`, all
identical, 36/44 paths (not reached: the attacking header's accept/refuse checks, `0x9728C0` never returned 2, and
unexpected return values of `0x971720`/`0x9728C0`: written from the disassembly, not verified by the test).

## 35. The task dispatchers (6/12)

`recomp/game/ai_tasks.cpp` (`ai_tasks.h`, group `aidec`, image `training_free`, sub-agent, checked here):
`0x916620` `Pes6AiTask_DefendingTasks`, `0x915EA0` `Pes6AiTask_AttackingTasks`, both returning v0, with
`setTaskDecisionHook`. Verification: samples `s3` 200 + 200, 17 edge cases `tf_*` (400 comparisons per run), nested
under `0x96B070` on `s2` 250: all identical; coverage 22/23 and 48/52 (not: type-4 marking refused by `0x990820`, the
player's own checks to 34/24/27 and the `0xC233D0` order, whose conditions sit inside callees).

## 36. ThreatRating (6/12)

`recomp/game/ai_threat.cpp` (`ai_threat.h`, group `aiteam`, image `training_free`, sub-agent, checked here):
`0x911160` `Pes6AiJob_ThreatRating`, 33 call sites, 69 backward branches, a helper per rule set. Samples `s3` 103
comparisons, nested in the team tick on `s1` 250/250, 10 edge cases `threat_*` (11 x 103 and 11 x 250): all identical;
74/75 paths (not: `0x90D0B0` returning 255); negative control (`deepReach` 2536): 3/103 DIFFERENT. 45 -> 27 us per call.

**Final sanity match (6/12, night)**: `PES6_REWRITE=aiclassic` with all 36 AI rewrites (aipos 14, aiteam 5, aidec 3,
aibhv 14) over the full CPU-vs-CPU match (`aiclassic_full2`, to vb63.000): **`[statehash]` identical to
`aiapi_ref_full` on all 1.257 samples**. Calls rewritten (resumed into the original at a checkpoint in brackets), e.g.
`0x96B070` 163.293 (736), `0x9E20D0` 95.717, `0x922120` 84.475, `0x9842D0` 51.624, `0x912530` 50.024, `0x989920`
41.238 (2.665), `0x916620` 31.999, `0x970590` 27.169, `0x970BE0` 24.906, `0x91A380` 19.214, `0x915EA0` 17.980,
`0x98D350` 17.051, the role adjusters 6.000-15.000 each, `0x98C460` 12.784, `0x90BD80`/`0x912460`/`0x90CDF0` 12.442,
`0xC661A0` 8.925, `0x918780`/`0x918D80` 5.154, `0x911160` 2.430, `0x970F70` 2.229.

## 37. The animation pipeline, group `anim` (13/12)

`recomp/game/game_anim.cpp`, nine resident functions (main ELF), all resumable (each has guest calls: the clip-format
decoders through the table at `0x375C20`, `sceVu0` helpers), `wholeRam`: `0x1314F0` `Pes6Anim_EvaluateClip` (advance,
clamp or wrap the controller's time, transitions, interval load, interpolation, mirror requests), `0x130370` find the
key interval, `0x1304E0` load the keys (formats 1–5; formats 0, 6, 7 go to `0x130BC0`, not rewritten), `0x1316F0`
interpolate (quaternions on the short arc, translations linear), `0x132500` / `0x1326D0` pose snapshot and hierarchical
matrices, `0x131D40` / `0x132280` / `0x1322C0` mirroring. The data layout (controller, clip, bone) is at the top of the
file. Drafted by Codex (gpt-6.3-astra) from the generated code and the disassembly, registered and checked here.

**Check** (`LOGIC`, cpu_vs_cpu, `PES6_REWRITE_VERIFY=anim PES6_REWRITE_VERIFY_WINDOW=1`, to vb9.000): the bound of
400.000 cycles sends every call to the gate without the window (§11); with it, **0 differences** in 25.580 compared
calls (whole RAM each: `EvaluateClip` 10.429, `PreparePoseMatrices` 10.616, `ApplyMirrorChange` 2.859,
`InterpolateLocalPose` 1.211, `MirrorBoneTransforms` 311, `LoadBoneKeyframes` 101, `BuildBoneMatrices` 50,
`FindKeyframeInterval` 3). `MirrorPose` (`0x132280`) is never compared (always at the gate).

**Long match** (`PES6_REWRITE=anim`, the whole CPU-vs-CPU match, 62.000 vblank): **identical to the reference** in all
1.239 `[statehash]` records and in the scenes, final hash `45f4b3a4a4379e93` (`wz_default3`). Calls rewritten:
`ApplyMirrorChange` 432.541, `EvaluateClip` / `FindKeyframeInterval` / `LoadBoneKeyframes` / `InterpolateLocalPose`
~327.400 each, `PreparePoseMatrices` 322.824, `BuildBoneMatrices` 187.405, `MirrorPose` / `MirrorBoneTransforms`
~156.630 (the rest resumed into the original at a checkpoint). `MirrorPose` is covered by this run only.
Not covered: `0x130BC0` (the other decoder) and the layers above (`0x27AB50` actor loop, `0x27ADB0`, the gaze rotations
`0x278610`…, the auxiliary morphs `0x1B36A0`).

## 38. Animation, second batch: group `anim2` (13/12)

`recomp/game/game_anim2.cpp`, nine more resident functions, same style: `0x27AB50` `Pes6Anim_UpdateMatchActors` (the
23 actors at `0x58E5B0`, stride `0x240`: position, morphs, animation, snapshot of the parameters at info
`+0x52..+0x5A`), `0x27ADB0` `Pes6Anim_UpdateActor` (current and previous clip, blend weight info `+0x48`, heading node
`+0x1F0`), the gaze (`0x278610` task, `0x27A2A0` actors with at least 17 bones, `0x279920` target and limits,
`0x278C30` blend into bones 11 and 16), the auxiliary morphs (`0x1B36A0`, `0x1B3820`, bank `0x3AFC28`), and
`0x130BC0` the decoder of clip formats 0, 6, 7. Drafted by Codex, checked here.

**One bug found by the check**: in `0x27ADB0` the original still holds in `v0` the table address it used for `s5`
(`0x27AE08`) when it calls `0x17E140`; the draft loaded `s5` without it. It shows only when the window stops exactly at
that call (3 of 4.939 compared calls of `0x27AB50`); fixed.

**Check** (`LOGIC`, cpu_vs_cpu, `PES6_REWRITE_VERIFY=anim2 PES6_REWRITE_VERIFY_WINDOW=1`, to vb9.000, after the fix):
**0 differences** in 62.349 compared calls (`UpdateActorMorph` 24.691, `UpdateActor` 8.088, `UpdateLookTask` 6.939,
`UpdateMatchActors` 4.939, `ComputeLookRotation` 3.811, `ApplyLookRotation` 3.757, `EvaluateActorMorph` 114,
`UpdateLookDirections` 10).

**Long match** (`PES6_REWRITE=anim,anim2`, 62.000 vblank): **identical to the reference** (all 1.239 records, scenes,
final hash `45f4b3a4a4379e93`), before and after the fix. Calls rewritten: `UpdateActorMorph` 1.214.204,
`UpdateActor` 328.850, `ComputeLookRotation` 243.676, `ApplyLookRotation` 190.898, `UpdateLookTask` 60.218,
`UpdateMatchActors` 57.030, `UpdateLookDirections` 56.967. **Not covered**: `0x130BC0` (0 calls: no clip of formats
0, 6, 7 in this match).

With §37, the animation of the match from the actor loop down to the bone matrices is readable C++ (18 functions).

## 39. The referee's foul handling: group `fouls` (13/12)

`recomp/game/game_fouls.cpp`, six functions of the match overlay (`image = "game"`), drafted by Codex (after a usage
limit, in two runs) and checked here: `0xB985A0` `Pes6Foul_Tick` (the referee's foul step: countdown and age of the
foul, then the four routines in order), `0xB98470` the advantage window, `0xB97E60` scheduling or cancelling the
whistle, `0xB98610` `Pes6Foul_Register` (severity adjusted by the referee bias, foul spot, offender and victim, the
sanction from the referee-profile thresholds), `0xB94C80` counting a card, `0xB94A70` the dismissal check. Data layout:
`GAME_RULES.md` §10 (the squad record is `0x592980 + team·0x6900 + slot·0x348`, confirmed live).

**Check** (`match_cross_long.txt`, `LOGIC`, `PES6_REWRITE_VERIFY=fouls PES6_REWRITE_VERIFY_WINDOW=1`, to vb13.000,
five fouls): **0 differences** (`Tick` 5.079 compared calls, `AdvantageWindow` 399, `Register` 10, `CountCard` 3,
`CheckDismissal` 3, `ScheduleWhistle` 1: almost always at the gate).

**First half with fouls** (`match_cross_long.txt` to vb32.000, `PES6_REWRITE=fouls` against the same binary without):
**identical** in all 639 `[statehash]` records and in the scenes; every call rewritten (`Tick`, `AdvantageWindow`,
`ScheduleWhistle` 19.564 each, `Register` 18, `CountCard` and `CheckDismissal` 3). **Not covered**: a yellow or red
card, a penalty, a dismissal (none in the run: sanction 1 every time).

## 40. CRI ADXSTM, the stream server: group `adxstm` (13/12)

`recomp/game/cri_adxstm.cpp`, three resident CRI functions drafted by Codex (offline it compared them with the
generated code on 100.000 synthetic cases) and checked here: `0x163890` `adxstm_ExecRead` (poll CVFS, publish the
finished chunk through the SJ vtable, boundary callback, reserve the next chunk, CVFS seek and read: the algorithm in
`FILE_SERVICE_PLAN.md`), `0x163CB8` `adxstmf_stat_exec` (open/close/start/stop requests `+0x45..+0x48`), `0x163EC0`
`adxstm_ExecServer` (guard `0x383D14`, scan of the 40 records). It is the step before a native file server: the
stream logic in readable C++, exact, ready to have its CVFS calls served by the host.

**Long match** (`PES6_REWRITE=adxstm`, the whole CPU-vs-CPU match): **identical to the reference** (1.239 records,
scenes, `45f4b3a4a4379e93`); rewritten `adxstm_ExecRead` 140.272 of 140.272 calls, `adxstmf_stat_exec` 520.825 of
521.436, `adxstm_ExecServer` 128.086 of 128.700.

**Differential check: not usable as is.** `PES6_REWRITE_VERIFY=adxstm` with the window reports 0 differences for
`adxstmf_stat_exec` (2.347 calls) but 2 for `adxstm_ExecRead` (of 141) and 321 for the scan (of 19.435; the first is
byte `0x383260`, written by `0x15F250` elsewhere in CRI, 0x12 against 0x01). These functions do disc I/O through CVFS
(the host `sceCdRead` and its streaming position are not part of the state the check saves and restores), so running
each call twice cannot give the same result [I]. The fix is the one of §21: stop both legs at the CVFS calls
(`stopAt` = the device functions reached through `0x16B0B0`, `0x16B118`, `0x16B2A0`), then compare there. Until then
the guarantee for this group is the long match.

**With the stops** (`stopAt` on `0x16AC80`, `0x16AFD0`, `0x16B0B0`, `0x16B118`, `0x16B180`, `0x16B2A0` in the
registration, rerun to vb9.000): `adxstm_ExecRead` **0 differences** (102 compared, each up to its first CVFS call),
`adxstmf_stat_exec` 1 of 12.117, the scan 122 of 19.523. In the scan's differences the two legs stopped at different
places (`s0`, `s1`, `sp`, `ra`, `pc` differ): in the rewritten leg the nested `0x163CB8` stops at the CVFS calls, in
the original leg the nested original does not, so the check cannot pair them [I]. The one difference of
`adxstmf_stat_exec` was not looked at (the 20 diff lines went to the scan). The guarantee stays the long match.

## 41. Action class 24, `recover_to_play`: group `class24` (13/12)

`recomp/game/game_class24.cpp`: the handler `0xACCFD0` (`GAME_PLAYERS.md` §11.2; match overlay), all 19 explicit
sub-actions of `+0x18` and the default path (braking, realignment of `+0x26/+0x28`, recovery motions, the choice
between open play and a stoppage; speeds `+0x1C/+0x20`, countdown `+0x62`), 172 call sites, 78 backward branches.
Drafted by Codex (offline: 600.000 synthetic cases against the generated code), checked here.

**Check** (cpu_vs_cpu, `LOGIC`, window, to vb12.000): **0 differences** in 391 compared calls (347 up to the window's
end). **Long match** (`PES6_REWRITE=class24`): **identical to the reference** (1.239 records, scenes). Of 3.773 calls,
443 run whole in the rewrite and 3.330 hand the rest to the original at a checkpoint (`resumed`): the tail of the
handler is less covered by this run than its head.

## 42. The match frame (`frame`) and action class 7 (`class7`) (13/12)

**`frame`** (`recomp/game/game_frame.cpp`, six resident functions): `0x271E40` `Pes6Match_SceneFrame` (eight
virtual pads, suspension check, the match update, pad history), `0x271DB0` `Pes6Match_Update` (one or two ticks from
the speed `0x591BCE` and the veto `0x5922F6`), `0x271080` `Pes6Match_TickRunning` (replay or the eight level-1 states,
tick phase `0x591DC4 & 3` → `0x591DC8`, effects, statistics, replay recording, countdown `0x5A3034`), and the sound
callback scheduler `0x255EF0` / `0x305F60` / `0x342570` (callback at context `0x58C6D0 + 0xC`; active and free lists
`+0x1C/+0x20`, links `+0x10/+0x14`, data `+0x18`; timed tasks through `0x338D00`, 32-entry command queue `0x332E70`).
The file reads as the map of a match frame: every callee is named in a comment.
- **Long match** (`PES6_REWRITE=frame`): **identical to the reference** (1.239 records, scenes). These functions
  call work that spans the frame, so almost every call hands the rest to the original at its first checkpoint
  (`SceneFrame` / `Update` run whole 6 times in 54.752, `TickRunning` 8.008 in 53.496, the sound callbacks a few
  hundred): exact, but as running code they cover little; their value is the map.
- **Differential check: hangs.** With `PES6_REWRITE_VERIFY=frame PES6_REWRITE_VERIFY_WINDOW=1` the run stopped
  advancing at vb7.408 with the process at 99% CPU and was killed after 35 minutes: the windowed check does not cope
  with functions whose calls span the frame [I]. Not investigated.

**`class7`** (`recomp/game/game_class7.cpp`, 6.014 lines): the handler `0x97DF20` of action class 7, `free_movement`
(`GAME_PLAYERS.md` §11.2: movement without the ball toward `+0x6C/+0x70`, turning, accelerating, braking, motion
changes, intervention checks), all 22 sub-actions of `+0x18` and the default path, 386 call sites, 110 backward
branches. Drafted by Codex, checked here.
- **Check** (cpu_vs_cpu, `LOGIC`, window, to vb9.000): **0 differences** in 34.159 compared calls (9.703 up to the
  window's end).
- **Long match** (`PES6_REWRITE=class7`): **identical to the reference** (1.239 records, scenes, `45f4b3a4a4379e93`);
  **712.214 of 712.353 calls run whole in the rewrite** (139 resumed in the original). The most frequent action of
  the match is readable C++ and exact.

## 43. Action class 253, `position_for_restart`: group `class253` (13/12)

`recomp/game/game_class253.cpp`: the handler `0xBA27F0` (movement and waiting while a restart is prepared: direction,
target `+0x6C/+0x70`, distance, turning, braking, stopping; gait `+0x201`), 15 sub-actions and the default path,
126 call sites, 66 backward branches. Drafted by Codex (offline: 600.000 synthetic cases), checked here.
- **Check** (cpu_vs_cpu, `LOGIC`, window, to vb12.000): **0 differences** in 561 compared calls (559 up to the
  window's end).
- **Long match** (`PES6_REWRITE=class253`): **identical to the reference**. Of 5.161 calls, 40 run whole and 5.121
  hand the rest to the original at a checkpoint: as for class 24, the head is covered better than the tail.

**All of the night together** (`PES6_REWRITE=anim,anim2,fouls,adxstm,class24,class7,frame`, the whole CPU-vs-CPU
match): **identical to the reference** (1.239 records, scenes, `45f4b3a4a4379e93`).

**Acceptance with the VU1** (`FAST`, cpu_vs_cpu to vb20.000, same binary): all eight groups of the night
(`anim,anim2,fouls,adxstm,class24,class7,class253,frame`) against no rewrite: `ee`, `spr`, `iop` **identical in all
399 records**, scenes identical; `more` (VU and GS memories, `FAST` profile) differs in 27 records, and two runs
without any rewrite already differ in 24: the noise the profile documents, not the rewrites.

## 44. Action class 2, `dribble`: group `class2` (13/12)

`recomp/game/game_class2.cpp` (13.135 lines): the handler `0xABA120`, the largest of the game (43.720 bytes), 35
sub-actions and the default path (steering, speed, ball attachment, touch motions, kick selection; desired travel
`+0x2C`), 966 call sites, 220 backward branches. Drafted by Codex, checked here.
- **Check** (cpu_vs_cpu, `LOGIC`, window, to vb12.000): **0 differences** in 339 compared calls (each up to the
  window's end).
- **Long match** (`PES6_REWRITE=class2`): **identical to the reference**, but **none** of the 2.991 calls runs whole:
  every one hands the rest to the original at its first checkpoint (`resumed` 2.991). The CPU match dribbles little,
  and this handler always reaches a checkpoint early: its exactness rests on the windowed check, its tail is not
  covered. A match with a human dribbling (pad script) is the next test.

Codex reached its usage limit at 05:18 (until 08:53) before starting class 43 (`kickoff`, `0x9F1470`).
- **Match with a human player** (`match_cross_long.txt` to vb32.000, `PES6_REWRITE=class2,class7,class24,class253`
  against no rewrite): **identical** (639 records, scenes). Whole runs: `class7` 368.087 of 368.165, `class24` 317 of
  2.542, `class253` 177 of 3.063, `class2` **0 of 1.847** again. The dribble handler always stops at a checkpoint
  before its end [I: one of its first callees spans the scheduler's fast-path window]; to cover its tail, it would
  need either a `cyclesFor` bound or the check with stops at that callee.

## 45. Action class 43, `kickoff`: group `class43` (13/12)

`recomp/game/game_class43.cpp` (467 lines): the handler `0x9F1470` (positioning and waiting for the kick-off, the
taker's first touch, then class 7), five sub-actions, 35 call sites, seven backward branches; countdown `+0x62`,
commands `+0xB4`, target `+0x6C/+0x70`. Drafted by Codex (after its usage limit reset at 08:53), checked here.
- **Check** (cpu_vs_cpu, `LOGIC`, window, to vb12.000): **0 differences** in 2.398 compared calls.
- **Long match** (`PES6_REWRITE=class43`): **identical to the reference**; 63.533 of 63.541 calls run whole.

## 46. Game logic, lots 1 and 2, and the pass and shot classes (13/12, afternoon)

Chosen from the time-weighted measure of `PORT_PLAN.md` §4.1 (the heaviest game-logic functions not yet rewritten),
drafted by Codex, checked here. All in their own groups, off by default.

**`logic1`** (`recomp/game/game_logic1.cpp`): `0x973EC0` `Pes6Player_UpdateBallGoalAndPlayerDistances` (bearing
and distance to ball `+0x10C..0x114`, to goal `+0x118..0x124`, to the other players `+0x128/+0x158`, the two sorted
nearest-player lists at `+0x1B4`), `0x99DCB0` `Pes6Match_BuildVirtualPads` (eight virtual controllers at `0xCB62B0`,
stride 24), `0xBDB8B0` `Pes6Player_IsOnPitch` and `0xBDB730` `Pes6Player_IsRosterActive` (squad record checks),
`0x9B4D70` `Pes6Replay_RecordFrame` (23 actor records into the 300-frame ring, 852 bytes a frame),
`0x99D5E0` `Pes6Ai_RefreshFormationRoles` (squad slots to formation roles, pages at `0x5A2020`). Declined by Codex as
too large to be sure of: `0x930240`, `0x9C1230`, `0x944A50` (a third lot was started and stopped at the usage limit).
- Long match: **identical**; whole runs `IsRosterActive` 19.640.976, `IsOnPitch` 12.090.442, the distances 1.311.749,
  formation roles 49.427, replay 37.391, virtual pads 8.218 of 54.752.
- Check (window, without `0x99DCB0`; stopped by the timeout at vb7.650): **0 differences** (at vb7.000: `IsOnPitch`
  122.014 compared, `IsRosterActive` 23.491, the distances 9.798, formation roles 431, replay 325). **With `0x99DCB0` the windowed check hangs** at vb7.408,
  like the `frame` group (§42) whose `SceneFrame` calls it: the pads are I/O (the pad script) and cannot run twice [I].

**`logic2`** (`recomp/game/game_logic2.cpp`): `0x208210` `Pes6Match_FindResourceIndex`, `0x284EA0`
`Pes6Ball_PredictTrajectory` (the ball's future path with the game's integrator: six 224-sample arrays),
`0x1CD6B0` `Pes6Math_PitchBearing` (fixed-point atan2, table `0x3D2670`), `0x1398B0` `Pes6GfxRing_Alloc` (graphics
packets in the 768 KiB arena `0x43C880`; graphics, rewritten anyway), `0xAFBFD0` `Pes6Player_ResolveOverlaps`,
`0xAA9F90` `Pes6Ball_FindInterceptStep`, `0x953400` `Pes6Ai_BuildDirectionPenalties` (eight directions scored
against opponents and the pitch's edges).
- Check (window, to vb9.000): **0 differences** (at vb8.000: `PitchBearing` 582.968 compared, `GfxRing_Alloc`
  185.708, `FindResourceIndex` 25.519, `FindInterceptStep` 3.926, `BuildDirectionPenalties` 1.661,
  `PredictTrajectory` 1.364, `ResolveOverlaps` 1.341).
- Long match: **identical**; whole runs `PitchBearing` 25.624.196, `GfxRing_Alloc` 6.170.990, `FindResourceIndex`
  1.080.359, `FindInterceptStep` 109.061, `BuildDirectionPenalties` 57.553, `ResolveOverlaps` 52.280,
  `PredictTrajectory` 51.932.

**`class5`** (`recomp/game/game_class5.cpp`): the handler `0xA7C090` of classes 5 and 6 (`pass`, `through_pass`),
25 sub-actions, motion and touch choice, the kick through `0xA75010`, the receiver, the player after the kick.
Long match **identical**, but 0 of 6.473 calls run whole (like the dribble, §44). Check (window, `class5` alone, to
vb20.000): **0 differences** in 1.419 compared calls.

**`class4`** (`recomp/game/game_class4.cpp`): the handler `0xAD7000` of class 4 (`shoot`), 21 sub-actions (charge
`+0x4D`, ticks `+0x4E`, motion windows, kick, cancellation). Check (window, to vb20.000): **0 differences** in 379
compared calls. Long match **identical**, 0 of 1.124 calls run whole.

The three ball-playing handlers (dribble, pass, shot) never run whole in a CPU match: each reaches a checkpoint early
(the kick and motion helpers they call first), so their tails rest on the windowed check.

**`logic3`** (`recomp/game/game_logic3.cpp`; the three functions Codex had declined, written in a second run with
permission to hand branches to the original, none needed): `0x930240` `Pes6Player_ApplyMotionMovement` (movement
rules from the animation `info+0x30` and frame `+0x38`: speed `+0x1C/+0x20`, heading `+0x26`, travel `+0x28`),
`0x9C1230` `Pes6Ball_ResolvePlayerContact` (24 animated contact points, bone/radius pairs at `0xCAA5C0`, the closest
qualifying contact moves the ball), `0x944A50` `Pes6Ai_ScoreRestartReceivers` (passing options for CPU restarts:
scores `+0x202`, pass modes `+0x20C`).
- Check (window, to vb9.000): **0 differences** (`ApplyMotionMovement` 20.573 compared, `ScoreRestartReceivers`
  2.453, `ResolvePlayerContact` 1.087).
- Long match: **identical**; whole runs `ApplyMotionMovement` 467.871 of 467.962, `ScoreRestartReceivers` 52.169,
  `ResolvePlayerContact` 19.677.

**`class14`** (`recomp/game/game_class14.cpp`): the handler `0xB18620` of class 14 (`trap_ball`, first touch of an
incoming ball), 20 sub-actions, 605 call sites. Check (window, to vb20.000): **0 differences** in 718 compared calls.
Long match **identical**, 0 of 2.611 calls run whole (the ball-handler pattern above).

**`class0`** (`recomp/game/game_class0.cpp`): the handler `0xACA520` of class 0 (`control_ball`: catching the
ball, orientation, shielding, start of the dribble and kicks), seven sub-actions, 141 call sites; opponent `+0x2E`,
target `+0x6C/+0x70`.
- Check (window, to vb20.000): **9 differences** in 4.171 compared calls, all the same: at a window stop inside the
  leaf `0x207BE0` (loop head `0x207C40`), called from `0xACAA00` / `0xACAA54`, the scratch register `a3` is 0 in the
  original and 1 in the rewrite. No path of the rewrite writes 1 into `a3` itself: a callee called (or not) on a rare
  path leaves it [?]. **Open**: by the contract (§1) scratch registers count, since the game saves them with `sq`.
- Long match: **identical** (16.493 of 16.703 calls whole): the difference has no visible effect in this match.

**`logic4`** (`recomp/game/game_logic4.cpp`, the next tail of the list; Codex skipped four that turned out to be
graphics: `0x17B6B0` stadium and world drawing, `0x17B2C0`, `0x1ED030` GS primitive packets, `0x1EBF50` 2D vertices):
`0x2B9280` `Pes6Pad_RemapButtons` and `0x1551D0` `Pes6Pad_Read` (the controller layer: physical buttons to
football controls), `0x12BFE0` `Pes6Math_ComposeRotation` (quaternion composition for skeletons and ball spin, VU0),
`0x97CF20` / `0x97D840` free running and jogging (sub-states 32/33 and 40 of class 7), `0xA08020`
`Pes6Anim_UsesImmediateMotionSpeed` (119 motion ids), `0xC168D0` `Pes6Match_DetectFormationChange`, `0x973CA0`
`Pes6Ai_RankActivePlayersByBallDistance`, `0x9C4E20` `Pes6Ai_ClassifyKeeperThreat`.
- Check (window, without the two pad functions, which are I/O like `0x99DCB0`; stopped by the timeout at vb7.658):
  **0 differences** (at vb7.000: `ComposeRotation` 145.213 compared, `UsesImmediateMotionSpeed` 1.942, free run
  1.482, keeper threat 637, formation change 629, ranking 431, free jog 211).
- Long match: **identical**; whole runs `ComposeRotation` 14.202.904, `RemapButtons` 1.742.321 of 1.752.064,
  `Pad_Read` 490.800, `UsesImmediateMotionSpeed` 486.733, free run 164.494, free jog 132.356, formation change 69.972,
  keeper threat 68.148, ranking 52.322.

**`class12`** (`recomp/game/game_class12.cpp`, written by Codex until its weekly usage limit, the file complete when
it stopped; wired and checked here): four handlers in one group: `0xAF3230` class 12 `standing_tackle`, `0xAE6F90`
class 13 `slide_tackle`, `0xA2E740` class 22 `chase_ball`, `0xA2A4C0` class 23 `support_chase`.
- Check (cpu_vs_cpu, window, to vb15.000): **0 differences** (`ChaseBall` 2.748 compared, `SupportChase` 956,
  `StandingTackle` 351; `SlideTackle` not called before vb15.000). `SlideTackle` on `match_cross_long.txt` (window, to
  vb32.000): **0 differences** in 130 compared calls.
- Long match: **identical**; whole runs `SupportChase` 5.044 of 5.044, `StandingTackle` 1.384 of 1.426,
  `ChaseBall` 105 of 17.596, `SlideTackle` 3 of 309 (the rest resumed in the original at a checkpoint).

## 47. Night of 14/12: rewrites by subagents (Haiku, Sonnet), checked here

Codex reached its weekly usage limit (until 19/12), so the rewrites of the night were drafted by Claude subagents
(Haiku 4.5 on small functions, Sonnet on medium ones), one file each, with the same brief as Codex plus a compile
check of the single file (`compile_check.sh`, the project's flags with `-fsyntax-only`); integration and every check
were done here. Functions chosen from a 60 s `sample` of a match with a human player (`match_cross_long.txt`), where
the time-weighted share of rewritten game logic was ~50% (`PORT_PLAN.md` §4.1).

**What the models did.** Haiku wrote 1 to 6 functions of the 6–10 it was given and declined the larger ones (it said
so). Sonnet, on the first round, wrote 3–4 by hand and *transcribed* the rest mechanically from the generated code
(same statements, kept gotos); those were cut before integration (they are exact but teach nothing, and would
inflate the measure); with the brief forbidding transcriptions it wrote 3–6 by hand. **Seven of the functions
delivered were not exact** and were found by the checks, not by the agents: a missing 32-cycle backward branch in
`0x98EAD0` (fixed here, see below), and six functions that make the whole match diverge (excluded from the
registration, kept in the files with a comment): `0x936BC0` SampleMotionMovement (h1), `0x987210`
FindNearestPairToPoint (h7), `0x9BF770` CanKeeperHandleBall and `0xA11DD0` UpdateTurnToHeading (m2), `0x983660`
UpdateNearestChasers (s2), `0x9D8D90` SelectEarlierKeeperOpponent (s5), `0x187800` IntersectCollisionQuad (h6); and
three with differences in the windowed check (s5: `0xC76CF0` pad cursor record 6.805 of 7.965, `0xC13CB0` ball
possession sampling 315 of 315, `0x97CD90` 1). How they were found: one long match per lot, then a short match to
just past the divergence for each function of a diverging lot (`PES6_REWRITE=<addr>`, 2–3 minutes each).

**The fix in `0x98EAD0`** (`Pes6Ai_GetPlayReferencePoint`, h2): the two exits at `0x98EC18` and `0x98EBE0` are
`b 0x98EBC4`, backward branches to the shared exit trampoline: 32 cycles and a checkpoint each; the draft treated
them as forward exits (the check: original 40 cycles, rewrite 8). After the fix the h2–h4 lots are identical.

**Kept, exact** (each lot's long match identical, or the lot's functions each identical to vb7.000–9.500; the
windowed check where it ran: 0 differences):
- `m1` (Haiku): `0x12BE80` QuaternionToMatrix, `0x12BF70` RotateVectorByQuaternion, `0x130A50` ReadQuaternionPair,
  `0x152DB0` Sin. Window: 0 differences in ~264.000 calls; long match identical; 5,6–6,4 million calls each.
- `h1`: `0xA1B4A0` IsActionRestricted, `0xC23970` CountSquadSlotMatches. `h2`: `0x9B33A0` PlanarDistanceSqToPoint,
  `0x98EAD0` GetPlayReferencePoint (fixed), `0xBBB4F0` UpdateCursorHoldCounters. `h3`: `0xC16E80`
  ComputeFormationCenter, `0xBBB9C0` ScaledSine, `0xC26720` IsTypeListed, `0xBBB260` ResolveSlotTiers. `h4`:
  `0x9E1C90` MatchFlow_GetState, `0xAFB7C0` AdjustRunSpeed, `0x99EDE0` QuantizeStickEntries. `h5`: `0x9835C0`
  LerpPercent, `0x9B37F0` StepAlongHeading. `h7`: `0x27A600` SetAttentionMode, `0x133C00` SetMorphTrack, `0x207390`
  CommitMotion, `0x131DB0` ResolveWorldPose.
- `s1`: `0x9A8670` ApplyGoalNetSpring, `0x98ED30` GetTeamPhase, `0xC77020` SelectRadarPlayer, `0xA07B40`
  IsBallInPlay. `s2`: `0xA15540` ResetPlayerIntercept, `0x9A84B0` DampGoalNetNodes, `0xC565C0`
  ComputeKeeperAdvanceDistance, `0x98FFA0` FindNearestOutfieldPlayer, `0x9A3210` AdvancePadPlayback. `s3`:
  `0xC17220` PollFormationChanges, `0x9B34C0` PointBearing, `0xBBB8C0` Pes6Random_Below, `0xA09950`
  LastTouchIsOpponent. `s4`: `0xC18430` SamplePlayerPosition, `0x98F7E0` IsPlayInOwnHalf. `m2`: `0xA9B270`
  AdjustSpeedForOpponent, `0xBC03A0` MapBankMotion, `0xC17EB0` UpdateSquadEventTracker, `0x9ACFE0`
  UpdateGoalNetBallState. `m3`: `0xC2FE10` UpdateSubstitutionTracker, `0xC10E10` SplatPositionOnZoneGrid, `0x9513C0`
  PickFreeHeading.
- Together: the s-lots with `m3` and `class12` in one long match: **identical**.

**All of them at once** (14/12, night): `kSlots` raised from 64 to 256 (with 64, `PES6_REWRITE=all` silently left
the rest out: "not installed (no slot)"). With `PES6_REWRITE=all`, **214 rewrites installed together, none left
out: the whole CPU-vs-CPU match is identical to the reference** (1.239 records, scenes, `45f4b3a4a4379e93`); with
every switch off the binary gives the reference too.

**Waves 5 and 6 of the night** (same method; lots `s6`, `s7`, `m4`, `m5`, `s8`, `s9`, `m6`, `m7`, 43 functions written,
35 kept). Excluded because a whole match diverges with them: `0x9B6B90` Referee_Arbitrate and `0xC20600`
DispatchKeeperMovement (s7), `0xB17430` IsBallOutOfReach and `0xBD9830` TestSequenceMode2Flag (s6), `0xC1E6E0`
UpdateKeeperPositionMode (m5, only at vb24.700 of the match with a human player), `0xC5A000`
RefreshReplayEventIndex (s8, vb16.050 of the same match). Found by group bisection (one long match per lot, then per
function, to just past the divergence). The human-player match (`match_cross_long.txt`, reference `c2_crossref`)
catches what the CPU match does not reach: three of these six only diverge there.

**Final state of the night: `PES6_REWRITE=all` installs 251 rewrites, none left out, and both the whole CPU-vs-CPU
match and the first half with a human player are identical to their references in every `[statehash]` column
(`ee`, `spr`, `iop`, `more`) and in the scenes.** With every switch off the binary gives the reference.

**Wave 7** (`s10`, `m8`, `m9`, 20 functions written, 18 kept): excluded `0xB075A0` PickGroundBallTarget (vb4.650) and
`0xBD9570` IsSequenceMode1 (vb7.000), both on the match with a human player. With them out the three lots are
identical on the whole CPU match and on the human-player half.

**Final count** (14/12, 04:45): `kSlots` raised again to 512 (with 256 the last 13 were left out). `PES6_REWRITE=all`
installs **269 rewrites**, none left out: the whole CPU-vs-CPU match and the human-player half are identical to their
references in every column.

**Wave 8** (`s11`, `s12`, `m10`, `m11`; 21 functions written, 18 kept): excluded `0xC05170` DispatchCarrierRequests
(vb4.550), `0xA21680` TestAerialBallReach and `0xAED7F0` TryStartChaseAction (both vb4.850), all on the match with a
human player. Not attempted or skipped by the agents: `0x98F530`, `0xBD1220`, `0xAEFFC0`, `0xC71510`, `0xB84FD0`,
`0x940600` (animation node chain, too tangled), `0xBB91F0` (jump tables into code not written yet). With the three out,
the four lots are identical on both matches.

**Wave 9** (`s13`, `m12`, `m13`; 15 functions written, all kept): identical on both matches on the first attempt.
s13 skipped five functions whose meaning it could not establish (`0xB35AA0`, `0xC68BF0`, `0xC74810`, `0xA17170`,
`0xBFB590`).

**End of the night** (14/12, 05:20, binary n48): `PES6_REWRITE=all` installs **302 rewrites**; the whole CPU-vs-CPU
match and the human-player half are identical to their references in every column. Of the 1031 overlay functions the
human-player sample executes, 203 are rewritten (about 20%). The share by time stays at about 92% (CPU) and 60% (human):
the functions added after wave 6 each weigh under 0.05% in the sample, so the tail is too flat for the time measure to
move. From here the useful measure is functions and code covered, not time.

## 48. Haiku sweep of the small functions (14/12, afternoon)

The 377 overlay functions under 100 instructions that the two reference matches execute, not yet rewritten, were given
to Haiku agents in 29 lots (`game_w01.cpp` .. `game_w29.cpp`, brief `agent_sweep`: name by observed role when the role
is unclear, skip only what cannot be made exact).

| Round | Size | Lots | Written | Outcome |
|---|---|---|---|---|
| 1 | < 20 instructions | w01-w07 | 138 | 137 kept, 1 excluded (`0xC8B2C0`, indirect call) |
| 2 | 20-60 | w08-w17 | 114 | w10, w11, w13-w16 kept after excluding the culprits; w08, w09, w12, w17 parked |
| 3 | 60-100 | w18-w29 | 59 | w19, w20, w22, w23, w25-w29 kept after excluding the culprits; w18, w21, w24 parked |

**Parked lots at the end of the sweep** (see §49 for the recovered entries). The seven lots compiled
but each diverged in the human match at vb5400–6400. w21 also stopped the game (an overwritten
`ra`, probably in `0xBA26B0`).

**Excluded single functions** (commented registrations, reason beside each): `0xC8B2C0`, `0x98F4A0`, `0x98F6C0`,
`0x98F750` (shared helper with a fixed call site), `0x9F42B0`, `0x9F4DC0`, `0xC8C0A0`, `0x997D60`, `0x9B21E0`, `0xC76890`,
`0xC76C10`, `0xA0DD50`, `0xA07A50`, `0xA250A0`, `0x962BC0` (inlines its callee), `0xBC2A30` and `0xBFE750` (stop the game),
`0xC0FB30`, `0xA0B8A0`, `0xC32710` (substitution list; the CPU match diverges only at vb42750), `0xB04290` (one RAM hash
different at vb45150 of the CPU match, found by halving groups).

**What Haiku gets wrong**: indirect calls, helpers shared between functions with a fixed call site, writes the original
does not make, inlined callees. Under 20 instructions it is as exact as Sonnet; between 60 and 100 instructions it skips
most functions with many calls.

**Method notes**: the windowed check (`PES6_REWRITE_VERIFY_WINDOW=1`) names culprits directly but stops making progress
around vb4900 of the human match: run it with `EXIT_VB=4800`. After that, lot runs and then function runs over a window
that covers the divergence; a divergence that appears only late (vb42750) is found faster by halving groups. `kSlots`
is now 1024.

**Result** (binary n61): `PES6_REWRITE=all` installs **523 rewrites**, none left out (`kSlots` 1024); the whole
CPU-vs-CPU match and the human-player half are identical to their references in every column, switches off identical
too. Of the 1054 overlay functions the two samples execute, about 425 are rewritten and active (was 203 before the sweep).


**Pitfall (14/12): a group name made only of hex digits is read as an address.** `PES6_REWRITE=c01` selects the
address 0xC01, not the group `c01`, so the run installs nothing and "identical" means nothing. The carrier lots are
named `cr01`..`cr07` for this reason. Always check that a run's log has `[rewrite] end` lines for what it was meant
to test.

## 49. Motion decisions, match logic and the parked sweep (15/12)

The switches remain opt-in. The two references here are `wz_default3` (CPU to 62000)
and `c2_crossref` (human to 32000), with LOGIC and replay skip. Acceptance compares
both complete files with `cmp`, including the "more" column. Windowed verification is a
separate test of individual calls. Its stops can change the match timeline (§16).

### Motion and geometry

See [GAME_ANIM_MAP §6](GAME_ANIM_MAP.md#6-running-and-stopping-1512) for the decisions, fields
and guest continuations in `game_locomotion.cpp`. The table gives measured successful
comparisons in one window per entry. A zero at 4800 prompted a longer window. Counts include
matching stops. They do not measure coverage of every branch or completion in native code.

| Group | Address | Window end | Identical calls |
|---|---|---:|---:|
| ballturn | AFE670 | 12000 | 106 |
| turntick | AFF630 | 8600 CPU | 5361 |
| runstep | AF71E0 | 4800 | 169 |
| locotick | A99F00 | 4800 | 404 |
| contactstep | AFCBF0 | 4800 | 1411 |
| stopaim | 97A6D0 | 4800 | 65 |
| stoprun | 979270 | 4800 | 650 |
| startstride | 97BD60 | 4800 | 83 |
| extseq | B2AD40 | 9500 | 796 |
| raytri | 12B220 | 9500 | 219217 |

[F] The first turn implementation lost 32 cycles on clip 695. The short check missed it.
With `turntick` alone the CPU hash first changed at 7950. The CPU window caught call 4149
at 7925 (8152 cycles against 8120). The commit at B005B8 returns to a backward branch to
B00408. Restoring that checkpoint fixed the difference. The first transition implementation
also confused the raw and coarse gaps and the unchanged 198 path. The ten clip ids initially
declined by `stoprun` now have explicit movement and braking rules.

[F] The long logic list already had nine entries in `game_logic1..3.cpp`. The standing
tackle AF3230 was in `game_class12.cpp`. All ten were checked by address together.
The 4800 window compared 10041, 544, 3992, 108648, 24237, 454, 2156, 414 and 440 calls
for 973EC0, 99DCB0, 930240, BDB8B0, BDB730, 944A50, 208210, 9B4D70 and 99D5E0
respectively, plus 57 tackles, with zero differences. See GAME_AI §16.17.

### Decision code

The three `game_decide_*.cpp` files replace the old translation units in both CMake lists.
Each includes the existing implementation once to share its private action and frame helpers.
Do not also link the included file. The registry calls only the new entry point.

| Group | Address | Decision | Identical calls |
|---|---|---|---:|
| ivx | A26180 | Own goal, chaser priority and intervention on the kick line | 373 at 4800 |
| p2x | 954910 | Build-up priorities and the two passing lanes followed by three sector scans | 11 at 8000 |
| rmx | AF8870 | Steering and speed limits, clip dispatch and running-turn eligibility | 404 at 4800 |

### Recovering the sweep

[F] Diagnostic snapshot c12 registered the 69 candidates from §48. At 4800, 52 ran,
with nine differences in 41633 comparisons. Later windows went to 7700 and 32000.
The 57-address first partition matched all 133 human hashes up to 6700. That
partition still contained 9A9B30, whose scratch-register failure is enough to exclude it.
`tools/rewrite_bisect.py c12 ta_example 9A9B30,BBD840 --until 6700` (run with Python 3)
split a divergent pair. Only BBD840 reproduced the first differing hash at 5750.

In `rewrite.cpp`, each parked lot is filtered by name and address. The individual
declarations remain in the sweep sources. The comments beside the disabled entries
record what failed. The catalog points at the filter for the restored entries.
Its parser recognises fewer registration forms than the runtime. Count the end records
to measure installation.

| Lot | Excluded addresses | Measured reason |
|---|---|---|
| w08 | BD97D0, BD9610, BD99D0 | The first two lost 32 cycles at 4228–4230. BD99D0 had five timing failures in the extended window. |
| w09 | BD96F0 | Same three early timing failures. |
| w12 | C12860 | 698 of 701 comparisons differed in timing. |
| w17 | 992DF0, 9A9B30, B9ECE0 | Timing from 5365, f12/f14 from 5569 and timing from 9895, respectively. |
| w18 | 967560, B54990 | 23 timing differences from 5494 for 967560. B54990 ran 250 times with the human pad and zero times on CPU. |
| w21 | None in the corrected set | The old BA26B0 differed in result and stack on 203 of 524 comparisons. |
| w24 | BBD840 | 905 of 905 comparisons differed, including cycles, results and scratch registers. |

[F] The old non-leaf entries in w21 saved registers below SP but left SP unchanged for
callees. The replacements in `Restart` move SP before dispatch. At 8000, BA26B0 matched
524/524, A502C0 41/41 and C32210 3737/3737. The other two entries reuse the original lot.
[I] Reuse of that part of the stack by a callee explains the lost return address in §48.

### Match checks

[F] c11 with `PES6_REWRITE=all` matched both references with 632 end records. c17 matched
both with the 82 candidates but B54990 had no CPU calls. The final c19 selection has ten new
entries, ten existing entries tested by address, three revised decisions and 58 of the 69
sweep entries. Of the 58, 55 use their original functions and three use the corrected w21
frames. Ten entries stay excluded for differences and one for missing coverage.

Use the following value for `PES6_REWRITE` to test the 81 together. For the short human
window also set `PES6_REWRITE_VERIFY` to the same value and `PES6_REWRITE_VERIFY_WINDOW=1`.

```
ballturn,runstep,locotick,contactstep,stopaim,stoprun,startstride,raytri,extseq,turntick,ivx,rmx,p2x,af3230,973ec0,99dcb0,930240,bdb8b0,bdb730,944a50,208210,9b4d70,99d5e0,w08,w09,w12,w17,w18,w21,w24
```

[F] All four c19 matches passed byte comparisons of `statehash.txt` and `scenes.txt`.
All 81 had calls and rewrites on each pad. The counters below cover those 81 and agree
per address between the two selections. No call was declined.

| Pad | 81 only | `all` | Hashes / scenes | Calls | Rewritten | Gate | Resumed |
|---|---|---|---:|---:|---:|---:|---:|
| Human | IDENTICO | IDENTICO | 639 / 26 | 21928359 | 21899827 | 290 | 28242 |
| CPU | IDENTICO | IDENTICO | 1239 / 35 | 40781225 | 40726452 | 551 | 54222 |

With `all`, the 690 end records cover 689 addresses. The existing `game_c01.cpp` and
`game_h4.cpp` both register 9E1C90. The latter handles the calls in these matches. This
duplicate lies outside the 81.

Use `tools/rewrite_audit.py` to repeat the two file checks, validate the end records
and report calls per function. It rejects a missing address, zero calls or zero rewrites
on either pad. The optional `--all` compares the same addresses in the registry runs.

```sh
python3 tools/rewrite_audit.py ta19_groupsh ta19_groupsc --expect 81 --all ta19_allh ta19_allc
```

## 50. Clip movement and the remaining sequence checks (15/12)

[F] All eleven heavy-logic entries from PORT_PLAN §4.1 and the Track A brief were in c19.
The game-logic candidate in PORT_STATUS §8.2 is `936BC0`. The other entries are graphics,
audio, vblank polling or shared library primitives. `motionkeys` samples direction and
speed, handles the clip's steering mode and applies the speed window (GAME_ANIM_MAP §7).
The first draft missed the backward jumps at `937134` and `937144`.

The second sweep revisited the ten differential failures from §49. The correction sites
below are EE branch addresses unless the row gives registers.

| Address | Correction [F] |
|---|---|
| `BD9610` | Rejection checkpoints at `BD9644`, `BD965C` |
| `BD96F0` | Rejection checkpoints at `BD9724`, `BD9738`, `BD974C` |
| `BD97D0` | Rejection checkpoints at `BD9804`, `BD9818` |
| `BD99D0` | Rejection checkpoints at `BD9A04`, `BD9A1C` |
| `C12860` | Checkpoint at `C12888` on the second kind-table probe |
| `992DF0` | Re-entry at `992ED0` after a miss outside the final central strip |
| `9A9B30` | Leave origin Y in f12 and origin X in f14 |
| `B9ECE0` | Checkpoint at `B9EDB8` after choosing the 512-unit bound |
| `967560` | Checkpoint at `967674` after the failed class-27 tests and exact vertical speed limit of 3008.0 (`0x453C0000`) |
| `BBD840` | Lower band checkpoints at `BBD984` and `BBD98C`, after the conditional store |

The four sequence predicates share their frame and rejection code in `game_sequence_checks.cpp`.
`game_match_metrics.cpp` reuses the tetrahedron arithmetic from `game_w17.cpp` and fills the two
scratch registers in its wrapper. CMake compiles `game_h1.cpp` through `game_motion_keys.cpp` and
`game_w17.cpp` through `game_match_metrics.cpp`, once each.

[F] d03 matched the human and CPU references byte for byte with `motionkeys,sequencechecks,matchmetrics`.
The human run matched 639 hashes and 26 scene records. The CPU run matched 1239 hashes and 35 scene
records. The table counts calls from those runs and physical C++ lines of the function-specific
implementation, including the motion sampler's helpers. The two sequence probes share their 22 lines
and use a common frame helper. The tetrahedron wrapper also reuses 73 lines from w17.

| Address | CPU calls | Human calls | Identical window checks | C++ lines | Coverage |
|---|---:|---:|---:|---:|---|
| `936BC0` | 466547 | 235011 | 4051 | 282 | Both pads |
| `967560` | 132312 | 73287 | 10050 | 47 | Both pads |
| `992DF0` | 66911 | 37875 | 6235 | 41 | Both pads |
| `9A9B30` | 4303 | 2113 | 63 | 14 | Both pads |
| `B9ECE0` | 992 | 460 | 143 | 67 | Both pads |
| `BBD840` | 6069 | 4676 | 1778 | 60 | Both pads |
| `BD9610` | 56703 | 29353 | 6125 | 22 | Both pads |
| `BD96F0` | 54894 | 27824 | 5859 | 24 | Both pads |
| `BD97D0` | 54894 | 27824 | 5855 | 19 | Both pads |
| `BD99D0` | 0 | 724 | 128 | 22 | Human only, disabled in d05 |
| `C12860` | 27085 | 14399 | 1616 | 36 | Both pads |

[F] The active entries have 41775 identical window checks, with 22652 whole-RAM checks and
2277 matching stops. The windowed runs are `g2a_d00_motionv` at 4800, `g2a_d02_sweeplatev`
at 10500 and `g2a_d04_classv` at 8000. Only d04 supplies the `967560` result. In d02 that
entry had 110 scratch differences from the incorrectly transcribed limit of 3000.0.

[F] The repeat on d05 at 4800 gave 8164 identical checks across six entries. The longer
windows above reach the other four entries.

[F] `PES6_REWRITE=all` in `pes6_headless_d05` matched both reference files on each pad in
`g2a_d05_allc` (1239 hashes, 35 scene records) and `g2a_d05_allh` (639 hashes, 26 scene
records). The ten active entries have the same call and rewrite counts as in the selected
d03 runs. `all` installed 700 registrations for 699 distinct addresses, including the
pre-existing duplicate at `9E1C90`.

For differential coverage append `--windows` followed by run names. A specification such
as `ta14_diagv=AFF630` limits a window to specific hexadecimal addresses, separated by
commas. Use this for mixed diagnostic builds, so each function is checked only against
windows of the version being tested. The tool rejects any difference for a selected
address, requires a positive comparison count across the windows for each address and
reports the largest successful sample for each.

[F] The combined c19 human window at 4800 (`ta19_finalv`) took 2557 s. It matched
188148/188148 comparisons for 65 addresses. Fifteen had no calls and C10410 had all eight
calls gated. The longer windows covered these 16, including 6013 matches for C10410.
Use a 3600 s timeout for this selection. The short window alone cannot establish coverage.

[F] Taking the largest successful sample per address across the group checks and this
combined check gives 437772 identical comparisons, 222810 with whole RAM. The 8987 matching
stops include all 547 for 99DCB0 and both for BC6E90. For 12B220 the memory check covers the stack and optional outputs
in t1–t3, with whole RAM on one call in 32 (6851 of 219217). The six entries with guest tails
are AFF630, A99F00, AFCBF0, 97A6D0, 979270 and B2AD40. Their counters include calls that
finish in the original code through `continueInOriginal`.

## 51. Match managers and high self time in open play (15/12, Track A round 3)

### Choosing the functions

[F] `tools/rewrite_rank.py` reads the same active GameThread stacks as PORT_STATUS §8.
It attributes a leaf once and counts each distinct caller once per stack, including
host work below a guest call. The clean log supplies slot order. The d05 registry
excludes already installed functions absent from the older catalog. Reproduce the
frozen ordering from the project root with

```sh
p=work/codex
for order in self inclusive; do
  python3 -B tools/rewrite_rank.py "$p/prof/clean/sample.txt" \
    --log "$p/prof/clean/log" --catalog "$p/g3a/before.tsv" \
    --registry work/portcheck-rewrite/runs/g2a_d05_allh/rewrite.txt --order "$order"
done
```

[F] The initial tables are `work/codex/g3a/self.tsv` and `inclusive.tsv`.
There are 526 candidates (343 game, 113 main and 70 training_free), 96 seen
only as callers. [I] The filter uses the match overlays, resident code ranges,
individual camera and animation helpers and the function names. The role of an
anonymous address remains provisional. Packet construction, texture cache, SDK
and transfer code, CRI and file handling are outside the selection.

[F] `game_match_steps.cpp` links the main match tick to running play and the
referee, and covers the match actor task, keeper dispatch and three HUD paths.
`C8ADB0` preserves the component's indirect call. `C90B10` re-reads the request
bits after each handler. `C85480` updates two indicators per record for eight
records. The original guest call sites and scheduling points remain in place.
`game_chaser_pair.cpp` handles both loose and owned balls. `game_player_samples.cpp`
covers player and ball queries, the animation clock, locomotion, contact tests,
keeper positioning, defensive lines, formation changes and event tracking.
See GAME_AI §16.18 and GAME_ANIM_MAP §8.

[F] Two previously excluded entries have new implementations. `9B6B90` keeps
the branches back to `9B6BAC`. `997D60` retains both backward branches and
the full vector move. The first `282F80` window differed on six of 437 checks
by 32 cycles each. Branches at `283330` and `283364` both require a checkpoint
on return to the actor loop at `2832F0`. The corrected window matches all 437.

[F] `1F8860` remains disabled. Its stage-8 implementation in e01 matched the
two complete reference matches in the first selection. All 550 differential
comparisons were matching stops. On the human pad 27785 calls yielded 27749
resumptions and 36 declines, with zero completed calls. The CPU pad had six
completions in 54820 calls. Its 2545 inclusive clean samples overlap the match
tick and other work already covered by inner functions.

### Verification

[F] All checks use the private headless build, LOGIC, replay skip and copied
test cards. The intermediate `all` pairs e01, e02 and e05 matched both references
with 708, 714 and 718 registrations respectively. The first two still included
the experimental scene entry. The final selection and `all` each use the same
snapshot as the live sample. Calls and completed rewrites are separate because
a call can hand control back to the EE scheduler.

[F] `pes6_headless_e11`, both the 22 selected groups and the full registry,
gave **IDENTICO** with byte comparisons of `statehash.txt` and `scenes.txt`.
The CPU match against `wz_default3` ended at vb62000 (1239 hashes, 35 scenes).
The human match against `c2_crossref` ended at vb32000 (639 hashes, 26 scenes).
`tools/rewrite_audit.py` found equal per-address counters for the selected and
full runs. Of 15433317 CPU and 8615245 human calls to the 26 entries, 15353974
and 8571535 completed in the rewrites. The remaining calls resumed in guest
code. Each entry completed on both pads.

[F] The installed count rose from 699 to **725 distinct PCs**. The two logs
each contain 726 registrations, including the existing duplicate at `9E1C90`.
The catalog covers 690 active entries (664 before), with 42 excluded and one
parked. The 35 other installed PCs remain outside the coverage numerator.
Of the 26 additions, 24 are new and two replace excluded implementations.

[F] The human vb4800 differential checks use `PES6_REWRITE_VERIFY_WINDOW=1`.
One successful window per PC, taking the larger count when nested checks
overlap, gives 206365 identical comparisons, 134694 with whole RAM. The 5206
matching stops include all comparisons for `9E1DC0` and `984E90`. Individual
branches outside these runs remain unverified. Run IDs and window choices
are in `work/codex/g3a/audit.txt`.

The table sorts by clean self samples. Inclusive samples count active stacks
including work in the runtime and overlap across rows. The C++ column counts
physical lines from the first function-specific declaration to the end of the
wrapper, excluding shared frame helpers and registration.

| PC | Function | Clean self / incl. | Final self / incl. | CPU calls / done | Human calls / done | Identical | Stops | C++ lines |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `A99360` | `Pes6Player_UpdateSquadEnergy` | 31 / 36 | 6 / 9 | 1517930/1517927 | 826919/826919 | 17162 | 0 | 72 |
| `988E10` | `Pes6Ai_UpdateChaserPair` | 30 / 106 | 2 / 9 | 52309/52308 | 26600/26600 | 448 | 90 | 564 |
| `93CD10` | `Pes6Anim_GetBallContactKey` | 28 / 28 | 1 / 1 | 136673/136673 | 104605/104605 | 2406 | 0 | 202 |
| `A14EC0` | `Pes6Ball_CachedInterceptValid` | 25 / 31 | 4 / 8 | 500800/500799 | 298853/298853 | 5631 | 0 | 112 |
| `282F80` | `Pes6Ball_ScanPlayerContacts` | 23 / 146 | 8 / 91 | 51363/51354 | 26272/26267 | 437 | 199 | 179 |
| `97C490` | `Pes6Player_SteerLocomotion` | 22 / 183 | 7 / 112 | 298116/298060 | 139504/139477 | 1944 | 1041 | 337 |
| `99F490` | `Pes6Match_UpdateFootstepEffects` | 19 / 31 | 10 / 19 | 54263/54243 | 27564/27547 | 540 | 58 | 323 |
| `906220` | `Pes6Ai_UpdateDefensiveLine` | 19 / 23 | 0 / 0 | 26202/26197 | 13359/13354 | 206 | 0 | 396 |
| `209830` | `Pes6Anim_AdvanceMotionFrame` | 18 / 23 | 7 / 11 | 1204945/1204945 | 612257/612257 | 10051 | 0 | 71 |
| `B0FA80` | `Pes6Player_TestBallControlObstruction` | 18 / 22 | 14 / 17 | 55099/55099 | 36976/36976 | 660 | 0 | 282 |
| `288670` | `Pes6Player_RatingAboveThreshold` | 18 / 18 | 5 / 6 | 2923414/2923414 | 1662488/1662488 | 41468 | 0 | 20 |
| `C1E010` | `Pes6Keeper_Position` | 16 / 98 | 5 / 44 | 58325/58318 | 34506/34502 | 816 | 189 | 363 |
| `997D60` | `Pes6Player_GetControlStatus` | 15 / 17 | 4 / 5 | 578066/578063 | 316910/316909 | 7110 | 0 | 41 |
| `984E90` | `Pes6Ai_UpdateStrategies` | 14 / 75 | 2 / 5 | 52291/48894 | 26588/25315 | 429 | 429 | 149 |
| `290C00` | `Pes6Ai_ApplyFormationAssignments` | 14 / 15 | 0 / 1 | 104590/104487 | 53182/53129 | 118 | 0 | 58 |
| `2AE670` | `Pes6Anim_FramesToTicks` | 14 / 14 | 4 / 5 | 2905294/2905294 | 1867571/1867571 | 32516 | 0 | 18 |
| `270530` | `Pes6Player_GetMatchPosition` | 13 / 13 | 5 / 5 | 3342227/3342218 | 1735379/1735373 | 65079 | 0 | 20 |
| `2BD8C0` | `Pes6Match_UpdateEventTrackers` | 6 / 118 | 0 / 73 | 53496/53457 | 27253/27230 | 531 | 189 | 26 |
| `9CD440` | `Pes6Keeper_DispatchAction` | 5 / 109 | 1 / 53 | 72305/72248 | 41388/41327 | 815 | 197 | 43 |
| `9E1DC0` | `Pes6Match_UpdateOpenPlay` | 4 / 2651 | 1 / 920 | 34987/5176 | 19565/2115 | 97 | 97 | 34 |
| `9B6B90` | `Pes6Referee_Arbitrate` | 4 / 66 | 1 / 32 | 34987/34955 | 19565/19554 | 408 | 0 | 24 |
| `271BA0` | `Pes6Match_Tick` | 3 / 2342 | 4 / 711 | 54357/8683 | 27609/2875 | 544 | 538 | 79 |
| `C90B10` | `Pes6Hud_ServiceRadarRequests` | 3 / 135 | 1 / 28 | 54750/54749 | 27752/27750 | 548 | 462 | 37 |
| `C8ADB0` | `Pes6Hud_UpdateComponent` | 2 / 526 | 3 / 101 | 1151294/1151254 | 583590/583585 | 11727 | 893 | 13 |
| `C85480` | `Pes6Hud_UpdateIndicators` | 2 / 76 | 2 / 12 | 53884/53878 | 27393/27393 | 543 | 93 | 78 |
| `27AA10` | `Pes6Anim_UpdateMatchActorsTask` | 1 / 340 | 0 / 299 | 61350/61281 | 31597/31564 | 4131 | 731 | 22 |

### Live sample and the coverage denominator

[F] One live headless run of `work/binsnap/pes6_headless_e11`, with sibling
call optimization disabled only for `rewrite.cpp` to preserve `slot<N>`.
The environment matches PORT_STATUS §8's frozen `prof/clean/env` except for
the path to the copied test card. Human `match_cross_long.txt` against basic,
50 Hz, headless present, speakers off, exit at vb13500 in 235 s. The audio
report at 210 s shows 100% real time, zero underruns and zero dropped frames.
Sampling started 20 s after the scene-8 transition and lasted 60 s at nominal
1 ms intervals, roughly vb9345–12345. There was no scene change in that window.

[F] The following rows use PORT_STATUS §8 definitions. Guest means active
GameThread leaves in recompiled EE or C++ rewrite code. Inclusive counts one
stack with any active catalog PC, even on a return to the original. The
middle column reclassifies the **same e11 sample** using the d05 catalog.

| Scope and attribution | Clean, 584 active | e11 with d05 catalog, 664 | e11, 690 active |
|---|---:|---:|---:|
| Guest self | 2664/13657 (19.51%) | 1267/7258 (17.46%) | 1364/7258 (18.79%) |
| Guest inclusive | 6938/13657 (50.80%) | 3089/7258 (42.56%) | 3109/7258 (42.84%) |
| Recompiled EE self | 89/10843 (0.82%) | 57/5899 (0.97%) | 61/5899 (1.03%) |
| Recompiled EE inclusive | 4183/10843 (38.58%) | 1750/5899 (29.67%) | 1767/5899 (29.95%) |
| Under guest including runtime, inclusive | 8714/24688 (35.30%) | 3838/13259 (28.95%) | 3859/13259 (29.10%) |

[F] The additional logic-only estimate restricts the guest leaf to the same
filter used to choose candidates, applied to installed and uninstalled PCs
alike. The inclusive numerator still accepts any active PC on its stack.

| Logic leaves only | Clean | e11 with d05 catalog | e11 |
|---|---:|---:|---:|
| Self | 2142/4337 (49.39%) | 1048/2047 (51.20%) | 1145/2047 (55.94%) |
| Inclusive | 4175/4337 (96.26%) | 1931/2047 (94.33%) | 1950/2047 (95.26%) |

[F] On the same e11 trace, the 26 entries add 97 guest self samples
(+1.34 percentage points) and 20 newly covered guest stacks (+0.28 points).
The union of their inclusive guest stacks is 1433, of which 1413 already
have a d05 PC. Within logic alone the added coverage is 97 self and 19
inclusive samples (+4.74 and +0.93 points). Zero samples for a PC such as
`906220` in the final column of the function table can coexist with thousands
of completed calls in the deterministic runs.

[F] Across the two live runs the logic self share rose 6.55 points and
logic inclusive fell 1.00 point. The full guest shares fell 0.71 and 7.97
points respectively. The two frame-wait PCs `13E310` and `14AAA0` account
for 3220/13657 (23.58%) of clean guest self and 2576/7258 (35.49%) on e11.
Clean predates d05. Scene 8 started at vb8705 in clean and vb8345 on e11,
with 3916/4574 and 3998/4590 ticks in play across the two runs. [I] The
larger frame-wait share dilutes whole-guest coverage. This pair of live
samples cannot establish a frame-time change caused by the rewrites.

Reproduce the percentages from the saved samples with

```sh
p=work/codex
report_rewrite_coverage() {
  python3 -B tools/port_sample.py "$1/sample.txt" --log "$1/log" --catalog "$2"
  python3 -B tools/rewrite_rank.py "$1/sample.txt" --log "$1/log" --catalog "$2" \
    --logic-coverage > /dev/null
}
report_rewrite_coverage "$p/prof/clean" "$p/prof/catalog2.tsv"
report_rewrite_coverage "$p/g3a/profile" "$p/g3a/before.tsv"
report_rewrite_coverage "$p/g3a/profile" docs/rewrite_catalog.tsv
```

[F] The e11 lists in `work/codex/g3a/after-self.tsv` and `after-inclusive.tsv`
start with `AEA150` (20 self), `AAE520` (19), `A1DB30` (16), and, by inclusive
time after the excluded scene entry, `93FE50` (171), `A46AB0` (141) and
`A02250` (104). `BA74A0` and `A813A0` remain large candidates from clean.

## 52. Open-play decisions and replay poses (15/12, Track A round 4)

### Catalog and selection

[F] The old e11 catalog had 690 active addresses. The e11 log had 726
registrations at 725 addresses. `9E1C90` has two names. The harvester
now reads designated fields, `game::fn` constants, paired draw heads,
`.inc` registrations, `PrimElement_` and `adxstm` names. It distinguishes
a discarded descriptor from one passed to `add`. This recovers **35**
active addresses and identifies `C549E0` as excluded. With an all log,
`python3 -B tools/harvest_rewrite_names.py --check-log PATH` checks
each address, overlay and chosen name against the registry before writing.
The 19 training_free entries now carry their actual module name.

[F] The same e11 sample goes from 1145 to 1175 self and 1950 to 1962
inclusive out of 2047 logic leaves solely from correcting the catalog.
The two e11 lists in `work/codex/g4a` match round 3's final rankings byte
for byte. The clean and e11 lists contain 500 and 436 uninstalled candidates.
They use `tools/rewrite_rank.py` and the filters from §51. The new active
addresses accounted for 177 self samples on e11 and appeared on 496 logic
stacks, only 45 of which lacked an already active ancestor or child.

### What runs in C++

[F] `game_play_decisions.cpp` uses the existing opt-in rewrite framework.
Seven functions implement the full decision or pose algorithm. Ten have
explicit translated continuations. All preserve guest call sites, stack
saves and scheduler exits. See GAME_AI §16.19 and GAME_ANIM_MAP §9.

| PC | Group | Native work and remaining paths |
|---|---|---|
| AEA150 | slidegate | Rival, slide angle, speed, difficulty, paired approach. Contact from AEA59C. |
| AAE520 | meetsteer | Meeting direction, speed, height, rival and approach. Clip choice from AAE9C4. |
| A1DB30 | reassign | Role and trajectory checks. Assignment changes from A1DF80. |
| A2C060 | chasechange | Rival and early class changes. Later zone checks from A2C514. |
| B00DF0 | receivegate | Reception and initial trap decisions. Final contact from B01160. |
| 2802C0 | contactreach | Height, reach and deflection dispatch. Remaining contact from 280894. |
| A02250 | changeaction | Live action table, initial decisions and selected commits. Other cases resume after the first handler or decline before entry. |
| B17570 | loosecontrol | Complete loose-ball control decision. |
| 90AD50 | freerunmode | Complete free-run selector in training_free. |
| C6ACA0 | goalsweep | Sweep 128 points near the goal. Re-evaluate the first possible hit at C6AE08 in EE before any response. |
| A18050 | controlpriority | Cached priority, rival choice and phase delays. Overtaking from A18294 and final prediction from A18A84. |
| A35BF0 | presstick | Challenge input and pair update. Remaining actions from A35DFC. |
| 131B90 | poseblend | Full linked-list blend. |
| A0FC40 | runtransition | Full locomotion transition test. |
| 93FE50 | poseplayer | Full reconstruction of a replay player's pose. |
| BE9C30 | restartlevel | Full second-level restart dispatch. |
| 940600 | posechain | Full linked transition reconstruction. |

[F] `A46AB0` remains excluded. Class 27 matched 52 out of 52 checks,
all at stops. Every call resumed in the experimental f11 matches, 8958
on human and 10749 on CPU. As for `1F8860` in §51, neither a matching
stop nor an inclusive sample demonstrates a completed call.

### Checks

[F] The three pose entries and restart dispatcher (f03) matched both references. The f05 all
pair diverged at human vb8100 and CPU vb8700. Extending the window to
11300 exposed a spurious angle call in `AEA150` from vb7165. The comparison
is against 384 squared, inclusive. The corrected slide and steering pair
matched 3730 and 2875 checks. The short windows also caught a reversed
branch at `A1DC20` and a height coefficient of -336 instead of -360
in `2802C0`. The corrected f11 all pair matched both references with
744 registrations, including the subsequently excluded class 27 entry.

[F] The final snapshot `pes6_headless_f14` preserves the dispatcher's stack
frame with `-fno-optimize-sibling-calls` on `rewrite.cpp` only. Both selections
ran on this exact binary, LOGIC with replay skip. Each comparison used
`cmp` on the complete hash and scene files, including the `more` column.

| Pad and reference | Hashes / scenes | New 17 | All | New calls / completed in each run |
|---|---:|---|---|---:|
| Human, c2_crossref | 639 / 26 | IDENTICO | IDENTICO | 438041 / 428116 |
| CPU, wz_default3 | 1239 / 35 | IDENTICO | IDENTICO | 741829 / 727518 |

[F] Each all run ended with 743 records and **742 distinct active PCs**,
all in the catalog. Of the 743 slots, 730 were called on human and 731
on CPU. Each new PC completed calls on both pads. Completion can include
an EE continuation. The combined f14 window through vb4800 matched 7791
calls. Separate f14 windows through vb7400 covered both replay managers.
Taking the largest successful window per final implementation across
the round gives 15037 whole-RAM comparisons, 2161 matching stops and zero
differences. See `work/codex/g4a/audit.txt` for the windows and
`work/codex/g4a/table.md` for the per-function results.

### Live sample

[F] One macOS sample on f14, `match_cross_long.txt`, basic opponent, 50 Hz,
headless presentation and silent speakers. The saved clean settings differ
only in the copied card path. Scene 8 began at vb8441. Sampling began 20 s
later and lasted 60 s at a nominal 1 ms interval with no scene change.
There were 28365 active CPU samples, 20495 on GameThread. Audio reached
210 s at 100% with no underruns or drops.

[F] The sample finished and the game reached vb13500. All 743 end records
were written. **The profiling process then aborted** (SIGABRT, return -6).
The macOS report for that PID shows a mutex failure on the main thread in
`FastRenderer::encodePresentHi` through `Present` and
`GS::latchHostPresentationFrame`. The profiling script's clean-exit assertion
failed. The saved call tree, log bounds, registry and scene checks passed
independently. Track B had already recorded an exit failure at that site.
[I] This is consistent with a renderer shutdown problem. The cause remains
open. No second sample was taken.

[F] PORT_STATUS §8 counts each active GameThread stack once, including
translated continuations at registered PCs. Logic uses the §51 filter.
Clean uses its historical `prof/catalog2.tsv` (584 PCs). The direct
round-to-round comparison uses e11 with the recovered 725-PC catalog.
The two f14 columns use the **same trace**.

| Measure | Clean | e11, 725 | f14, 725 | f14, 742 |
|---|---:|---:|---:|---:|
| Logic self | 2142/4337 (49.39%) | 1175/2047 (57.40%) | 2207/3484 (63.35%) | 2313/3484 (66.39%) |
| Logic inclusive | 4175/4337 (96.26%) | 1962/2047 (95.85%) | 3434/3484 (98.56%) | 3446/3484 (98.91%) |
| Guest self | 2664/13657 (19.51%) | 1460/7258 (20.12%) | 2789/10586 (26.35%) | 2895/10586 (27.35%) |
| Guest inclusive | 6938/13657 (50.80%) | 3765/7258 (51.87%) | 6356/10586 (60.04%) | 6368/10586 (60.15%) |
| EE self | 89/10843 (0.82%) | 101/5899 (1.71%) | 160/7902 (2.02%) | 213/7902 (2.70%) |
| EE inclusive | 4183/10843 (38.58%) | 2406/5899 (40.79%) | 3675/7902 (46.51%) | 3684/7902 (46.62%) |
| Under guest incl. runtime | 8714/24688 (35.30%) | 5523/13259 (41.65%) | 10030/20146 (49.79%) | 10044/20146 (49.86%) |

[F] Across e11 and f14, logic self rose 8.99 points and inclusive rose
3.06 points. Restricting the self numerator to attributed C++ leaves
(including rewrite helpers) gives 1127/2047 (55.06%) and 2218/3484
(63.66%). On f14 the 17 PCs account for 106 self samples, split equally
between C++ and translated EE. They appear in 287 logic stacks. Only 12
lack an older active PC. Their same-trace contribution is 3.04 points
self and 0.34 points inclusive, calculated before rounding. The two
frame waits went from 2576/7258 to 2495/10586 guest self samples.
[I] Different play sequences and frame waits affect the live comparison.
These percentages measure coverage and do not establish a speedup.

[F] The final lists `work/codex/g4a/after-{self,inclusive}.tsv` have 422
remaining candidates. `999150` and `937180` lead by self (25 and 24).
After the excluded scene entry, `A813A0` and `27DA80` lead by inclusive
samples (131 and 78). For the partial functions already installed,
`A2C060` and `A1DB30` retain 19 and 12 translated self samples.

Reproduce the two f14 columns from the repository root with

```sh
d=work/codex/g4a
for catalog in "$d/before.tsv" "$d/final.tsv"; do
  python3 -B tools/port_sample.py "$d/profile/sample.txt" --log "$d/profile/log" --catalog "$catalog"
  python3 -B tools/rewrite_rank.py "$d/profile/sample.txt" --log "$d/profile/log" --catalog "$catalog" \
    --logic-coverage > /dev/null
done
```

## 53. Player control, keeper, motion and HUD (15/12, Track A round 5)

### Selection and code

[F] The starting catalog matches §52's f14 catalog. With those 742 active
addresses, `tools/rewrite_rank.py` leaves 485 candidates on clean and 422
on f14. Both f14 orders match the previous final lists byte for byte.
`work/codex/g5a/{clean,f14}-{self,inclusive}.tsv` keeps these rankings.
The 27 additions include all top 20 by f14 self. They account for 300
self samples and occur on 545 of 3484 logic stacks on f14. Only **one**
of those stacks had no previously active PC. Inclusive coverage already
had little room to grow. [I] The visibility setup at `20E3A0` belongs
with rendering. It stays in the unchanged §51 filter for comparisons.

[F] `game_control.cpp` includes the previous `game_play_decisions.cpp`
so the two share its private frame and player accessors. CMake compiles
the combined unit once. The existing opt-in selectors apply. Explicit
`continueInOriginal` calls flush the frame and set the PC before testing
for one of the new C++ continuations. A scheduler resume still goes
through normal guest dispatch. Other labels keep their previous path.
See GAME_AI §16.20 and GAME_ANIM_MAP §10 for fields and decisions.

| PC | Selector | Work in C++ and remaining EE paths |
|---|---|---|
| 999150 | switchpads | L1 and automatic switching. Candidate searches at 999B94, 99A07C and 99A3E4. |
| 937180 | actionmotion | Turn, step and release rules. 159 special ids decline, clip 934 can resume at 93B218. |
| 908560 | runlevel | Initial off-ball run checks. Role-specific tuning at 9086A4. |
| C552F0 | keeperpoint | Keeper position, depth and width. |
| 2DCA30 | replayflag | Read the replay flag. |
| 9DA300 | keepermode | Keeper reference and modes 21–25. |
| A11DD0 | headingturn | Turn clip, rate and mirror choice. |
| BA74A0 | refmove | Referee tracking and movement. Six EE paths for steering and gestures. |
| B13270 | trapstart | Trap eligibility. Search at B135F0. |
| 2794B0 | lookangle | Bone-local target direction and angle. |
| A14020 | approachready | Arrival checks, point clamp and flag. Further checks at A14650. |
| 207BE0 | clipclock | Reset or wrap the clip clock. |
| 270630 | attention | Player target modes, countdowns and team scans. |
| C7F590 | hudfive | Component 5 visibility, variant and fade. |
| BC44F0 | endzones | Side, end zones and score. Outcomes at BC46F8. |
| A315B0 | chasepoint | Adjust and constrain the intercept point. |
| C788B0 | hudsix | Component 6 transitions, timer and opacity. |
| 130970 | clipclock | Read paired XYZ tracks. |
| 27D0B0 | bonepoint | Bone or auxiliary node to world coordinates. |
| B0B6B0 | motioncontact | Contact geometry. Motion-specific checks at B0B8F8. |
| 1A5F20 | clipbank | Resolve the loaded animation bank. |
| 27DA80 | ballresponse | Select response. Contact solution at 27DE7C. |
| 97CD90 | resetmove | Reset the movement class. |
| C877A0 | hudrequests | Consume and dispatch match HUD requests in order. |
| C76CF0 | cursorrow | Publish the current cursor and player pointers. |
| C20600 | keepermove | Dispatch keeper locomotion and test both headings. |
| 1A3C90 | viewangles | Camera callback, pitch clamp and yaw. |
| 979270 | stoprun | Existing entry. Finish all 20 previously delegated exits. |
| A1DB30 | reassign | Existing entry. Extend A1DF80 up to A1E150, A1E364 or A1E968. |
| A2C060 | chasechange | Existing entry. Extend A2C514 through the checks before A2C830. |

[F] Of the 27 additions, 18 have no explicit EE continuation and nine
are partial. Four replace previous exclusions (`C20600`, `C76CF0`, `97CD90`,
`A11DD0`). The earlier `1F8860` exclusion stands. Receiver `A813A0`
matched 118 scheduler stops in the window but completed **zero** of 6024
CPU and 4184 human calls on g08. Its registration stays commented out.

### Verification

[F] Intermediate all runs g02, g08 and g15 matched both references.
The g15 window caught four scratch-register differences at vb4722–4726
in `A14020`. Restoring the phase 5 base in `a0` gave 184/184 in g17.
Static checks matched all 217 call sites and targets of `C877A0`, 34 of
`C552F0`, 21 of `9DA300` and the 20 explicit exits of `979270`.
Dynamic branch coverage depends on the match.

[F] `pes6_headless_g25` preserves the dispatcher's stack frame with
`-fno-optimize-sibling-calls` on `rewrite.cpp` only. All four final match
runs used this binary with LOGIC and replay skip. Each comparison used
`cmp` on the full statehash and scene files, including the `more` field.
The selected set comprises 29 groups at 30 PCs (`clipclock` has two).

| Pad and reference | Hashes / scenes | Selected | All | Selected calls / completed in each |
|---|---:|---|---|---:|
| Human, c2_crossref | 639 / 26 | IDENTICO | IDENTICO | 8516162 / 8512442 |
| CPU, wz_default3 | 1239 / 35 | IDENTICO | IDENTICO | 16436179 / 16431367 |

[F] For each selected address all call counters match between modes.
Every selected function completed calls on both pads. A completion may
include an EE continuation. The two all logs and catalog agree on **769
active addresses** in 770 slots. Only `9E1C90` is registered twice.
757 slots were called on human and 758 on CPU. The generated catalog
describes the entry files. For the extended paths see the table above
and `function_names.tsv`.

[F] The combined g25 verification window to vb4800 matched 144112/144112
comparisons, 27016 on whole RAM, including 1780 matching scheduler stops.
Taking one largest successful window per final implementation across
the round gives 148912 identical comparisons (28489 whole RAM, 1782
matching stops) and zero differences. The counts overlap between the
two summaries. The differential windows compare individual calls.
Running both paths can change the window's overall hash sequence. The
full match checks above run without the verifier. See
`work/codex/g5a/audit.txt` for the windows and `work/codex/g5a/table.md`
for each function's sampled time and match counters.

### Live sample

[F] One macOS `sample` on g25 with `match_cross_long.txt`, basic opponent,
50 Hz and headless presentation, speakers off. Only the copied card path
differs from the saved clean settings. The match entered scene 8 at
vb9840. Sampling began 20 s later at a nominal 1 ms interval. There was
no change of scene. The log reaches 210 s of audio at 100%, no underruns
or drops. The call tree contains 27498 active samples, 19080 on GameThread.

[F] **The profile process aborted during shutdown** at the vb13500 exit
limit. The interval from the sample header to the crash report timestamp
is 52.41 s of the requested 60 s. The launcher failed its clean-exit
assertion (SIGABRT, return -6). The main thread hit `std::mutex::lock`
in `FastRenderer::encodePresentHi` via `Present` and
`GS::latchHostPresentationFrame`, as in §52. This time only 762 of the
770 end counters are intact. The call tree and all 770 **initial**
registrations are present. Slot order matches both complete all runs.
Their end counters supply the match table. No second sample was taken.

[F] The following table uses the entire saved sample. Excluding stacks
with explicit process exit frames removes 16 active GameThread samples,
12 under the guest and zero guest, EE or logic leaves. The runtime
inclusive result then becomes 11073/18762 (59.02%). See
`work/codex/g5a/profile-validation.txt` and `exit-share.txt`.

[F] PORT_STATUS §8 counts a stack once for inclusive coverage. Self counts
both C++ and translated leaves at an active address. The C++ row counts
only attributed rewrite leaves, including helpers and wrappers. The
logic filter is unchanged from §51. Clean uses the original 584-PC
catalog. Both g25 columns use the **same trace** and the g25 log.

| Measure | Clean | f14, 742 | g25, 742 | g25, 769 |
|---|---:|---:|---:|---:|
| Logic self | 2142/4337 (49.39%) | 2313/3484 (66.39%) | 1834/2619 (70.03%) | 1955/2619 (74.65%) |
| Logic C++ self | — | 2218/3484 (63.66%) | 1693/2619 (64.64%) | 1773/2619 (67.70%) |
| Logic inclusive | 4175/4337 (96.26%) | 3446/3484 (98.91%) | 2574/2619 (98.28%) | 2578/2619 (98.43%) |
| Guest self | 2664/13657 (19.51%) | 2895/10586 (27.35%) | 2453/8473 (28.95%) | 2574/8473 (30.38%) |
| Guest inclusive | 6938/13657 (50.80%) | 6368/10586 (60.15%) | 5551/8473 (65.51%) | 5555/8473 (65.56%) |
| EE self | 89/10843 (0.82%) | 213/7902 (2.70%) | 279/6219 (4.49%) | 320/6219 (5.15%) |
| EE inclusive | 4183/10843 (38.58%) | 3684/7902 (46.62%) | 3297/6219 (53.01%) | 3301/6219 (53.08%) |
| Under guest incl. runtime | 8714/24688 (35.30%) | 10044/20146 (49.86%) | 11068/18774 (58.95%) | 11073/18774 (58.98%) |

[F] From f14 to g25, logic self rose **8.26 points**, C++ self rose
**4.04 points** and inclusive fell **0.47 points**, before rounding.
On g25 alone, the 27 additions account for **121 self samples** (80 C++,
41 translated) and occur on 270 logic stacks. Four stacks have no
previously active PC. This adds 4.62 self points and 0.15 inclusive
points on the same trace. The three extensions were already active,
so recataloguing cannot measure their contribution. The two frame-wait
PCs `13E310` and `14AAA0` fell from 2495/10586 to 16/8473 guest self
samples. [I] The play sequence, wait time and shorter capture limit
comparability. No frame-rate change follows from these shares.

[F] The two `work/codex/g5a/after-*.tsv` lists contain 340 remaining
candidates. Skipping excluded entries, `A09690` leads by self (10),
then `AB4A60` and `279770` (9 each). `A8C2B0` and `A01560` have 116
and 88 inclusive samples. The installed `908560` retains 14 translated
self samples. Reproduce the two g25 columns from the repository root with

```sh
d=work/codex/g5a
for catalog in "$d/before.tsv" "$d/final.tsv"; do
  python3 -B tools/port_sample.py "$d/profile/sample.txt" --log "$d/profile/log" --catalog "$catalog"
  python3 -B tools/rewrite_rank.py "$d/profile/sample.txt" --log "$d/profile/log" --catalog "$catalog" \
    --logic-coverage > /dev/null
done
```

## 54. Formation, motion and action selection (Track A round 6)

### Selection and scope

[F] The starting catalog contains 769 active PCs. The two g25 ranks in
`work/codex/g6a` match both final round 5 lists byte for byte. The §51
filter finds 458 candidates on clean and 340 on g25. The narrower
`logic-{clean,g25}-{self,inclusive}.tsv` lists also omit stadium
visibility and shared pose helpers (451 and 334 PCs). Keep the original
filter for the time series. Graphics packets, texture management, file
operations, SDK and audio are outside the rewrite set.

[F] The top 17 by g25 self include two earlier exclusions. `1F8860`,
`A813A0` and the lower-ranked `A46AB0` remain off after zero completed
calls in earlier rounds. The other fifteen of the first seventeen are
covered below. The deepest changes are the two chaser scans, formation
and phase updates, locomotion exits and the running turn. See GAME_AI
§16.21 and GAME_ANIM_MAP §11. The single native experiment at `BDB730`
is separate, documented in [NATIVE_REWRITES.md](NATIVE_REWRITES.md).
Plain `all` still uses the original logic1 rewrite.

[F] `game_match_choices.cpp` includes the previous control and decision
units and reuses their field access and EE frame helpers. The CMake lists
compile that chain once. `game_locomotion_finish.cpp` likewise includes
the previous locomotion unit to reuse its choice routine. The registry
checks the new labels before calling the translated continuation. All
other labels fall through. No additional environment variable is needed.

| PC | Group | Scope |
|---|---|---|
| A09690 | motionfacing | Body, bone and mirrored facing. |
| A0B8A0 | motionfacing | Turn alignment checks. Replaces the excluded w29 version. |
| AB4A60 | runsteer | Six running turn clips, heading and speed. |
| 279770 | looktarget | Attention point and ball fallback. |
| 987EB0 | chaserchoice | First and second outfield scans, both pair updates. |
| AAC150 | contestgate | Opponent, alignment and speed gates. Continues at AAC2D0. |
| BCBFA0 | highlighttick | Replay eligibility. Dispatch remains at BCBFC8. |
| 207EE0 | motionpoint | Sample, interpolate and transform a local point. |
| AA5D60 | positionsteps | Pending turn, two directions and fast approach. AA5DCC or AA6224 for other steps. |
| 987210 | projectedpair | Rank a projected pair. Replaces the excluded h7 version. |
| 27AAB0 | poseoffsets | Actor offsets across 23 records. |
| 9F9150 | receivelatch | Squad attributes, latch and clip veto. Search resumes at 9F92A8. |
| C93860 | teamicons | Four status bits, packed icons and visibility. |
| A8C2B0 | passchoice | Validate or replace the receiver. Trajectory resumes at A8C3FC. |
| A01560 | actionexpiry | Ownership and expiry. Pending action dispatch resumes at A017D8. |
| 907230 | teamlines | Two passes per side, three strips and second-player flags. |
| 98ED90 | teamphases | Team phase update for 22 records. |
| 207920 | clipprogress | Clip progress between keys. |
| 985350 | teamlevel | Attack level from controller assignments. |
| A663B0 | passcontact | Player evaluations and predicted distance. Continues at A66484. |
| C72620 | playerpanel | Player panel manager, level and stamina cache. |
| A99F00 | locotick | Existing entry. Complete twelve delegated exits. |

[F] Fourteen additions have no explicit fallback label. Seven retain
translated continuations. A completed call can include a translated
tail. Scheduler stops can still resume translated code in every
group. The `locotick` labels are A9A29C, A9A420, A9A5C8, A9A664,
A9A6AC, A9A6DC, A9A784, A9A7D0, A9A8A4, A9AC24, A9AED8 and A9B028.
A static check matched 125 constant target and site pairs to guest
calls and eight explicit fallback labels to generated switch cases.
This does not establish coverage of unvisited branches.

### Verification

[F] The h04 window caught 74 time and call differences in 596 checks
of `AB4A60`. Restoring the two direction copies on the mirrored branch
gave 588/588 identical checks on h09. The h16 check included an older
entry because of a shared group name. The final selector for `9F9150`
is `receivelatch`, independent of `receivegate`.

[F] The final h18 combined window to vb4800 matched **19414/19414**
whole-RAM comparisons with 373 matching stops across all 22 selected
PCs. The last individual group windows matched 19553/19553, with 396
matching stops. These counts overlap. A stop in both legs checks the
state at that boundary, so both full matches also require actual
completions at every selected address.

[F] The reference runs used LOGIC and replay skip. Each comparison
checked every byte in statehash.txt (including the more field) and
scenes.txt. The intermediate `all` snapshots h09 and h14 matched on
both pads. The four final runs used `pes6_headless_h18`, with
`-fno-optimize-sibling-calls` only on rewrite.cpp to expose the slot
frames during sampling.

| Reference | Hashes / scenes | Selected | All | Selected calls / completed in each |
|---|---:|---|---|---:|
| Human, c2_crossref | 639 / 26 | IDENTICO | IDENTICO | 769417 / 768849 |
| CPU, wz_default3 | 1239 / 35 | IDENTICO | IDENTICO | 1291436 / 1289688 |

[F] The selected counts include the existing locomotion entry.
The 568 human and 1748 CPU interruptions resumed via the scheduler.
There were no declines or gates among the 22 selected entries.
The selected and `all` counters agree for each address. The registry
and catalog contain **790 active addresses**, up from 769, in 791
slots. Only `9E1C90` is registered twice. Of these slots 778 were called
on human and 779 on CPU. See `work/codex/g6a/table.md`
for per-function times and counts, `audit.txt` for the whole-RAM checks
and `finalcheck.txt` for registry agreement.

### Live sample

[F] One h18 run used `all`, `match_cross_long.txt`, basic opponent,
50 Hz, headless presentation, speakers off and a private copy of the
card. The exit limit was extended from vb13500 to vb15500 to allow the
full 60 s. Scene 8 started at vb9555. macOS `sample` started 20 s later
at a nominal 1 ms interval and finished without a scene change. Of 36457
active CPU samples, 24712 were on GameThread. None of those contained
a process exit frame.

[F] **The profile process aborted at shutdown.** At vb15500, about
34 s after the capture file was complete, the main thread raised
SIGABRT in `std::mutex::lock` via `FastRenderer::encodePresentHi`
and `GS::latchHostPresentationFrame`, as in §53. The process returned
−6. Only 142/791 end counters survived. All 791 initial registrations
match both complete `all` runs in order. Attribution uses those initial
registrations. Per-function counts come from the four completed
reference runs. See `work/codex/g6a/profile-validation.txt` and
`exit-share.txt`.

[F] PORT_STATUS §8 counts each inclusive stack once. Logic self counts
both translated and rewrite leaves at active addresses. C++ self counts
only attributed rewrite leaves. The middle column applies the starting
catalog to the same h18 stacks as the final column.

| Measure | g25, 769 | h18, 769 | h18, 790 |
|---|---:|---:|---:|
| Logic self | 1955/2619 (74.65%) | 2847/3897 (73.06%) | 2912/3897 (74.72%) |
| Logic C++ self | 1773/2619 (67.70%) | 2684/3897 (68.87%) | 2726/3897 (69.95%) |
| Logic inclusive | 2578/2619 (98.43%) | 3857/3897 (98.97%) | 3865/3897 (99.18%) |
| Guest self | 2574/8473 (30.38%) | 3595/12049 (29.84%) | 3660/12049 (30.38%) |
| Guest inclusive | 5555/8473 (65.56%) | 8128/12049 (67.46%) | 8136/12049 (67.52%) |
| EE self | 320/6219 (5.15%) | 341/8751 (3.90%) | 364/8751 (4.16%) |
| EE inclusive | 3301/6219 (53.08%) | 4833/8751 (55.23%) | 4839/8751 (55.30%) |
| Under guest incl. runtime | 11073/18774 (58.98%) | 14399/24350 (59.13%) | 14407/24350 (59.17%) |

[F] On h18 the 21 additional PCs account for **65 self samples**
(42 C++, 23 translated). They appear on 153 logic stacks, eight of
which have no previously active address. This adds 1.67 self points,
1.08 C++ self points and 0.21 inclusive points on the same trace.
The catalog comparison cannot isolate the new paths at the already
active `A99F00`. Across g25 and h18 the differences before rounding
are +0.08, +2.25 and +0.74 points respectively.

[I] Play sequences and sampling windows differ (52.41 s to the g25
abort versus a full 60 s on h18). These shares measure coverage.
They cannot establish a frame-rate change.

[F] The final ranks in `work/codex/g6a/after-{self,inclusive}.tsv`
contain 428 candidates. The narrower `logic-after-*` lists contain
422. `A06F90` and `C83110` lead by self (18 and 14). Skipping the
three earlier exclusions, `B7A8A0` and `BFFA50` lead by inclusive
samples (151 and 92). Use the commands in §53 with
`d=work/codex/g6a` to reproduce both h18 columns.

## 55. Match decisions and HUD updates (Track A round 7)

[F] `game_match_followup.cpp` uses the same guest frames as §52–54.
It includes the earlier units and replaces `game_match_choices.cpp` in
both CMake source lists. `Guest::continueInOriginal` now checks a third
list of explicit handoffs. A scheduler stop still returns the live frame
to the scheduler. No new switch or native-mode experiment was added.

[F] The initial catalog had 790 active addresses. The filtered self and
inclusive lists from `prof/clean` contain 430 candidates each. The two
`logic-h18-*` lists contain 422 and match the last round's final lists
byte for byte. The work list omits the same shared pose and visibility
helpers as §54. The coverage denominator retains the §51 filter, including
the earlier exclusions. All ranks and logs are under `work/codex/g7a`.

### Scope

[F] All seven partials from §54 have additional C++ paths. The original
handoffs at `A017D8` (pending action), `AA5DCC` and `AA6224` (positioning)
and `BCBFC8` (replay) now have handlers. The replay dispatcher covers 15
known destinations and defers unknown ones with the frame intact. The older `A14020`
and `A2C060` also cover their remaining explicit handoffs. See GAME_AI
§16.22 and GAME_ANIM_MAP §12 for fields and decisions.

| Extended PC | New work | Remaining overlay work |
|---|---|---|
| 9F9150 | Chaser and receiver checks, height and facing | Trajectory sampling at 9F96C0 |
| A663B0 | Reject distant samples and compare both chasers | Contact search at A66514 or A66518 |
| A8C2B0 | Resolve a receiver or reuse kind 8 | Uncached aim at A8C3FC, pass and clip table at A8C4EC |
| AAC150 | Pace, two clips and angle checks | Special clips at AAC3AC, AAC78C, AAC824 and rival cases at AAD0E4 |
| 908560 | Twenty tactical modes and two squad adjustments | Other modes at 9086A4 |
| A02250 | Four action policies, including clip 46 transitions | Other policies and specialised reception paths |
| AAE520 | Running, turn and plant transitions | Interception search at AAED54 |
| AEA150 | Opponent selection and difficulty tests | Selected cases at AEA59C, projection and alternatives at AEAA70, AEAB14, AEAC40 |
| B13270 | Compute the two trap bearings | Motion search from B13810 |
| BC44F0 | Score flags and expiry clocks | Detailed expiry rules from BC4920 |

[F] Eleven other earlier partials were left unchanged. Their initial
self and inclusive counts are in `partials-h18.tsv` beside those of the
fifteen revisited entries. The ten new entries include the first eight
by h18 self time and two shared animation leaves. `C83110` compares
the requested label against a marker's cached keys. `C85950` positions
the label inside the viewport. `C72D00` checks four independent visibility
flags. Bit zero at panel +28 suppresses one extra identity element.

### Verification

[F] The first long human comparison exposed sixteen EE hash mismatches
with unchanged scene files. A temporary focused check found the missed
target update at `AA5F94` in `AA5D60`. Both intermediate `i17` matches
then passed with `all`. Two other differential checks caught the high
product word in a1 on an early rejection by `B04740` and the polarity of
the visibility bit at `C72F00`. The table uses the corrected build only.

[F] `i24` is the release headless build with sibling-call optimisation
disabled on `rewrite.cpp` only, to retain the slot frames for sampling.
The 25-entry selection and `all` each matched both references byte for
byte with no exclusions. The human match had 639 hashes and 26 scenes
through vb32000, CPU 1239 hashes and 35 scenes through vb62000. The
registry has 801 slots and **800 distinct active addresses**. The two
names at `9E1C90` share an address as before. Selected and full runs
agree on the counters of all 25 entries.

[F] Through vb4800 the combined window matched on all 29409 whole-RAM
comparisons, including 424 matched stops. At `A8C2B0` all 13 comparisons
stopped at the window limit. Longer matches covered 1080 calls on the
human pad and 657 on CPU. The checks do not prove every branch.

[F] New entries are ordered by filtered h18 self rank. The remaining
rows are previously active entries. Rank and sample pairs are self /
inclusive. Inclusive samples can overlap across functions. Done counts
exclude scheduler exits (7324 human, 7765 CPU) and declines (138 human,
47 CPU, all at `A02250`). A completed call can include translated code.
Stops count matching stops inside the differential window.

| PC | Function | Scope | h18 rank | Clean | h18 | i24 | i24 C++ / EE | CPU calls / done | Human calls / done | Identical | Stops |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `A06F90` | `Pes6Player_ChooseBallAction` | full | 1 / 19 | 10 / 19 | 18 / 23 | 6 / 9 | 6 / 0 | 48454/48454 | 29688/29688 | 21 | 0 |
| `C83110` | `Pes6Hud_UpdateMarkerLabel` | full | 2 / 26 | 7 / 11 | 14 / 17 | 1 / 4 | 1 / 0 | 45590/45590 | 22656/22656 | 523 | 0 |
| `2871C0` | `Pes6Ball_GetRenderPosition` | full | 3 / 40 | 5 / 7 | 12 / 14 | 6 / 8 | 6 / 0 | 382190/382189 | 195076/195074 | 3806 | 0 |
| `C85950` | `Pes6Hud_LayoutMarkerLabel` | full | 4 / 48 | 8 / 9 | 12 / 12 | 2 / 4 | 2 / 0 | 45622/45622 | 22672/22672 | 536 | 0 |
| `A9E2C0` | `Pes6Player_AssignBallContestResponse` | full | 5 / 22 | 8 / 11 | 11 / 19 | 7 / 8 | 7 / 0 | 21955/21953 | 16205/16204 | 199 | 28 |
| `B04740` | `Pes6Player_TryLateralContact802` | full | 6 / 34 | 3 / 4 | 11 / 15 | 0 / 6 | 0 / 0 | 7763/7763 | 5091/5091 | 93 | 0 |
| `A10C50` | `Pes6Player_TryEnterBallContest` | full | 7 / 43 | 5 / 6 | 11 / 13 | 3 / 5 | 3 / 0 | 12035/12035 | 7013/7013 | 101 | 0 |
| `C72D00` | `Pes6Hud_RefreshPlayerPanelElements` | full | 8 / 58 | 12 / 12 | 11 / 11 | 3 / 3 | 3 / 0 | 109500/109500 | 55504/55504 | 1086 | 0 |
| `131B60` | `Pes6Anim_ScaleClipTime` | full | 23 / 80 | 4 / 4 | 8 / 8 | 2 / 2 | 2 / 0 | 330888/330888 | 189911/189911 | 3833 | 0 |
| `208310` | `Pes6Anim_GetMotionDescriptor` | full | 24 / 81 | 3 / 3 | 8 / 8 | 8 / 8 | 8 / 0 | 1567505/1567505 | 887972/887972 | 15305 | 0 |
| `908560` | `Pes6Ai_UpdateFreeRunLevel` | extended | — | 11 / 23 | 10 / 19 | 7 / 19 | 4 / 3 | 50667/50663 | 27756/27754 | 518 | 67 |
| `9F9150` | `Pes6Player_TryReceiveAction` | extended | — | 6 / 8 | 1 / 2 | 3 / 11 | 0 / 3 | 4129/4128 | 3187/3187 | 72 | 2 |
| `A01560` | `Pes6Player_CheckPendingAction` | completed | — | 4 / 5 | 0 / 0 | 2 / 99 | 1 / 1 | 24176/24174 | 18459/18459 | 275 | 2 |
| `A02250` | `Pes6Player_TestActionChange` | extended | — | 14 / 94 | 12 / 65 | 23 / 195 | 7 / 16 | 50926/43527 | 31587/24353 | 680 | 55 |
| `A14020` | `Pes6Player_TestBallApproachReadiness` | completed | — | 12 / 15 | 11 / 14 | 6 / 6 | 6 / 0 | 26276/26275 | 18394/18394 | 177 | 0 |
| `A2C060` | `Pes6Player_TryChaseTransition` | completed | — | 8 / 39 | 15 / 60 | 1 / 34 | 1 / 0 | 17568/17222 | 8498/8305 | 177 | 14 |
| `A663B0` | `Pes6Player_PredictPassContact` | extended | — | 2 / 7 | 0 / 0 | 7 / 29 | 0 / 7 | 979/979 | 1293/1293 | 12 | 9 |
| `A8C2B0` | `Pes6Player_StartPassMotion` | extended | — | 1 / 19 | 1 / 4 | 5 / 111 | 0 / 5 | 657/656 | 1080/1080 | 13 | 13 |
| `AA5D60` | `Pes6Player_UpdatePositioningSteps` | completed | — | 1 / 10 | 9 / 26 | 4 / 18 | 4 / 0 | 25970/25963 | 12319/12316 | 259 | 139 |
| `AAC150` | `Pes6Player_TryContestedApproach` | extended | — | 12 / 20 | 7 / 13 | 6 / 10 | 4 / 2 | 37264/37264 | 23708/23707 | 230 | 0 |
| `AAE520` | `Pes6Player_SteerToBallIntercept` | extended | — | 6 / 25 | 14 / 38 | 8 / 36 | 2 / 6 | 18359/18355 | 13206/13205 | 177 | 65 |
| `AEA150` | `Pes6Player_TrySlideTackle` | extended | — | 13 / 37 | 13 / 36 | 6 / 14 | 3 / 3 | 30111/30109 | 18829/18829 | 271 | 8 |
| `B13270` | `Pes6Player_TryStartTrap` | extended | — | 14 / 46 | 8 / 28 | 3 / 46 | 2 / 1 | 8147/8147 | 6704/6703 | 127 | 22 |
| `BC44F0` | `Pes6Match_EvaluateEndZones` | extended | — | 15 / 30 | 9 / 19 | 6 / 16 | 5 / 1 | 34987/34987 | 19565/19565 | 406 | 0 |
| `BCBFA0` | `Pes6Replay_UpdateHighlightSequence` | completed | — | 6 / 7 | 4 / 4 | 4 / 5 | 4 / 0 | 54752/54710 | 27750/27726 | 512 | 0 |
| **New** | 10 PCs | 10 full | — | 65 / — | 116 / — | 38 / — | 38 / 0 | 2571502/2571499 | 1431788/1431785 | 25503 | 28 |
| **Existing** | 15 PCs | 5 completed, 10 extended | — | 125 / — | 114 / — | 91 / — | 43 / 48 | 384968/377159 | 232335/224876 | 3906 | 396 |
| **All changes** | 25 PCs | 10 full, 5 completed, 10 extended | — | 190 / — | 230 / — | 129 / — | 81 / 48 | 2956470/2948658 | 1664123/1656661 | 29409 | 424 |

[F] The complete commands and evidence are in `g7a/run.sh`,
`finish.sh`, `audit.txt`, `finalcheck.txt` and `i24.sha256`. The selected
group list is in `groups`. `table.md` links to the rankings.
`remaining-partials.tsv` orders the 21 open entries by final EE self
samples. Those leaves can also follow a scheduler stop.

### Live capture

[F] One live run used `i24`, `all`, `match_cross_long.txt`, basic opponent,
50 Hz and headless presentation with speakers off. Only the test card
copy and the exit limit (vb15500 as in §54) differed from the saved
`prof/clean` environment. Scene 8 began at vb4788. Sampling started
20 s later for 60 s at a nominal 1 ms interval. There was no scene
change. GameThread had 24942 of 37080 active samples, none with exit
frames. The registry matched both deterministic runs in order.

[F] The ten new entries contributed 0.99 self points and 0.21 inclusive
points on the same final sample. Across the two captures the 15 earlier
entries went from 34 C++ / 80 EE self samples to 43 C++ / 48 EE. The
five completed entries went from 18 / 21 to 16 / 1. The single remaining
EE leaf at `A01560` was directly under `EeScheduler::run`. [I] Closing
a known handoff cannot prevent resumption by the scheduler.

[F] **The profile process aborted on exit at vb15500** (SIGABRT, −6).
The diagnostic report places the main thread in `std::mutex::lock` via
`FastRenderer::encodePresentHi` and `GS::latchHostPresentationFrame`,
as in §54, about 128 s after the capture file was complete. Only 598
of 801 final counters survived. The sample uses the full set of initial
registrations. Call counts come from the four completed comparisons.
See `profile-validation.txt`, `exit-share.txt` and `crosscheck.txt` in
`work/codex/g7a`.

[F] PORT_STATUS §8 counts each stack once for inclusive coverage.
Self counts guest and rewrite leaves at active addresses. C++ self
counts attributed rewrite leaves only. The middle column reapplies
the starting catalog to the final sample.

| Measure | h18, 790 | i24, 790 | i24, 800 |
|---|---:|---:|---:|
| Logic self | 2912/3897 (74.72%) | 2879/3832 (75.13%) | 2917/3832 (76.12%) |
| Logic C++ self | 2726/3897 (69.95%) | 2686/3832 (70.09%) | 2724/3832 (71.09%) |
| Logic inclusive | 3865/3897 (99.18%) | 3781/3832 (98.67%) | 3789/3832 (98.88%) |
| Guest self | 3660/12049 (30.38%) | 3649/11549 (31.60%) | 3687/11549 (31.92%) |
| Guest inclusive | 8136/12049 (67.52%) | 7950/11549 (68.84%) | 7958/11549 (68.91%) |
| EE self | 364/8751 (4.16%) | 362/8222 (4.40%) | 362/8222 (4.40%) |
| EE inclusive | 4839/8751 (55.30%) | 4632/8222 (56.34%) | 4633/8222 (56.35%) |
| Under guest incl. runtime | 14407/24350 (59.17%) | 14620/24578 (59.48%) | 14631/24578 (59.53%) |

[F] The two i24 columns apply both catalogs to the same stacks. The 10 new entries account for 38 logic self samples, including 38 C++ leaves. They appear on 49 stacks, 8 without any earlier entry. This comparison cannot isolate changes to existing entries.

[F] Across the separate captures, the changes are +1.40 points for self, +1.13 for C++ self and -0.30 for inclusive coverage. [I] Differences in gameplay and sampling affect the result. These figures measure coverage and do not estimate frame rate.

[F] `logic-after-self.tsv` contains 441 candidates. The first three by self after the earlier exclusions are `AA1110` (17), `996190` (17), `C1E6E0` (15).

[F] `logic-after-inclusive.tsv` contains 441 candidates. The first three by inclusive after the earlier exclusions are `B7A8A0` (129), `BFFA50` (94), `B67060` (39).

## 56. Native variants of active rewrites (Track A round 8)

[F] 23 new variants and the earlier BDB730 experiment share the
existing slots. 800 active addresses, 801 registrations, unchanged
catalogue and order. The top three self counts across h18 and i24 were
285100 (432), 973EC0 (363) and 208210 (197). See
[Native game logic](NATIVE_REWRITES.md#round-8-typed-match-calculations)
for all PCs, contracts, fallbacks and measurements.

* `nativepitch` and `nativeroster` cover geometry, proximity and player
  eligibility. 592,805 identical checks.
* `nativescan` and `nativefields` cover bounded lookups, button mapping,
  timers, rotation keys and packet allocation. 196,124 identical checks.
* `nativeball` and `nativeclip` cover forecasts, the stationary state,
  replay query and actor clocks. 82,142 identical checks.

[F] 871,071 comparisons through vb4800 with windowing, no differences,
611,687 whole-RAM checks and 3,391 matching stops. Each group alone,
the paired groups, the six together and the complete registry were
IDENTICO on both pads. Full files matched c2_crossref (639 hashes and
26 scenes) and wz_default3 (1,239 and 35). The j06 `all` matches counted
31,095,175 / 61,301,516 direct JALs and 2,918,466 / 4,618,447 fallbacks
to the prior entries. The exact slot must still be installed and the
complete cost must fit before the next checkpoint. Keep the dispatch
history and verifier contract. `all,legacy` selects the previous bodies.
All 12 final port profiles passed. Logs under `work/codex/g8a`.

[F] j06 same-binary medians over six trials per selection. Process M
instructions and M cycles per LOGIC tick were 47.075 → 45.810 and
10.435 → 10.060. Per Metal ×2 offscreen vblank they were 116.780 →
115.980 and 34.945 → 36.305. Each set of 12 had identical scenes and
final EE, SPR and IOP. An extra run with the asynchronous presenter on
differed in final EE between two legacy controls. See NATIVE_REWRITES for
the separate series and limits.

[F] j05 human pad, 60 s at 1 ms. The 24 addresses accounted for 716 of
3,542 logic leaves (20.21%). All active addresses covered 2,749 self
(77.61%) and 3,501 inclusive (98.84%). The three new units accounted for
0.48% self and 3.39% inclusive on the active game thread. The process
exited normally at vb15500. [I] Lower instruction counts support inclusion
in `all`. There is no demonstrated gain in rendered frame rate. The app
default remains a separate decision.

## 57. Moving ball forecasts (Track A round 9)

[F] In j06 the previous integrator still ran 1,479,365 / 2,202,269
rolling and 989,758 / 1,554,066 airborne predictions (human / CPU).
The airborne counts include bounces. These are counts of steps, not kicks.

`PES6_REWRITE=nativeforecast` selects 285100, four established helpers
and three new functions. `all` includes the group. `all,legacy` leaves
the three new entries translated and restores the old implementations.
The same selector works with `PES6_REWRITE_VERIFY`. The old `nativeball`
group alone retains the stationary path. No application defaults changed.

### Contract

* `nativeforecast` extends the existing 285100 slot. The live tick,
  replay, contacts, bounces and unexpected argument layouts keep the
  previous code. A8 still handles a stationary ball. The 284EA0 caller
  passes addresses inside the 32-byte sample at ball +1440 (hex).
  The sample holds spin, speed and vertical velocity at +0/+4/+8,
  curl and direction at +12/+14, state at +15, heading at +16 and
  x/y/z at +20/+24/+28 (decimal). Preserve the two padding bytes.
  Reject overlap with tables, globals or stack. Read the current
  coefficients, wind and table entries on every step.
* On grass, exchange spin and speed, advance x/z, set y to −28, clear
  curl, apply rolling resistance and drag, then stop below speed 256.
  Keep vertical velocity and the fractional step. When airborne, apply
  curl before the projections. Wind acts at y < −64. The contact test
  includes a quarter tick of downward travel. Apply lift and gravity
  before combining the speeds for drag. All float operations follow the
  guest rounding order. Keep the signed low product before each shift.
* Eleven loop edges and three calls cost 376 cycles on grass. Flight
  takes 384 without wind, 424 with wind or 456 with a reflected bearing.
  Check the complete budget and each installed target before writing.
  Restore the 528-byte frame's spills, the local vector, the wind return
  address below the frame and the wind step at +192 (decimal) when used.
  Keep the dispatch order, FCR31, accumulator, HI/LO and all scratch
  lanes. The ordinary verifier stays unchanged.
* The three new entries are 2953D0 (wind direction via 1CD6B0, 16-byte
  frame), 295540 (strength in f0) and 1CD9E0 (square root of f12 in f0).
  The prediction also uses 2DCA30 and BBB990/BBB9C0. The forecast and
  pitch calculations share one translation unit to reuse the existing
  table projection and octant calculation.

[F] `python3 -B tools/rewrite_roster_bench.py --forecast-test` uses
synthetic RAM and linked recompiled functions. It checks the context,
dispatch history, cost, sample and stack on each step, the entire RAM
periodically and at the end. Separate calls check scratch values even
when the parent would overwrite them. Rejection cases include exact
deadlines, pending work, aliasing, a replaced callee, a modified branch
table, replay and a possible bounce.

### Tests

[F] The explicit group ran on k02 through vb4800 with
`PES6_REWRITE_VERIFY=nativeforecast` and `PES6_REWRITE_VERIFY_WINDOW=1`.
All eight entries had comparisons. 518,073 identical, 123,968 whole-RAM
checks, zero differences. No simultaneous stops were compared. All
81,510 completed comparisons of 285100 checked the whole RAM. The direct
edges included 12,807 roots and 6,291 wind calculations. The gate skipped
6,923 entries and the adapter declined 1,243 before writing.

[F] The standalone fixture passed 10,608 rolling and 10,672 airborne
steps, plus 6,144 individual calls to the three helpers. The old and new
adapters were also timed with the aistudy objects on synthetic RAM.
Nine alternating pairs of 250,000 calls after one warm-up pair, including
the same input setup, gave these medians in ns per step.

| Path | Previous | With forecast |
|---|---:|---:|
| Stationary through the adapter | 127.22 | 137.46 |
| Rolling | 836.27 | 196.32 |
| Airborne | 830.94 | 248.97 |
| Airborne with wind | 1,175.03 | 349.69 |

[F] j06 made 8,547,927 stationary calls directly from 284EA0 across the
two full matches. These avoid the slower stationary adapter. The
remaining 45,522 went through the 285100 entry.

[F] Both the standalone group on k02 and `all` on k05 matched both
full LOGIC references with `cmp` on statehash.txt and scenes.txt.
The human pad had 639 hashes and 26 scenes through vb32000, CPU had
1,239 and 35 through vb62000. All eight entries completed calls on
both pads. The registry has 804 entries at 803 addresses including
the historical second registration at 9E1C90.

| 285100 in full matches | Human | CPU |
|---|---:|---:|
| [F] Calls | 5,155,397 | 9,958,270 |
| [F] j06 fallbacks | 2,562,318 | 3,957,900 |
| [F] k05 fallbacks | 220,433 | 400,883 |
| [I] Native stationary steps | 2,593,079 | 6,000,370 |
| [I] Native rolling steps | 1,438,648 | 2,141,425 |
| [I] Native airborne steps | 903,237 | 1,415,592 |
| [I] Of which with wind | 560,954 | 850,619 |

[I] Count one root per flight, one wind speed per windy flight, one
projection pair per moving step and a second pair for wind. These
account for 5,898,902 moving steps. [F] The old integrator ran 90.47%
less often. Across the entire registry, direct calls rose from
92,396,691 to 119,531,365.

[F] The extra counter check in `rewrite_audit.py --all` flags a one-call
difference on CPU. 1CD6B0 had 25,624,226 calls standalone and 25,624,227
in `all`, with 30 resumptions each. A8 j03 standalone and j06 `all` have
exactly the same counts. For all 801 historical entries, comparing k05
`all` to j06 `all` changes only the 17A3C0 resumption counts (+4/+9).
These are the calls missing an outcome at exit in j06. All 804 k05
entries balance on both pads.

[F] All 12 k05 port checks passed with `PES6_REWRITE=all` using the
official references and a private output directory. Independent `cmp`
confirmed all 30 files. All ten EE runs joined before the 804 final
reports. Results are in `work/codex/g9a/port05.log` and
`work/codex/g9a/finalcheck.log`. No app was installed or rebuilt.

### Cost in a match

[F] k03 compares `all` before promotion with `all,nativeforecast` on
the same binary. Two series in opposite order (011001 and 100110)
gave six trials per selection and mode. All 12 scene logs and final
EE/SPR/IOP hashes agreed within each mode. Medians for the process
per vblank and elapsed time per window follow.

| Window | M instructions | M cycles | Seconds |
|---|---:|---:|---:|
| LOGIC 5000–10000 | 40.995 → 40.705 | 12.505 → 10.820 | 34.65 → 25.05 |
| Metal ×2 offscreen 5000–7000 | 104.595 → 102.495 | 31.470 → 34.605 | 25.65 → 30.20 |

[F] Metal game-thread instructions fell 0.25% and process cycles rose
9.96%. Other emulator jobs ran concurrently. [I] The instruction saving
and coverage support the opt-in registry change. Rendered performance
remains uncertain. Repeat both orders with the machine idle before
drawing a conclusion about frame rate.

### Headless presentation control

[F] The standard aistudy link used an older runtime. A j06 legacy control
with the asynchronous presenter reported 801 final counters and then
aborted on a mutex. k03 links the same game objects as k02 with the
g7b runtime, IOP and raylib archives in a private executable. All six
controls reached vb7000 and exited normally. Both offscreen runs matched
in every hash and all 32 MiB of RAM. With presentation, SPR and IOP
matched but `more` varied from vb150. Two of four runs also differed in
EE RAM from vb4100. Of 82 and 79 changed bytes, 81 and 78 were in the
image at 14FB6C0. Each had one more byte at 151BA0C in the last GS
readback row, also present in the copied image (SPEED §3). The second
EE hash, 7d7c8a1e39328d33, is the one observed with j06 `all,legacy`.
No address was masked in the acceptance runs.

[F] In nine further runs with the GS readback capture enabled, including
two k05 `all` and two k05 `all,legacy`, all 265,216 captured bytes and
the entire EE RAM matched the offscreen control. [I] The sporadic
difference is consistent with the freeze frame. See §58 for the follow-up
with forced Metal batch boundaries.

## 58. Player ordering and model checks (Track A round 10)

### Profile and remaining A9 controls

[F] The 60 s k06 sample at 50 Hz stayed in scene 8. Of 32,770 active
process samples, the leading registered function by self samples was
973EC0 with 255. The 111 translated samples all came through
`Guest::continueInOriginal`. Its only call site in the native function
is the sort at 9741D0. Both 1420F0 and 1423D0 fell through to the
translator on all 199,434 calls each. Their fixed checkpoint limits of
2,000 and 3,000 cannot fit between probes spaced 1,024 checkpoints apart.

[F] The k05 `rewrite_check.sh` pair matched on base, user and wide.
Both the run without rewrites and the one with `all` also matched the
official files. The check used private run directories and the shared
port lock.

[F] In a private Metal probe the presenter queued a snapshot between
draws 408 and 409 at vb4083. The snapshot path calls `submit(false)`.
With presentation off, a single extra submission in that interval
reproduced both EE variants from §57. The offsets below count queued
operations immediately before the extra submission. Comparisons cover
all 32 MiB at vb7000 and all 139 EE, SPR and IOP records per run.

| Submission | Matching A9 run | Bytes different from offscreen | Bytes different from matched run |
|---|---|---:|---:|
| None | Offscreen control | 0 | 0 |
| After 234 operations | joined/3, also the A8 EE hash | 79 | 0 |
| After 400 operations | joined/2 | 82 | 0 |

[F] In the two comparisons with a presented run, `more` differed at
137 of 139 records. The offscreen control matched all fields. Submitting
after 814 operations, just before draw 409, matched the control through
vb4200. [I] The position of the batch boundary suffices to explain the
observed EE variants. The exact GPU operation and the original thread
interleavings remain unknown. No renderer change or hash exclusion.

### Player lists

[F] `nativeorder` extends the existing native 973EC0 slot. The atomic
sort remains in place. If it cannot fit, `game_native_order.cpp` uses
two local ID lists and the player's 23 unsigned squares (GAME_AI §16.23).
It bounds groups of up to 16 backward edges, charges only those taken
and publishes the current list and scratch registers before a possible
stop. The original loop remains available for an unexpected frame or
malformed list and for resumption after a scheduler stop.

[F] `python3 -B tools/rewrite_roster_bench.py --budget-test` compares
5,579 synthetic orders with the translated entry at 9741D0. It covers
702 swap stops, 1,868 pair stops, 633 pass stops, 36 team stops and
2,340 returns, plus two invalid lists declined without mutation. It
also checks the internal branch PC. The two branches with empty delay
slots retain the last nonempty one, 9741E0 or 974258.

[F] A direct comparison at that continuation used 256 synthetic lists,
65,536 calls per trial and four measured trials per side. Median thread
CPU time in ns per call fell from 2,577 to 447 for a complete sort,
1,114 to 287 over mixed deadlines and 65.6 to 57.0 at the first edge.
The measurement includes fixture setup and excludes the preceding
atomic sort attempt.

### Realtime model limits

[F] `nativemodel` selects the two existing C++ bodies in `game_cull.cpp`.
For 1420F0 the rigid case needs at most ten checkpoints. A skinned
model needs three getters and at most 13 checkpoints per bone (one
getter, four for the multiply, seven corner edges and one loop edge).
For 1423D0 allow 14 for the prologue, five per matrix and the existing
66-checkpoint getter bound when the camera is dirty. Unexpected counts
retain the old limits. The cycle deadline and actual charges are unchanged.
The budget fixture checks 2,119 model cases including the last allowed
probe, a cycle deadline and the first disallowed probe where applicable.

### Verification

[F] Separate LOGIC windows at vb4800 compared 10,012 orders through
the parent 973EC0, 16,181 culls and 14,539 matrix builds. All 40,732
matched. All 10,012 parent comparisons used whole RAM. Of 2,946 common
stops, 2,413 were in the new loop. With both selectors in `all` and
the same three PCs under verification, 10,012 + 16,184 + 14,387 =
40,583 comparisons matched. These windows test the two implementations
at scheduler boundaries. Full match results are compared separately.

[F] The extra vb9000 test used `PS2X_REALTIME=1` and the human LOGIC
pad. The control explicitly selected 1420F0 and 1423D0 on the same
binary. Their original limits skipped all 137,403 calls each. With
`nativemodel`, 127,629 culls and 109,414 matrix calls were checked
against the translation. No discrepancies or bound violations. These
two verifier runs retained the original results and matched on 179
state hashes and 26 scene records. The verifier measured 1,324 → 1,466
ns per cull and 2,927 → 2,681 ns per matrix build. [I] The timings
point in different directions. They do not establish an FPS change.

[F] Both standalone selections matched `c2_crossref` through vb32000
and `wz_default3` through vb62000. Each pair covered 639 + 1,239 full
state hashes and 26 + 35 scene records, compared byte for byte.

| LOGIC path | Human calls / rewritten | CPU calls / rewritten |
|---|---:|---:|
| 973EC0 | 677,199 / 677,100 | 1,311,938 / 1,311,749 |
| 1420F0 | 715,428 / 681,139 | 1,326,548 / 1,272,039 |
| 1423D0 | 715,428 / 611,475 | 1,326,548 / 1,132,769 |

[F] Within 973EC0 the continuation completed 164,248 / 315,201 times,
stopped 78 / 141 times and never declined. The LOGIC model runs
exercise the same C++ bodies with realtime probes disabled.

[F] A third realtime run used the new model bodies directly. Its
127,629 culls and 109,414 matrix builds ran in C++, with zero declines.
All 179 hashes and 26 scene records matched the legacy budget control.

[F] The two full `all` matches also passed. All 804 end counter tuples
(calls, rewritten, declined, gate and resumed) matched A9 k05 on each
pad. The stricter `rewrite_audit.py --all` comparison of standalone
versus combined runs flagged one extra gate for 1420F0 on the CPU pad
(54,509 → 54,510). That difference first appears in the vb47000 report.
All 56 periodic and final records for this function in the combined
CPU match matched A9. No acceptance file was filtered.

[F] The explicit 1420F0,1423D0 CPU control on A9 matched the same
56 reports on the standalone A10 selection, including the 54,509 gates.
The one-call difference between selections predates A10.

### Return after a scheduler stop

[F] The first 50 Hz run of the combined candidate ended after vb10508
with a missing target at AA32A8. In the native AA3210 wrapper, the
second call passes the delay slot AA32A0 as the instruction address.
The JAL to 9B33A0 is at AA329C. Its saved return address must point to
the load of the caller's return address at AA32A4. An uninterrupted
native call restores that register itself, hiding the error. A stop in
the child instead leaves the guest to resume through the dispatch table.
AA32A4 is in that table and AA32A8 is absent.

[F] Of 4,845 distinct literal target/site pairs in direct calls and
`PES6_CALL`, 4,834 matched the generated JALs for the resident,
game and training_free images. Eleven passed a delay slot. Three are
in inactive bodies (m2 A11DD0, s5 97CD90 and w14 B04290). The first
two PCs have replacement bodies. Those three old bodies remain unused.
The inline `Guest::call` corrects only the eight affected pairs in
active bodies. The translated return labels are listed below.

| Caller | Return labels |
|---|---|
| 940D30, carrier shot | 941110, 941730, 9418A8 |
| A09230, slot identity | A09304 |
| AA3210, side cell | AA32A4 |
| AA3980, turn clip | AA3B7C |
| B863E0, focus | B865F0, B865FC |

[F] The budget test uses the real AA3210 wrapper and translated entry
with a stub for the first child. Deadlines at cycles 8 and 16 stop both
implementations at the same dispatch with identical RAM, registers and
branch PC. A 50 Hz rerun with just the AA3210 repair completed vb15500.
It recorded one resumption in 1,390 calls to AA3210. [I] The interrupted
call in the first run explains why the full LOGIC matches, with zero
resumptions there, did not expose the failure.

[F] For each of the eight JALs the test also forces the next dispatch
to stop at cycle 8, both with the original JAL address and with its
delay slot. It checks the callee PC, branch PC, clock, return address
and membership of the return label in the correct translated function.

[F] The final five-PC verification window at vb4800 compared 307 calls
on full RAM and matched 75 common stops. Neither 940D30 nor B863E0
ran in that window. Extending it to vb7000 gave the following results.
Both windows had zero differences. A separate 940D30 check through
vb11500 matched 11 of 11 calls on full RAM with five common stops.

| Caller | Calls | Full RAM identical | Common stops |
|---|---:|---:|---:|
| 940D30 | 1 | 1 | 1 |
| A09230 | 134 | 123 | 0 |
| AA3210 | 881 | 817 | 10 |
| AA3980 | 371 | 349 | 187 |
| B863E0 | 2,791 | 2,592 | 92 |

[F] A fresh `all` window with all eight PCs selected for verification
matched 40,974 comparisons at vb4800, including 11,289 full RAM
comparisons and 3,037 common stops. The two inactive PCs in that
window were the same as in the five-PC check. The tests of individual
return labels are separate from coverage in live matches.

[F] Both complete five-PC LOGIC matches and the two final `all`
matches were identical to the references. For the five entries the
strict audit matched the final counters between selections, with 3,892
identical comparisons using one window per address. The five-PC run
completed all 29 human and 40 CPU calls to 940D30. AA3980 resumed once
on the human pad and B863E0 once on CPU. The final `all` runs retained
the same 804 end records per pad as A9, including the gate count
discussed above.

### Live check

[F] The final 50 Hz headless run used presentation, speakers off and
the basic AI. It reached vb15500 with 804 complete records after a
60 s sample in scene 8. AA3210 resumed four times in 1,697 calls and
AA3980 twice in 883. The ordering continuation completed 25,436 sorts
and stopped 43 times without declining. Of 187,489 calls per model
function, 180,909 culls and 153,515 matrix builds ran in C++.

[F] Counting the translated 973EC0 symbol directly in active GameThread
leaf samples gave 111 of 23,094 in A9, 7 of 23,915 with the first return
repair and 0 of 21,101 in the final run. The latter still includes
samples in the native `distances` and `continuePlayerOrder` functions.
[I] This is consistent with the new continuation removing most of the
translated sort work. The live matches and concurrent load differed.
These coverage checks cannot establish an FPS change.

### Reference profiles

[F] The first final-candidate `port_check` returned DIVERSO. Eleven
profiles passed. In `user` the only difference in 30 compared files
was the `more` field at vb2650. The next sample matched. All 102 EE,
SPR and IOP hashes, pictures and scenes matched. A fresh `user` run
on the same executable and settings returned IDENTICO on all three
files, including the original full state hash. This gives a clean
comparison on each of the 12 profiles across two invocations.

[F] The first difference was in menu scene 4. The game image was
activated between vb3900 and vb3950. The 173 periodic rewrite records
through vb4000 were identical across A9, the initial A10 build with
both groups enabled, the final build and its repeat. None of the eight
affected PCs had been called by then. [I] The isolated difference is
consistent with the asynchronous VIF1, VU1 and GS worker in this
profile (GS_OFF §14.6). Its exact cause is unconfirmed.

[F] A separate `rewrite_check.sh` pair on the final executable passed
`user`, `base` and `wide`. The two sides used fresh private directories,
with rewrites disabled and with `PES6_REWRITE=all`. All files also matched
the official references, including the full `user` hash at vb2650.
