# L'AI dei giocatori (fase 4, 1/12; binario di studio dal 5/12: §6-§10; dal 6/12 in inglese: §11 la decisione di squadra, §12 la mappa dell'AI, §13 i comportamenti)

## How PES6's AI thinks (plain-language overview, 6/12)

Every CPU player on the pitch is run by the same small chain, many times a second. Nothing in it is "magic": it is a
set of rules with numbers, written in the 2006 game, and every piece below has been read, named and rewritten so that
it can be changed one at a time.

**1. The team tick (once per tick, one team at a time).** The team looks at the match and keeps its picture up to date:
how tired every player is (sprinting drains a fuel tank, walking refills it), where the ball is about to be, the two
defensive lines (the offside line and the line height), and a "phase" for each player (around halfway, attacking half,
wide and deep, deep and central). Then it runs about 30 small *team jobs*, each on one tick of a short cycle. The jobs
do not move anyone; they hand out **tasks**: how dangerous each attacker is, which defender marks which attacker, who
presses the ball carrier, who overlaps, who makes a run in behind, a late run, a run to the edge of the box. A task is
just "player number N does this".

**2. The decision dispatcher (every player, every tick).** Each player has one current **decision** (a number, e.g. 8
"hold the attacking shape", 36 "hold the defensive shape", 37 "go for the ball", 39 "mark your man"). The dispatcher
changes it: the first man to the ball goes for it (or carries it), the second man closes down, and everyone else picks
up the task the team gave him, in a fixed order of priority. When nothing applies, the player falls back to the two
"rest" decisions: the attacking shape with the ball, the defensive shape without it.

**3. The behaviours (one per decision).** A behaviour is what a player does while he has that decision: where to stand
and when to give it up. Most of them start from the same idea, the **formation point**: the slot the player has in the
formation editor, sliding with the ball up and down the pitch and across it. Then the behaviour and the player's
**role** bend it: full-backs overlap when the ball is on their side and their defenders outnumber the opponents'
forwards, wingers come inside for the cross, strikers stay on the shoulder of the last defender, midfielders screen in
front of the defence, defenders hold the line and the line defender steps up. A marker stands about 3 m goal-side of
his man. A ball chaser decides between running onto the ball and going up for a header from the ball's height and his
own.

**4. The actions.** The behaviour finally writes a target point and, for the man on the ball, pad-like commands (stick
direction, pass, shot, sprint). The same action code then moves the player exactly as it would for a human with a pad.

**Where a mod can change things** (all opt-in, the original stays the default; `PES6_REWRITE=aiclassic` runs the
readable version, which is identical to the original until something is changed):
- *numbers*: every constant of the pieces above is in a tuning struct with a name and a comment (how far forward the
  team pushes, how deep the line drops, marking distance, stamina drain, the overlap and presser criteria, each role's
  touch: `OffBallTuning`, `DefensiveRestTuning`, `MarkingTuning`, `StaminaTuning`, `FullBackTuning`, `PresserTuning`...);
- *replace one piece*: `setOffBallHook` (where a player stands), `setTeamJobHook` (skip or replace one team job, e.g. our
  own presser choice), `setDecisionHook` (change the decision the dispatcher gives, e.g. a defender never chases),
  `setTaskDecisionHook` (veto or redirect one task);
- *replace everything*: the AI API (`docs/AI_API.md`) lets an outside policy drive a whole team.

The rest of this file is the detailed map: §11 the team tick and its jobs, §13 the dispatcher and the behaviours, §15
the role adjusters, §12 the status table of every function, §14 what is left.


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
| 39 | `0x98C460` | **man-marking** [V] `aibhv` (`ai_marking.cpp`): every tick channel 3 is cleared unless his man is the opponents' first man with a threat, a pass is under way, or he has no man; he stops at once (-> 40 via `0x98AC30`) when he becomes his side's first man in play or is in class 26; (re)start when the sub-step does not match his marking type (1 -> 5, 2 -> 7, 3 -> 6 in front, 4 -> 10; none -> 1; throw-in -> 2), keenness +0x1F4 = 40 + ability(+0x6B)/2 (max 100); sub-steps 2/3 (throw-in / corner) take the restart spot `0x98C060`; marking proper (1, 5, 6, 7, 10; tight with tactics mode 2/3 or a strict sub-step): switch to a newly assigned man (`0x98CA50`), drop him when unassigned, free to drop (`0x910D80`), harmless (threat 0) or (threat 1, loose marking, role < 8, in play) unless channel 3; else the defensive point overridden by the goal-side spot `0x912460`; runs there (`0x9842D0`, dead ball `0x9840C0`). `ManMarkTuning`: keenness formula, the drop role | [V] |
| 4 | `0xC68B80` | 11.613 | 10,6 | [?] |
| 8 | `0xC66F20` | 10.842 | 9,9 | **riposo con la palla**: `0x912D50` + `0x9842D0`, inserimento a caso (§8) |
| 12 | `0xC661A0` | **carry the ball (movement)** [V]: first tick set-up and a first steer toward the free direction; ends when he is neither on the ball nor receiving it; "may turn toward goal" unless pressed (`0xC050E0`, three pressure cones `0x952420` of 4096/8192/16384 wide, 1792/1408/1024 long), a low dribble level `0x962BC0` (< 2, or 2 with squad +0x72 < 80), button 0x800 or no space; receiving: steer to the free heading if >= 6145 off the goal direction; on the ball: 12288..20480 off goal -> turn 45 deg if the space score < 99, 20480..28672 -> turn 90 deg if it beats straight at goal. Pass/shot choice is `0xC23AA0`. `CarryTuning` | [V] (30/31 paths) |
| 7 | `0xC65990` | **keeper holds the ball** [V]: opponents (sub-step 2/3) from the defensive point, defenders 4096 deeper, the others x 1/10 toward their own line then 2048 deeper, z x 0.8; keeper's team (4/5) from the off-ball point, non-defenders 2048 higher but 512 short of the opponents' offside line; "settled" within 2048 x a pace factor; everybody to sub-step 6 (end) when the keeper releases or for the man on the ball. `KeeperShapeTuning` | [V] |
| 2 | `0xC68E00` | 6.654 | 6,1 | [?] (2 = riposo dopo la ripresa 1) |
| 41 | `0x98B5B0` | **close down** (the side's second man) [V] `aibhv` (`ai_behaviours2.cpp`): ends when `0xC5EAB0` fails, he is no longer the second man, becomes the first man, or his team wins the ball (unless break state 10 in his own half facing the ball's way); sub-step 1: the chase core, then in class 7 a cover spot 1024 from the first man (turned toward his own heading by at most 45 deg) when near him, else 2048 ahead of the ball along his heading; a pass under way -> sub-step 2: shadow at the first man's x - 2560 x dir (\|x\| <= 9241), z from the ball or the landing point (5/10 toward his own z, 1/10 to the middle, 1024 apart from the first man). `CloseDownTuning` | [V] |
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

(6/12: point 1 done, §11; the map of the whole AI is §12, the behaviours §13.)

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

## 11. The team tick `0x989920` `Pes6Ai_TeamTick` (6/12, English from here on) [F: code + unit tests, REWRITE.md §29]

Called once per tick by the match loop; **one team per tick**, alternating by the parity of the tick counter `0x591DC4`
(odd: the team of id 2, `0x58EA30`; even: the team of id 13, `0x5902F0`). It is not a "brain" that decides by itself:
it is the **team AI's scheduler**. Its own logic is small (stamina, the ball target, a few clocks); the decisions are
made by ~30 job functions, each run on one tick of a cycle. **No job sets a player's decision (+0x1DD) directly**: the
jobs write *who should do what* (team-task bytes holding a player id, marking fields, an order queue); each player's
behaviour then reads them and switches its own decision (e.g. 8 -> 28 when `0xCB52AB` = his id).

