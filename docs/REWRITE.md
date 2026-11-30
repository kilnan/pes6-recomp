# Fase 4: il codice riscritto, un pezzo alla volta (avviata 30/11)

Le funzioni tradotte automaticamente dal ricompilatore (`work/gen`, `func_XXXXXXXX`) vengono sostituite, una alla
volta, da C++ scritto a mano, con nomi e tipi veri (`recomp/runtime/pes6_game_types.h`). Ogni sostituzione è
opt-in e viene verificata contro l'originale sullo stesso stato. Questo documento è il metodo, da seguire in serie
nelle prossime sessioni, più lo stato del primo gruppo e la lista dei prossimi.

Codice:
- `recomp/game/rewrite.h`, `rewrite.cpp`: registro, interruttori, involucro di sostituzione, confronto differenziale;
- `recomp/game/ps2_math.h`: l'aritmetica della PS2 come la fa il codice ricompilato (FPU, VU0, routine SDK pure);
- `recomp/game/game_camera.cpp`: il primo gruppo (camera e proiezione);
- `recomp/game/game_hud.cpp`: lo stato della partita letto dall'HUD (in `game.ovl`);
- `recomp/game/game_cull.cpp`: il culling dei modelli e delle parti;
- `tools/rewrite_check.sh`: `port_check` su una build e un riferimento privati.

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

Anche `branch_pc` e `in_delay_slot` (stato interno del codice ricompilato, non visibile al gioco) sono nel confronto:
le riscritture li impostano come l'originale, costa una riga.

## 2. L'infrastruttura

### 2.1 Sostituzione (`PES6_REWRITE=<lista>`)

`installRewrites` (primo passo di `installOverrides`, `pes6_overrides.cpp`) sostituisce le funzioni scelte con
`runtime.replaceFunction`, tenendo l'originale da `lookupFunction`. Essendo installate per prime, tutti gli altri
involucri (16:9 di `pes6_camera.cpp`, sonde, HUD) stanno sopra e funzionano invariati. Lista: `all`, un gruppo
(`camera`) o indirizzi esadecimali (`PES6_REWRITE=12a110,143040`).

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
- Non coperto dalla partita di prova: punteggio diverso da 0-0, secondo tempo, supplementari, tempo scaduto
  (rami scritti e semplici, ma da verificare con `cpu_vs_cpu.txt`, gol a vb≈21.300).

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

## 11. Prossimi gruppi, in ordine

1. **HUD, il resto**: radar `0xC916B0`, segnalino `0xC82DB0`/`0xC82300` (stesso metodo del §8).
2. **Camera per frame**: `0x1A4150` (`Pes6Camera_UpdateFrame`), `0x1A3940` (CameraWork → modulo), i setter
   `0x129DD0..0x12A0D0`, `0x1AFDD0` (posizione a schermo dei nodi, `+0x1CC`).
3. **Culling, il resto**: `0x142ED0`/`0x1428B0` (copia di `DrawProjection` nel contesto), `0x1839A0` (effetti).
4. **libm** dopo la correzione della mappa delle funzioni (§10).
5. **Liste 2D** (`GAME_2D.md`): `0x1EC140` (render di un layer), `0x1EC650` (ordinamento), `0x1ECAA0` (PrimList).
6. **Dispatcher delle scene** `0x17A3C0` e i task del frame `0x120E80`.
