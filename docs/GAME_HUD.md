# L'HUD di partita: dati, oggetti, chi lo costruisce (fase 1, 30/11)

L'HUD che si vede in partita, cioè punteggio, cronometro, radar, segnalino del giocatore controllato e targhette in
basso. Per ogni elemento: chi lo costruisce in `game.ovl`, da quali dati, con quali oggetti 2D, e come ridisegnarlo da
noi nella fase 2b.
- Oggetti 2D e liste di disegno: `GAME_2D.md`.
- Tipi C++: `pes6_game_types.h` (`PrimList`, `PrimElement`, ...).
- Sonda: `PES6_GAME_PROBE=hud,2d+` (`pes6_gameprobe.cpp`).

Legenda: **[F]** verificato (codice letto e/o sonda dal vivo), **[I]** dedotto, **[?]** aperto.

## 1. Com'è fatto in una immagine di partita [F, sonda `2d+`, run deterministica, vb4648/vb5148]

- **Un solo layer**, il 3, con 5 elementi (48.080 byte di GIF):
  - 3 oggetti di stato GS: chiave 65536, registri 0x104; chiave 4266, 0x110; chiave 0, 0x1FF (ripristino);
  - 2 **liste di quad** (`PrimList`): chiave 4250 con 82 elementi e 36.816 byte, chiave 4251 con 24 elementi.
- **Ordine di disegno: chiave decrescente**, dallo sfondo verso il davanti: 65536, 4266, 4251, 4250, 0.
- Nessun oggetto testo, nessuno sprite di layout.
- **Coordinate HUD.**
  - x dal centro dello schermo, GS = 2048 + x, cioè pixel 256 + x sul buffer da 512;
  - y in unità di 448 righe dal centro, GS = 2048 + y·1,1429 (`*(f32*)0x3E74B4` = 512/448, letto dal vivo).

## 2. Componenti dell'HUD in game.ovl [F codice; I dove indicato]

- `0xC8A3D0` azzera la tabella degli oggetti HUD a `0xCCCE30` (1.660 byte), crea gli oggetti con `0xC89FE0` e avvia il
  task `"init_game2d_obj"`, corpo `0xC8AFD0`.
- `0xC8ADF0` registra i componenti con `0xC88EC0(id, update, fn2)`:
  - slot a `0xCCD08C + id·32`: +16 update, +20 seconda funzione;
  - `0xC88DD0` registra mostra/nascondi (+24/+28).
- Il task per frame `0xC8ADB0` chiama l'update del componente.
- Tutto il 2D di partita sta in `0xC6C000–0xC95000`.

| Componente | init / update | Dati letti | Oggetti |
|---|---|---|---|
| 24 punteggio e cronometro | `0xC707B0` / `0xC707A0` → `0xC70810` | gol `*(0xCB3300) + 8 + lato·0x2F4` (`0xCBD8E8`/`0xCBDBDC`), lato `0x591DCC`; tempo da `0x99FF80` | elementi di `PrimList`, cifre `0xC70A50` → `0xC711D0` (punteggio) / `0xC71510` (orologio) |
| 23 radar | `0xC91F90` / `0xC90B10` → `0xC916B0` | giocatori `0x58E5B0 + i·0x240` (+0xE0/+0xE8, squadra +0x12), palla `*(0x3E7574)+0x10`, modo `0xCCD8B0` (specchio 0..3) | elementi di `PrimList`, posizionati da `0xC90910` |
| 0 segnalino del giocatore controllato | `0xC84210` / `0xC820D0` → `0xC82DB0` + `0xC82300` | cursori `0x592800` (8 × 0x28), record `0xCCCC30` (passo 44), posizione a schermo del nodo (+0x1CC/+0x1D0, `0xC76AE0`) | elementi di `PrimList` |
| 25–29 | `0xC6xxxx`, `0xC77490` | | targhette, stamina, didascalie [?] |

## 3. Punteggio e cronometro [F]