In order:
1. **Stamina** (only in live play, `0x9E1C90(1)` = 1, the match flow's level-1 state): for all 22 players, by speed
   (+0x1C; `T` = sprint threshold `7342 - 16 * record byte +0x5C`, +0x5C grows as the energy falls, `0x287650`):
   sprinting (>= T) the sprint fuel (squad +0xE0, 0..1000 x ticks per second `0x591BE4`) drops 39..55 per tick,
   running (>= (T + 6400 - 12 * +0x5C) / 2) 13..20, jogging fast (> 5120) / jogging (> 2560) / walking it recovers
   1..5 / 5..10 / 10..20 (more with a better stamina ability, squad +0x6D rescaled above 50). While draining with the
   fuel under 91 % the long-term energy (squad +0xD8, `0xA99360`, scaled by weather-like bytes `0x5A24A0/A4`) drops
   too, a second time under 41 % when sprinting. Squad +0xDC (the tick's energy change) is cleared.
   `StaminaTuning` exposes every constant;
2. the timed order tables tick (`0xC047D0`: 10 slots at `0xCB56DC`; `0xC22E20`: the 22 order/marker slots at `0xCB595C`,
   "type 5" = a marker of 3 s, "type 14" = a chase order, "type 4/6" = support-run events);
3. **the ball target** `0x59227C/80` (floats, read by the jobs): a pass under way (ball +0x84 = 1, stage >= 2) -> its
   target `0x591F1C/20`; the ball flying loose (no owner, a landing spot `0x591F30` != 32767) -> its first reachable
   point (`0x284380(-512)`: the first step of the predicted path below head height), re-predicted every 4th tick
   (`0xCB56A8`); otherwise the predicted path's step `0x5926E0`;
4. **the team of this tick**: `0x988E10` the first and second man to the ball (`0x591E4F/50 + 2 * side`, ranked by
   +0x114, a time/distance to the ball) and `0x983660` the two support men (`0x591F16/17 + 2 * side`, by +0x110); when
   the team has the ball (or both "without the ball" flags are equal, odd ticks): `0x907960` (attack presence,
   possession-change reset `0x9E2AE0`), `0x907230` **the lines of both teams** (`0x591E80` most advanced outfielder x,
   `0x591E90` the offside line = second-deepest, `0x591EE0` third-deepest, widths, per-lane extremes, the line
   defender gets channel 2), `0x906220` the defending line height `0xCB530E[side]` (by team phase and the tactics'
   bytes), `0x98ED90` **the team phase +0x20D** of every player (0/1 around halfway, 2 < 5746, 3 <= 8217, 5 deeper, 4
   = wide and deep; from the restart spot, the pass target, the landing spot or the predicted ball);
   the "without the ball" clock `0x591F00[side]` (+1 to 255, the other side's reset); four countdowns
   `0xCB53BD/BE`, `0xCB56B8/B9`;
5. **the jobs** (below); between the two lists `0x9155D0` (a 3 s marker on the ball carrier when the pressure test
   `0x915200` says so);
6. a float clock `0x5926D8` (+1 to 500), the substitutions (`0xC301C0`, `0x9A1580` queue, `0x9A0700` announcements),
   and for human teams the manual strategies (`0x984E90`: strategy buttons -> `0xCB52BF + 4 * team`, formation
   switch; `0x984AD0`: the timed strategy 9 expires) and the attack/defence level buttons (`0x985350`: **`0x591EEE[team]`
   0..4**, the "level" of §7); skipped in game mode 5 (`0x591C09`) when its state (`0xB29E50`: 1 or 2, or the flags
   `0xB29350`/`0xB29310`) says so.

### 11.1 The jobs

A job runs when `counter % period == phase` (or, when its phase byte equals the period, on the tick of phase
`0x5926DC`). First list: period `0x5926F0`, only in open play (`0x9E1C90(1)` = 1 and `0x591F14` = 0); outside open
play only the threat rating (with a0 = the period) and "who marks me". Second list: period `0x5926E6`, always. Most
jobs have a gate **G** = open play and `0xA07B40()` and `0xCB52C8 >= 0x5926EC` (`0xCB52C8` counts up to 255 in
`0x911160`): when G fails they clear their task byte. Team A = ids 1..11 (keeper 1), team B = 12..22 (keeper 12).
The task byte -> decision pairs are those `0xC6A440` frees (§8). Status: [R] read (code read by a sub-agent pass and
cross-checked on the decision table), football meaning [I]; none rewritten yet.

| List/phase | Function | `TeamJob` | What it decides | Writes |
|---|---|---|---|---|
| 1 / DC | `0x911160` | ThreatRating | **[V]** (`ai_threat.cpp`, `ThreatTuning`) how dangerous each attacker is, by the attacking team's phase, the predicted x = (aim + 2 x)/3 + 24 vx against the defenders' offside line: **3** on an unmarked run or within 1536 (deep) / 2048 (middle) / 2560 (high) of the line and central (reach + for a high line, + 1024 if he was a 3, + 512 with an open lane to goal), **2** near the line but wide, central and ahead of the ball, or arriving past it, **1** inside the lateral/depth limits (moved by the opponents' tactics value) or the widest per flank; dead ball: men in the box 3; restart 2: the set-piece list; defenders' +0x1D4 counts down every ticks(3) | +0x1D4, `0xCB52C8`++, `0xCB5352` |
| 1 / DE | `0x91F050` | GiveAndGoChaser | a defender (class 7, nearest to 1536 ahead of the runner) sent after an unmarked runner (class 5, +0x18 = 0x81/82) | order type 14 (`0xC22EC0`), `0xCB52AD` (dec. 50) |
| 1 / E0 | `0x90CFA0` | CoverWingers | a covering defender per attacking winger (from the role preference tables `0x92E000/0x92E010`), team phase < 4 | +0x1D5 (target), +0x1D6 (4/1) |
| 1 / E2, EC | `0x910F70` | WhoMarksMe | +0x1D9 = the nearest opponent in **decision 39 (man-marking)** targeting this player | +0x1D9 |
| 1 / E4 | `0x90F4A0` | DesignatedMarkers | the tactics' man-markers: +0x1D7 target, +0x1D8 mode (3 always, 2 when the target is deep) | +0x1D5/+0x1D6/+0x1DB |
| 1 / E6 | `0x90D6F0` | MarkingAssignment | pairs free defenders with the dangerous (3) attackers by distance, drops stale marks; "all covered?" `0xCB53C5`, "someone free" `0xCB53C6` | +0x1D5, `0xCB5348[10]`, `0xCB52D8/DC` |
| 1 / E8 | `0x9193C0` | EmptyJob | empty | |
| 1 / EE | `0x920030` | LastManCover | the deepest defender in decision 8/36 becomes the last man | `0xCB52AF` (dec. 52) |
| 2 / DC | `0x918780` | OverlapRunner | **[V]** with gate G and nobody already in 28: the last of the 10 outfield players passing `0x91A380` **[V]** (on the pitch, not the first man, keenness dice +0x1CA, a full-back's partner not already running, nobody coming short (22) or overlapping (28), 1536..4096 behind his side's most advanced man for the +0x7C/+0x7D bonus, the ball within 6732.5 + 32 x ability +0x6A, has squad flag +0x7C or +0x7D); `OverlapTuning` | `0xCB52AB` (dec. 28) |
| 2 / DD | `0x904E20` | CoverNeed | the team's cover value from the defenders' fatigue and the level | `0xCB530B[team]` (read by `0x912530`) |
| | `0x91F2D0` | MidfieldRunPress | a midfielder's late run into the box (level < 4, attacking third, dice `5 * level`); a wide player's high press on the build-up | `0xCB52A4` (dec. 20), `0xCB52A5` (dec. 53) |
| | `0x91C9C0` | ForwardRunner | a forward run per side by role, the +0x1DC "arrow" class, abilities +0x81/+0x6A, level and dice | `0xCB5309 + side` (dec. 15) |
| 2 / DE | `0x905AE0` | PossessionClock | possession age `0xCB5300`, breakaway flags (no blocker in the cone to goal) | `0xCB5300/06/07/08/97`, `gp-31080[]` |
| 2 / DF | `0x905600` | CarrierSpace | the carrier has room and a clear lane ahead | `0xCB5397/98` |
| | `0x91B030` | StrategyRunners | the manual strategies' runners (left/right attack, counter target) | `0xCB5301..03` (dec. 9, 10, 11) |
| | (inline) | | each side's first man faces away from his run (`0x9B3070` > 0x4800, ~101 deg) | `0xCB5372 + side` |
| 2 / E0 | `0x918680` | BehindRunner | a forward (role >= 29) goes in behind (possession old enough, dice +0x1CA/10 %) | `0xCB52AC` (dec. 23) |
| 2 / E1 | `0x918880` | SupportCalls | support events for players at a good angle to the carrier; a forward comes short | events type 6, `0xCB52AA` (dec. 22) |
| 2 / E2 | `0x91C6F0` | EdgeOfBoxRunner | a midfielder arrives at the edge of the box (attacking third) | `0xCB52B5` (dec. 31) |
| | `0x918D80` | MainPresser | **[V] the team without the ball's presser**: with gate G and urgency (a breakaway, `0xCB5308` = 5, the carrier has room, or a sweeper role 4), every dangerous attacker marked (`0xCB53C5`), the ball central (\|z\| <= 5160 broken through / 4392 with a sweeper / 3368 with fewer than 3 in his cone), not phase 4, nobody in 51 yet: among the centre-backs of `0x9192A0` the lowest time-to-ball minus (ball ahead)² (the deepest goal-side man); `PresserTuning` | `0xCB52AE` (dec. 51) |
| | `0x918350` | SupportRunners | how many team-mates run to support the carrier (level, tactics `0x5A216C`), the nearest ones | events type 4 |
| | `0x913F80` | OccupancyGrid | a 27 x 17 grid of both teams | `0xCB5462`, +0x204/+0x205 |
| 2 / E3 | `0x91DC30` | OneTwoRunner | a run off the carrier (level 1-3: one, 4: two), abilities +0x82/+0x74/+0x7B/+0xEE | `0xCB52B4` (dec. 13) |
| | `0x920880` | DirectionalRunners | runs into four directions with a passer | `0xCB52D4[4]` (dec. 17), `0xCB52A0` |
| | `0x920ED0` | GoalLaneBlockers | the two players between ball and goal (`0x9861C0`); "only the keeper" flag | `0x591E53/54 + 2 * side`, `0x591EFD` |
| 2 / E4 | `0x921370` | LateRunner | a midfielder's (or forward's) late run (abilities +0x82/+0x81) | `0xCB52BD` (dec. 19), `0xCB52BC` |
| | `0x287650` | FatigueParams | per player from the energy: +0x5C, +0x5E (slower when tired), +0x58 | record +0x58/5C/5E |
| 2 / E5 | `0x9189D0` | FlankRunners | overlapping runs per flank (roles 1, 2, 6-9) | `0xCB5304/05` (dec. 29) |
| | `0x91FDF0` | TempoTimers | timers `0xCB52BB/BC`, a build-up meter `0xCB52C9` | |
| | `0x921030` | DeepRestartPressure | decision 45 (the defending side's second man on a deep restart), a pressure counter | `0xCB52BE` (dec. 45), `0xCB52BB` |
| | `0x915120` | PeriodicFlags | periodic per-team flags | `0xCB5353/55 + team` |

The marking fields of a player record: +0x1D4 threat (as an attacker), +0x1D5 the marked opponent, +0x1D6 the marking
type, +0x1D7/+0x1D8 the tactics' designated target and mode, +0x1D9 who marks me, +0x1DB designated flag.

### 11.2 Rewrite, tuning, hook

`recomp/game/ai_team.cpp` (group `aiteam`, part of `aiclassic`): the logic as above with named data; the job lists are
tables (`kList1`, `kList2`: phase, functions, call sites). `ai_team.h`: `StaminaTuning` (every stamina constant:
thresholds, drains, recoveries, low-fuel energy drain) and `setTeamJobHook(fn, user)`: called on the tick a job is
due, before it runs, with the `TeamJob` and the team; returning true skips the original job, so a mod can **replace
one team task** (e.g. its own `MainPresser` writing `0xCB52AE`) or switch it off, while every other job runs as the
game's. Verification: REWRITE.md §29 (250/250 sampled calls and 11 edge cases identical).

### 11.3 Answers to the open questions of §10

- `0x591E80` / `0x591E90` are written by `0x907230` (the lines of both teams, every team tick of a team with the ball):
  `0x591E80[team]` the most advanced outfielder's x, `0x591E90[team]` the offside line (second-deepest) [R];
- `0x591EEE[team]` is the **attack/defence level 0..4**, moved by the human team's level buttons (`0x985350`) [R];
- `0x591E67[team]` = "the team does not have the ball": read everywhere, mirrored by `0x907960`; its writer is not in
  the team tick [?];
- squad +0xE0 = sprint fuel, +0xD8 = energy (16.16), +0xDC = this tick's energy change, +0x6D = stamina ability;
  record +0x5C = a fatigue penalty (lowers the sprint threshold), written by `0x287650` [R].

## 12. The map of the whole AI (keep updated; status: [V] verified rewrite, [R] read, [?] unknown)

| Level | Function | What it decides | Status |
|---|---|---|---|
| team, per tick | `0x989920` TeamTick | stamina, ball target, lines, team phase, the job scheduler (§11) | [V] `aiteam` |
| team jobs | `0x911160` .. `0x915120` | who marks whom, who presses, who makes which run (§11.1) | `0x911160` ThreatRating, `0x918780`, `0x91A380`, `0x918D80` [V] `aiteam`; the rest [R] |
| team lines | `0x907230`, `0x906220`, `0x98ED90` | offside lines, defending line height, team phase | [R] |
| ball men | `0x988E10`, `0x983660` | first/second man to the ball, two support men | [R] |
| player, per tick | `0x96F290` PlayerTick | set pieces, channels, positioning turn, takeover on the ball, decision dispatch (§3) | [V] `ai` |
| player | `0xC6A440` | the rest decision 8 / 36 / restarts; frees the team-task byte (§8) | [R] |
| player | `0x9E20D0`, `0x912D50`, `0x912530` | formation point, off-ball point with / without the ball (§7) | [V] `aipos` |
| player | role adjusters (§15), `0x922120` manual strategies, `0x9842D0` run to the point | per-role touches of the point | 9 adjusters + `0x922120` + `0x9842D0` [V] `aipos` (`ai_roles.cpp`); `0x978F00`, `0x977EA0`, `0x974290`, `0x976CA0`, `0x9777B0` [?] (never ran in the samples) |
| behaviours | table `0xCA9DF0` (§2) | one per decision; 37, 36, 39, 4, 8, 12 most frequent (§9) | 8, 36, 4, 37 (wrapper, core, ground chase), 39, 41, 12, 7 [V] `aibhv`; 2, the header machine `0x970F70` [R]; see §13 |
| transitions | `0x96B070` DecisionDispatch | who changes decision and why (§13.1) | [V] `aidec` |
| transitions | `0x915EA0`, `0x916620` | the team-task bytes -> decisions (attacking / defending side, §13.1) | [V] `aidec` (`ai_tasks.cpp`, `setTaskDecisionHook`) |
| on the ball | `0x957640` carrier tick, plan handlers `0x94CD70` / `0x942A90` / ... | the carrier's choice (pass/shot/dribble); `0xC23AA0` is only a request dispatcher (§16) | [R] map (§16) |
| keeper | `0x9E02F0` + choosers | keeper state machine (AI_API.md §9) | [R] |

## 13. The behaviours and how a player changes decision (6/12)

### 13.1 Who sets a decision [R: every call site of the setters `0x9832C0`, `0x983260`, `0x9832A0(p, d, sub-step)` in
`game.ovl` and `training_free`; meaning [I]]

The behaviours almost never choose the next decision: they only end themselves (`0xC6A440`, §8). **The transitions are
made by `0x96B070`**, which `0x96F290` runs for every CPU player every tick (§3 step 3; it returns 1 after a change,
the caller then clears the player's orders, or 2 = skip the player this tick):
1. the keeper holds the ball (`0x591F14` != 0) -> **7** for everybody;
2. in play, **the first man to the ball** (`0x591E4F + 2 * side`): on the ball or receiving it (`0x967560`: classes
   2/11/14/19/25/27) -> **12**; else his team has the ball -> **14**; else -> **37** (go for the ball);
3. the second man or a support man (`0x591E50`, `0x591F16/17`): `0xA17240`/`0xA1A5C0` -> 0 (re-pick); team without
   the ball and `0xC5EAB0` (the ball target in his half, the carrier close or coming, phase 2..5) -> **41** (close down);
4. not his turn (`id % 0x5926F2`) and nothing new -> keep;
5. by the current decision: 1..3 (restarts) with a marked opponent -> **39**; 8..35 -> `0x915EA0`; 36..54 (not 40) ->
   `0x916620`.

**Rewritten readable** (group `aidec`, `recomp/game/ai_decision.cpp`, [V], REWRITE.md §31) as `Pes6Ai_DecisionDispatch`,
with `ai::setDecisionHook(fn, user)` (`ai_decision.h`): called just before the dispatcher gives a decision, with the
reason (`DecisionReason`: keeper holds the ball, first man on the ball / team has it / go for it, ball man re-pick /
close down, restart marking) and the decision it would give; the hook returns the decision to give instead. A mod can,
for example, keep a defender from going to the ball (`FirstManGoToBall` -> 36 for a role), or make a second man always
close down (`BallManCloseDown`), while the rest of the AI stays the game's. Details of the turn: a player not on his
turn (id % `0x5926F2`) is still dispatched when `0x9142F0` (his decision's own stride: 39, 36, 8) or the channels 0, 2,
3 of +0x208 (`0x914390`) say so; otherwise he keeps his stored command (+0xB8 -> +0xB0) and returns 2.

**Rewritten readable** [V] (`ai_tasks.cpp`, group `aidec`) with `ai::setTaskDecisionHook(fn, user)`: called before either
function sets a decision, with the task byte that caused it (or 0 for the player's own checks); a mod can veto or
redirect one task (e.g. never let role 4 take the presser task). Details found by the rewrite: in `0x915EA0` gate G is
tested before the first-man and class checks and `0x920260` runs before the task bytes; in `0x916620` 43/44 return 1
after clearing the marking, and 43 also sets a run point = position + velocity x ticks(44).

`0x915EA0` (team with the ball, from 8..35; class 7, not the first man, gate G): `0xCB52BE` -> 45; a marked opponent ->
39; then the team-task bytes in this priority: `0xCB5301/02/03` -> 9/10/11, `52BD` -> 19, `52A4` -> 20, `52AB` -> 28,
`52AA` -> 22, `52AC` -> 23, `52B4` -> 13, `5309 + side` -> 15, `52D4[0..3]` -> 17, `52B5` -> 31, `0x910CE0` -> 27,
`52B0 + side` -> 16; **only from 8** the player's own checks: `0x917F90` -> 34, `0x917390` -> 32, `0x916F00` -> 26,
`0x916B10` -> 24, ball at feet + role 1/2/6-9 + fewer than 2 team-mates in 29 -> 29.
`0x916620` (team without the ball, from 36..54): `0xCB52AE` -> **51** (the presser), `52BE` -> 45; 43/44 stay;
`0x9193D0` (tactics bytes `0x5A2021/2073`) 2 -> 44, 1 -> 43; a marked opponent -> **39**; gate G, then `52A5` -> 53,
`52AF` -> 52, `52B0 + side` -> 16.
Restarts: `0xBEAA80` and the restart set-ups give everybody 2 (free kick, restart 1), 3 (throw-in, 2), 1 (corner, 3),
4 (goal kick, 6), 6 (kick-off?); `0xC6A440` gives the same by restart; 39 ends through `0x98AC30` in **40** in open
play (2/3/1/4 at restarts).
**Never set**: 18, 21, 25, 30, 33, 35, 38, 42, 46, 47, 48, 49, 50, 54 (so the task bytes of 47 and 50 never become
decisions; `GiveAndGoChaser` works through an order). Correction to §7.2 / §2: restart 6 is the **goal kick** (its
focus `(±12057, ±2344)` is the goal-area corner), not the corner; restart 3 is the corner.

The graph from the two rests: **8** -> 9, 10, 11, 13, 15, 16, 17, 19, 20, 22, 23, 27, 28, 31, 45, 39 and (only from 8)
24, 26, 29, 32, 34; **36** -> 51, 52, 53, 16, 45, 39, 43/44; both -> 12/14/37/41/7 forced by `0x96B070`.

### 13.2 The behaviours read so far [R, meaning I]

| Dec. | Function | What the player does | Status |
|---|---|---|---|
| 8 | `0xC66F20` | **attacking rest**: the off-ball point of the team with the ball (`0x912D50`), kept 2048 away from a nearby player (`0x914430`), run there. Ball just lost: the first man gives up (-> 36); a forward far up (dir * x > 7961, \|z\| < 4392) **stays up for the counter** if the ball is loose in his attacking zone and either squad flag +0x7A bit 7 or a dice `rand(50 - attack/5 + 5 * (+0x7E bit 7)) < 25` (attack = +0x81 above 40); else -> 36 (then the empty `0x9045E0`). Mode 5: 512 short of the offside line | [V] `aibhv` |
| 37 | `0x98BE90` -> `0x970590` | **go for the ball** (the first man of the team without the ball, or a support man) [V] `aibhv` (`ai_chase.cpp`): nothing when `0x962990` says no, out of play, or ball action 6 with his team on it; a CPU-kept man at level 0 in class 7 waits until the clock `0x5926D8` reaches 240 frames, then only for a loose ball. Modes +0x20F: 1 ground (`0x970BE0`), 2 air (`0x970F70`, headers [R]); every switch resets the header step and starts a 3-tick cooldown +0x20E. Up: a ball in the air (action 3) at path height >= -128 or +0x50 >= 4096; else the level test (`0x591BBC` < 3 always up; higher only with a meeting point `0xA14EC0` and the ball not low `0x9637C0`). Down: a low action-3 ball, or the path below his head height now or at the meeting step within 156 ticks (head = -(144 x (148 + squad +0x8C >> 2)) / 183, the height in cm), or the other side holds it. **Ground chase** by class: not on the ball -> a ball man starts class 15 (very close, `0xAA3540` < 0x14400) or 22, others 23, target = position + 32 x velocity, run button 0x40000; 23 -> 22 for a ball man; 22: the second man hands over to 23 when the first man is nearer; 27: shoot when `0xA37D50`/`0x970150`; then the stick toward the ball through free sectors (`0x951980`). `ChaseTuning`, `GroundChaseTuning` | wrapper, core, ground, air (`0x970F70` `ai_air.cpp`: gates, state 0 choose attacking/defensive by position, 1 defensive header/clearance, 7 attacking header (refused when turned away and fast, or the ball not above his head), 2 the duel in class 27 by squad +0x86 bit 0 and ability dice, 4/5 shoot held, 6 back with a cooldown; `AirChaseTuning`; 36/44 paths) [V] |
| 4 | `0xC68B80` | **goal kick**: during restart 6 the restart layout (`0x96D1A0` -> `0x92BCA0`), then three ticks and the end | [V] `aibhv` |
| 36 | `0x98D350` | **defensive rest**: ends when his team wins the ball (unless the last touch was the other side's, `0xA09950`) or he becomes the first man (not in break state 10 when in his own half and facing the ball's way); the defensive point (`0x912530`); **midfielders and forwards (role >= 10) never deeper than the line height `0xCB530E[side]`; defenders never ahead of it**, except the line defender (`0x591EE8`, roles 8-9, class 7) who **steps up** while the ball is owned or passed beyond the third-deepest player (`0x591EE0`); early in the possession (`0xCB52C8 < 0x5926EC`) defenders below role 8 in their own half pull z 6/10 toward the ball; sub-step 3 squeezes z to (z + ball z) / 3 until the breakaway flag and `0xCB5308` clear; kept 1024 from a nearby player (`0x914430`), run | [V] `aibhv` |
| 39 | `0x98C460` | **man-marking**: +0x1E8 the man; the spot = the defensive point overridden by `0x912460`: **goal-side** `x = (man x + 3 x')/4 - d * dir` with d = 768 (3 m) in open play (896 at free kicks/throw-ins), ahead of a man running at goal; z: threat 3 = his z pulled to the centre and the ball, threat 1/2 = 1 m goal-side and his z + 32 * vz; strict marking by type (sub-steps 5/7/10, 6 = in front); drops the man when unassigned, free to drop (`0x910D80`), harmless (threat 0) or (threat 1, role < 8, loose marking); ends in 40 | [R] |
| 41 | `0x98B5B0` | **close down** (second man): the chase core in sub-step 1, a point 1024 off the carrier at 45 deg or the ball + 2048; sub-step 2 shadows during a pass | [R] |
| 12 | `0xC661A0` | **on the ball (movement)**: dribble heading toward `0xCB5386[side]` in 45/90 deg steps when the space score `0x952A50` allows, blocked by pressure tests; the pass/shot choice is `0xC23AA0`; ends off the ball | [R] |
| 7 | `0xC65990` | **keeper holds the ball**: shape for the distribution (defenders drop 4096 / push 2048, others clamped to the lines) | [R] |
| 2 | `0xC68E00` | **free kick**: the free-kick layout `0x928A50`, attackers' run patterns (`0xCB4B00`, 8 patterns by abilities and dice), defenders on the line and marking a nearby man | [R] |

**The marking distance and spot** [V] `aibhv`: `0x912460` `Pes6AiMark_Spot` (marker, man): when the man takes part, the
distance `0x90CDF0` `Pes6AiMark_Distance` is smoothed into the marker's +0x1D2 ((old + new) / 2), then `0x90BD80`
`Pes6AiMark_GoalSideSpot` [V] (`ai_air.cpp`, `GoalSideTuning`) places him: the opponents' first man is shadowed toward
the goal; x = (man x + 3 x')/4 - d * dir when the man comes at goal (else 7/8), led by the speed difference, "in front"
(sub-step 6) 256 ahead; z by threat (runners: blend toward his aim, +20/+50 % in a breakaway or near goal; threat 3:
to the centre by \|z\|/16, + 32 vz when coming inside; threat 1/2: 1 m goal-side, z + 32 vz); last touches: 768
goal-side when a pass goes to his man, snap to the offside line by the team margin (`0x5A2185`), clamps 12569/12057. The distance: **768 (3 m) in open play and at
corners; 896 at throw-ins; 896 - 2 x marking ability (squad +0x6B above 20) at free kicks; at set pieces + |dx| / 2
when the ball is nearer the marker's goal than he is; (d + 128) / 2 when `0x98F220` asks for tight marking**.
`MarkingTuning` exposes every constant (tighter or looser man-marking without touching anything else).

The fields of the marking and chase: +0x1E8 the marked man, +0x1EC..+0x1F4 marking scratch, +0x1E0/+0x1E4 the player
`0x914430` keeps the point away from (36 / 8), +0x20E chase cooldown, +0x20F chase mode (1 ground, 2 air), +0x210 the
header state.

### 13.3 Rewrite, tuning

`recomp/game/ai_behaviours.cpp` (group `aibhv`), `ai_behaviours.h`: `HoldShapeTuning` (decision 8: stay-up depth and
width, the dice, the keep-apart distance), `DefensiveRestTuning` (decision 36: the keep-apart distance, the role that
splits "never deeper" / "never ahead" of the line height, the early z pull toward the ball, the squeeze divisor),
`MarkingTuning` (man-marking distances), `kShortWaitTicks`. Customisation examples: a higher block = `midfieldRole` lower (more players held in front of the
line) together with `defensiveTuning()` (§7.6); a narrower defence = `ballZPull` up; a more patient forward = the
decision-8 dice. Verification REWRITE.md §30.

## 14. State on 6/12 and the next pieces

Verified readable rewrites (unit tests, REWRITE.md §29-§36; final full match with all 36 statehash-identical), all under `PES6_REWRITE=aiclassic` (the original stays the
default): `aipos` (formation, off-ball points), `aiteam` (team tick: stamina, ball target, lines, job scheduler), `aidec`
(the per-player decision dispatcher), `aibhv` (decisions 8, 36, 4, the 37 wrapper, the man-marking distance and spot).
Mod points: `OffBallTuning`/`FormationTuning`/`DefensiveTuning` + `setOffBallHook`, `StaminaTuning` + `setTeamJobHook`,
`setDecisionHook`, `HoldShapeTuning`, `DefensiveRestTuning`, `MarkingTuning`.

Next, in order of value:
1. task dispatchers done (`setTaskDecisionHook`);
2. chase core, ground chase, 39, 41, 12, 7 done; header machine and marking spot done; next decision 2 `0xC68E00`, decision 41 `0x98B5B0`, 12 `0xC661A0`, 7 `0xC65990`, 2 `0xC68E00`;
3. the team jobs: MainPresser, OverlapRunner, ThreatRating done; next `0x90D6F0` MarkingAssignment (1685 instructions),
   `0x91F2D0` + `0x91F370`/`0x91F8D0`, `0x91C9C0` ForwardRunner (samples in `s3`);
4. role adjusters done except `0x978F00`, `0x977EA0`, `0x974290`, `0x976CA0`, `0x9777B0` (no samples: those roles did not
   play in the capture matches).
Open [?]: who writes `0x591E67`; the +0xB0 bit 0x40000; the action classes 15/22/23/27/14; `0x591BBC` (a CPU level?);
the role values +0x10 on a known team's formation.

Correction (6/12, found by the chase rewrite): `0x2AE670(n)` is not a random generator but frames -> ticks (PAL n / 1.2);
the bytes `0x5926DC..0x5926FF` are one frames -> ticks table ([0, 1, 2, 2, 3, ... 27]: `0x5926DC` = ticks(0), `0x5926E0`
= ticks(4), `0x5926E4` = ticks(8), `0x5926E6` = ticks(10), `0x5926F0` = ticks(20), `0x5926FC` = ticks(32)). So the team
tick's job "phases" and "periods" (§11.1) are tick counts derived from frame counts, and `aipos`'s "squeeze table" names
for `0x5926E4/E7/EA` (§7.4) are such tick values; the [I] readings that took `0x2AE670` as a dice (§11.1: "dice
`0x2AE670(64)`", "`0x2AE670(20)`") are frame -> tick conversions.

## 15. The role adjusters and the run to the point (6/12) [V] `aipos`, `recomp/game/ai_roles.cpp`

After the off-ball point (§7) each role touches it; then `0x922120` applies the manual strategies and `0x9842D0` runs
the player there. "Phase" = team phase +0x20D (0/1 around halfway, 2/3 attacking half, 4 wide and deep, 5 deep and
central); "arrow" = the formation arrow +0x1DC (0 none, 1, 2 = values 3/4/5); "level" = attack/defence level `0x591EEE`.

| Function | Roles | What it does to the point | Tuning |
|---|---|---|---|
| `0x975DE0` FullBackOverlap | 8-9, with the ball | **the full-back overlap**: keenness k = arrow (+1 if +0x1FD = 2), 0 unless his defenders near their line outnumber the opponents' forwards there; only with dir * ball x > 1683 - 768 * level; on the ball's side x 15k % toward ball x + dir * 24 * (10 * level + attack) (past the ball); on the far side only by manual strategy (3 for role 8, 2 for 9): 10k %, z = ±5160; \|x\| <= 9241 | `FullBackTuning` |
| `0x978910` WideAttack | 15-16, 22-23, with the ball | wingers / wing-backs: phase 0/1 x = `0x591E88` / 2; 2/3 z 1/10 toward the ball, x forward by level x 192/384 (forward arrows: 1/10 toward the ball + 512 x level); 4 forward arrows up to 10649 (less below level 3), the far winger tucks in; 5 holds at 6169 until past 9241, comes in for the cross | `WideAttackTuning` |
| `0x976510` Striker | 29-40, with the ball | phase 0/1 stay 2560 + 160k ahead of the ball (29/30 pull toward `0x591E88`); 2/3/5 away from the ball's side, toward the edge of the box 9241, narrower when central; 4 attack the goal area (12057, \|z\| <= 2344) | `StrikerTuning` |
| `0x9783E0` CentralMidfield | 17-21, with the ball | as WideAttack, z shifting with the ball by \|dz\|/512 % | `CentralMidfieldTuning` |
| `0x975950` BackLine | 0-7 and others, with the ball | 3584 behind the ball with `0xCB52BB` set and the ball held (not past halfway, spread ±5120 when the keeper holds it); 1024 behind a loose ball; a line limit by role and ball zone, lowered by the tactics | `BackLineTuning` |
| `0x974B50` DefendLine | 1-3, 6-7, without | z x 4/5, lerps by phase toward the focus z, the centre and the own line; no one on the ball: toward the opponents' front man; never past halfway | `DefendLineTuning` |
| `0x974510` FullBackCover | 8-9, 15-16, without | as DefendLine, 512/1024 ahead of the line; wing-backs past -9241 pulled to it | `FullBackCoverTuning` |
| `0x977330` MidfieldScreen | 17-24, without | screen in front of the defence: at least 2048 + 768k ahead of the line and 1024 + 768k ahead of the line height | `MidfieldScreenTuning` |
| `0x976280` ForwardOutlet | 0, 29-40, without | forwards stay 1024 behind the opponents' line, onside for the counter; tired players stay nearer | `ForwardOutletTuning` |
| `0x922120` ManualStrategies | all | the 4 strategy slots: 1 narrow, 2/3 attack down a flank (z toward ±8729), 4 far flank wide, 5 roles >= 22 mirror z, 7 pressing (energy drain via `0xA99360`), 8 counter (forwards 512 short of the line) | `StrategyTuning` |
| `0x9842D0` RunToPoint | CPU players, class 7 | aim = point + the player's own jitter (±512, re-rolled near the aim), clamped; sprint bit 0x800 by `0x908560`/`0x907D30`; the move `0x914A70` | `RunToTuning` |

Correction: the overlap of the full-backs is `0x975DE0` (roles 8-9), not `0x978910` as guessed in §7.4/§10.

## 16. The ball carrier's tick: where pass / shot / dribble is decided (14/12) [R: static reading of the code]

Correction to §12: `0xC23AA0` is **not** the carrier's choice. It walks the 22 request slots of 64 bytes at
`0xCB595C` (`0xCB52A0 + 0x6BC`), two passes (slots with byte +0x11 = 0 first, then the others), and for each slot whose
byte +0x10 is this player calls the handler `0xC9F360[kind]` (kinds 1..15: `0xC26E30` .. `0xC23CC0`; +0 = kind, 0 = empty).
A handler answer 4 clears the slot and ends (1), 3 ends (1), 1 clears the slot and goes on, 2 remembers a 1. In the two
sample matches the handlers almost never run: these are rare scripted requests, not the decision. Its twin for the
carrier is `0xC05170` (`Pes6Ai_DispatchCarrierRequests`, ten slots at `0xCB56DC`, table `0xC9F0F0`).

The decision is in the subtree of behaviour 12 (`0xC661A0`, "on the ball"), which calls **`0x957640`, the carrier's
tick** (384 instructions). It switches on the player's action class (+0x16):

| Class (+0x16) | What runs |
|---|---|
| 0, 1, 19, 64 (on the ball, normal) | `0xC05170` (scripted requests first; one answered = done), then `0x950B20` and `0x957D00`, then **the plan +0x1E0**: 0 -> `0x9699C0`, 1 -> `0x94CD70`, 2 -> `0x954910`, 3 -> `0x942A90`, 12 -> `0x94A8C0`, 14 -> `0x9552B0`, other -> `0x961710` |
| 5, 6 (pass / through ball in progress) | `0x956470` |
| 27, 11 (first-time / volley) | `0x956610` |
| 25, 3 | a check of the receiver (`0x591E4F`-style table, +0x62) then end |
| 9 (lob / cross in progress) | +0x1EC set -> its own path |
| 65, 10 | a heading check (`0x9B3070` < 8192) |
| 14, 2 | pressure (`0xC050E0`), `0x9634B0` speed window, `0x965E50` |
| 4 (shot in progress) | nothing (ends) |

The plan handlers are the big functions that press the virtual buttons (+0xB4: 0x4000 pass, 0x8000 shot, 0x2000
lob, 0x1000 through ball; +0x48 the receiver, AI_API.md §6.1): `0x94CD70` (3256 instructions, 69 calls), `0x942A90`
(2032, 41 calls; the most pass/shot constants), `0x9552B0` (1132), `0x9699C0` (932), `0x94A8C0` (724), `0x954910` (492).
`0x957D00` (320) picks a team-mate with `0xBBB8C0` (random(n)) and keeps its choice and a cooldown in +0x21B..+0x21E;
`0x950B20` (428) is not read yet.

### 16.1 From the choice to the buttons: the request queue [R]

The plan handlers do not always press the buttons themselves: many choices are **posted as a request** into the ten
64-byte slots at `0xCB56DC` (`0xCB52A0 + 0x43C`) by `0xC04E00` (kind 3: target point, player, subject, a countdown of
5 s), `0xC04990`, `0xC04830` (find-or-add, kind 2) and `0xC04AD0`; `0xC050E0` / `0xC05130` only ask whether a request
for this player (and kind) is already queued (so `0xC050E0` is a queue lookup, not a pressure test). The next ticks the
carrier's tick calls `0xC05170`, which runs the handler `0xC9F0F0[kind]` for each request of his: kinds 2, 3 and 5
(`0xC08A80`, `0xC07A70`, `0xC05470`) do run in the sample matches. The buttons themselves are staged: the AI puts the
button word in +0x1EC and `0x965E60` copies it into +0xB0 when the tick timer +0x1F0 expires (a reaction delay), while
`0x961AB0` writes +0x48 (the receiver) and +0xB4 (the one-tick press) directly.

### 16.2 What the carrier looks at [R: read from the code by Haiku agents on 14/12, not verified; `docs/function_names.tsv`]

- **Pressure.** `0x964B40` says 1 (free) or 2 (pressed: an opponent moving toward him within 90 deg);
  `0x952420` is the cone test used by most choices: **1 = the cone is clear**, 0 = an opponent inside (cone from his position plus 2 x velocity);
  `0x990590` counts players in a cone. **Escape pass**: `0x95FA40` only with at least 3 opponents in a 45 deg cone
  ahead, to the best-placed mate.
- **Pass.** Candidates are the team-mates whose position 2..6 ticks ahead is inside the angle limit (`0x9498C0`); the
  lane test `0x95DF80` turns the aim by up to 22.5 deg (then 11.25) and tests cones of 8, 12 and 16 m; `0x959320` widens
  the cone step by step and returns a mate or 255; `0x95B900` is the forward pass to the first mate up the pitch within
  16 m with a free lane; `0x958200` the far-side runner for a cross or a switch (opposite side, at least 8 m further up).
  The player record keeps, per other player, the squared distance (+0x158 + 4 id) and the bearing (+0x128 + 2 id).
- **Shot.** `0x941FE0` presses the shot only in a band 20+ m off the centre line and 36 to 48.6 m from the centre, with
  space ahead and rolls on attributes; `0x95A220` aims at two points of the goal and tests a 24 m cone; `0x95E130` is the
  wing cut-in shot (wider than 17 m, facing the centre, a free 16 m lane); `0x966280` the duel with the keeper (keeper
  within 4 m moving, 14 m still).
- **The action list** `0x95BCD0`: a shot lane first, then in the attacking third (beyond 36 m) a draw `random(18)`
  against a per-role table, then a pass in a 112 deg cone with a 45 deg facing check.
- **Dribble / carry** is a percentage from the role table and the team phase (`0x950560`, only with |x| < 36 m);
  `0x951980` steers through free 45 deg sectors; `0x9511D0` pulls a wide carrier's aim toward goal by up to 45 deg.
- **Abilities** come from the squad table (`0x592980 + 26880 team + 840 slot`, attributes +0x72/+0x73/+0x81, rescaled
  above 40 by `0x288670`); the rolls use `0xBBB8C0` random(n) and `0xBBB7F0` (a signed random offset).

### 16.3 The whole picture: how a CPU player with the ball decides (14/12, night) [R: 42 large functions read by Sonnet agents, merged into `docs/function_names.tsv`; not verified]

In plain words, every tick of the player on the ball:
1. **The team picks an attacking plan, not the player.** `0x960450` `ChooseCarrierPlanCode` rolls `random(100)` against
   a percentage for each candidate plan (13, 12, 11, 15, 10 in that order), built from the team's **tactic entry**
   (`0x5A2020 + 360 * team`, bytes +324..+331), the squad attributes (+0x72 / +0x74 / +0x81) and the per-slot tactic
   weights `0x962900`; +30 late in the game; a per-side hold timer (`0xCB5380`) stops it re-rolling every tick. The plan
   is kept per side in `0xCB537E` and in the player's +0x1E0. So the *style* of an attack comes from the tactics.
2. **The flank.** `0x950B20` picks one of two flank carry-direction tables, re-deciding every 180 + 2 x (99 - skill)
   frames from the team's left / right percentages.
3. **The receiver he has in mind.** Every team-mate has a "wants the ball" level 0..3 (+0x218); `0x957D00` takes the
   highest (random among equals) and keeps it with a cooldown and a 3-tick hysteresis.
4. **The plan runs** (§16): plan 0 `0x9699C0` keeps the ball by pressure level (opponent under 3 m / 9 m / free); plan 2
   `0x954910` is the cautious build-up (try the action chooser, then a clearance, then passes in a fan of headings, and
   only then carry); plan 12 `0x94A8C0` a small state machine that hands over to the shot / pass / cross helper; plan 1
   `0x94CD70` and plan 3 `0x942A90` the long attacking plans.
5. **The gates are dice against abilities, behind a clear cone.** Almost every "go" passes through `0x952420`
   (1 = cone clear) and a roll against an attribute:
   - **pass**: a per-tick chance of about 1 in ((99 - passing +0x74) / 5 + 2) (`0x95C5E0`), or 1 in N with N from 20
     down to 4 for a good mate (`0x9458A0`); range 16 m growing to about 24-26 m with the passing attribute
     (`0x947760`, `0x9470E0`); the through ball wants a mate 7 m+ ahead near the offside line, and a roll on the
     attributes decides whether the carrier checks offside at all (`0x9462B0`);
   - **shot**: a 0..100 score (`0x940D30`: +10 for an ability roll against the tactic slot, +10 facing the goal side,
     +10 keeper in the band) and shrinking cones toward the penalty spot;
   - **dribble / carry**: scores from +0x81 / +0x79 and the role table (`0x95A660`), carry headings from 45 deg sector
     preferences (`0x954460`, `0x94C850`, `0x952AD0`, stored in `0xCB5386[side]`);
   - **hold or sprint**: leading and running straight -> he lets go of the stick; the presser within 6 m and the way
     ahead free -> he taps R1 (`0x967AC0`);
   - **kick it away**: `0x949D10` (keeper with an opponent ahead, held too long, pressed deep in his own half).
6. **The choice becomes a request** (§16.1: `0xC04830` pass types 0..3, `0xC04F80` kick ahead / cross-field, `0xC04990`
   runs, `0xC04E00` kind 3) and the buttons are pressed a few ticks later.

What makes it feel human: the long-lived choices (plan, flank, favourite receiver) are held with timers instead of being
re-decided every tick, and every action is a roll against the player's own attributes, so a good passer looks for the
pass far more often and a poor one hesitates.

### 16.4 The plan chooser `0x960450` `Pes6Ai_PickCarrierPlan` (rewrite `game_planpick.cpp`, group `pcx`) [V: windowed check 176/176 identical; both full matches identical, 6488 and 9194 calls]

Called once per tick for the carrier; returns the plan code (1..15), kept per side (`0xCB537E`).
- A per-side **hold timer** (`0xCB537C`): while it runs, the plan stays; it counts down once per game tick (every call
  when the carrier has space, in a breakaway or under a scripted request). Out of time: re-armed to 128 frames, re-roll.
- **Urgent flag** (`0xCB5390`): plans 3 and 13 raise it with a chance that grows with the nearest opponent's rating and
  falls with the carrier's attack and dribble ratings; a team trailing in the second half, deep in the opposing half,
  with dribble 50+, can raise it too.
- **The basic roll**: a chance from the tactic bytes, +10 outside his own half, +30 late, +30 for the team's tactic flag
  (cap 100), plus up to 32 near the goal line; one `random(100)` splits the plans into **{2, 1, 3} or {5, 4, 6}**; the
  main tactic byte picks 2 / 5, half the long tactic byte 1 / 4, else 3 / 6.
- **Long possession** (60+ frames): the play must be in the attacking half, else plan 2; past 192 frames plan 2; else
  plan **7 (long ball)** first when random(150) beats the long-ball tactic byte (not past the mid-attack line, no breakaway).
- **The special plans**, a chain of dice in this order: 13; 8 (wider than 20.2 m, by the wing tactic byte); 9 or 14
  (second half on, minute 31+, level or ahead); 12, 11, 15, 10; none -> plan 2.

### 16.5 Plan 2, the cautious build-up `0x954910` `Pes6Ai_CarrierPlan2Tick` (rewrite `game_decide_plan2.cpp` with `game_plan2.cpp`, group `p2x`) [V: both full matches identical; runs rarely, 26 and 30 calls]

Each tick: aim snapped to a free 45 deg sector (`0x967760`); the action chooser `0x95BCD0` may shoot or pass (done);
team phase 4 (all-out attack) -> plan 3; else the per-tick pass dice (`0x95C5E0`). With fewer than 3 opponents in the
45 deg cone ahead he may take the man on (a roll against his +0x81, within 20.1 m of the centre line, an opponent inside
5 m / 33.75 deg along his aim -> request kind 3). With the side's push-forward flag and within 36 m of the centre: a kick
request along his aim. In the settled stage: shot / lob / pass (`0x965B10`) when facing the sector, in zone B and after
3/4 of 20 frames on the ball; then the pressed-pass options (`0x954460`); when the side's timer runs out he turns the
ball back and goes to plan 1; in his own half the build-up ladder (`0x95EBD0`); then up to three pass tries along the
sector and his aim, **power -3 and the cone +11.25 deg per opponent on him**; too many opponents or no heading -> plan 1;
`0x964E20` "release now" or deep in his own half -> request kind 6 (get rid of it). Every path ends with "kick ahead"
toward the cheapest sector (octant byte < 31), or nothing.

### 16.6 Plan 0, the transition plan `0x9699C0` `Pes6Ai_CarrierPlan0Tick` (`game_plan0.cpp`, group `p0x`) [V: windowed check and both full matches identical, 143 / 98 calls]

The default plan (+0x1E0 = 0): it measures the pressure, may act, then hands the carrier to plan 1 or 2 and picks a
flank table. Pressure = the squared distance to where the nearest opposing outfielder will be in 3 ticks. A "mode":
0 deep in his own half or with a clear 32 m cone along his aim; 2 with the pass-lane flag or a lane receiver
(`0x9550C0`, by the tactic dice); else 1 (the distance ladder). Mode 2 is a lane-pass chance of about 1 in (4 + main
tactic byte / 10), halved by the long-ball dice (opponent 8 m+ away -> plan 14). Mode 1: opponent under 3 m and a
blocked cone -> a safe pass (`0x95E510`). Then requests (kind 7 forward gate, kind 12 a skill roll on a slow ball) and
events, and **the carry chance**: half the rescaled squad attribute +0x72, +20 / +10 by role flags, halved for plans
1-3, +20 for 4, 5, 6, 12, halved under pressure or in a break -> plan 2 with that chance, else plan 1. The flank table:
by a clear cone toward either touchline, else the less crowded flank (counting the ten opponents), else by his side.
The tick ends with the shoot-or-kick decision `0x96A850`.

### 16.7 Plan 12 `0x94A8C0` `Pes6Ai_CarrierPlan12Tick` (`game_plan12.cpp`, group `p12x`) [parked: never runs in the two reference matches nor in the nine other pad recordings up to vb40000]

A five-stage machine on +0x1E4: an opening run with passes along his body (power 80, cones 45 then 90 deg), a held
advance (stage 4) with free-cone tests on his stored free heading and a pass at 128 / 256 frames of the side's timer,
a stage that turns him toward a heading (stage 2) and a stage that hands everything to the shot / pass / cross helper
`0x965B10` (stage 3). Not installed until a match reaches it (the plan chooser picks 12 only on its chance percent).

### 16.8 Plan 14, holding the ball in the second half `0x9552B0` `Pes6Ai_CarrierPlan14Tick` (`game_plan14.cpp`, group `p14x`) [V: both full matches identical; thin coverage: 4 calls in the human match, none in the CPU match]

Chosen from minute 31 with the team level or ahead. Stage 0: a man out wide (22.7 m+) may switch play to the far-side
runner (`random(10 + (99 - wing rating) / 5)` = 0, halved by the wing tactic, +100 before the play is live); the lead a
receiver needs comes from the team phase (8 m in phases 0-1, 6 m, 4 m, then 0); a tolerance of 56 / 67.5 / 90 deg from
four cone tests; the search over the ten mates prefers the first within 33.75 deg, replaces it one time in three up to
56 deg and one in five up to 79 deg, never takes a mate with an opponent within 7 m. Stage 3 plays it to that mate when
he is within 45 deg, the cone is clear for 14 m and nobody is within 8 m. Stages 16-17 are the switch of play.

### 16.9 Plan 3, the all-out attack `0x942A90` `Pes6Ai_CarrierPlan3Tick` (`game_plan3.cpp`, group `p3x`) [V: both full matches identical, 58 / 61 calls; plus the rewriting agent's own instruction-level test, 920,000 random cases]

A state machine on +0x1E4 with a 17-entry jump table (`0xCA9800`). A fresh plan opens with the break-out (stage 3) when
the shoot decision says a shot is on, with the run to the corner flag (stage 16) when his side leads by exactly one goal
late in the match, else with the look-around (stage 1). The look-around tries, in order, the action chooser, the pass
dice, the build-up ladder (middle of the pitch only), a shot attempt, a cross from the flank, pass option 3 and the
keeper duel; the first that acts ends the tick. Stages 2 / 5 re-assess from team phase 3 up (dice on squad ratings move
him to 9 or 11, or to the turn-back 12 / 13); stage 9 reacts to the opposing first man being close (break out, release,
walk round him, sidestep); stage 11 passes back to a mate behind him; the carry step picks the run heading (`0x942340`)
and ends with an event record, a kick request or the steer. Limits used: 30.1 m across, 36.1 m and 48.6 m along.

### 16.10 Plan 1, the main attacking plan `0x94CD70` `Pes6Ai_CarrierPlan1Tick` (`game_plan1.cpp`, group `p1x`) [V: both full matches identical, 412 / 898 calls; plus the rewriting agent's own instruction-level test, about 1.4 million random cases]

The plan most carriers get from plan 0 (3256 instructions, a 12-entry stage table at `0xCA9920`). Each tick: if the ball
is flying fast and a button press is staged, `0x9630D0` may release it and end the tick; the aim is snapped to a free
45 deg sector; a fresh plan asks the run chance `0x950560` (yes -> carry along the aim, stage 3, 64-frame timer, plus a
kick request when wide; no -> the look-around, stage 1); a per-tick pass dice (`0x963340` against random(100)) may post
an event. The look-around tries pass options 0, 1 and 3, the action chooser and two dice on his passing rating, then
in a fixed order the wing cut-in shot, a safe pass request, timed action 10, build-up passes, the forward pass to a lane
mate, a move request and the aimed kick; it can switch to hold-or-sprint, the keeper duel, a run (3), a flank run (2) or,
in team phases 4-5, plan 3. Every stage ends in a common step that picks a heading (the carry helper `0x94C850` and the
side's direction lists, checked against the octant cost bytes), hands it to the forward / cross request picker
`0x94B410`, then the shot / cross check `0x95BB00`, the release tests, a take-on kick request on a die against his
+0x81, and finally the steer, so **he always ends a tick with a move**.

### 16.11 The carrier's plans: status (15/12)

| Plan | Function | Size | Status |
|---|---|---|---|
| chooser | `0x960450` | 704 | [V] |
| 0 | `0x9699C0` | 932 | [V] |
| 1 | `0x94CD70` | 3256 | [V] |
| 2 | `0x954910` | 492 | [V] |
| 3 | `0x942A90` | 2032 | [V] |
| 12 | `0x94A8C0` | 724 | written, parked (never runs in eleven recorded matches) |
| 14 | `0x9552B0` | 1132 | [V], thin coverage |
| other +0x1E0 values | `0x961710` | 40 | sets +0x1E0 (no handler of their own; note: the chooser's team plan code 1..15 in `0xCB537E` and the player's +0x1E0 are not the same number space, to be mapped) |

### 16.12 The decision atoms and the request dispatcher (rewrites `game_atoms1..4.cpp`, `game_requests.cpp`) [V: windowed check and both full matches identical (e.g. the dispatcher 4307 / 6120 calls, the pass dice 277 / 426, the shot score 29 / 40); `0x965B10` never runs in the two matches and is not installed; the kind-3 handler `0xC07A70` always continues in the original]

- **The action chooser** `0x95BCD0`: dribble (request kind 3), shot lane (0), attacking gate (4); in phase 5 within 17 m
  of the centre line and 36 m+ up the pitch a `random(18)` under a quarter of his dribble rating shoots; the shot from
  the centre; a pass to a mate in a 112 deg cone (squared distance under 0x2710000, body within 45 deg of the aim) -> 2;
  last the shot at the keeper (1).
- **Shot / lob / pass** `0x965B10`: nothing when the opponents' first man is ahead in time within 90 deg; outside the
  zone with the aim near the body -> lob / cross with no target; else the nearest eligible mate, and the space test plus
  the 4096-wide lane decide shot or lob; under pressure 3+ a `random(6 - level)` picks; it always resets the plan to 0.
- **The shot score** `0x940D30` (0..100): the tactic byte / 10 and a skill term, +10 / +20 for blocked cones and his
  position 32 ticks ahead, two dice on the tactic row (+10 each), +10 with the side's heading, a bonus in the box, +100
  with the first-man flag and a long possession; then a heading limit (90 / 98.4 / 123.75 deg, the widest on a roll of
  score / 2 percent) and four cones toward the penalty spot that **get stricter as the score rises**.
- **Shoot or kick** `0x96A850`: under little pressure the man without a cursor kicks ahead; else a roll against +0x72;
  a **trailing team shoots even through a blocked cone**.
- **The pass, 1 in N** `0x9458A0`: N starts at 20 and is halved by three tactic rolls, tuned by the team phase (phase 5
  doubles it far up the pitch); a hit with the mate 3 to 14 m away posts a kind-9 request.
- **The pass dice** `0x95C5E0`: N from the passing rating and a phase table; up to three rolls, each scanning the ten
  mates with a different lane tester (`0x9484D0`, `0x947F60`, `0x9470E0`, `0x947760`, the forward target `0x946810`),
  and last the through-ball rating loop (`0x9462B0`: 2 = pass now, 1 = request kind 3).
- **The receiver in mind** `0x957D00`, **the flank table** `0x950B20`, **kick it away** `0x949D10`: as in §16.3, now in
  code with every gate and constant.
- **The dispatcher** `0xC05170`: two passes over the ten slots (counter byte set first), expired slots cleared, the
  owner's handler `0xC9F0F0[kind]` run (4 = clear and stop, 3 = stop, 2 = busy, 1 = clear and go on); kind 5 ends a "go"
  request when he has run 8 m + 0.25 m per ability point or reached the keeper's area; kind 2 drops a pass request when
  the other side wins the ball; kind 3 forwards to one of five variants (that last jump still runs in the original).

### 16.13 The carrier's tick, the end of a decision, the keeper step, the forward runner (15/12) [V: windowed check and both full matches identical; calls human / CPU: carrier tick 6488 / 9194, keeper step 53176 / 104582, forward runner 3326 / 6537; `0xC6A440` 4189 / 7629 calls but every one continues in the original at a stop point, so only its first part runs rewritten]

- **The carrier's tick** `0x957640` `Pes6Ai_CarrierTick` (`game_carriertick.cpp`, group `ctx`): the plan chooser, the
  dribble level byte `0xCB5382` (3 fixed in mode 2, else from his dribbling attribute), the pending action, the switch on
  the action class (§16), then in normal possession the request queue `0xC05170`, the button timer `0x965E60`, the flank
  and receiver picks and the plan handler by +0x1E0; staged buttons are flushed when no button is set.
- **The end of a decision** `0xC6A440` `Pes6Ai_EndDecisionChooseNext`: frees the team-task byte the ended decision held
  in `0xCB52A4..0xCB5309` (20 decisions), clears the decision memory, and picks the next one: from the restart kind
  (`0x591F24`: 2 -> 3, 3 -> 1, 1 -> 2) or, in open play, **8 for the team with the ball and 36 for the team without**;
  the cover job `0xC230D0` runs after decisions 13, 33, 23, 22, 18.
- **The keeper step** `0x9E02F0` `Pes6Ai_KeeperTick` (`game_keeper.cpp`, group `kpx`; the rewriting agent's own test,
  about 1.5 million states, found and fixed one wrong address before delivery): the per-tick class step of the keeper
  (classes 128..173) and of receivers and carriers. It decides little itself: it asks the choosers (`0xC567F0`,
  `0x9BFEB0`, `0x9DDCF0` / `0x9DF1F0` / `0x9DFC70`, the action chooser `0x9DFF20`) and executes their answers. A reaction
  counter (+0xAC) reloaded from the ticks table; the threat of the opposing first man, "may handle" and "the ball heads
  into the goal" stored each tick; the keeper's point kept within ±52.1 m along and ±2.67 m across when he is behind his
  line; a CPU keeper with the ball 25 m+ away and no shot may come off his line (class 24, 128 frames).
- **The forward runner** `0x91C9C0` `Pes6AiJob_ForwardRunner` (`game_forward.cpp`, group `frx`, training_free overlay;
  the agent's test: 600,000 states): picks who of the team with the ball makes the forward run (decision 15) and writes
  his id in `0xCB5309 + side`. The carrier himself may go (roles 1..7, 10..14, team level 2+, dice on his attack and
  his +0x6A ability); otherwise the job walks the eleven men of the side in order with one gate per **role group**
  (forwards often, on their +0x82 ability; defenders only at level 4; midfielders by level with a 1-in-5 roll; the
  sweeper 1 in 5; full-backs 1 in 10 with a partner veto; the stopper 1 in 20), an **urgency** bonus for a team behind or
  2+ goals ahead in the second half, and a final dice from ability, attack and urgency (score 8+ always goes).

### 16.14 How the goalkeeper decides: the choosers (`game_keeper2..4.cpp`) and two more team jobs (`game_jobs2.cpp`) (15/12) [V: both full matches identical, every function called in both (e.g. hands/dive/claim/save 35564 / 59795, may-he-handle 39540 / 71255, where-he-stands 35923 / 60852); plus the rewriting agents' own instruction-level tests]

The keeper step (§16.13) only executes; these choose:
- **Hands, dive, claim, save** `0x9DFF20` `Pes6Keeper_ActionChooser`: a positioned keeper with the ball in play and no pad
  on him becomes "ready" (class 157); a ball 12 m+ away does nothing; with nobody or the keeper on the ball the chain is
  hands -> dive -> claim -> save; with an opponent on it, the dive only when the heading is 104+ off, and the save gated
  by the predicted x when `0xA09950` says it is a shot.
- **May he use his hands** `0x9BF770` `Pes6Player_CanKeeperHandleBall`: the restart and match-flow states, the ball in
  his own area (x at most -36 m by goal direction, |z| at most 20 m), then the touch history of the ball kind by kind
  (a back-pass rule).
- **The reaction** `0x9DFC70`: a shot coming (ball 3 to 16 m away, its predicted x after 28 frames inside the goal
  line) -> react A (`0x9DDCF0`) if he may handle it, else B; a close keeper who may not handle it asks for a clearance.
- **Nobody on the ball** `0x9DDCF0` `Pes6Ai_KeeperReactBallFree`: three candidate points (target, current, alternative)
  with costs; a "threat" flag from the forecast ball x; **his rating biases the costs** (8 x (rating - 50)^2 on one side
  or the other: a good keeper stays, a poor one goes); a four-bit mask (may handle, target in his half, inside the box
  width, reaction counter out) decides between going for the ball, waiting, acting on the target or releasing it to a
  team-mate.
- **The opponent touched it last** `0x9DF1F0` `Pes6Keeper_ReactOpponentTouched`: three meeting points (opponent,
  team-mate, keeper; his reach height grows with +0x8C); he races the opponent to the ball and **comes out only when
  his meeting point is in his box**, whose size grows with his skill (x below -9753 + 20 x skill, |z| below 2344 - 2 x
  skill).
- **Where he stands** `0xC567F0` `Pes6Keeper_ChoosePoint` (26-case table): a step of at most 1.5 m toward his target;
  the line point (z shaded by the sine of the bearing to the ball, amplitude 8 m); closing down the opposing first man,
  capped at 3/4 of his distance to the goal line; the human pad.
- **Caught it?** `0x9D8C10`; **the cover job** `0xC230D0` (a kind-12 order in the 22 slots at `0xCB595C`).
- **Team jobs** `0x91F2D0` (the gate), `0x91F370` `LateBoxRunner` (the midfielder who makes the late run into the box,
  decision 20, the one nearest the offside line), `0x91F8D0` `WidePresser` (who presses the build-up, decision 53, the
  lowest cost of |z| + |x - offside line| + |z - ball z|).

### 16.15 The keeper subtree: planning, timing, covering (`game_keeper5..9.cpp`, 15/12) [V: both full matches identical, e.g. the reaction gate 7883 / 9703 calls, the cover approach 3575 / 4480; `0xC549E0` never runs in the two matches and is not installed; agents' own instruction-level tests caught two real bugs before delivery]

- **The meeting point** `0x9DCC40` (threatened) / `0x9DB730` (calm): his **reach height** = -(factor x (148 + reach byte
  +0x8C / 4)) / 183, factor 584 against a slow ball, 544 against a fast one, 358 close-range; then the ball intercept
  search, the step budget cut by a ticks-table byte, and the wanted speed = distance / remaining steps.
- **Go or wait**: `0x9DD310` the reaction gate (react at once on a free kick to him, a ball close and fast along his
  heading, or by the ball's last action: a time = ball speed / 8192 + 18..40 frames + his reaction delay, against a
  limit); `0x9DB360` commit (the alternative point must be cheaper than the target with a 262144 bias against a keeper
  not set); `0x9D9800` go on (his ticks to the current point + rating / 5 against the target's); `0x9DABB0` "may he go
  for the ball now" (his time to the point = sqrt(cost) / 6656 against its ticks, with a tolerance byte);
  `0x9DBDA0` commit to a planned move (deep / very deep target, 0.9 x his speed, biases for being set).
- **Covering** `0x9D9C50`: a spot from the ball forecast led by the opposing man's velocity, the bearing to his goal
  line, cases 5 / 2 / 0; `0xC55C50` **the cover point against the marked man: pushed out 9 x rating + 12 m-units (3072),
  scaled by the heading gap and the depth of the ball, x1.5 deep near the posts, capped at 15 m** (a better keeper comes
  further out); `0xC549E0` the point from the ball plan.
- **Releasing** `0x9D8F10`: the ball to a team-mate, who is ordered into class 24 "receive the keeper's ball".

### 16.16 Two more keeper helpers, and the ball intervention read (15/12)

- `0x9D8100` `Pes6Keeper_CheckPointAgainstFirstMan` and `0xA2A010` `Pes6Ai_EstimateApproachOffset` (`game_keeper10.cpp`,
  group `k10x`) [V: both full matches identical, 981 / 1388 and 6122 / 13361 calls; `PES6_REWRITE=all` (612 rewrites) identical]: the check of the refreshed
  keeper point against the opposing first man (hold, tackle class 13, or the loose-ball control) and **how far the
  keeper may come out toward the first man: a probe walked out along the aim from 0.25 m until he could no longer get
  there in time, at most 16 m**.
- **The ball intervention** `0xA26180` `Pes6Player_TryBallIntervention` (2169 instructions, `game_decide_intervention.cpp` with `game_intervene.cpp`, group `ivx`)
  [V: windowed check 373 / 373 identical, both full matches identical, 22863 / 39115 calls. The revised decision separates goal defence,
  chaser priority and challenge selection. The lower-level actions still preserve register values at checkpoints]: the
  ball must be in play or last touched by an opponent; nothing if the opposing selected man is already in line with the
  ball; a reach gate (out of reach, too high at y -624); with nobody on the ball a slide tackle first, a header / volley
  within about 2 m; a squad attribute against the ball height and the own-goal distance may start the sliding
  intervention (class 68); otherwise the partner and the opposing man are compared by their distances to the ball, the
  opponent's action class and his predicted kick heading; the ball projected 5 / 8 / 10 / 17 ticks ahead, a speed band
  and random dice choose; the tackle is built with motion 727 / 729 / 733 and class 13.

### 16.17 Where the two chasers get their measurements (15/12)

[F] `0x973EC0` in `game_logic1.cpp` writes the two per-player arrays used by the intervention and
restart decisions. The origin is the player at `0x58E5B0 + 0x240 * id`. The update takes the live
ball's bearing (+0x10C) every tick. It takes the square (+0x110) and linear range (+0x114) from
the X/Z trajectory sample selected by `0x5926DC`. Do not treat +0x110 as a countdown.

The remaining measurements alternate by player id and tick parity. A forced update or selection
in the side's pair at `0x591E4F + 2 * side` bypasses that throttle. The two goal bearings and their
squares occupy +0x118..+0x124. For each other eligible id, +0x128 + 2 × id holds the bearing from
truncated X and inverted-Z deltas. +0x158 + 4 × id holds a square computed from the **unrounded**
deltas. The two lists at +0x1B4 are sorted by those squares. The strict comparison preserves ties.

| Consumer or related producer | Observed use [F] |
|---|---|
| `BDB730`, `BDB8B0` | Roster availability uses the actor and squad flags. The on-pitch variant also excludes class 255. |
| `944A50` | Score restart targets against the ten opposing outfield players, using the taker's bearing and distance arrays. Candidate +0x202 holds the score and +0x20C a mode. |
| `A26180` | Beyond 2048 units an outfield player needs a place in the pair. After `987BF0` refreshes it, the second yields if the first is tackling (class 13) and either before frame 3 or within a squared distance of 65536. |
| `954910` | If the pass heading is 0xFFFF, try the sector and current aim, then scan eight directions at each of three thresholds. The two rows at 0xCB5408 have stride 9. |
| `AF8870`, `930240` | The run chooser steers by at most 512 units, caps speed and continues the clip or picks a transition. The movement sampler applies heading, travel and speed from frame keys. See GAME_ANIM_MAP §6. |
| `99DCB0`, `99D5E0` | Build eight virtual pads of 24 bytes (four button words and eight analog bytes) and refresh formation coordinates for the ten outfield roles on each side, respectively. |
| `9B4D70`, `208210` | Each replay entry is 852 bytes. Resource lookup searches 205 ids, with 205 as the miss value. |
| `12B220` | A geometric test outside the overlay. Reject a near-zero determinant, then a point outside the triangle. Optional u, v and t outputs are written even for a final negative t. |

[I] The throttling favours the players who may have to act on this tick. A stored range and the
live ball heading can refer to different positions even when refreshed together.

Open follow-ups include the plan-12 paths without match coverage and the original tail of the
kind-3 request in §16.12.

### 16.18 From team strategy to the player closest to the ball (15/12)

[F] `984E90` samples manual strategy input once per frame. The first four buttons
of each team select up to four entries at `CB52BF + 4 * team`. Strategy 11
selects formation 2 when available. Strategy 10 can override it with formation 1.
`290C00` reads one of the 82-byte rows at `5A2020 + 360 * team`, copies three
settings per player and translates the marking index to a slot on the opposite
side. An index of 255 clears the mark. Team (`P+12`) and side (`P+13`) are hex
offsets and have distinct uses.

[F] `906220` runs in `training_free`. It keeps a signed anchor at `CB5312` per
side and keeps the previous value for changes of at most 1024 units. It combines
the direction of attack, tactic and phase with the ball and team positions.
The line at `CB530E` moves by one eighth or one quarter of the distance to the
new target, depending on direction. The final limit applies after this smoothing.

[F] `988E10` updates the two bytes at `591E4F + 2 * side`. Normally it scans ten
outfield players. Possession, action 11 or an existing keeper selection can bring
the keeper into the scan. The owned and loose ball paths have different eligibility
and ordering rules. `997D60` checks possession, then the control state, first
chaser and up to eight 40-byte cursor records. The failed side test at `997DFC`
is a scheduling point. Its cursor flag test copies the full vector on MOVN.

[F] `A14EC0` publishes a cached intercept before returning whether it can be reused.
`B0FA80` uses bits 16 and 17 at `P+238` for the checked and blocked states.
`282F80` tests 22 actors. It filters by availability, side and possession,
then dispatches a contact test using the mode at `P+66` and ball speed.
`9CD440` dispatches keeper action classes, including `C1E010` for class 130.
The latter keeps target coordinates at `P+1CE/+1D0`, projects them into the
ball record in some modes and limits the target along the goal axis.

[I] The four formation bytes copied after the player loop appear to be team
settings. The two chaser indices are candidate roles, with pad ownership and the
ball state influencing which candidate actually acts. See REWRITE §51 for checks.

### 16.19 Who can meet the ball (15/12, Track A round 4)

[F] In `game_play_decisions.cpp`, the team and squad slot address the
ratings, while the side indexes the two chaser pairs. The player record
has a bearing at +0x10C, squared and linear distances at +0x110 and
+0x114, and decision flags at +0x238. The following offsets are hexadecimal.

* `A1DB30` sets bit 0x40000 once per player. With the normal flow query,
  state 5 keeps the existing assignment. Otherwise it compares the previous
  touch, control mode and the side-relative predicted ball position.
  `A2C060` can ask it to reassign the chase before requesting a new action.
* `A18050` tests bit 4 for a cached answer and bit 8 for a positive answer.
  It can select the current owner or call `987A90` for the other side. Its
  four tests of rating 112 add (99 minus rating) / 20 to a delay of 12, 18
  or 32 before conversion by `2AE670`.
* `B17570` checks two future ball positions and the nearest opponent.
  `B00DF0` handles the first reception decisions and the excluded `A46AB0` dispatches
  class 27. The latter can ask `A02250` to change action, then try
  `B17570` if that fails. `A02250` reads the live 24-entry table at
  `CAAC60` and checks +1A for a pending action. Four destinations with a
  pending action defer before any writes. `A35BF0` handles the initial
  challenge for classes 15 and 67, including the cost of pressing.
* `AEA150` checks a possible duplicate slide within 384
  units (squared distance at most 147456), then tests speed,
  direction, ratings and difficulty. `AAE520` sets +32 to the intended
  heading and can clear the fast approach before calling `AAC150`.
* `90AD50` in training_free reads the sprint bit 0x800 at +B0 first.
  Otherwise it considers +201, geometry, `90B0A0` and the limit derived
  from the square root of the squared distance. It returns 0, 1, 3 or 4.

[I] The role names describe the observed decisions. Some paths continue
in translated code with a live guest frame. See REWRITE §52 for boundaries
and test coverage.

### 16.20 Cursor switching, chasing and keeper movement (15/12, Track A round 5)

[F] In `game_control.cpp`, offsets below are bytes in decimal.

- `999150` decrements 22 individual delays at `592800+323` and updates two team
  counters at +345 every 30 ticks. Eight 40-byte rows at `592800` carry the
  pad (+0), enable (+3), switch request (+13), delays (+14/+15) and player
  (+16). The manual pass checks bit `400` hex at `CB62B0 + 24 × pad`. The
  automatic pass visits alternate rows on successive ticks. The phase table
  at `CAA260` can lock switching to a particular player. The three ranking
  searches resume in EE at `999B94`, `99A07C` and `99A3E4`. `C76CF0` builds
  the separate 24-byte HUD record at `CCBDE0`.
- `270630` updates attention for 22 players. The auxiliary countdown at +8
  distinguishes values below 128, the decision point at 128 and a long
  cooldown starting at 255. The two team scans each visit ten players.
  `908560` reads the initial free-run conditions and a random tick threshold.
  Role-specific adjustments resume at `9086A4`.
- `A1DB30` now continues at `A1DF80` in C++. The keeper and the first chaser
  have separate tests. The second chaser repeats the intercept probe on a
  scheduled tick using `591DC4` and `5926E4`. Later decisions still enter
  EE at `A1E150`, `A1E364` or `A1E968`. `A2C060` continues at `A2C514`
  through the cover, proximity and challenge checks. If these do not settle
  the action it proceeds to the timing test at `A2C830`.
- `A315B0` adjusts the intercept point along the chosen bearing, then
  limits it near the goal and touchlines. `A14020` checks the projected
  point, last touch, facing, speed and nearest opponent. One early success
  writes the sampling frame at player +68. Later tests resume at `A14650`.
- `9DA300` selects a reference point and keeper mode 21–25. `C552F0`
  adjusts depth and width from the goal, ball and marked player.
  `C20600` dispatches locomotion using the **separate** mode at player
  +58 and the nine entries at `CB3700`. One alignment branch checks
  both target headings against the facing before requesting clip 701.
- `BA74A0` follows phase and ball changes, chooses referee movement and
  blends a clip over eight frames. Gestures and new steering choices
  still use EE. `BC44F0` tests two end zones and the score difference
  before the outcomes at `BC46F8`.

[I] L1, attention and the names of the tactical decisions describe the
observed control flow. The tests in REWRITE §53 cover the paths reached
by the two pads.

### 16.21 Team lines, phases and chasing (Track A round 6)

[F] `907230` in training_free scans eleven players on each side for the
three deepest X positions. It records the second and third ids in
`591EE8` and `591EEC` plus side. The outfield players determine the
width. A second scan splits that width into three bands and computes X
limits in each. The two sides reverse both the inequalities and the
order of the bands. The phase updater `98ED90` visits 22 players and
writes +525, read by `98ED30`. A loose ball changes the choice of
reference record. The test for phase zero uses the midpoint of the
reference X and the live or saved ball X. Other phases use absolute
coordinates, including a central range up to 2304.

[F] Two pairs have different purposes. `987210` writes `591E53/54`
plus twice the side. It projects positions by 16 ticks, applies role
and action filters and scores squared distance to a point. Branch
`9873AC` skips the replacement when the radius is already at least
2560. This corrects the reversed bound in the excluded h7 rewrite.
`987EB0` updates `591E4F/50` plus twice the side. It first ranks
ten outfield players and then omits the winner while scoring the
second player. Its second scan includes a periodic incumbent discount,
goal-angle scaling and a class-67 override. A tie can replace the
second player, while the first scan requires a strict improvement.

[F] `985350` consumes changes to `591EEE + team` from the designated
controller or up to eight assignments. Values saturate at 0 and 4.
The button still counts at a limit. The resulting level is one of
the cached fields displayed by `C72620`. See REWRITE §54 for scope
and verification. [I] The three bands describe the shape of the team.
Their tactical use is a separate question.

### 16.22 From a chase to a ball action (Track A round 7)

[F] `A2C060` continues the timing draw at `A2C830`. It can latch
`player+72`, then compares the goal bearing with the approach angle.
The pressure level selects different tests of the projected X coordinate,
lateral gap, cover and opponent bearing. A successful challenge writes
class 15 and substate 4. The fallback can call `AF6840`. The two
versions of the close-range alignment test have distinct call sites.

[F] `A06F90` returns the choice used in several branches of `A02250`.
The same code can cause a direct change at `+22/+24`, a pending request
at `+26` or a remapping to class 5. `A01560` saves nine quadwords for
a speculative request. Rejection can restore the movement parameters
while retaining the retry counts. `A14020` checks the projected point
and timing, writing the accepted coordinates at `+108/+112` and a
possible hold count at `+68`.

[F] `A9E2C0` preserves ball fields `+5204/+5212` across eleven candidate
slots. Its class-69 branch stores the initiating player at `+72` and the
initiator's class at `+144`. One path also stores a projected point at
`+148/+152`. [I] These are responses to a nearby contest. The fields
have other uses in different classes.

[F] `908560` now handles twenty tactical modes after `9086A4`, including
the squad attribute adjustments to `+0x201`. Other modes still use the
training overlay. In `BC44F0`, two signed score cases feed stack flags
at +160 and +176. The elapsed counter at `CBD2CC` is compared with
120 times the tick scale. The detailed expiry rules can still run at
`BC4920`. See REWRITE §55 for the remaining boundaries.

[F] `A10C50` tests the two rival chasers and calls `A14EC0` on
the selected one. When the actor is second in its own pair, the
first player can still win the comparison against the saved point.
The final decision can set class 27, set class 15 or increment +78
if the player is already in class 15.

### 16.23 Player proximity lists, 973EC0 (Track A round 10)

[F] Each player has 23 unsigned squared distances at +0x158, indexed
by player ID. The two 11-byte lists at +0x1B4 and +0x1BF contain IDs.
The producer visits roster slots in order, skips the current player
and unavailable players, and fills the tail of each list with 255.

[F] From 9741D0 each side gets ten passes over a shrinking prefix.
The first 255 on the right ends the pass. A pair exchanges only when
the right square is strictly smaller, so equal distances retain roster
order. A stop at 974220 sees both IDs exchanged and the old pair index.
The other possible stops are 9741E8 (advance), 9741D8 (next pass) and
9741D0 (second team). See REWRITE §58 for the scheduler checks.
