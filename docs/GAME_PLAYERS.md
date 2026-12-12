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

## 10. Le classi d'azione dal vivo: primo campionamento (12/12) [I]

Run `players_classes` (`match_cross_long.txt` fino a vb9000, `PS2X_WATCH_CHANGES` sulla parola +0x14 dei 22
giocatori): la classe +0x16 campionata una volta per vblank, quindi le classi che durano meno di un frame non si
vedono. 344 cambi, 29 classi diverse. Le più frequenti: 7 (49), 253 (43), 24 (39), 0 (35), 1 (23), 43 (22), 51 (22),
22 (18), 5 (15), 27 (14).

Sequenze ricorrenti, con un'ipotesi di significato da verificare:
- **calcio d'inizio e riprese**: 0 → 24 → 253 → 43 → 7 (22 volte la stessa catena): 24 e 43 sono con ogni probabilità
  "vai alla posizione della ripresa" e "aspetta/riposizionati", 253 uno stato d'attesa breve;
- **dopo un gol**: 24 → 51 → 253 (11 volte): 51 = esultanza o ritorno a centrocampo;
- **gioco**: 7 è la classe generica del gioco in movimento (è anche quella del gestore più grande, `0x97DF20`, §6), con
  uscite verso 22, 24, 51, 5, 27, 11.

Per dare un nome a ogni classe serve un campionamento per frame di gioco (sonda su `0xACFAB0` o un watch per tick)
insieme agli eventi della palla (passaggio, tiro, contrasto). **Correzione (§11):** le classi non passano dalla tabella
`0xCAB3E0`, che è quella dei 16 modi di controllo (§8), ma dalla catena di confronti su `+0x16` che parte a `0xACFDBC`;
il §11 dà gestori e nomi proposti, e rilegge le catene di questa sezione (253 è la classe del posizionamento per la
ripresa, con gestore proprio `0xBA27F0`, non un'attesa breve; 43 è il calcio d'inizio).

<!-- §11: scritto da Codex (gpt-6.3-astra, sola lettura) il 12/12 a partire da work/dis/game.dis, work/gen/game,
recomp/game e dai log di players_classes; verificato a campione da Claude: la catena dei confronti su +0x16 a
0xACFDBC (lbu v0,22(s0)), classe 4 -> 0xAD7000 e classe 5 -> 0xA7C090. I nomi restano proposte, con la loro
confidenza. -->
## 11. Le classi d'azione: nomi dal codice (Codex)

Indagine statica del 12/12 sulla build PAL SLES-542.03, confrontata con i campionamenti già disponibili in `work/`. I nomi sono proposte per le prossime riscritture C++.

**Una correzione importante rispetto al §10.** `0xCAB3E0` è la tabella dei 16 modi di controllo del §8. La classe d'azione è smistata da una catena di confronti che inizia a `0xACFDBC`. Ho ricostruito la catena dal disassemblato e confrontato tutti i suoi casi con `game_actions.cpp`.

| Dispatcher | Classi esplicite | Gestori distinti |
|---|---:|---:|
| `0xACFAB0`, chiamate dirette | 58 | 50 |
| `0xACFAB0`, chiamate indirette | 14 | 14 |
| `0x9CD440`, secondo dispatcher, soprattutto portieri | 23 | 21 |
| **Totale** | **95** | **85** |

Il primo dispatcher ha 67 siti di chiamata specifici per le azioni. Alcune classi condividono il sito, altre chiamano lo stesso gestore da siti diversi. **253 ha un gestore proprio**, `0xBA27F0`, chiamato a `0xAD0444`.

Anche la dimensione relativa dei gestori merita una correzione. Secondo `functions.csv`, il più grande è quello della classe 2 (43.720 byte), seguito da 14 (34.336), 27 (31.836), 11 (26.028) e 7 (21.008).

### 11.1 Come leggere le tabelle

- **[F]** il comportamento che dà il nome è riconoscibile nel codice o confermato dalle misure già disponibili. **[I]** interpretazione plausibile. **[?]** si conosce il comportamento tecnico, resta da identificare il gesto calcistico.
- Gli indirizzi dei gestori sono verificati [F], anche quando il nome è incerto. Tutti gli indirizzi sono esadecimali. Classi, sotto-azioni e numeri dei moti sono decimali.
- **Passa a** riporta le uscite principali individuate, senza pretendere di enumerare tutte le combinazioni dei sottostati. `→` indica una scrittura riconosciuta nel gestore, `via` una funzione chiamata, `obs.` una successione campionata. `altro` indica che la scrittura riguarda un altro giocatore. `—` indica che non ho identificato un cambio di classe.
- `M(n)` = richiesta di moto `0x209A00(info,n,…)`. `K` = applicazione del calcio mediante `0x284AB0`, che scrive fra l'altro direzione e velocità verticale della palla e aggiorna la storia dei tocchi. `P` = aggiornamento della traiettoria mediante `0x284E60`.
- `fine` = `0xAB3CB0`, uscita comune alla fine del moto. `coda` = `0xA02030`, applicazione della classe preparata in `+0x1A`. `C` = catalogo dei comandi e della palla `aiapi_cat2`, già descritto in `AI_API.md` §6.
- Il campo della sotto-azione `+0x18` viene normalmente letto con `lhu` e scritto con `sh`. Anche `+0x1A` è una mezza parola. La classe `+0x16` è effettivamente un byte.

### 11.2 Gioco corrente, possesso e contrasti