- **Copie dell'HUD.**
  - `0xCCBD04`/`0xCCBD08`: gol a sinistra/destra, scambiati secondo il lato `0x591DCC`;
  - `0xCCBD0C`: minuti (s16);
  - `0xCCBD10`: secondi (s16);
  - `0xCCBD14`: etichetta del periodo (s16).
- **Formula del tempo.** Dal vivo l'orologio `0x591E0C` scende da 15.000 tick (5 min reali per tempo). Il tempo
  mostrato è `45 · (15000 − t) / 15000` minuti, più 45 nel secondo tempo e più 15 nei supplementari (`0x99FF80`):
  - t = 14.715 → 0:51 (HUD 0:51);
  - t = 14.215 → 2:21 (HUD 2:21).
- **Atlante delle cifre** (texture `0x1dd2eb0` nel run, indirizzo heap variabile):
  - cifra d: `u = 87 + 10·d`, `v = 177`, 10×14;
  - due punti: (186, 176) 6×16; separatore del punteggio: (194, 177) 7×16;
  - etichetta del periodo: (120|162, 137|157) 40×18, tabella `0xCA8550 + periodo·8`.
- **Posizioni** (unità HUD, angolo in alto a sinistra del quad):
  - cronometro: cifre a x −183, −173, due punti −163, cifre −155, −145, y −207;
  - etichetta del periodo: x −229..−189;
  - punteggio: cifre a x 155 e 182, separatore 169, y −207;
  - stemmi o colori delle squadre: 32×32 a x 122..147 e 199..224, con ombra nera spostata di 1 px.
- **Verifica dal vivo.** Le cifre ricavate dagli UV degli elementi visibili coincidono con `0xCCBD0C..14` e con
  l'orologio in tutti e 4 i resoconti di partita: "00:06", "00:51", "01:36", "02:21", sempre "1st" e "0-0".
  - Il punteggio diverso da 0-0 non è ancora verificato dal vivo sugli elementi. È verificato sulla struttura
    `0xCBD8E0` (`GAME_INTERNALS.md` §9b); la copia nell'HUD viene dal codice di `0xC70810`.

## 4. Radar [F]

- **Origine** dei punti: (−0,5, 161) in unità HUD, cioè in basso al centro.
- **Cornice:** quad (132, 1) 123×46, specchiato tra y 115..161 e 161..207, chiave 4251.
- **Mappatura** misurata con 22 giocatori, modo `0xCCD8B0` = 0: `punto = origine + (x · 0,00434, z · 0,00474)`, con
  x e z della posizione `+0xE0/+0xE8` in unità di gioco.
  - Errore RMS **0,03 px** su ciascuna squadra, a vb4648 e a vb5148.
  - È circa ±58,6 px per ±13.500 (porte) e ±40 px per ±8.450 (laterali).
- **Punti:**
  - squadra 0: colore (48, 164, 234); squadra 1: (80, 80, 80) [I: colori presi dalle maglie];
  - quad 10×10 UV (18, 101);
  - giocatore controllato: un quad in più 14×14 UV (18, 110), colore (79, 143, 255);
  - palla: 16×16 UV (1, 101), bianco. La palla a (−1855, −3145) cade a (−8,0, −14,9): previsione (−8,05, −14,9).
- **Modi 1..3 [I, codice].** Specchiano x e/o z (`neg.s`) e usano le scale delle tabelle `0xCA8988 + modo·16` e
  `0xCA8A10/0xCA8A30 + modo·8`: cambio di campo e radar ruotato. Non osservati dal vivo [?].

## 5. Segnalino del giocatore controllato [F per x, I per y]

- **Forma.** Un quad 14×14 UV (27, 103), colore (79, 143, 255), con sopra il numero del pad: 11×12 UV (156, 120).
  Il primo elemento della lista con chiave 4250 ne ha 8 coppie, una per pad; le coppie dei pad liberi sono nascoste.
