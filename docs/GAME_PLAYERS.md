# I giocatori: chi li controlla, per tick (fase 4, 1/12)

Secondo blocco della logica di gioco riscritto in C++ dopo la palla (`docs/GAME_BALL.md`): la decisione "pad o CPU"
per ogni giocatore a ogni tick di partita e i comandi del pad scritti come "intento" del giocatore. Codice:
`recomp/game/game_players.cpp` (gruppo `players`), tipi in `recomp/game/game_types.h` (`MatchPlayer`, `PadCursor`).
Fonti: `work/dis/game.dis`, il codice generato (`work/gen/game`), `ext/pes6decomp` (`src/overlays/game/func_00AD0A20.c`
identica, `nonmatching/game/func_00AD0720.c`, `func_0099E470.c`, `func_00ACFAB0.c` sollevate),
`docs/GAME_INTERNALS.md` §5 e §9b. Tutte le funzioni sono in `game.ovl` (installate a ogni attivazione).

## 1. Il giocatore di partita (`MatchPlayer`, `Pes6MatchPlayers` `0x58E5B0`, 23 × 0x240)

Indice = id % 23; id 1-11 casa, 12-22 ospiti, il record 0 è l'arbitro. Campi usati dal controllo:

| Offset | Campo | Chi lo scrive / legge |
|---|---|---|
| +0x00 | id | |
| +0x04 | `info` → record di 0x80 byte (`0x58DA30 + id*0x80`); **+0x2C ≠ 0 = attivo** in questo tick | `0xAD0A20` (salta i non attivi) |
| +0x12 | squadra 0/1 | `0xAD0720` (confronto con il cursore +1) |
| +0x13 | lato: indice delle coppie `0x591E4F + 2·lato` / `0x591E50 + 2·lato` | `0xAD0720` |
| +0x16 | classe d'azione; 46 = mai a un pad | `0xAD0720` |
| +0x24 | stato del controllo: 0 sul pad, 1 tenuto dalla CPU, 2 ridato alla CPU | `0xAD0720` |
| +0x40 | ≠ 0: i tasti "tenuti" (+0xB8) diventano i tasti correnti (+0xB0) | `0x99E470` |
| +0x47 | **controllore: pad 0-7, 8 = CPU** (riscritto a ogni tick) | `0xAD0720`, letto da `0x99E470` e altri |
| +0x48 / +0x49 | bersaglio 1..22 / bersaglio tenuto | `0xAD0A20` copia +0x48 in +0x49 |
| +0xB0 / +0xB4 / +0xB8 | tasti correnti / nuovi in questo tick / tenuti; i 4 bit 0xF0 di +0xB0 = le direzioni | `0x99E470` |
| +0xFC / +0xFE | angolo della levetta sinistra / destra (u16, 0x10000 = giro), ruotati del quarto della camera | `0x99E470` |
| +0x100 / +0x101 | forza delle due levette | `0x99E470` |

I cursori dei pad `0x592800` (8 × 0x28, `PadCursor`): +0 pad (0xFF libero), +1 squadra, +3 modo (< 2: il pad guida un
solo giocatore), +0x10 l'id sotto il cursore (0xFF nessuno). Il pad virtuale di ogni pad: `0xCB62B0 + 0x18·pad` (+0
tasti, +8 i precedenti), le levette `0xCB6370 + 4·pad` (+0 angolo, +2 forza) e `0xCB6390 + 4·pad` (+0 angolo, +2
forza, +3 un byte di tasti con le direzioni).

## 2. Il flusso per tick

```
0x271BA0 tick di partita
 └ 0xAD0A20 Pes6Players_ControlTick
    ├ 0x989920, 0xBBB260
    ├ giocatori 1..21: +0x48 in 1..22 → +0x49
    ├ 0x973CA0; per 1..21: 0x973EC0(p, 0), 0x96B4A0(p)
    ├ per i 23 attivi (info+0x2C): 0xACFAB0(p)  ── la macchina a stati delle azioni (§8)
    │    ├ 0xAD0720 Pes6Player_ControlMode(p) → modo 0..15, smistato con la tabella 0xCAB3E0 (§8):
    │    │    1..8 = pad (modo−1) → 0x99E470 Pes6Player_PadCommands(p) (comandi dal pad)
    │    │    9/10 = CPU → 0x96F290 (l'AI, GAME_AI.md), 11 = comandi tenuti, 0 = la ripresa, 14 = rete
│    └ il gestore della classe d'azione +0x16 (66 funzioni) e 10 conti alla rovescia
    ├ per i 23: 0x9B37F0(p)
    └ 0xAFBFD0
```

