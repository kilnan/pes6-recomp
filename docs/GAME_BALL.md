# La palla: struttura, passo per tick, riscrittura (fase 4, 1/12)

Il primo blocco della logica di gioco riscritto in C++ (`recomp/game/game_ball.cpp`, tipi in
`recomp/game/game_types.h`). Fonti: il disassemblato (`work/dis/main.dis`), il codice generato (`work/gen/main`),
`ext/pes6decomp` (`src/game/match/ball/unit_0027A880/Pes6Ball_Update.c` identica, `nonmatching/main/
Pes6Ball_IntegratePhysics.c`, `docs/ball_physics.md`). Metodo e verifica: `docs/REWRITE.md` §1-§5, §22.

## 1. L'oggetto palla (`game::Pes6Ball`, `*(Pes6Ball **)0x3E7574` = gp−32252, in pratica `0x5A0B90`)

| offset | tipo | campo | chi lo scrive |
|---|---|---|---|
| +0x000 | u32 | modello/nodo della palla; la sua rotazione (quaternione a +0x40) riceve lo spin | creazione |
| +0x010 | float[3] | posizione x, y (negativa = in alto, a terra −28), z | integrazione |
| +0x020 | float[3] | posizione del tick prima | `Pes6Ball_Update` |
| +0x030 | float | vy, 1/256 di unità per tick (negativa = sale) | integrazione |
| +0x050 | s32 | velocità orizzontale, 1/256 di unità per tick | integrazione, calci (overlay) |
| +0x058 / +0x05A | u16 | direzione (0x10000 = giro) / quella del tick prima | integrazione / update |
| +0x05C | s16 | angolo verso la porta (`0x9B34C0`) | update |
| +0x062 / +0x063 | u8 | stato / stato del tick prima (0 ferma, 1 in aria, 2 rotola, 3 ai piedi, 4 piazzata) | integrazione / update |
| +0x065, +0x067 | u8 | due conti alla rovescia (a 0 di +0x67 gira `0x282F80`) | update |
| +0x066 | u8 | tick ai piedi (fino a 32): peso della fusione verso il punto di contatto | stato 3 |
| +0x06A / +0x06C | u16 / u8 | effetto (curl) e suo verso | calci, integrazione |
| +0x06E | u16 | conto alla rovescia tenuto a 1 salvo azione 1/2 | update |
| +0x074 | s32 | spin (segno = top/back spin) | integrazione, calci |
| +0x080 | s32 | ≠ 0: la palla piazzata ruota il modello | |
| +0x084 / +0x088 | u16 / s32 | azione / tick dell'azione (+1 a tick) | update |
| +0x0F8 | float | resistenza al rotolamento | |
| +0x47C, +0xB7C | float | argomenti di `0x9B34C0` | |

