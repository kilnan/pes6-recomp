# L'AI dei giocatori (fase 4, 1/12; binario di studio dal 5/12: §6-§10, stato e prossimo pezzo al §10)

Terzo blocco della logica di gioco dopo la palla (`docs/GAME_BALL.md`) e il controllo dei giocatori
(`docs/GAME_PLAYERS.md`). Qui la mappa dell'AI per giocatore e la riscrittura del suo smistatore. Codice:
`recomp/game/game_ai.cpp` (gruppo `ai`), `recomp/game/ai_positioning.cpp` + `ai_positioning.h` (gruppo `aipos`, §7). Fonti: `work/dis/game.dis`, `work/gen/game/raw/func_0096f290_0x96f290.cpp`,
`ext/pes6decomp` (`nonmatching/game/func_0096F290.c`, `func_00983130.c`, `func_00983260.c`, `func_00C6A440.c`,
`src/overlays/game/func_009832C0.c`, `func_00C23BF0.c`). Tutto in `game.ovl`. [F] = verificato (codice + run di
controllo), [I] = dal codice, [?] = aperto.

## 1. Chi chiama l'AI

`0xACFAB0` (la macchina a stati delle azioni, `GAME_PLAYERS.md` §8) per ogni giocatore attivo a ogni tick [F]:
- modo 9 (compagno di un umano: prima +0x24 = 2) e modo 10 (CPU) chiamano `0x96F290` direttamente;
- modo 0 (il battitore di una ripresa): `0x983130(p)` sceglie il "tipo": 1 = AI, 2 = `0x983260(p, 12)` poi AI;
- modo 11 non chiama l'AI (tiene i comandi del tick prima), i modi 1..8 sono i pad.

L'AI non muove il giocatore: scrive **l'intento** (decisione +0x1DD, sottopasso +0x1DE, comandi +0xB0/+0xB4, +0x74/+0x78) che poi il gestore della classe d'azione (+0x16) esegue, come per un umano (`GAME_PLAYERS.md` §7).

## 2. La decisione: +0x1DD / +0x1DE [I]

Ogni giocatore CPU ha una **decisione** corrente, il byte +0x1DD (0..55, 0 = nessuna), con un sottopasso +0x1DE.
- `0x9832C0(p, d)` la imposta (+0x1DD = d, +0x1DE = 0, poi `0x9143D0(p, 0, 1)`) [F: C identico];
- `0x983260(p, d)` lo stesso solo se cambia;
- `0xC6A440(p)` la sceglie quando è 0 (dal codice: 1, 3, 8, 36);
- 55 = l'AI non fa niente (il gestore della decisione ha il controllo esclusivo).

Tabella di salto `0xCA9DF0` (56 voci) [F: letta dalla RAM e confrontata]: decisione → comportamento (tutti `f(p)`):

| Decisioni | Comportamento |
|---|---|
| 0, 21, 30, 35, 38, 42, 48, 50, 54, ≥ 56 | `0x9832C0(p, 0)`: azzerata |
| 1..7 | `0xC69BB0`, `0xC68E00`, `0xC68BF0`, `0xC68B80`, `0xC68AF0`, `0xC68AA0`, `0xC65990` |
| 8..20 | `0xC66F20`, `0xC679C0`, `0xC67AE0`, `0xC677D0`, `0xC661A0`, `0xC65E50`, `0xC666C0`, `0xC64D40`, `0xC64B50`, `0xC63BD0`, `0xC61260`, `0xC63120`, `0xC62C50` |
| 22..29 | `0xC642D0`, `0xC66810`, `0xC67520`, `0xC67430`, `0xC67230`, `0xC648C0`, `0xC61CD0`, `0xC62630` |
| 31..34 | `0xC624F0`, `0xC60F70`, `0xC5FEF0`, `0xC603E0` |
| 36, 37, 39, 40, 41 | `0x98D350`, `0x98BE90`, `0x98C460`, `0x98BF30`, `0x98B5B0` |
| 43, 44 / 45, 46, 47 / 49 | `0x98CCF0` / `0x98BB00`, `0x98D930`, `0x98E4F0` / `0x98DCD0` |
| 51, 52, 53 | `0x98B050`, `0xC61C50`, `0x98CF40` |
| 55 | niente |

I comportamenti `0xC5FEF0..0xC69BB0` e `0x98B050..0x98E4F0` sono ancora da leggere uno per uno (prossimo passo, §5).

## 3. `0x96F290`: un tick di AI, in ordine [F]

1. **le palle ferme della coppia del lato** (`0x591E4F + 2·lato`, i due giocatori designati per le riprese): il primo
   esegue `0x953400` (preparazione, 3.632 byte) e `0x944A50` (esecuzione, 3.664 byte); il secondo, fuori dalla classe
   d'azione 7 e a meno di 0x400 (+0x114, una distanza), solo `0x953400`;
