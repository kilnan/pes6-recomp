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
    ├ per i 23 attivi (info+0x2C): 0xACFAB0(p)  ── la macchina a stati delle azioni (17 tabelle di salto)
    │    └ 0xAD0720 Pes6Player_ControlMode(p) → modo 0..15, smistato con la tabella 0xCAB3E0:
    │         1..8 = pad (modo−1) → 0x99E470 Pes6Player_PadCommands(p) (comandi dal pad)
    │         9/10/11 = CPU → 0x96F290 (l'AI), 0 = il giocatore della ripresa, 14 = rete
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

- `0xACFAB0` (794 istruzioni, 17 tabelle di salto): la macchina a stati delle azioni per giocatore, chiamata da
  `0xAD0A20` per ogni attivo; smista il modo di `0xAD0720` con la tabella `0xCAB3E0`;
- `0x96F290` (l'AI per giocatore, 373 istruzioni) e `0x99E7D0`;
- il cambio giocatore: `0x999150` (L1 sul pad virtuale, 2.277 istruzioni) e `0x9983C0(player, motivo)`;
- l'esecuzione del movimento dall'intento (+0xB0.., +0xFC..) verso velocità +0x1C e direzione +0x28: da trovare
  partendo dai lettori di +0xFC/+0xFE.