Stato della partita usato (`0x591E18`...): proprietario `0x591E18` (0xFF = giocatore 1), ultimi tocchi `0x591E19[10]`,
tick dall'ultimo tocco `0x591E24`, giocatore a cui è attaccata `0x591E4C`, ultimo tocco `0x591E57`, i tre del lato
`0x591E64`, punto di contatto `0x591E6C[3]`, "proprietario pronto" `0x591F14`, `0x591F30`/`0x591F38` (0x7FFF fuori
dall'aria). Giocatori: `0x58E5B0 + 0x240·(id % 23)` (0xFF → 1). Costanti: resistenza dell'aria `0x591BF8`
(4.551.266), portanza dello spin `0x591C00`, tick al secondo `0x591BE4`; dt = `*(float *)*(gp−32420)` (1,2 in PAL).

## 2. Il flusso di un tick

```
overlay match loop (0x981324)
  Pes6Ball_Update 0x286A60
    pos/dir/stato -> "prima"; 0x591E24 += 1; +0x88 += 1
    0x591F14 = proprietario fermo (+0x10 == 0) e +0x16 >= 0x80
    +0x6E: -1 se azione 1/2, altrimenti 1
    ultimo tocco (salvo 0x5926FD): touch[0] se = 0x5924B1, altrimenti touch[1]; i tre del lato
    Pes6Ball_IntegratePhysics 0x285100 (skip 0, ..., record del proprietario o 0)
    +0x5C = 0x9B34C0(palla, +0x47C, +0xB7C, 13465 * goalDirection dell'ultimo toccante o del proprietario, 0)
    +0x67 (0x282F80 a 0), +0x65
    0xC6ACA0, 0x9B21E0, 0x93F720 se lo stato del flusso (0x9E1C90(1)) != 1, 0x284EA0(0x2AE670(224)), 0x996190
```
`0x285100` è chiamata anche da `0x284490`, `0x284FC8`, `0x2850E0` (previsioni della traiettoria, skip ≠ 0: niente
rotazione del modello né effetti globali).

## 3. `Pes6Ball_IntegratePhysics` per stato

Prologo: dt = 1 se 0; in moviola (`0x2DCA30`, `0x8481D0`, `0x8B142D` = 0) dt /= `0x84B4C0(1)`, e nello stato 3 il
giocatore attaccato diventa il primo toccante se vuoto.

- **0 / altri**: velocità 0, vy 0, y = −28.
- **4, piazzata**: (non previsione e +0x80) il modello ruota una volta di (dir, −spin); poi 1 se vy ≠ 0 o y < −36,
  altrimenti 2.
- **1, in aria**: l'effetto gira la direzione (2048·dt·s / (curl·7·4096)); x, z con le tabelle dell'overlay
  `0xBBB990`/`0xBBB9C0` (componenti di (dir, s)), y += dt·vy/256; sopra −64 il vento (`0x2953D0` direzione,
  `0x295540` intensità); rotazione del modello (rotX dell'angolo dell'effetto, rotY di −dir, quaternione di
  sqrt(effetto² + spin²)/10240); se resta in aria: vy += dt·(188 + s·(s·w/`0x591C00`)/24576) (gravità + portanza);
  altrimenti il **rimbalzo**: perdita di velocità da |1 + vy| (più 2 se `0x288580`), atterraggi duri oltre 6016,
  vy = −vy·min(0x88 + s/512, 0xA0)/256 (oltre 9024: 184/256 e un termine fisso), y = −28, l'effetto gira ancora la
  direzione e cresce di 64, spin e velocità si scambiano, velocità negativa = la palla si gira (`0x9B0970`), troppo
  debole (vy > −376·dt) → stato 2. Poi l'attrito quadratico: v = sqrt(s² + vy²) (−0x2333 oltre 0x5800),
  s −= dt·v·s/4.551.266, vy −= dt·v·vy/4.551.266.
- **2, rotola**: s −= dt·(s − w)/32, w += dt·(s/20 + 384); x, z; (non previsione) rotazione del modello, vy = 0,
  y = −28 (saltelli di random(10) sopra 0x1800 con spin > 0), `0x591F30` = 0x7FFF; resistenza (+0xF8), −20,
  attrito quadratico su s compressa oltre 0x5800; w ≤ s; sotto 0x100 → stato 0.
- **3, ai piedi**: il giocatore attaccato (o il proprietario): previsione → stato 2 con la sua direzione +0x28;
  altrimenti bandierine del lato `0x591E67`, dir = +0x26, s = +0x1C, vy = w = 0, `0x27D650(0)`, proprietari
  aggiornati, `0x9B3560` calcola il punto di contatto, per alcune animazioni (639, 999, 641, 940) un secondo punto
  `0x9B36C0` fuso con peso min(w, 1); animazioni 568, 819, 111, 0: solo y = −28; altrimenti la posizione va verso il
  punto di contatto in `0x5926E2 + 1 − (+0x66)` tick (+0x66 contato fino a 32).

## 4. Riscrittura e verifica

Vedi `docs/REWRITE.md` §22.