2. decisione 55, classi 53 e 253: fine. Fuori dalle classi 16, 21, 7, 43 e dalle riprese 2 e 7 (`0x591F24`):
   `0x90BA30(p)` e +0x201 = 4;
3. i comandi +0xB0 e +0xB4 azzerati (l'AI li riscrive); `0x96B070(p)` (912 byte): 2 = fine, 1 = `0xC23BF0` (azzera
   le voci di `0xCB52A0 + 0x6BC` di questo giocatore, 22 × 0x40), altrimenti nella classe 7 (palla al piede)
   `0x90B2F0(p, 255)`; poi i tre "canali" `0x9143D0(p, 1, 0)`, `(p, 0, 0)` e, salvo decisione 39, `(p, 3, 0)`;
4. **il posizionamento a turno**: se `0xA07B40()` (gioco in corso) e id % n = `0x591DC4` % n (n = `0x5926F2`, un
   giocatore su n per tick; `0x591DC4` un contatore [?]): `0x912D50(p, 0)` o, se il flag di squadra
   `0x591E67 + squadra` è acceso, `0x912530(p, 0)`; poi +0x74/+0x78 = `0xCB531C`/`0xCB5320` (due float scritti dal posizionamento: probabile punto d'arrivo [?]);
5. classe 7 (palla al piede): `0xC23AA0(p)` può prendere il controllo (≠ 0 = fine); decisione 0: `0xC6A440(p)` ne
   sceglie una;
6. il comportamento della decisione dalla tabella del §2.

## 4. Riscrittura e verifica

`0x96F290` `Pes6Ai_PlayerTick`, riprendibile, `wholeRam`: ogni chiamata attraverso la tabella, i 7 salti all'indietro
come checkpoint veri, la tabella `0xCA9DF0` letta dalla RAM (Declined se una voce non è nota), `div`/`divu` del passo 4
con la semantica del codice generato (divisore 0: il dividendo in HI). Verifica e numeri: `docs/REWRITE.md` §26.

## 5. Prossimi passi

Superato dal binario di studio (§6-§10): lo stato e il prossimo pezzo sono al §10.

## 6. Il binario di studio (5/12): capire il "cervello" per l'approccio ibrido

Scopo (richiesta del capo progetto): poter migliorare/personalizzare l'AI dei compagni tenendo l'AI originale e
sostituendo o tarando un pezzo alla volta (terzini che sovrappongono di più, punta che attacca la profondità, linea più
alta, pressing a comando). Per ogni pezzo: (1) cosa fa in termini di gioco, con i dati che legge e scrive; (2)
riscrittura **leggibile** (nomi, tipi, struct, costanti con nome) ma bit per bit identica, verificata con il confronto
differenziale su una partita CPU contro CPU intera e registrata dietro `PES6_REWRITE`; (3) i punti di taratura e di
sostituzione per una mod. Ordine: posizionamento senza palla (§7), scelta della decisione `0xC6A440` (§8), comportamenti per
frequenza (§9).

**Dove vive il codice.** Il posizionamento (`0x912530`, `0x912D50` e i loro aiuti `0x904820`, `0x914930`, `0x922120`) non è in `game.ovl` (il punto di formazione `0x9E20D0` sì) ma nell'overlay dello slot 5
(`0x8F6000`) che il gioco carica dopo l'ingresso e tiene per tutta la partita: nel nostro registro si chiama
`training_free` (nome del modulo nel disco; in partita fa da seconda metà del motore) [F: `activated training_free`
nei log di ogni partita, `GAME_INTERNALS.md` §8.3]. Le riscritture lì dichiarano `image = "training_free"`.
Disassemblato: `mips-linux-gnu-objdump -d -m mips:5900 work/gen/training_free/image.elf`.

**Come è scritta una riscrittura leggibile** (`recomp/game/ai_positioning.cpp`): la logica si legge come il gioco la fa
(campi con nome di `MatchPlayer`, le operazioni float della PS2 di `ps2_math.h` nell'ordine dell'originale, le costanti in
una struct di taratura); ogni chiamata passa dalla tabella, ogni salto all'indietro è un checkpoint vero; a ogni chiamata e
all'uscita i registri sono lasciati come li lascia l'originale, con righe marcate `footprint` che non contengono logica
(`REWRITE.md` §1, §4.4). Le metà alte a 128 bit non cambiano mai in queste funzioni (solo `SET_GPR_*` a 64 bit), quindi
l'impronta è il valore basso dell'ultimo scrittore di ogni registro in ogni tratto fra due chiamate.

## 7. Il posizionamento senza palla

### 7.1 Chi lo chiama [F]

- `0x96F290` (§3 passo 4): a ogni tick un giocatore su n (`0x5926F2`) ha il suo **turno di posizionamento**:
  `0x912D50(p, 0)` o, se il flag di squadra `0x591E67[squadra]` è acceso, `0x912530(p, 0)`; il punto `0xCB531C/20`
  finisce in `+0x74/+0x78` (`homeX/homeZ`), letto poi solo da `0xBE86B0`;
- i comportamenti chiamano `0x912D50` da 19 siti (`0xC60A38..0xC67C24`) e `0x912530` da 10 (`0x98BF94..0x98E5C4`,
  `0xC64C98`, `0xC65054`, `0xC65A44`), di solito con a1 = 1: con a1 = 1 la funzione chiama anche `0x9842D0(p, x, z)`, che scrive il punto di corsa
  `+0x6C/+0x70` (`aimX/aimZ`, quello che il gestore della classe d'azione insegue). **Il punto di posizionamento è quindi
  il "dove stare" condiviso da quasi tutti i comportamenti senza palla.**

### 7.2 Il punto di formazione `0x9E20D0` `Pes6Ai_FormationPoint` (in `game.ovl`) [F: codice + verifica §7.5]

1. **Il punto di riferimento della squadra** (`0xCB5328/0xCB5330[lato]`, "focus"), per ripresa (`0x591F24`, tabella
   `0xCAA950`): 7 (calcio d'inizio, gol, fine tempo) `x = −6732,5·dir`, `z = 0` (un quarto di campo indietro nella
   propria metà); 1-3 (punizioni, rimesse) il punto della ripresa `0x591E58/0x591E60`; 4, 5 e ≥ 8 la palla
   (`+0x10/+0x18`); 6 (angolo) `(±12057, ±2344)` verso l'angolo della palla; 0 (in gioco): un passaggio in corso
   (azione della palla `+0x84` = 1) → il suo arrivo `0x591F1C/0x591F20` (per la squadra senza palla, `0x591E67`, 1536
   più indietro); una palla in aria (`0x591F38 ≠ 32767`) → dove cade `0x591F38/0x591F3C`; la palla ai piedi di un
   giocatore (`0x591E4C`) → lui più `velocità/4 + 1024` lungo la sua direzione `+0x26` (`0xBBB990/0xBBB9C0`: r·sin/cos
   ≫ 12); palla libera → il punto `0x5926E6` tick più avanti della traiettoria prevista della palla (`+0x47C/+0xB7C`).
   In gioco un focus che si è spostato meno di 1536 dall'ultima chiamata di quel lato resta dov'era
   (`0xCB5338/0xCB5340`) [?: effetto in partita da misurare]; sempre tenuto entro `|x| ≤ 13465`, `|z| ≤ 8729`.
2. **La casella di formazione**: per i 10 di movimento (`(id − 2) % 11`) due byte per squadra, profondità
   `0xCB5644 + 20·squadra + i` e larghezza `0xCB564E + 20·squadra + i`, ognuno una casella di una griglia 7 × 15
   (byte = fascia·15 + sotto-posizione): profondità = `0xCAA8E8[b/15] + 0xCAA900[b%15]` (fasce di 3.847 da −13.465,
   passi di 256), larghezza = `0xCAA920[b/15] + 0xCAA930[b%15]` (fasce di 2.494 da −8.729, passi di 166). È la griglia
   dell'editor di formazione.
3. **Il punto**: x scorre fra la profondità della casella (palla nella propria metà) e quella della casella + 40
   (circa 2,7 fasce più avanti: palla nella metà avversaria) in proporzione a `focusX / 13465`; z fra larghezza ± 2048
   in proporzione a `focusZ / 10777`; segni girati per il lato; limiti `|x| ≤ 13337`, `|z| ≤ 8601`. Scrive
   `0xCB531C/0xCB5320`.

In termini di gioco: **la squadra è un blocco che scivola con la palla** (avanti/indietro fino a ~40 m, di lato fino a
±8 m per giocatore), ognuno attorno alla sua casella dell'editor di formazione; il blocco segue dove la palla *sta per
essere* (arrivo del passaggio, punto di caduta, davanti al portatore), non dove è. Taratura (`FormationTuning`, §7.6):
l'escursione in profondità (40 caselle: **quanto la squadra sale e scende**), quella laterale (2048: **quanto stringe
sul lato della palla**), i normalizzatori (13465, 10777), i focus delle riprese, l'anticipo sul portatore (1024),
l'isteresi (1536), i limiti.

### 7.3 `0x912D50` `Pes6Ai_OffBallPoint`: la squadra con la palla [F: codice + verifica §7.5]

Dopo il punto di formazione (in `x` lungo il campo, "avanti" = verso la porta avversaria, `dir` = `+0x14`):
1. **avanti di 2304** (~9 m): `x += 2304·dir`;
2. **verso il riferimento del lato**: `x = lerp(x, 0x591E80[lato], livello·8 %)`, livello = `0x591EEE[squadra]` (0..4,
   un'impostazione di squadra [?: candidata il livello attacco/difesa della tattica]); `0x904820(p, 0)` è sempre falso;
3. **il ritocco di ruolo**: ruolo di formazione `+0x10` 8..40 → tabella `0x92E420` → una di 6 funzioni (`0x976510`,
   `0x978F00`, `0x978910`, `0x9783E0`, `0x977EA0`, `0x975DE0`), fuori tabella `0x975950`; poi `0x922120` [?];
4. **la linea avversaria** (il fuorigioco): parte da `0x591E90[altro lato]`, poi il più avanzato verso la propria porta
   dei 10 di movimento avversari in campo (`0xBDB8B0`) e in movimento (`+0x1C ≠ 0`), ognuno visto in
   `(aimX + 2·posX) / 3` (dove sta e dove va);
5. **la distanza da tenere dietro la linea** (`margine`), per fase di squadra `+0x20D` (scritta dalla decisione di
   squadra `0x989920`): fase 0 → `1024 − 3·a`, 1 → `512 − 3·a`, 4/5 → `256 − 2·a`, le altre `384 − 3·a`, con
   `a` = byte `+0x6A & 0x7F` della rosa (`0x592980`, [2][32] × 0x348) riscalato sopra 20 (`0x288670`: 0..100) [?: quale
   abilità; candidata l'attacco/il senso della posizione]. **Vicino al focus** (entro 4096 in x): margine = `−5·b`
   (`b` = byte `+0x81` riscalato sopra 40) oppure `−1024` se il bit 7 del byte `+0x7B` è acceso [?: un'abilità speciale];
   altri 1024 indietro entro 2048 o se `+0x1D9 ≠ 0`; **256 nell'area avversaria** (`0x98F290`: `dir·x > 9241`,
   `|z| < 5160`). Un margine negativo vuol dire *oltre* la linea: vicino alla palla l'attaccante va a giocarsela;
6. **i limiti**: mai oltre `11769` (46 m dal centro, ~6 m dalla linea di fondo); `x ≤ linea − margine`; **chi è già
   oltre la linea** (`+0x203` = 1): il punto torna a 16 dietro la linea (o 272 dietro di lui se è a meno di 256), poi
   alla linea si aggiunge la velocità x del difensore più arretrato (`0x914930`, `+0xF0`) per gli n tick fino al
   prossimo turno, e z va a metà fra il punto e lui;
7. con a1 = 1: `0x9842D0(p, x, z)` lo manda lì.

In termini di gioco: **è la regola dell'attaccante e della linea**: stare nel blocco di squadra ma non oltre il
penultimo avversario, tanto più dietro quanto più la squadra è in una fase "lunga" (fase 0) e quanto meno il giocatore è
bravo; vicino alla palla attaccare lo spazio oltre la linea; rientrare in gioco subito se si è in fuorigioco,
anticipando dove andrà la linea.

### 7.4 `0x912530` `Pes6Ai_DefensivePoint`: la squadra senza palla [F: codice + verifica §7.5]

Gira quando `0x591E67[squadra]` è acceso (la squadra non ha la palla: è anche il flag con cui `0xC6A440` sceglie la
decisione 36, §8). Dopo il punto di formazione:
1. **verso la propria linea**: `x = lerp(x, 0x591E90[lato], 20 − 5·livello %)` (livello `0x591EEE[squadra]`; dimezzato
   per un giocatore tenuto dalla CPU, `+0x24` = 1, quando `0x591BBC` < 3);
2. **il fattore di ruolo** (tabella `0x92E390`, ruoli 8..40): 8-9 → 36, 10-16 → 26, 17-28 → 22, 29-40 → 18, altri 38;
   **il tempo di stretta** `t` = `0xCB5300 · 0x5926E4/E7/EA` (per ruoli < 10, 10..23, ≥ 24) più un valore di squadra
   (`0x290B80` sui byte `0x5A216F/0x5A2183 + 360·squadra`: da `0x5926DC` o scalato col tick), al massimo 768 tick;
3. **z verso il focus**: se il gioco è nella propria metà (`0x98F7E0`: la propria linea più la palla, diviso 2) e la
   palla è oltre 6732,5 dal centro, il focus z va verso il centro di `(|palla x| − 6732,5)/256` % (/128 oltre 8977, /64
   oltre 9241: più la palla è vicina alla porta, più si chiude al centro); poi `z = lerp(z, focus z, |Δz| / (2048 −
   t) %)`: **più dura la fase difensiva, più la squadra stringe sulla palla**;
4. **la linea scende**: col gioco nella propria metà `x = lerp(x, −13465·dir, fattore/2 %)` (focus oltre 6732,5) o
   `fattore·|focus x|/13465 %`;
5. il ritocco di ruolo (tabella `0x92E310`, ruoli 0..28: 0 → `0x976280`, 1-3 e 6-7 → `0x974B50`, 4-5 → `0x974290`, 8-9 e
   15-16 → `0x974510`, 10-14 → `0x976CA0`, 17-24 → `0x977330`, 25-28 → `0x9777B0`, altri `0x976280`), poi `0x922120`;
6. limiti: `|x| ≤ 11545`; mai oltre l'inizio della linea avversaria `0x591E90[altro lato]`; davanti alla propria linea
   `0xCB530E[lato]` (s16) ritorna verso di lei del `0xCB530B[squadra]` %;
7. con a1 = 1: `0x9842D0`.

I ruoli (`+0x10`) [I]: i gruppi delle tabelle vanno a coppie e a cinquine (8-9, 10-14, 15-16, 17-21, 22-23, 24-28,
29-40): più basso = più arretrato; 15-16 e 22-23 condividono il ritocco d'attacco `0x978910` (candidati: terzini e
esterni, sinistra/destra) [?: da confermare con la formazione di una squadra nota].

### 7.5 Riscrittura e verifica

`recomp/game/ai_positioning.cpp`, gruppo **`aipos`**: `0x9E20D0` `Pes6Ai_FormationPoint` (riprendibile, `wholeRam`,
`image = "game"`; la tabella delle riprese `0xCAA950` letta dalla RAM, Declined se diversa; le due chiamate
`0xBBB990/0xBBB9C0` dalla tabella; i 2 `b` all'indietro come checkpoint; HI/LO dell'ultima `div` come l'originale, i
`mult` per /15 assorbiti); `0x912D50` `Pes6Ai_OffBallPoint`, riprendibile, `wholeRam`, `image = "training_free"`; `0x912530` `Pes6Ai_DefensivePoint` (uguale, le tabelle `0x92E390`/`0x92E310` lette dalla
RAM, 7 salti all'indietro, `mult s0` col suo LO/HI); la tabella dei ruoli `0x92E420` letta dalla RAM (Declined se una voce non è una delle 6
etichette che lo `switch` ricompilato conosce); 9 salti all'indietro (il ciclo dei 10 avversari e 6 `b` all'indietro)
come checkpoint veri. Campi nuovi in `MatchPlayer` (`game_types.h`): `formationRole` +0x10, `aimX/aimZ` +0x6C,
`homeX/homeZ` +0x74, `posX/posY/posZ` +0xE0, `velX` +0xF0, `unk_1D9`, `beyondLine` +0x203, `teamPhase` +0x20D.

**Verifica** (build privata `work/harness-build-aistudy`, `cpu_vs_cpu_full.txt` fino a vb63.000):
- `PES6_REWRITE_VERIFY=aipos` + `PES6_REWRITE_VERIFY_WINDOW=1` (`aist_vfull4`, 25 min): `0x912D50` 31.876 chiamate
  confrontate su 34.451 (1.841 fermate a fine finestra), `0x912530` 46.367 su 50.024 (2.262), `0x9E20D0` 10.394 su
  17.474 chiamate esterne (le altre girano dentro le gambe delle due sopra), tutte su tutta la RAM: **0 differenze** in
  tutte le classi (risultato, registri scratch, pila, tempo, chiamate, non dichiarate), al primo tentativo per tutte e
  tre;
- `PES6_REWRITE=aipos` (`aist_rw`, con `PES6_RANGE_TRACE` per i conteggi del §9): 34.451 + 95.717 + 50.024 chiamate
  riscritte (2 riprese dall'originale a un checkpoint), **`[statehash]` identico al riferimento su tutti i 1.257
  campioni** (`aiapi_ref_full`, `aist_trace1`);
- percorso di default (interruttori spenti): `port_check check patch base` con il binario privato: **IDENTICO**.
Costo: `0x912D50` 12,6 → 8,5 µs per chiamata nella gamba riscritta (con le chiamate), `0x912530` 12,7 → 6,8,
`0x9E20D0` 2,6 → 2,2.

### 7.6 Punti di taratura e di sostituzione (approccio ibrido)

`recomp/game/ai_positioning.h` (valgono solo dove gira la riscrittura: `PES6_REWRITE=aipos` o `all`):
- `pes6::ai::offBallTuning()` → `OffBallTuning`: le costanti dell'originale con il loro significato: `pushForward`
  (2304, quanto avanti rispetto alla formazione), `pullPerLevel` (8 % per livello di squadra), `lineMarginBase[6]` /
  `lineMarginWeight[6]` (la distanza dalla linea per fase e quanto conta l'abilità: **altezza e aggressività della
  linea d'attacco**), `nearFocus`/`veryNearFocus`/`nearFlagMargin`/`nearAttrWeight`/`extraBack`/`inBoxMargin` (**gli
  inserimenti oltre la linea vicino alla palla**: il "taglio in profondità" della punta), `maxDepth` (11769),
  `pastLineSlack`/`pastLineBack`/`stepBackNear`/`stepBack` (rientro dal fuorigioco). Con i valori di default il
  risultato è bit per bit l'originale;
- `pes6::ai::formationTuning()` → `FormationTuning` (`0x9E20D0`): `depthSlideCells` (40: quanto la squadra sale con la
  palla), `lateralShift` (2048: quanto ognuno scivola verso il lato della palla), `focusNormX/Z`, i focus delle riprese
  (`kickoffFocusX`, `cornerFocusX/Z`), `defendingFocusBack` (1536), `carrierLeadBase` (1024), `focusStick` (1536),
  i limiti (`focusMaxX/Z`, `maxX/Z`);
- `pes6::ai::defensiveTuning()` → `DefensiveTuning` (`0x912530`): `pullBase`/`pullPerLevel` (20, 5: quanto la
  squadra senza palla torna verso la propria linea), `roleSqueeze[5]` (36/26/22/18/38: **quanto scende la linea** per
  gruppo di ruoli), `deepZone[3]`/`deepDiv[3]` (la chiusura al centro con la palla vicina alla porta), `goalLineX`,
  `maxX` (11545). La stretta nel tempo (`0xCB5300`, `0x5926E4..`) è un dato della partita, non una costante;
- `pes6::ai::setOffBallHook(fn, user)`: **sostituire il pezzo** lasciando girare il resto dell'AI: `fn(player,
  OffBallPoint&, user)` (chiamato da `0x912D50` e, con `defending = true`, da `0x912530`) riceve quello che l'originale ha calcolato in termini di gioco (fase, vicino al focus, oltre la
  linea, x dopo la formazione, linea, margine, x/z finali) e può cambiare `x/z` prima che il gioco li usi (il chiamante
  li copia in `homeX/homeZ`, `0x9842D0` ci manda il giocatore). Es. "terzino che sovrappone": se ruolo = terzino e la
  squadra è in fase d'attacco, `x = linea − 256·dir`; "linea più alta": `x += 1500·dir` per i ruoli difensivi;
- `PES6_AI_TUNE=push=..,pull=..,margin=..,maxdepth=..,near=..,slide=..,width=..,log=N` (prove senza ricompilare; `log=N` stampa i primi N
  punti `[aipos] id .. phase .. formation .. line .. margin .. -> x,z`). Prova (`aist_tune1`, `PES6_REWRITE=aipos
  PES6_AI_TUNE=push=3500,margin=-300,slide=55`): la partita si separa dal riferimento al primo campione dopo il calcio
  d'inizio (vb6.500) e prosegue senza errori fino a vb12.000 [F]; l'effetto in campo (linea più alta) non è ancora
  misurato con una statistica [?].

**Come si collega all'API (`AI_API.md`, agente API).** Le due vie sono complementari:
- la `Policy` dell'API sostituisce **l'intera decisione** di un giocatore (l'`Intent`: `aimX/aimZ`, comandi, decisione);
  il posizionamento originale gira comunque dentro `0x96F290` ma il suo risultato viene sostituito dall'Intent;
- l'hook di questo binario cambia **un pezzo dentro** l'AI originale (dove stare), lasciando all'originale scelta della
  decisione, comportamenti, esecuzione: è l'approccio ibrido.
Proposta di aggancio (da cablare dall'agente API / dal capo progetto, non fatta qui): un metodo opzionale della
`Policy`, es. `virtual bool adjustOffBall(const Observation&, int team, const ai::OffBallPoint&, float &x, float &z)`,
chiamato dall'host dentro l'hook di `setOffBallHook` per i giocatori delle squadre con quella policy (la squadra da
`MatchPlayer::team`, il lato dall'`Observation`); `ReferencePolicy` non lo implementa (= originale). Così una policy
"ibrida" eredita l'AI del gioco (`PES6_AIAPI_TEAMS=game`) e tocca solo i punti che vuole; lo stesso schema per i
prossimi pezzi (scelta della decisione, singoli comportamenti) con un metodo per pezzo.

## 8. La "scelta della decisione" `0xC6A440`: non è un cervello a punteggi [I, letto]

`0xC6A440` (327 istruzioni, 3 chiamate) gira quando la decisione `+0x1DD` è 0 (`0x96F290` passo 5) e la chiamano anche i
comportamenti quando finiscono. Non ha punteggi, soglie né casualità:
1. **libera il "posto di squadra"** della decisione che finisce: per 20 decisioni (53, 16, 50, 52, 47, 31, 17, 15, 13,
   51, 23, 22, 28, 20, 19, 11, 10, 9, 29, 45) un byte dell'area `0xCB52A4..0xCB5305` tiene l'id del giocatore che
   fa quel compito per la squadra (es. "chi pressa", "chi copre"); se è lui, lo azzera (per la 17 una lista di 4 a
   `0xCB52D4`, per la 15 e la 16 un byte per lato, `0xCB5309`/`0xCB52B0`);
2. azzera la memoria della decisione (`+0x1E0..+0x1F8`, `+0x1CE/+0x1D0`) e chiama `0x90BA30(p)`;
3. **sceglie la decisione di riposo**: ripresa 1 → 2, 2 → 3, 3 → 1 (`0x591F24`); in gioco, squadra con la palla
   (`0x591E67[squadra]` = 0) → **8** (`0xC66F20`: tenere la posizione d'attacco = `0x912D50` + `0x9842D0`, con un
   inserimento `0x9045E0` quando abilità e caso lo dicono: `0xBBB8C0` < 25); squadra senza palla → **36**
   (`0x98D350`: la posizione difensiva = `0x912530`), con `0xC230D0` se la decisione finita era 13, 33, 23, 22 o 18.

**Dove sta allora il "cervello".** Le scelte vere sono distribuite: (a) la decisione di squadra `0x989920` (una volta
per tick e squadra, AI_API.md §2.3): scrive la fase `+0x20D` di ogni giocatore e assegna i posti di squadra
`0xCB52A4..` (chi pressa, chi marca, chi copre: usa i generatori `0x376A9C`/`0x3EA778`); (b) ogni comportamento decide
da sé quando passare a un altro (`0x9832C0`/`0x983260` chiamati dai comportamenti: es. l'8 passa all'inserimento, il 36
al pressing quando riceve il posto). Il prossimo pezzo per capire "chi fa cosa" è quindi `0x989920` (con
`0xC047D0`/`0xC22E20`), non `0xC6A440`.

## 9. Quanto gira ogni pezzo (partita CPU contro CPU intera) [F]

Misurato con `PES6_RANGE_TRACE=8f6000-c9a2c0` (smistamenti per indirizzo d'ingresso) nella run `aist_rw`
(`cpu_vs_cpu_full.txt` fino a vb63.000, `PES6_REWRITE=aipos`: `[statehash]` identico al riferimento, §7.5). Un
comportamento gira una volta per tick per ogni giocatore CPU con quella decisione: **109.916 chiamate di comportamenti**
su 167.415 tick di AI per giocatore (`0x96F290`; il resto: la presa di controllo con la palla `0xC23AA0`, 62.603, e le
riprese).

| Decisione | Comportamento | Chiamate | % | Cosa [I] |
|---|---|---|---|---|
| 37 | `0x98BE90` | 20.073 | 18,3 | senza palla (famiglia `0x98xxxx`) [?] |
| 36 | `0x98D350` | 17.051 | 15,5 | **riposo senza palla**: `0x912530` + `0x9842D0` (§8) |
| 39 | `0x98C460` | 12.784 | 11,6 | senza palla; salta il canale 3 di `0x9143D0` (§3) [?] |
| 4 | `0xC68B80` | 11.613 | 10,6 | [?] |
| 8 | `0xC66F20` | 10.842 | 9,9 | **riposo con la palla**: `0x912D50` + `0x9842D0`, inserimento a caso (§8) |
| 12 | `0xC661A0` | 8.925 | 8,1 | [?] |
| 7 | `0xC65990` | 6.814 | 6,2 | [?] |
| 2 | `0xC68E00` | 6.654 | 6,1 | [?] (2 = riposo dopo la ripresa 1) |
| 41 | `0x98B5B0` | 5.213 | 4,7 | senza palla [?] |
| 14, 29, 9, 3, 31, 53, 51, 20, 15, 10, 28 | | 2.172 .. 370 | 2,0 .. 0,3 | |
| 40, 17, 32, 24, 13, 45, 22, 19, 26 | | 272 .. 10 | < 0,3 | |
| 1, 5, 6, 11, 16, 18, 23, 25, 27, 33, 34, 43, 44, 46, 47, 49, 52 | | 0 | | mai in questa partita |

Il resto dell'AI nella stessa partita: `0x9E20D0` 95.717 (formazione: anche dalle palle ferme), `0x912530` 50.024,
`0x912D50` 34.451, `0x9842D0` 51.624, `0x922120` 84.475; ritocchi di ruolo con la palla `0x976510` 8.044, `0x975DE0`
6.926, `0x9783E0` 6.711, `0x975950` 6.647, `0x978910` 6.123 (`0x978F00` e `0x977EA0`: 0, nessun giocatore con i ruoli
24-28 / 10-14); `0x989920` e `0xBBB260` 41.238 (una per tick e squadra), `0x973CA0` 41.252; `0xC6A440` 4.613;
`0x983260` 152.259, `0x9832C0` 7.682 (i cambi di decisione); i canali `0x9143D0` 844.357; `0x96B070` 163.293; palle
ferme `0x953400` 45.352, `0x944A50` 41.434.

Lettura: i due comportamenti di riposo (36, 8) fanno il 25 %; con 37, 39 e 41 (tutti della famiglia `0x98xxxx`, senza
palla) i comportamenti senza palla sono **oltre il 55 %** delle chiamate. Ordine per i prossimi pezzi: 37, 36, 39, 4, 8,
12.

## 10. Dove siamo e il prossimo pezzo (5/12)

**Fatto e verificato** (gruppo `aipos`, `REWRITE.md` §28): il posizionamento senza palla intero al livello delle tre
funzioni che lo compongono: `0x9E20D0` (formazione e focus), `0x912D50` (con la palla), `0x912530` (senza palla),
riscritte leggibili, bit per bit, con i punti di taratura e l'hook di sostituzione (§7.6). Capito ma non riscritto:
`0xC6A440` (§8: non è il cervello, sceglie solo la decisione di riposo 8 / 36 / riprese).

**Restano dentro il posizionamento** (girano all'originale attraverso la tabella): i ritocchi di ruolo (6 + 7 funzioni:
`0x975950..0x978F00` con la palla, `0x974290..0x9777B0` senza), `0x922120`, `0x9842D0` (il "corri lì": scrive
`aimX/aimZ`), `0x98F7E0`, `0x914930`. I ritocchi di ruolo sono il posto dei comportamenti per ruolo richiesti dal capo
progetto (terzino che sovrappone = il ritocco d'attacco dei ruoli 15-16/22-23 `0x978910`; punta = `0x976510`, ruoli
29-40).

**Prossimo pezzo, in ordine:**
1. `0x989920`, la decisione di squadra (992 istruzioni, una volta per tick e squadra): la fase `+0x20D` che decide il
   margine dalla linea (§7.3), i posti di squadra `0xCB52A4..` (chi pressa, chi marca, chi copre), i generatori casuali;
   leggerla, documentarla, riscriverla come le tre di sopra. Prima lettura [I]: una testa che legge abilità
   (`0x288670` ×5), lo stato di squadra (`0xC047D0`, `0xC22E20`, `0x988E10`/`0x983660`, `0x907960`/`0x907230`/
   `0x906220`, `0x98ED90`) e `0xC301C0`, poi (da `0x98A568`) una catena di ~35 chiamate a funzioni dell'overlay
   `training_free` (`0x904E20..0x921370`: `0x910F70`, `0x911160`, `0x91F050`, `0x90CFA0`, `0x90F4A0`, `0x9193C0`,
   `0x920030`, `0x918780`, `0x91C9C0`, `0x905AE0`, `0x91B030`, `0x918680`..`0x921370`, `0x915120`): con ogni probabilità
   un'assegnazione di compito di squadra ciascuna (il "cervello" vero, distribuito). Contate in `aist_rw`: la catena
   gira ~5.155 volte (contro 41.238 chiamate di `0x989920`: una volta ogni ~8, sotto una condizione da capire), alcune
   ~1.800 (`0x91F050`, `0x90CFA0`, `0x90F4A0`, `0x90D6F0`, `0x9193C0`, `0x920030`), `0x910F70` 4.225, `0x911160`
   2.430; la testa (`0xC047D0`, `0xC22E20`, `0xC301C0`, `0x983660`, `0x984E90`/`0x984AD0`/`0x985350`) a ogni chiamata; infine `0x9A1580`/`0x9A0700`,
   `0xB29E50`/`0xB29350`/`0xB29310`, `0x984E90`/`0x984AD0`/`0x985350`. Da contare per funzione e da leggere una alla
   volta;
2. i comportamenti per frequenza (§9): 37 `0x98BE90`, 36 `0x98D350` (riposo senza palla), 39 `0x98C460`, 4
   `0xC68B80`, 8 `0xC66F20` (riposo con la palla), 12 `0xC661A0`;
3. i ritocchi di ruolo (§7.3 punto 3, §7.4 punto 5).

**Aperti [?]:** il significato dei byte di rosa `+0x6A`, `+0x7B` bit 7, `+0x81` (abilità); `0x591E80`/`0x591E90` (chi
li scrive: candidato il calcolo delle linee per lato); il livello `0x591EEE` (impostazione di squadra); i valori dei
ruoli `+0x10` sul campo; l'isteresi del focus (1536) in partita; cosa accende `0x591E67` (candidato: la squadra senza
palla, scritto dalla decisione di squadra).