| Classe | Gestore | Nome proposto | Cosa fa | Passa a | Evidenza | Confidenza |
|---:|---|---|---|---|---|---|
| 0 | `0xACA520` | `control_ball` | Controllo di base, anche da fermo. Orienta il corpo, gestisce l'aggancio della palla, avvia la conduzione e i calci. M(25,111,819). | → 1,7,19,130. Via `9F9150` 2. Coda | `ACACF4` aggancio, `ACB95C` distacco, `ACB630` → 19. C | [I] |
| 1 | `0xAC8D40` | `approach_ball` | Calcola il punto da raggiungere e la distanza dalla palla, prepara il controllo o torna al gioco libero. | → 0,7,24,71. Via `A10C50` 15/27 | `AC900C/9064` bersaglio, `AC9188` angolo, `AC9F78` → 0. C, 1→0 ×134 | [I] |
| 2 | `0xABA120` | `dribble` | Conduzione vera e propria. Aggiorna velocità, direzione, distacco e riaggancio del pallone, seleziona i moti dei tocchi e le varianti di corsa. | → 0,19,24,25,64. Via `A01560` calci. Coda | `ABA960` aggancio, `ABAD00` contatto, `ABAB80` calcio. C, palla ai piedi 2.985/3.210 | [F] |
| 3 | `0xAB7970` | `recover_long_touch` | Misura distanza e direzione dopo un tocco, corregge la corsa e prova a riprendere la conduzione. | → 1,7,24,25,27. Via `9F9150` 2 | `AB7ABC`, `AB7E34/8C`, `AB82B0`, `AB8468`. Entrata anche da 25 | [I] |
| 4 | `0xAD7000` | `shoot` | Esegue il tiro, segue le finestre del moto, calcola il calcio e ammette l'annullamento. | → 1,24. Via `AD11C0` 64. Fine | `AD73B0` → `AD2A20` → K a `AD465C`. `ADA380` annulla con `0xA00`. C, 11/11 tiri | [F] |
| 5 | `0xA7C090` | `pass` | Passaggio al destinatario, scelta del moto e del tocco, gestione del giocatore dopo il calcio. Comprende passaggi alti e varianti di uno-due. | → 1,24,27. Via `A71800` altro 11/27. Fine | `A7E0B4/C0` tasti, `A7E260` → `A75010` → K a `A79624`. C, 17/17 | [F] |
| 6 | `0xA7C090` | `through_pass` | Variante dello stesso gestore del passaggio, selezionata anche per il filtrante. | Come 5. Obs. 5 | `9E9E5C–7C` sceglie 6 o 5 secondo `+0x4C`. C, comando `0x1000` | [I] |
| 7 | `0x97DF20` | `free_movement` | Movimento ordinario, soprattutto senza palla. Corre verso `aimX/aimZ`, gira, accelera, frena, cambia moto di locomozione e verifica se può intervenire. | Via `97CD90` 0,1,22. Altre uscite nel controllo e nell'AI | `97E1F4`, `97E5B4`, `97E724`, `97ECEC`, `97CE7C–A4`. C, palla ai piedi 4/631.969 | [F] |
| 8 | `0xA70B00` | `lofted_kick_setup` | Prepara un calcio alto, corregge l'orientamento, può eseguirlo direttamente o selezionare un'altra variante. | → 1,4,9,10,24,64. Fine | `A70DB4` → `A6D860` → K a `A6EB08`. `A71258` rotazione. `9E9E88` entrata da piazzato | [I] |
| 9 | `0xA95C30` | `lofted_pass` | Lancio o cross. Controlla il moto e la finestra del calcio, può trasformarsi in finta. M(9,205). | → 1,24,64. Fine | `A95F8C` → `A90AD0` → K a `A91AE4`. C, 9/10 comandi `0x2000` | [F] |
| 10 | `0xA6C360` | `clearance` | Calcio di liberazione o intervento diretto. Verifica palla, avversario, angolo e momento del contatto. | → 1,9,24. Via `AEA150` 13. Fine | `A6C640/650` intervento, `A6CBC0` → `A69150` → K a `A69E14`, `A6C9EC` → 9 | [I] |
| 11 | `0xA813A0` | `run_to_receive_pass` | Destinatario di un passaggio. Analizza la traiettoria prevista, cerca il punto d'incontro e prepara controllo, prosecuzione o giocata di prima. | → 14,19,24,25,27. Via `B00DF0` 2/14. Coda | `A72560` assegnata dal passaggio, `A82BC8/D8` bersaglio, `A86910` → 14. C, 11→14 ×53 | [F] |
| 12 | `0xAF3230` | `standing_tackle` | Intervento in movimento sulla palla vicina. Gira verso il contatto, frena e può proseguire con recupero, calcio o contrasto più impegnativo. | → 0,1,7,13,15,27. Coda | `AF376C`, `AF3A34`, `AF3ADC`, `AF4440`. C, 30 cambi di ultimo tocco entrando/restando in 12 | [I] |
| 13 | `0xAE6F90` | `slide_tackle` | Intervento prolungato, con direzione, avanzamento, possibile deviazione della palla, frenata e recupero. | → 0,1,17. Via `AE63E0` 24 | `A0730C–54` tasto `0x2000` contro il portatore → `A07788`. `AE7D9C` stato palla, `AE89F0` frenata | [I] |
| 14 | `0xB18620` | `trap_ball` | Primo controllo della palla in arrivo. Orienta il corpo e il tocco secondo la traiettoria, aggancia la palla e prepara conduzione o calcio immediato. | → 0,1,19,24,27. Via `9F9150` 2. Coda | `B19584` aggancio, `B19DF0` calcio, `B19F0C` conduzione. C, 86 acquisizioni, 14→0 ×72 | [F] |
| 15 | `0xA35BF0` | `challenge_for_ball` | Il giocatore designato è vicino alla palla. Valuta raggiungibilità, angoli e avversario, sceglie il tipo d'intervento. | → 19,27,67. Via altri gestori 12/13. Obs. 1,12,14 | `970BE0` e `ai_chase.cpp`, soglia `AA3540 < 0x14400`. `A36798`, `A37540`, `A37B74` | [I] |
| 16 | `0xB23230` | `contact_reaction` | Reazione a un contatto o interruzione del moto. Gestisce numerose sotto-azioni, l'orientamento e la ripresa del controllo. | → 1,24,253. Coda | `B22630` prepara la reazione e il moto, `B234A0` coda, `B23B7C–84` arresto. C, 16→24 ×48 | [I] |
| 17 | `0xB7C940` | `get_up` | Recupero dopo un moto che ha portato il giocatore a terra. Vale anche per il portiere. Ripristina velocità, orientamento e stato di gioco. | → 157. Via `B7B970` 0,7,253. Obs. 130 | `AB3D18–54` vi instrada i moti 645/678. `B7CE8C`. C, 137→17→130 | [I] |
| 18 | `0xACF1E0` | `recover_balance` | Breve correzione di velocità e direzione, con moti 266,462,506. Può preparare un calcio. | → 1,16,24. Coda | `ACF354`, `ACF418`, `ACF4BC`, `ACF7E0`, `ACF82C`. Entrate da 64 e 69 | [I] |
| 19 | `0xAC5020` | `turn_with_ball` | Conduzione con cambio di direzione e controllo ravvicinato. Aggiorna corpo, marcia, contatto e traiettoria. | → 0,1,24 e classe preparata. Via `9F9150` 2. Obs. 25,4,5,9 | `AC5158–64`, `AC5348–60`, `AC54FC`. C, palla ai piedi 2.236/2.284 | [I] |
| 20 | `0xC03440` | `collision_sequence` | Delega l'intera sequenza a `C02D10` e aggiorna il giocatore con `273EC0`. Ricorre prima di 79 e 17. | Via `C02D10` 1,7,24. Obs. 79 | Due sole chiamate a `C0344C/54`. C, 20→79 ×4 | [I] |
| 21 | `0xA8FD80` | `set_piece_support` | Azione di supporto alla battuta. Calcola direzioni e posizione rispetto alla palla, poi restituisce il giocatore al gioco libero. | → 7 | `BF1D80` chiamata da 48/54, `BF20A4` propaga 21 a giocatori collegati. `A90384/9C`, `A90680` | [I] |
| 22 | `0xA2E740` | `chase_ball` | Inseguimento del primo uomo. Aggiorna il punto d'incontro, può arrivare al contrasto o giocare di prima. | → 1,7,24. AI → 15,23. Altro → 67. Coda | `970BE0`, `A2EF28/2C` bersaglio, `A31520` → `961AB0` (FirstTime), `A3154C` calcio | [F] |
| 23 | `0xA2A4C0` | `support_chase` | Secondo uomo nell'inseguimento. Mantiene un punto di avvicinamento e può diventare il primo uomo. | → 1,7,15,22,24 | `ai_chase.cpp`, `A2AE5C/AC` bersaglio, `A2ACDC` → 22, `A2B0A4` → 15 | [F] |
| 24 | `0xACCFD0` | `recover_to_play` | Stato di raccordo dopo un'azione. Frena o arresta, riallinea la direzione, richiede moti di recupero e sceglie fra gioco corrente e interruzione. | → 0,1,7,27,253. Via `C1EE80` anche 130 | `ACD5B4`, `ACD600`, `ACEBC8` M(913), `ACEBE4` → 253/20. C, 24→7 ×104 | [F] |
| 25 | `0xAB6280` | `sprint_dribble` | Corsa lunga con la palla. Calcola la direzione del prossimo tocco e la riaggancia durante la corsa. | → 1,3,19,24. Via `9F9150` 2 | `AB6D74`, `AB7418`, `AB7674` aggancio. `AI_API.md` §6, R1 ripetuto. C, 1.428/1.433 ai piedi | [F] |
| 26 | `0xA28AD0` | `move_to_predicted_contact` | Insegue un punto preparato, orienta il corpo, verifica punti di contatto, può arrestarsi. Anche nella preparazione dell'angolo. | → 1,7 | `9EF5BC` sotto-azione 4, `ADDE4C` altro giocatore, `A2947C/A29628` contatto | [I] |
| 27 | `0xA46AB0` | `meet_loose_ball` | Cerca l'intercetto sulla traiettoria libera, anche in aria. Corregge il punto d'incontro, seleziona controllo, contrasto o calcio di prima. | → 1,7,15,19,24,25,130. Via `B13270` 14, `9F9150` 2. Coda | `A46E74`, `A47354`, `A4815C/74`, `A48CCC`. `ai_chase.cpp` consente il tiro da 27. C | [F] |