## 3. `0xAD0720`: pad o CPU

- **id 1 e 12** (il primo di ogni squadra, quello delle riprese): se la palla è ai suoi piedi (`0x591E4C`) e la CPU
  non lo tiene (+0x24 ≠ 1) torna alla CPU (+0x24 = 2); poi CPU (+0x47 = 8) salvo un cursore su di lui: il suo pad, e
  +0x24 = 0 (pad < 8) o 2. Modo 0.
- **gli altri, durante una ripresa** (`0x591F24` < 8): la tabella `0xCAB420` (per tipo di ripresa) dice da dove
  partire: `0xCBCC62` e +0x24, poi `0xA07A50()`, poi `0x591F14` deve essere 0; allora i cursori della sua squadra:
  uno con +3 < 2 → "1", altrimenti "2" (registro s0); un cursore su di lui → +0x47 = quel pad, **modo = pad + 1**.
- **altrimenti la CPU** (+0x47 = 8): se è uno dei due della coppia del suo lato, o `0xA0D0F0(p)`/`0x96D040(p)` ≠ 0:
  con lo stato di flusso 12 (`0x9E1C90(1)`) e `0xBF6280()` = 0 → 11; classe d'azione 46 → 11; "1" (un pad a
  giocatore singolo in squadra) con +0x24 ≠ 1 e `0x591F14` = 0 → **9** (compagno di un umano); altrimenti **10**.
  Se no **11**.

## 4. `0x99E470`: i comandi del pad

Solo se +0x47 < 8. Tasti: correnti dal pad virtuale +8, nuovi +0 (azzerati se `0x591DD9` > 0); con +0x40 i tasti
tenuti diventano correnti, altrimenti si tengono quelli correnti. Le due levette: angolo e forza; l'angolo ruotato
del quarto di campo della camera `0x59274A` (0 → −0x4000, 0x8000 → +0x4000, 0x4000 invariato). Se non ci sono
direzioni in +0xB0 e il flag `0x591972 + 36·pad` è 0, le direzioni vengono dal byte di tasti della levetta destra.
Poi: con lo stato `0x592743` = 12 e la camera a 0x4000 → `0x99E7D0(p)`; altrimenti le direzioni ruotate allo stesso
modo (bit 0x70/0x80 o 0xE0/0x10 scambiati) in `0x591E7C`. Con `0x591C09` = 5 anche `0xB29EE0(0x5E3810, p)`.

## 5. Riscrittura e verifica

Gruppo `players`, riprendibile, `wholeRam`, in `game.ovl`. Verifica e numeri: `docs/REWRITE.md` §24 (0 differenze
sulla run base e su un primo tempo CPU contro CPU, `[statehash]` identico sulla partita intera con tutte le
riscritture).

## 6. Prossimi passi

- i gestori delle classi d'azione (§8: 66 funzioni, `0x97DF20` per la classe 7 da 5.251 istruzioni), dove nasce
  davvero il movimento (§7);
- l'AI: `docs/GAME_AI.md` (smistatore riscritto; restano i comportamenti, la scelta della decisione `0xC6A440`);
- il cambio giocatore con L1: `0x999150` (2.277 istruzioni; `0x9983C0` fatta, §9);
- `0x99E7D0` (comandi del pad con la camera di lato, flusso 12).

## 7. Dall'intento alla velocità (+0x1C) e alla direzione (+0x28) [F]

**Non c'è una funzione "movimento".** Trovato con `PES6_RANGE_TRACE=930000-c00000` + `PES6_WATCH_MEM` sulle parole
+0x1C e +0x28 del giocatore 2 (`0x58EA4C`, `0x58EA58`) nella run base: le scrivono **i gestori delle classi d'azione**
di `0xACFAB0` (§8) nel proprio corpo, soprattutto `0x97DF20` (classe 7, palla al piede: 8 scritture di +0x1C e 25 di
+0x28 nel disassemblato), poi `0xAFB7C0` e altri, sempre dopo una delle primitive qui sotto. Il flusso:

