# L'AI dei giocatori (fase 4, 1/12)

Terzo blocco della logica di gioco dopo la palla (`docs/GAME_BALL.md`) e il controllo dei giocatori
(`docs/GAME_PLAYERS.md`). Qui la mappa dell'AI per giocatore e la riscrittura del suo smistatore. Codice:
`recomp/game/game_ai.cpp` (gruppo `ai`). Fonti: `work/dis/game.dis`, `work/gen/game/raw/func_0096f290_0x96f290.cpp`,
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

- leggere e riscrivere i comportamenti più frequenti (contarli con `PES6_RANGE_TRACE` su una partita CPU contro CPU);
- `0xC6A440` (scelta della decisione), `0x96B070`, `0x9143D0` (i "canali"), `0x912D50`/`0x912530` (posizionamento);
- le palle ferme `0x953400`/`0x944A50`.