### 11.3 Calci in movimento e gioco aereo

Un gruppo particolarmente riconoscibile è quello scelto da `0xA41BE0`. Con il comando di tiro (`+0xB4 & 0x8000`) valuta la palla futura, la velocità, gli angoli e diversi candidati di moto. Da `0xA41F70` in poi prova, fra gli altri, i selettori delle classi 32, 33, 66, 30 e 31.

Per varianti molto simili conviene conservare il numero della variante nel nome finché non si identifica il moto. Il parametro di `0xADD850` è un buon discriminante del trattamento successivo al calcio.

| Classe | Gestore | Nome proposto | Cosa fa | Passa a | Evidenza | Confidenza |
|---:|---|---|---|---|---|---|
| 29 | `0xA527E0` | `aim_at_corner` | Imposta nella previsione della palla un angolo del campo, conserva la propria posizione come bersaglio e controlla la distanza dalla linea di fondo. | → 7 | `A52830` X = 13465 × direzione di porta, `A5285C/68` Z = ±8729, `A528DC` | [F] |
| 30 | `0xA392F0` | `first_time_shot_2` | Calcio diretto con calcolo di direzione e forza, distacca la palla e la mette in stato 4. | Via fine. `ADD850(2)` può assegnare 26/27 ad altri | Selettore `A3A3A0`, `A393D4` distacco, K `A3A0C8`, `A3A100` | [I] |
| 31 | `0xA3DC60` | `falling_shot` | Calcio con controllo del punto di contatto e possibile caduta. M(678/681) e recupero a terra. | → 17/64 o 17/65. `ADD850(11)` | Selettore `A3E450`, K `A3E198`, `A3E3EC–E41C` | [I] |
| 32 | `0xA3EB60` | `first_time_shot_3` | Calcio diretto con spin, distacco, aggiornamento della palla e della velocità del giocatore. | Via fine. `ADD850(3)` | Selettore `A3F070`, K `A3ED10`, `A3ED30–6C` | [I] |
| 33 | `0xA3AAA0` | `first_time_shot_1` | Calcio in movimento. Corregge velocità e direzione, verifica il contatto e applica lo spin. | Via fine e `B7C7F0` 17. `ADD850(1)` | Selettore `A3B850`, K `A3B660`. §10, giocatore 18, 27→33→17 | [I] |
| 34 | `0xA56850` | `aerial_shot` | Corregge corsa e orientamento per una palla alta, cerca il contatto e calcia. M(106,109). | → 0,1. Via fine e coda. `ADD850(0)` | `A569E0`, K `A57BC0`. C vb38383 e 43704, tocco a Y −581 e −566 | [I] |
| 36 | `0xA65BD0` | `aerial_touch` | Intervento sulla palla in volo. Gira, accelera o frena per raggiungere il contatto e delega il colpo. | Via fine, `AA0110` 27 | `A65CA4`, `A65F04–4C`, `A662D0` → `A5FB50` → K `A61D28`. C | [I] |
| 37 | `0xA65BD0` | `aerial_clearance` | Variante di 36 selezionata se la classe attuale o preparata è 65,10,37 o 40. | Come 36 | `A68BBC–C44` distingue esattamente 36/37. C vb45357, contatto a Y −656 | [I] |
| 38 | `0xA53EA0` | `aerial_play` | Segue l'altezza prevista della palla, adatta il movimento e gestisce un intervento aereo. | → 24. Via fine, `AA0110` 27 | `A62290` selettore, `A63B4C` → 38, `A54664` contatto, `A54FE4` → `A5FB50` | [I] |
| 39 | `0xA53EA0` | `header_shot` | Ramo specifico per la conclusione di testa. Calcola direzione, effetto e velocità del colpo. | → 24. Via fine. `ADD850(0)` | `A54058/A54744` test esplicito 39, K `A54FA0`. C vb47148/60418, Y −516/−551. `AI_API.md` §6 | [I] |
| 40 | `0xA53EA0` | `defensive_aerial_play` | Variante di 38. Il selettore confronta l'altezza futura della palla con quella del contatto, può azzerare la velocità verticale. | Come 38 | `A63A70–BC` → 40. `A68BE4` la raggruppa con 10/37/65 | [I] |
| 42 | `0xA380B0` | `first_time_lofted_kick` | Controlla il punto di contatto, distacca la palla e applica il calcio. Può usare le primitive dei lanci 8 e 9. | → 24. Via fine e `AA0470` 27 | `A381B8`, `A3826C`, K `A38864`, `A388F8` → `A6D860`, `A3890C` → `A90AD0` | [I] |

### 11.4 Riprese, interruzioni e azioni speciali

`0xBEA1D0` seleziona la preparazione della ripresa mediante `0x5926FF` e la tabella `0xCB2640` di sei indirizzi [F]. In ordine di indice, i preparatori sono `0x9F27C0` (inizio), `0x9F3EC0` (laterale), `0x9F0D30` (fondo), `0x9EF5F0` (angolo), `0x9ED080` (punizione), `0xB942B0` (rigore). Il significato degli indici è documentato anche in `GAME_RULES.md` §2.

Le voci contrassegnate con `*` sono chiamate indirette. L'indirizzo indicato è quello installato dall'inizializzatore `0xB2A4E0`, confermato dal sorgente `ext/pes6decomp/src/overlays/game/func_00B2A4E0.c`.