```
pad   0x99E470: tasti +0xB0/+0xB4, levette +0xFC/+0xFE (angolo) e +0x100/+0x101 (forza)
CPU   0x96F290: decisione +0x1DD, comandi +0xB0/+0xB4, +0x74/+0x78                 (GAME_AI.md)
        │
0xACFAB0 → gestore della classe +0x16 (§8)
        ├ direzione voluta: 0xA70990 (+0x228 dalla levetta) o 0x9B3480 (angolo verso un punto)
        ├ direzione +0x28 girata verso quella voluta: 0x9B32D0 / 0x9B3220 (passo massimo, scalato a 60/0x591DF0)
        ├ di quanto è girata: 0x9B3070 / 0x9B30B0 (distanza sul cerchio, intera o /256)
        └ velocità +0x1C: scritta dal gestore (frenata con 0xB00970, limiti con 0xA13E50)
```

| Indirizzo | Nome | Cosa fa |
|---|---|---|
| `0x9B3070` | `Pes6Heading_Distance` | \|a − b\| sul cerchio (u16, 0x10000 = giro): la via più corta (chiamata 3.646 volte nel codice) |
| `0x9B30B0` | `Pes6Heading_DistanceCoarse` | la stessa in 1/256 di giro |
| `0x9B32D0` | `Pes6Heading_TurnToward` | corrente → bersaglio di al più `passo` (arriva al bersaglio se è più vicino) |
| `0x9B3220` | `Pes6Heading_TurnTowardRate` | lo stesso con passo·60/`0x591DF0` (la frequenza dei tick) se ≠ 0 |
| `0x9B3480` | `Pes6Player_AngleTo` | direzione dalla posizione (+0xE0, +0xE8) a (x, z): `0x1CD6B0` (atan2 a virgola fissa) di (−(z − pz), x − px) |
| `0xB00970` | `Pes6Player_SlowDown` | +0x1C −= n, non sotto 0 |
| `0xA13E50` | `Pes6_MinS32` | min con segno |
| `0xA70990` | `Pes6Player_StickTarget` | +0x224 = +0x228 = la direzione del corpo +0x26, +0x4C = 0, `0x5922D6` = 0; scatto (+0xB0 & 0x400) accettato da `0xA427F0(p, 1)` → +0x228 = levetta sinistra +0xFC; altrimenti, per un pad con l'opzione `0x591972 + 36·pad`, la levetta destra +0xFE (forza +0x101 ≠ 0) o +0x26 (decide il tasto +0xB0 & 2 o la forza, secondo `0x591974 + 36·pad`); +0x4C = 4 quando c'è un bersaglio |

Campi nuovi: +0x1C velocità (s32) [F], +0x26 direzione del corpo e +0x28 direzione di marcia (u16) [I: la palla al
piede prende +0x26, la previsione +0x28, `GAME_BALL.md` §3], +0x224/+0x228 direzioni voluta prima/dopo [I], +0x4C "bersaglio di direzione presente" (4), +0xE0/+0xE4/+0xE8 posizione (float).

## 8. La macchina a stati delle azioni `0xACFAB0` [F]

Un tick di un giocatore attivo (chiamata da `0xAD0A20`), tre stadi, riscritti in `recomp/game/game_actions.cpp`
come funzioni separate:

1. **chi lo guida**: il modo da `0xAD0720` (in una partita in rete, `0x591C09` = 5, prima l'aggancio `0x5E3944`; 13 =
   no), l'arbitro (id 0) è il modo 15. Poi +0x238 = 0, la direzione di porta +0x14 come float in `0xCB5324`,
   `0x209830(info)`, e il codice del modo dalla tabella `0xCAB3E0`:

   | Modo | Codice | Cosa fa |
   |---|---|---|
   | 0 | `ctlRestart` (`0xACFBA4`) | il battitore di una ripresa: comandi azzerati (con `0x591DD1`/`0x591DD2` anche `0x591E14` e i bit non di direzione); `0x983130(p)` sceglie: 4 pad (`0x99E470`), 3 palle ferme (`0x953400`, `0x944A50`), 1 AI, 2 `0x983260(p, 12)` + AI, 0 `0x983260(p, 37)`; poi sempre `0x9E02F0(p)` (6.368 byte, il passo della ripresa) |
   | 1..8 | `ctlPad` (`0xACFCBC`) | `0x99E470` (comandi del pad), +0x24 = +0x1D5 = 0; durante il gioco (`0xA07B40`) `0x983260(p, 37)` |
   | 9 | `0xACFCEC` | +0x24 = 2, l'AI; direzioni in `0x591E7C` |
   | 10 | `0xACFD10` | l'AI; con `0x591DD1`/`0x591DD2` i comandi ridotti alle direzioni; +0xB8 = +0xB0, `0x591E7C` |
   | 11 | `0xACFD54` | +0xB0 = +0xB8 (i comandi del tick prima) |
   | 14 | `0xACFD8C` | l'aggancio di rete `0x5E394C(0x5E3950, p)` |
   | 12, 13, 15 | — | niente |