- **Posizione = offset dell'elemento.** Confrontata con i piedi del giocatore sotto il cursore del pad 0
  (`0x592810`), proiettati con `worldScreen` 0x3FB2B0 (sonda `hud`):
  - **x uguale entro 1–2 px** (piedi −62,2 / −15,3 / 104,0 / −171,1 contro segnalino −63,1 / −15,6 / 105,5 / −173,8,
    con un frame di distanza);
  - y circa 59–64 unità HUD sopra i piedi (all'altezza della testa, varia con la distanza) [I].
- Il componente legge la posizione già proiettata del nodo (`+0x1CC`, scritta da `0x1AFDD0` con `worldScreen`) e non
  proietta da sé [F codice].

## 6. Targhette in basso [I]

Ci sono due pannelli a y 177..200: x −207..−75 a sinistra e 75..207 a destra.
- Bordi e sfondi sono quad semitrasparenti (19, 19, 19, 76/255).
- Il nome del giocatore è una texture già scritta: 70×16 a sinistra (texture `0x1db3dd0`), 32×16 a destra.
- Ci sono icone 28×15 (UV (30, 65) e (59, 97)), un indicatore 18×23 (UV (17, 74)) e una barra 16×5.
- Barre nascoste a y 199..206 e 172..176 [?: stamina/potenza del tiro].
- Da attribuire ai componenti 25–29.

## 7. Piano per la fase 2b (HUD disegnato da noi dai dati)

1. **Stato dell'HUD per tick.** Una struttura `HudState` letta a inizio frame (come `pes6::readState`) e passata al
   presenter:
   - gol (`0xCBD8E8`/`0xCBDBDC`), lato, minuti, secondi e periodo (`0xCCBD04..14`);
   - posizioni dei 22 giocatori, della palla, squadra, giocatore controllato per pad e modo del radar;
   - posizione a schermo dei segnalini (dagli elementi del componente 0, o proiettando come al §5);
   - visibilità di ogni blocco: il flag `visible` degli elementi, così si rispettano replay, pause e dissolvenze.
2. **Sopprimere il disegno del gioco senza toccarne lo stato.** Con `PES6_HUD=own`, un override della funzione di
   disegno `0x1ECAA0` salta le due `PrimList` del componente HUD:
   - si riconoscono da chiave 4250/4251 nel layer 3 durante la partita, o dall'indirizzo salvato quando `0xC89FE0` le
     crea;
   - il pacchetto resta vuoto e la RAM di gioco non cambia, a parte il contenuto del pacchetto GIF.

   Alternativa senza override: il renderer scarta i quad PATH2 dentro i rettangoli noti. Più fragile.
3. **Disegno nostro alla risoluzione di uscita.**
   - Stessi rettangoli e UV dell'atlante del gioco (dal TEX0 della texture, via la cache del renderer: niente
     sgranatura del font) oppure asset nostri.
   - Layout 16:9 per gruppi: cronometro all'angolo sinistro, punteggio a destra, radar al centro in basso, segnalini
     sulla mappa `x'` del 3D (`GAME_CAMERA.md` §5).
4. **Verifica.**
   - Un controllore nella sonda decodifica a ogni frame le cifre del gioco dagli UV e le confronta con `HudState`:
     0 differenze su una partita intera con gol (script `work/native/pads/goals2.txt`).
   - I punti del radar devono restare entro 0,1 px dalla mappatura del §4.
   - Immagini a mezza risoluzione HUD nostro contro HUD del gioco nello stesso vblank.
   - `tools/port_check.sh` IDENTICO a interruttore spento.

## 8. Aperti

- Componenti 25–29: targhette, barre, didascalie ("Exhibition", nome dello stadio), sostituzioni, replay.
- Colori delle squadre nel radar e da dove vengono.
- Modi 1..3 del radar.
- Lato e scambio dei gol nel secondo tempo (`0x591DCC`) dal vivo.
- Formula esatta della y del segnalino.