| Classe | Gestore | Nome proposto | Cosa fa | Passa a | Evidenza | Confidenza |
|---:|---|---|---|---|---|---|
| 43 | `0x9F1470` | `kickoff` | Posizione e attesa del calcio d'inizio per tutti. Il battitore esegue il primo tocco, gli altri attendono il via e riprendono il movimento. | → 7. Obs. anche 14 e 130 | `9F2504` assegnazione, `9F14D8` flusso, `9F16D4` P con forza 5120, `9F1778` cambio cursore, `9F1984` → 7 | [F] |
| 44 | `0x9F2940` | `throw_in_take` | Arresto, scelta del destinatario, mira, moto della rimessa laterale e lancio dalla posizione di contatto. | → 7. Altro → 11 | `9F2A40` → `BEF810` ThrowIn, K `9F3194`, `9F3214` stato palla, `9F32B8/37F0` destinatario | [F] |
| 45 | `0x9F0150` | `goal_kick_setup` | Prepara il rinvio dal fondo. Ruota il battitore, regola la mira e inizializza la battuta. | → 7,45. Via `9EFCA0` 48 | `9F1154` assegnazione, `9EFD10` → `BF14F0` GoalKick, `9EFE0C` → 48. C, 45→48 ×8 | [F] |
| 46 | `0xC33120`* | `period_end_sequence` | Movimento e animazioni di scena sotto controllo automatico. Aggiorna il bersaglio e gira il giocatore. | — | Slot `592318`, assegnata da `C35960` con decisione 55. C, solo nelle due interruzioni a vb30762 e 60447, tipo 7 | [I] |
| 47 | `0x9EE9B0` | `corner_kick_setup` | Prepara il battitore dell'angolo, controlla posizione, distanza e direzione verso il bersaglio. | → 7,48 | `9EF850` assegnazione nel preparatore dell'angolo, `9EEEFC` → `949160`, `9EEFA0/9EF0AC` → 48 | [F] |
| 48 | `0x9E8460` | `take_placed_kick` | Esecuzione comune delle battute piazzate. Mira, rincorsa, velocità, animazione e scelta di passaggio, lancio o tiro. | → 0,1,5,6,7,8,24,27. Via fine | `9E9D84` velocità, `9E9E2C–94` scelta, `9EAC84` tiro, `9EB680` → `BF1590` PlacedAim, `9EB8A8` passaggio | [F] |
| 49 | `0xB940B0` | `penalty_wait` | Giocatore in attesa durante il rigore. Rimane fermo e orientato, cambia fra i moti 0 e 447. | → 7 | `B94340–98` assegna 49 agli attivi e li piazza, `B94178/90`, `B941D8` → 7 | [F] |
| 50 | `0xB4FC20`* | `foul_player_reaction` | Sequenza del giocatore identificato nel record del fallo. Diversi moti, attese e sotto-azioni. | Via `B4E1E0` 0. Obs. 253 | Slot `59231C`, `B7A7F8–820` confronta l'id con `CBCDE2`. C, tre episodi, tutti tipo 1 | [F] |
| 51 | `0xB3E340`* | `goal_reaction` | Grande sequenza collettiva dopo il gol. Distingue un protagonista e gli altri giocatori, smista molti gruppi di animazioni e movimenti. | Obs. 253. Via `B84BA0` anche 0 | Slot `592328`, `B3CED8/CF18` sotto-azione 104, `B3CEF4/CF44` sotto-azione 0, `B3E3A0` protagonista. §10 | [F] |
| 53 | `0xBAA070` | `free_kick_wall` | Giocatore selezionato per una punizione. Si piazza e orienta, gestisce moti e reazioni al calcio, anche l'eventuale impatto. | → 1,7,13,16,24 | `BAB6B0` verifica tipo 1 e una lista di dieci id, `9ED498` → `BA9BA0`, `BAA034` assegna 53. M(264/265) | [I] |
| 54 | `0x9E65D0` | `penalty_take` | Rigore. Mira, rincorsa, comando di tiro, forza, spin, aggiornamento della palla e intervento del portiere. | → 0,1,74. Altro → 27 | `B94474` seleziona 54, `9E6D0C` stato 4, `9E6D34` → `9BC580` (portiere), `9E7AFC` verifica tipo 4 | [F] |
| 64 | `0xA43A90` | `fake_kick` | Annulla o trasforma un calcio, conserva o recupera il pallone, cambia direzione e prepara il gesto successivo. Numerose varianti di moto. | → 1,14,16,18,19,24. Coda | `AD11C0` richiede `0x4000` durante il moto di calcio, `AD1328` classe 64, `A43F18–54` P e riaggancio | [I] |
| 65 | `0xA6C360` | `keeper_clearance` | Variante di 10, selezionata anche dalla logica del portiere quando interviene su una palla giocabile. | Come 10. Obs. 130,16 | `9D8034`, `9D8160`, `9E12F8` → 65. C, entrambi i casi sono dei portieri | [I] |
| 66 | `0xA3C700` | `first_time_shot_10` | Variante del calcio diretto. Aggiorna spin, stato della palla, velocità e orientamento del giocatore. | Via fine. `ADD850(10)` | `A42000–14` seleziona 66, K `A3CAA0`, `A3CAC8`, `A3CB44` | [I] |
| 67 | `0xA35BF0` | `press_ball_carrier` | Variante aggressiva di 15. Valuta il portatore e la possibilità di arrivare al contrasto. | Come 15. Obs. 1,12,15,23,27 | `A36500/A36A18` rami espliciti 67, `A17840` lo assegna. `AI_API.md` §12, contrasto CPU avviato da 7 | [I] |
| 68 | `0xAE6F90` | `sliding_intervention` | Variante dell'intervento 13 preparata da un selettore specifico. Può agire sulla palla e terminare a terra. | Come 13 | `AEA10C` assegna 68 e chiama `AE8F30`. Selettore `AE93B0` chiamato da `A26180` e `A41BE0` | [I] |
| 69 | `0xACC100` | `track_opponent_action` | Segue un altro giocatore identificato da `+0x48`, ne memorizza la classe e reagisce al suo cambiamento. M(506). | → 1,7,18,24 | `A9EC04–10` memorizza bersaglio e classe, `ACCBF8` controlla classe 10, `ACCD9C` confronta la classe memorizzata | [F] |
| 70 | `0xBED930`* | `scripted_player_event` | Sequenza automatica con 11 sotto-azioni. Controlla il moto e ripristina lo stato del giocatore. | → 0 | Slot `59232C`, `BEAE24` assegna 70/2, `BEDD80` 70/7 con M(1436), `BEDA20/DB70` reset | [?] |
| 71 | `0xB67060`* | `stoppage_transition` | Reazione e riposizionamento nell'interruzione. Calcola orientamento e distanze, aggiorna la sequenza e passa alla preparazione della ripresa. | → 253. Via `B67780` anche 1,7 | Slot `592330`, `B671D4`, `B67338`, `B67614`. C, 71→253 ×194. `B7B5AC` anche dopo fuorigioco | [F] |
| 72 | `0xB57A60`* | `foul_bystander_reaction` | Sequenza dei giocatori coinvolti nell'interruzione per fallo diversi dal giocatore designato per 50. Posizionamento e reazioni. | Via `B56510/B53A10` 253 | Slot `592320`, `B7A7F8–83C` divide 50/72. C, 5.662 campioni tutti con tipo 1 | [F] |
| 73 | `0xB6CE80`* | `shootout_lineup` | Sequenza collettiva nella preparazione dei rigori. Ferma e anima i giocatori secondo la sotto-azione. M(1161,1062). | — | Slot `592310`, `9E37F0` scorre le due squadre, `9E3954` assegna 73 e decisione 55, `9E5D8C` | [I] |
| 74 | `0xB77910`* | `penalty_reaction` | Gestisce i moti e le reazioni della sequenza dei rigori, anche dopo la battuta. | → 7 con sotto-azione 28 | Slot `592314`, `9E3A6C` preparazione, `9E6FFC/838C` da 54, `B779BC` → 7 | [I] |
| 75 | `0xB82510`* | `no_action` | Gestore vuoto. Il giocatore non esegue una nuova azione in questo stadio del tick. | — | Slot `59233C`, esattamente `jr ra` e `nop`. `C04364` assegna 75 | [F] |
| 78 | `0xBDE750`* | `scripted_group_motion` | Sequenza coordinata con 11 sotto-azioni. Vari preparatori allineano giocatori e copiano informazioni del moto. | — | Slot `592344`, `BDDEB8/DF54` assegnano 78/3, `BDD048` 78/5. Tabella `CB2610` | [?] |
| 79 | `0xC1A550`* | `resolve_collision` | Verifica l'esito di una sequenza di contatto, può riprendere un altro stato speciale o avviare il recupero. | → 0. Via `C19870` 17,20,35 | Slot `592324`, `C1A5E4` reset. C, 20→79→17 ×3, un solo campione di 79 ogni volta | [I] |
| 81 | `0xBA5390`* | `scripted_stoppage_motion` | Sequenza automatica di interruzione, con 16 sotto-azioni, attese e richieste di moto. | — | Slot `592334`, `BA5000/510C` assegnano 81/15 e 81/0 con decisione 55. `BA5524/568C` richieste di moto | [?] |
| 224 | `0xBA74A0` | `referee_movement` | Movimento ordinario dell'oggetto 0. Calcola punto, angoli e orientamento in relazione alla palla e alla fase della partita. | — | `BA64E0` usa direttamente `58E5B0`, `BA6588` assegna 224, `BA77BC/77D0` angoli. M(402) | [F] |
| 225 | `0xB47740`* | `referee_foul_sequence` | Sequenza dell'arbitro durante l'interruzione per fallo. Smista gesti e sotto-azioni automatiche. | — | Slot `592338`, `B7A79C–7C8` seleziona id 0 e assegna 225/13. Nello stesso preparatore di 50 e 72 | [F] |
| 226 | `0xBDC4F0`* | `referee_restart_sequence` | Tre sotto-azioni che delegano la preparazione dell'arbitro e il ritorno al movimento ordinario. | Via `BDBEA0` 224 | Slot `592340`, `B7AAF4–AB20` id 0 e riprese 6/3/2, `B7B4A0` → 226, `BDBFA4` → 224 | [F] |
| 251 | `0xAD7000` | `finish_shot` | Conserva il gestore e il moto del tiro mentre la partita entra nella sequenza successiva. Non soddisfa il test di annullamento della classe 4. | Come 4, salvo i rami che testano esplicitamente 4 | `B3CCBC` chiama `A09EC0` durante la sequenza del gol, `A0A040` assegna 251. `ADA380` verifica 4 | [I] |
| 253 | `0xBA27F0` | `position_for_restart` | Movimento e attesa durante la preparazione della ripresa. Calcola direzione, bersaglio e distanza, gira, frena e si arresta. Ha rami per i vari tipi di palla ferma. | → 7,163. Via `BA1BB0` anche 24, `BA26B0` 71. Esterno → 43,48 | `BA2880`, `BA2C20`, `BA30E8` tipi 1/6/3, `BA3480` frenata, `BA3538` velocità zero, `BA483C` M(447) | [F] |
| 255 | `0xB27BC0` | `wait_off_pitch` | Stato escluso dalla selezione del cursore. Può essere piazzato oltre la linea laterale, rallentare, orientarsi e rientrare nel gioco. M(1111,447). | → 7,130,163 | `B28118` Z = 9497, `9F2304/26C8` preparazione, `B27DB8/EF8/F54` uscite. §9 esclusione dal cursore | [I] |