2. **l'azione**: la classe +0x16 sceglie uno di 66 gestori (`kActions`, catena di confronti nell'originale: v1 resta
   l'ultima costante confrontata). Fra i principali: 0 `0xACA520`, 1 `0xAC8D40`, 2 `0xABA120`, 3 `0xAB7970`, 4/251
   `0xAD7000`, 5/6 `0xA7C090`, **7 `0x97DF20`** (palla al piede), 8 `0xA70B00`, 9 `0xA95C30`, 11 `0xA813A0`, 13/68
   `0xAE6F90`, ...; 14 classi (46, 50, 51, 70-75, 78, 79, 81, 225, 226) passano dalla tabella di agganci `0x592310`
   (JALR); le altre `0x9CD440`;
3. **dieci conti alla rovescia** del giocatore (+0x62, +0x3E, +0x63, +0x65, +0x41, +0x3F, +0x44, +0x46, +0x40, +0x102),
   −1 a tick se non 0.

Le "17 tabelle di salto" della nota di prima erano una stima sbagliata: la funzione ne ha una sola (`0xCAB3E0`), il
resto è una catena di `beq`.

## 9. Il cambio giocatore per evento: `0x9983C0(player, motivo)` [F]

~52 chiamanti (passaggio, tiro, contrasto, palla ferma). Riscritta in `recomp/game/game_switch.cpp` (gruppo `switch`).
- **Ingresso**: in rete (`0x591C09` = 5) `0xB29CB0` e `0xB27500(0)` = 1 possono annullarlo; niente se la classe +0x16
  è 255. Il motivo (`a1 & 0xFF`, < 9) va per la tabella `0xCAA230`.
- **4 e 1**: il giocatore diventa il primo della coppia del lato (`0x591E4F + 2·lato`; col 4, se era il secondo, il
  vecchio primo scala al secondo posto). Se la CPU lo tiene (+0x24 = 1) cambia solo la coppia; altrimenti
  `0x998290(p)` dà il cursore: +0x10 = id, +0xE = `0x5926F0`, +0xF = `0x591BE4` >> 2, e `0x592940 + squadra` = +2
  del cursore (la testa della catena dei cursori della squadra).
- **8**: lo stesso, mai per gli id 1 e 12 (chi batte le riprese).
- **5**: lo stesso; un cursore in modo 2/3 cambia solo con la palla libera (`0x591E4C` = 0) e `0x9B33A0(p, x, z)` <
  0x90001 (x, z = il bersaglio della palla, +0x47C/+0xB7C).
- **0**: il cursore di `0x998290` (non in modo 2): +0xD = 1, +0xE = 0, +0xF = `0x591BE4` >> 2. **2**: +0xD = 2, +0xE = 0.
- **3, 6, 7: riassegnazione completa.** `0x278400()`; punto di riferimento = il giocatore (+0xE0/+0xE8) o la palla
  (id 0). Per ogni squadra con una catena di cursori: `0x278280(pad)` e il cursore diventa libero (salvo i pad a
  giocatore singolo, +3 = 0). Gli 11 della squadra hanno un punteggio, più basso = meglio: classe 1 → 16, chi ha la
  palla → 0, altrimenti la distanza `0x9B33A0`; termini per le riprese (1 punizione, 3 angolo, 6 rimessa dal fondo,
  8). Esclusi gli inattivi, le classi 255/70/79, chi è già su un cursore singolo; il portiere salvo ripresa 8, motivo
  7 o evento di 1/12. I migliori 8 restano ordinati (id a sp+280, punteggi a sp+208), i cursori liberi della catena
  (+2 = il seguente) prendono gli id in ordine (+0x10). Alla fine `0x987A80(0/1, 0, x, z)` e le coppie
  `0x591E4F..52` = `0x591E53..56`.
- **Un bug del gioco**: l'array dei punteggi è inizializzato con memset di 0x7FFFFFFF, che usa solo il byte basso:
  la soglia iniziale vale −1 invece di INT_MAX (riprodotto). Lo spostamento srotolato a `0x998E4C..0x998FFC` non si
  raggiunge mai (il punto d'inserimento è sempre fra 0 e 6).

`0x999150` (L1, 2.277 istruzioni: chiama `0xA09950` ×8, `0xA98F80` ×7, `0x2AE670` ×6, `0x9B34C0`, `0x9B33A0`,
`0x9B30B0`, `0xAB4370`, `0xAA9F90`) resta da fare.