**Nota sugli agganci.** I due indirizzi riportati per 70 e 226 in `PITCH_MAP.md` differiscono da quelli effettivamente installati. Il `lui` seguito da `addiu` usa l'immediato basso con segno. Per 70 si ha `0xBF0000 − 9936 = 0xBED930`, per 226 `0xBE0000 − 15120 = 0xBDC4F0`. Il sorgente decompilato dell'inizializzatore conferma entrambi.

### 11.5 Il secondo dispatcher `0x9CD440` e i portieri

La chiamata di default di `0xACFAB0` a `0xAD0464` conduce a una seconda catena di confronti. Questa spiega le classi 130,131,143,157,163 del §10 che altrimenti rimarrebbero senza gestore.

Esistono quindi due livelli di esecuzione per il portiere. `0x9E02F0`, nello stadio del controllo del modo 0, sceglie e prepara le azioni (`AI_API.md` §§9–12). Successivamente `0x9CD440` esegue il gestore della classe risultante.

| Classe | Gestore | Nome proposto | Cosa fa | Passa a | Evidenza | Confidenza |
|---:|---|---|---|---|---|---|
| 129 | `0x9C6BC0` | `keeper_hold_ball` | Portiere in possesso. Movimento con palla, orientamento, scelta del destinatario e della distribuzione. | → 0,24,130,146,148,149,151 | `9C72AC` destinatario, `9C72C8` → 146. C, palla attaccata 551/551 | [F] |
| 130 | `0xC1E010` | `keeper_position` | Posizionamento ordinario del portiere. Distanza e direzione della palla, aggiornamento del punto da raggiungere. | → 7. Controllo → 157 e interventi | `9CD58C`, `C1E064`, `C1F8F0/C1FA80`. C, 130→157 ×143 | [F] |
| 131 | `0x9CCAE0` | `keeper_recover` | Recupero dopo un intervento. Verifica se ha la palla, si riorienta e riprende la posizione. | → 129,130,157 | `9CD32C`, `9CD278`, `9CCC10`. C, ingresso da 137/143 | [I] |
| 132 | `0x9CB6B0` | `keeper_follow_up` | Prosegue l'intervento, cambia moto e verifica le condizioni di presa e recupero. M(670,344). | → 129,158. Via `9CC680` 131 | `9CBA54`, `9CBF14`, `9CBBE4` | [I] |
| 135 | `0x9D34E0` | `keeper_collect_ball` | Intervento selezionato sulla palla, possibile aggancio, prosecuzione del moto o ritorno in posizione. | → 17,129,140,149,157 | `9D3D00`, `9D44B4–4528`. C, tre acquisizioni | [I] |
| 136 | `0x9C9E40` | `keeper_catch` | Gestisce una variante della presa. Al termine può entrare nel possesso con il moto 344. | → 129. Via `9CA5A0` 131 | `9CA374`, `9CA0A8`. C, 136→129 | [I] |
| 137 | `0x9CE220` | `keeper_dive` | Grande gestore del tuffo. Calcola traiettoria e orientamento, sceglie moti e verifica il contatto e il recupero. | → 17. Via `9CA5A0/9CC680` 131 | `9D0094`, `9D0E98`, `9D23CC`. `AI_API.md` §11, C | [F] |
| 138 | `0x9D2EE0` | `keeper_intervention_138` | Intervento con controllo del moto e del contatto, seguito da M(678) e possibile recupero. | → 158. Via `9CC680` 131 | `9D3238`, `9D32EC`, `9D3464` | [?] |
| 140 | `0x9D6500` | `keeper_save` | Gestisce un intervento selezionato sulla traiettoria della palla. Possibile presa, reazione al contatto o recupero. | → 16,24,129. Via `9CA5A0` 131 | `9D69B0`, `9D6D10/3C`. Selettore Save `C4E110`. C, 140→129 | [I] |
| 143 | `0x9D5F20` | `keeper_parry` | Intervento su una palla da parare, con verifica del contatto e recupero successivo. | → 130,143. Via `9CC680` 131 | `9D60C4`, `9D6418`. §10 portiere 1, 157→143→131 | [I] |
| 144 | `0x9D6500` | `keeper_save_144` | Variante del gestore di 140. | Come 140 | `9CD4D8` confluisce a `9CD60C` | [?] |
| 145 | `0xC53770` | `keeper_release_or_collect` | Intervento della famiglia Hands. Aggiorna il rapporto fra il portiere e la palla, il moto e la posizione. | → 129. Via recupero 130/131. Obs. 132 | `C53DE4`, `C53E14`. `AI_API.md` §11, selettore `C51660` | [I] |
| 146 | `0x9C80D0` | `keeper_throw` | Distribuzione a un compagno. Mira, moto di lancio, rilascio del pallone e assegnazione del ricevitore. | → 129,130. Altro → 11,27 | `9C8748` K, `9C87AC/B8` cambio cursore e classe 11. M(606,607,639,640) | [I] |
| 147 | `0x9D5560` | `keeper_intervention_147` | Breve intervento con selezione del moto e controllo dell'esito. Compare anche fra le azioni preparate sul rigore. | → 132,158 | `9D579C`, `9D57E0`, `9D5808`. `9BC580` | [?] |
| 148 | `0x9C8970` | `keeper_punt` | Rinvio del portiere. Gira, esegue il moto di rilascio, calcola il calcio e aggiorna il punto di contatto. | → 130,51 | M(641,642,998,999), K `9C8E84/91B4`, `9C9A70`. C, quattro distacchi | [I] |
| 149 | `0x9C57A0` | `keeper_prepare_distribution` | Posizione e comandi del portiere con pallone controllato. Prepara la distribuzione corta o lunga. | → 129,130,146,148 | `9C5E5C/7C`, `9C615C/9C`. C, palla attaccata 67/67 | [I] |
| 150 | `0x9CAD90` | `keeper_save_attempt` | Avvia la risposta a un tiro o a una palla alta. Sceglie il moto, frena e verifica il contatto e il recupero. | → 158. Via `C1EE80` 130/253 | `9CB0C0`, `9CB304/350/364`. `AI_API.md` §11, selettore Save | [F] |
| 151 | `0x9C6A80` | `keeper_hold_and_choose` | M(344), aspetta il comando di distribuzione e prepara la classe successiva. | Coda → 129,146,148 | `9C6B98` prepara 129, `9C6B24` 148, `9C6B50` 146, `9C6AA8` applica | [F] |
| 153 | `0xC1B320` | `keeper_face_target` | Imposta `+0x66 = 3`, calcola l'angolo verso `+0x6C/+0x70` e lo passa alla primitiva di movimento. | — | `C1B330–350` → `9B3480`, `AA5D60` | [F] |
| 157 | `0xC1B9B0` | `keeper_ready` | Posizione di guardia, orientamento verso la palla e scelta della postura. M(419,423) e varianti. | → 7. Controllo → 130 e interventi | `9CD59C`, `9BFEB0` Stance, `AI_API.md` §11. C, 157→130 ×129 | [F] |
| 158 | `0x9CC0B0` | `keeper_get_up` | Sequenza di recupero con moti 679–681,447,926. Si riorienta e verifica se può riprendere il gioco. | Via `C1EE80` 130/253, `9CA5A0` 131 | `9CC188`, `9CC324`, `9CC50C` | [I] |
| 163 | `0xC1B370` | `keeper_restart_position` | Posizionamento automatico del portiere durante l'interruzione. Distanza, orientamento e ritorno al gioco ordinario. | → 7,130 | `C1B3C8`, `C1B5F0`, `C1B978`. C, soprattutto riprese 1,2,6,7 | [F] |
| 173 | `0x9D6500` | `keeper_hands_save` | Variante di 140 scelta anche dal selettore Hands. | Come 140 | `9CD4E4` → `9CD60C`. `AI_API.md` §11, `C51660` | [I] |

**Classi senza gestore specifico.** Tutti gli altri valori arrivano al fondo di `0x9CD440`, che decrementa `+0x4E` se diverso da zero (`0x9CD6B4–CC`). Poi continuano i contatori del §8. Questo vale anche per 28,35,41,52 e 55–63. La classe 128 è un esempio interessante, viene scritta dalla macchina del portiere `0x9E02F0` ma non ha un caso proprio nel secondo dispatcher. Non è possibile concludere che tutti questi valori siano inutilizzati.

### 11.6 Alcune primitive comuni che spiegano i passaggi

| Indirizzo | Nome proposto | Comportamento |
|---|---|---|
| `0xA02030` | `apply_queued_action` | Copia `u16 +0x1A` in `u8 +0x16`, azzera `+0x18` e inizializza diversamente alcune classi, fra cui 253,5,6,8,4. [F] |
| `0xAB3CB0` | `finish_action_motion` | Se il moto è finito, salva la velocità in `+0x20` e imposta `+0x1A = 255`. Moto 645 → 17/35, 678 → 17/64, 709 → 24/4, 447 o 0 → fermo e classe 7 per il giocatore di movimento oppure 130 per il portiere. Gli altri → 24/16. [F] |
| `0x97CD90` | `leave_free_movement` | Uscite comuni di 7. Verifica la situazione di gioco e seleziona anche 0,1,22. [F] |
| `0xA01560` | `start_kick` | Seleziona la famiglia di calcio e richiama i preparatori di passaggio, tiro, lancio e calcio diretto. [I] |
| `0xA41BE0` | `select_first_time_shot` | Confronta posizione futura della palla, angolo e velocità con i candidati di tiro in movimento. [I] |
| `0xA71800` | `assign_pass_receiver` | Assegna al destinatario 11 o 27 e gestisce il cambio cursore. [F] |
| `0xAD11C0` | `cancel_kick_into_feint` | Durante un calcio, verifica `+0xB0 & 0x4000`, il tempo restante del moto e l'angolo, prepara 64. [I] |
| `0xC1EE80` | `return_keeper_to_play` | Uscita comune verso 130 o 253. [F] |

La distinzione tra classe corrente e classe preparata spiega perché guardando solo `sb …,22(p)` si perde una parte consistente delle transizioni.

### 11.7 Le catene del §10, riviste

Ho riletto direttamente `work/portcheck-rewrite/runs/players_classes/log.txt`. Confermati **344 campioni iniziali/cambi e 29 classi**, comprese le frequenze delle prime dieci riportate al §10.

#### Calcio d'inizio

| Sequenza iniziale effettiva | Giocatori |
|---|---:|
| 0 → 24 → 253 → 43 → 7 | 20 |
| 0 → 24 → 71 → 43 → 7 | 1, il portiere id 1 |
| 0 → 24 → 253 → 43 → 14 | 1, il giocatore id 11 |

[F] Tutti e 22 sono in 24 a vb4222. A vb4223 si dividono fra 253 e 71. A vb4245 sono tutti in 43. Le prime uscite verso 7 avvengono a vb4363–4364, mentre l'id 11 entra in 14 a vb4367 e l'id 10 resta in 43 fino a vb4398.

Interpretazione aggiornata [I]:

1. **0** è anche il valore iniziale del record. Vederlo prima dell'avvio della partita non dimostra che il giocatore stia controllando il pallone.
2. **24** raccorda il moto precedente alla situazione successiva, spesso azzerando la velocità.
3. **253** si occupa del posizionamento per la ripresa. Non è una semplice sentinella.
4. **43** è il calcio d'inizio vero e proprio, compresi gli uomini che aspettano e il battitore.
5. **7** è la locomozione ordinaria. Il ricevitore può entrare direttamente in 14 per controllare la palla.

Il preparatore `0x9F1F70` scrive direttamente 43. Quindi la successione campionata 253→43 non richiede un'istruzione che scriva 43 dentro `0xBA27F0`.

Le altre riprese hanno preparatori diversi. Non estenderei la catena del calcio d'inizio alle rimesse laterali, agli angoli o alle punizioni.

#### Dopo il gol

Il dato più utile è la distribuzione completa delle entrate in 51.

| Classe precedente | Ingressi in 51 |
|---|---:|
| 24 | 11 |
| 7 | 8 |
| 131 | 1 |
| 163 | 1 |
| 17 | 1 |
| **Totale** | **22** |

[F] Tutti e 22 passano successivamente da 51 a 253 a vb6335. I primi ingressi in 51 avvengono a vb5570, l'ultimo a vb5612.

La sequenza completa **24→51→253** esiste effettivamente 11 volte. La classe 51 riguarda però entrambe le squadre. Il suo preparatore `0xB3CB50` assegna diverse sotto-azioni, il gestore distingue esplicitamente un protagonista dagli altri (`0xB3E3A0`).

Il nome `goal_reaction` copre meglio il comportamento osservato. `celebrate` potrebbe essere appropriato per alcuni sottostati di 51, da identificare.

#### Gioco corrente

Un secondo campione indipendente è disponibile in `work/aiapi-verbs/cat2.txt`, già prodotto nelle prove di `AI_API.md`. Ho analizzato le **38.286 righe `B`**, ciascuna con stato della palla e classi dei 22 giocatori. Sono 842.292 osservazioni individuali e 58 classi diverse.

| Classe | Campioni | Con `0x591E4C` uguale all'id | Percentuale |
|---:|---:|---:|---:|
| 0 | 19.387 | 12.943 | 66,76% |
| 1 | 2.226 | 1 | 0,04% |
| 2 | 3.210 | 2.985 | 92,99% |
| 7 | 631.969 | 4 | 0,0006% |
| 11 | 3.219 | 0 | 0% |
| 14 | 1.896 | 1.256 | 66,24% |
| 19 | 2.284 | 2.236 | 97,90% |
| 22 | 19.025 | 0 | 0% |
| 23 | 3.913 | 0 | 0% |
| 24 | 2.539 | 8 | 0,32% |
| 25 | 1.433 | 1.428 | 99,65% |
| 27 | 8.219 | 7 | 0,09% |
| 253 | 3.467 | 104 | 3,00% |

**La correzione più importante per le prossime riscritture riguarda 7.** La descrizione «palla al piede» dei §§7–8 va rivista. È soprattutto la classe del movimento senza palla. Il possesso prolungato si trova invece in 2,19,25 e in parte in 0.

Alcune successioni frequenti nel secondo campione, contando solo coppie di vblank consecutivi dello stesso giocatore:

| Transizione | Volte | Interpretazione |
|---|---:|---|
| 7 → 27 | 165 | incontro con la palla libera |
| 7 → 22 | 132 | primo uomo all'inseguimento |
| 7 → 23 | 90 | secondo uomo all'inseguimento |
| 23 → 22 | 30 | cambio del primo uomo |
| 15 → 12 | 44 | avvicinamento seguito dal contrasto |
| 12 → 27 | 35 | intervento seguito dalla ricerca della palla |
| 11 → 14 | 53 | ricezione seguita dal controllo |
| 14 → 0 | 72 | fine del primo controllo |
| 2 → 19 | 55 | conduzione con cambio di gesto |
| 19 → 2 | 51 | ritorno alla conduzione |
| 71 → 253 | 194 | passaggio alla preparazione della ripresa |
| 45 → 48 | 8 | preparazione ed esecuzione del rinvio dal fondo |

[F] Sono successioni osservate. L'AI può scrivere una classe nello stadio precedente al gestore, un altro giocatore può assegnare la classe del destinatario e il codice dell'interruzione può cambiare simultaneamente tutti i record. Non tutte queste frecce sono archi interni al singolo gestore.

### 11.8 Questioni aperte

1. **Moti e nomi dei gesti.** Manca una corrispondenza verificata fra numero di moto e gesto visibile. Servirebbe soprattutto per distinguere 30/31/32/33/34/66 (volée, girata, rovesciata, colpo in caduta), 36/37/38/40 e le varianti di presa e respinta del portiere.
2. **12,13,15,67,68.** La separazione fra pressione, contrasto in piedi e scivolata è plausibile. Per renderla definitiva occorre correlare i comandi, il moto richiesto e il contatto nello stesso tick. 67 è sicuramente avviabile senza palla dall'AI.
3. **16,17,18,20,79.** Occorre distinguere le reazioni fisiche a un urto, la perdita di equilibrio, la caduta e il recupero, e capire quali sottostati registrano il fallo.
4. **51.** Identificare i sottostati del marcatore, dei compagni, degli avversari e del portiere. Verificare anche la classe 251 durante il passaggio dal tiro alla sequenza del gol.
5. **70,78,81.** Sono sequenze automatiche riconoscibili, ma il nome dell'evento resta aperto. Il punto di ingresso utile è il dispatcher delle scene `0xBF4AF0`, tabella `0xCB2930`, e la scelta degli eventi in `0xBF4D80`.
6. **Transizioni indirette.** Per costruire il grafo completo occorre seguire `+0x1A`, i preparatori esterni e distinguere sistematicamente il giocatore corrente dagli altri record scritti dal gestore. La tabella qui sopra è una prima mappa comportamentale.
7. **Verifica dinamica futura.** Una sonda all'ingresso e all'uscita dello stadio azione di `0xACFAB0` dovrebbe registrare id, classe, `+0x18`, `+0x1A`, moto `info+0x30`, velocità, direzioni, `0x591E4C`, `0x591E57` e stato della palla. Permetterebbe di distinguere una classe realmente eseguita da una classe sovrascritta prima del tick successivo.

### 11.9 Come è stato fatto

Analisi **interamente in sola lettura**. Nessuna modifica al repository, build, esecuzione del gioco o dell'emulatore. Nessun nuovo campionamento. I risultati dinamici sopra sono ricalcoli sui log esistenti. Il controllo dei processi con `ps` è stato bloccato dal sandbox e non è stato possibile verificarne l'elenco.

Fonti principali:

- `work/overlays/17_game.ovl`, `work/dis/game.dis`, `work/dis/main.dis`, `work/gen/game/raw/func_*.cpp`.
- `ext/pes6decomp/config/overlays/game/{functions.csv,symbol_addrs.txt,units.txt}`, `ext/pes6decomp/src/overlays/game/`, `ext/pes6decomp/nonmatching/game/`. Non ho trovato nomi semantici preesistenti per i gestori esaminati. I sorgenti usano prevalentemente `func_00XXXXXX`.
- `recomp/game/game_actions.cpp`, `game_players.cpp`, `game_motion.cpp`, `game_types.h`, `ai_chase.cpp`, `ai_api.cpp`.
- `GAME_PLAYERS.md`, `GAME_INTERNALS.md`, `GAME_BALL.md`, `GAME_AI.md`, `AI_API.md`, `GAME_RULES.md`, `PITCH_MAP.md`.

Comandi di ricerca usati, in forma abbreviata:

```sh
find work disc ext/pes6decomp -iname '*game*ovl*'
rg -i 'CAB3E0|kActions|ACA520|9CD440' recomp/game/game_actions.cpp
rg '^  (acfb|acfd|acfe|acff|ad0[0-5])' work/dis/game.dis
rg '^  (9cd[456]|b2a[45])' work/dis/game.dis
rg -i 'ad0444|ad0464|ad051c' work/gen/game/raw/func_00acfab0*
rg -i 'class|kick|tiro|contrasto' docs/AI_API.md
```

Lettura delle 66 parole richieste, con indirizzo virtuale relativo alla base dell'overlay:

```python
import struct

ov = open("work/overlays/17_game.ovl", "rb").read()
words = struct.unpack_from("<66I", ov, 0xCAB3E0 - 0x930000)
for i, addr in enumerate(words):
    print(i, hex(0xCAB3E0 + 4*i), hex(addr))
```

Le prime 16 parole risultano `ACFBA4`, otto volte `ACFCBC`, `ACFCEC`, `ACFD10`, `ACFD54`, `ACFDBC`, `ACFDBC`, `ACFD8C`, `ACFDBC`. A `0xCAB420` comincia la tabella della funzione successiva. Più avanti compaiono anche zeri, `FFFFFFFF` e sequenze di byte che non sono indirizzi di codice. Il limite di 16 è esplicito a `0xACFB7C` (`sltiu at,s1,16`).

Ricostruzione della catena di confronti con Python, qui ridotta al nucleo riproducibile:

```python
D = {
    int(line[:8], 16): " ".join(line.split()[2:])
    for line in open("work/dis/game.dis")
    if line.startswith("  ") and line[8:9] == ":"
}

sites = {}
for pc in range(0xACFDC0, 0xAD0124, 4):
    ins = D[pc]
    if ins.startswith("li "):
        value = int(ins.split(",")[1])
    if ins.startswith("beq"):
        cls = 0 if "z" in ins else value
        target = int(ins.split(",")[-1], 16)
        while target < 0xAD05CC and not D[target].startswith("jal"):
            target += 4
        sites[cls] = target

print(len(sites), len(set(sites.values())))
for cls, pc in sorted(sites.items()):
    print(cls, hex(pc), D[pc], D[pc - 4])
```

Risultato **72 classi, 67 siti**, zero discordanze con i siti di `game_actions.cpp`, compreso il caso 0 gestito separatamente nella riscrittura. Verificati anche i 14 `jalr` e i relativi offset di caricamento nella tabella `0x592310`.

Per ogni gestore ho usato i confini delle funzioni del CSV, enumerato le chiamate `jal`, cercato le scritture `sb …,22(reg)`, `sh …,24(reg)`, `sh …,26(reg)` e quelle dei campi di movimento e della palla. Ho controllato i rami e i delay slot dei casi significativi. Per esempio a `0xAB7B18` il valore di classe è 24, caricato nel delay slot del salto a `0xAB7AFC`. Il `li …,48` più vicino appartiene invece al ramo che inizializza la sotto-azione di 1. Una semplice ricerca dell'ultima costante precedente produce quindi falsi positivi.

Per il campionamento del §10, estrazione delle classi dalle parole osservate:

```python
import re
from collections import Counter, defaultdict

players = defaultdict(list)
path = "work/portcheck-rewrite/runs/players_classes/log.txt"

for line in open(path):
    m = re.match(
        r"\[watch\] vb(\d+) (0x\w+): (0x\w+) -> (0x\w+)", line
    )
    if not m:
        continue
    vb, addr, old, new = (int(x, 0) for x in m.groups())
    pid, rem = divmod(addr - 0x58E5C4, 0x240)
    cls = (new >> 16) & 255
    if rem == 0 and 1 <= pid <= 22:
        seq = players[pid]
        if not seq or seq[-1][1] != cls:
            seq.append((vb, cls))

freq = Counter(c for seq in players.values() for _, c in seq)
print(sum(freq.values()), len(freq))
print(Counter(tuple(c for _, c in s[:5]) for s in players.values()))
```

Per il catalogo `aiapi_cat2`, lettura delle classi esadecimali nell'ordine degli id 1–22, come scritto da `recomp/game/ai_api.cpp`:

```python
from collections import Counter

count, attached, transitions = Counter(), Counter(), Counter()
prev = None

for line in open("work/aiapi-verbs/cat2.txt"):
    if not line.startswith("B "):
        continue
    fields = line.split()
    vb = int(fields[1])
    feet = int(fields[5][4:])
    classes = [int(x, 16) for x in fields[-1][1:].split(".") if x]
    assert len(classes) == 22

    count.update(classes)
    if 1 <= feet <= 22:
        attached[classes[feet - 1]] += 1
    if prev and vb == prev[0] + 1:
        transitions.update(
            (a, b) for a, b in zip(prev[1], classes) if a != b
        )
    prev = vb, classes

print(sum(count.values()), len(count))
```

Risultato **842.292 osservazioni, 58 classi**. Gli script di analisi sono stati eseguiti con `python3 -B -c`, senza creare file.
