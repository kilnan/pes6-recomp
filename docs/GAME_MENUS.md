# Menu e schermate 2D: dati, file, disegno e piano della fase 2c (30/11)

Seguito di `GAME_2D.md` (fase 1: liste di disegno, i quattro tipi di oggetto, ordine per chiave). Qui: come sono fatti
i menu (title, menu principale, selezione squadre, formazioni, opzioni, memory card, pre-partita) e le schermate 2D
(logo, filmato, dissolvenze), da quali file vengono, come diventano pacchetti GIF, e il piano per disegnarli noi.
- Tipi C++: `recomp/runtime/pes6_menu_types.h` (banche di layout, sprite, testi, font, tabelle di stringhe).
- Sonda: `PES6_MENU_PROBE=<vblank>` (`pes6_menuprobe.cpp`; con `PES6_GAME_PROBE=2d+` per le liste).
- HUD di partita: `GAME_HUD.md` (fase 2b, altro percorso).

Legenda: **[F]** verificato (codice letto all'indirizzo dato, dati del disco, o sonda dal vivo), **[I]** dedotto,
**[?]** aperto, **[D]** nome o dato da `ext/pes6decomp`.

**Correzioni a `GAME_2D.md` / `pes6_game_types.h` (fase 1).**
- La chiave di lista di uno sprite di layout è **`pos.z + layout.z`** (`0x1D97E0`), non `pos.z`: risolto il "4450 contro
  4200" (layout con z = 250) [F codice + sonda, §2.4].
- `SpriteNode` +0x48 è il puntatore al *gruppo* di animazione, +0x4C il contatore di frame dentro la chiave corrente,
  +0x4E l'indice della chiave (non "frame").
- Lo strato "schermata" `0x2F9xxx` non è il sistema dei menu: i suoi costruttori `0x2F9390`/`0x2F9120` sono chiamati
  solo da `game.ovl` (didascalie in partita/ingresso). I menu chiamano direttamente sprite, `PrimList`, testi e nodi.
- La lista delle banche di `include/pes6/image_layout_bank.h` (`D_003E9978`) è di un altro sistema (unit
  `0x1F66B0`): le banche degli sprite stanno nella lista `0x3E9944`.
- `0x1DB410` (layer 0) non è uno sfondo: è l'atlante condiviso delle icone (stemmi, bandiere) di `0x265BF0`.

## 1. Mappa: schermata → codice → file

**Identificativi di file** [F loader `0x17F9A0`]: id = (archivio << 16) | voce; archivi nell'ordine di montaggio
0_SOUND, 0_TEXT, E_SOUND, E_TEXT, OVER. Quindi `0x1nnnn` = voce di `0_TEXT.AFS` (banche di layout e font, verificato
decodificando le voci 0x3B, 0x29E, 0x2A4 dal disco), `0x3nnnn` = `E_TEXT.AFS` (texture e stringhe che dipendono dalla
lingua, [I]: 0x30001 è il testo del dialogo PAL). Tutte le voci hanno l'involucro Konami di 32 byte (`tools/konami.py`,
zlib se u8+2 = 1; nel gioco `0x14AB90`).

| Caricatore | Cosa | Ritrovato con | Libera |
|---|---|---|---|
| `0x1D5EE0(id, ctx)` / `0x1D5F80(id)` → callback `0x1D6150` → `0x1D5350` riloca, `0x1D51F0` costruisce | banca di layout | `0x1D5A10(id)` | `0x1D5C40` |
| `0x1D5D80`/`0x1D5E20` → `0x1D6130` → `0x1D5050` | pacchetto di banche ({n, offset}, la i-esima ha id `id | i<<24`) | `0x1D59D0` | `0x1D5A50` |
| `0x1E75A0(id)` | pacchetto di texture (nomi → nodi texture) | `0x1E6660(nome)`, `0x1E6E10` | `0x1E7140` |
| `0x1F04F0(id)` / `0x1F0590` → `0x1F0670` | tabella di stringhe | `0x1F08B0(chiave)`, `0x1F00C0` | `0x1F0210` |
| `0x1DD680` / `0x1DD3C0` | font (per slot) | slot `0x52AE18 + id·16` | |

Gli id che dipendono dalla lingua escono da `0x21E000(i)` (tabella `0x3D4550[i][lingua]`) e `0x21DF90(i)` (`0x3D7650`).

| Schermata (scena) | Codice | Funzioni | File |
|---|---|---|---|
| dialogo PAL 50/60 (1) | `bootset.ovl` | `0x2CBE20` | finestra di dialogo `0x2EF260` + stringhe [F] |
| memory card (2) | `memorycard.ovl` (caricato da `0x2E8E14`) | `0x17AA60` | layout 0x103D6 (anche `ime.ovl`), messaggi `D_0065A450` [F] |
| loghi KONAMI/JFA (3) | `title.ovl` | `0x901440` setup, `0x901320` → `0x900E20` per frame, `0x9013F0` fine; stato `*0x3EA610` | texture 0x30182 [F]; quad `PrimList` z 1500, dissolvenza propria (`D_009025F0`) |
| title "PRESS ANY BUTTON" (3) | `title.ovl` | `0x900A10` / `0x9005A0` / `0x9009D0`; stato `*0x3EA60C` | texture 0x30183, stringhe 0x30166 [F] |
| filmato introduttivo | `title.ovl` `0x901560` → `0x135C40` | §5 | `PES6PAL.PSS` / `PES6NTSC.PSS` (`0x1CDAA0`) [F] |
| menu principale, opzioni, impostazioni amichevole (4) | `0x2404C0` → `0x240140` → `select.ovl` `Pes6SelectMenu_Update` `0x931A70` (15 pagine) | | layout 0x10388 [F] + lista di risorse a tabella (intorno a `0x934800`) [?] |
| selezione squadre, impostazioni, divise (4) | `select1.ovl` | `0x8B7540`, `0x8C94A0`, conferma `0x8C9A60` | [?] (dal vivo §6) |
| formazione / strategia | `formation.ovl` via `0x2408E0` | `0x8B96D0`; loader `0x3626D0` | texture 0x30080, stringhe 0x3007F, layout 0x10239/0x10238, font 23/25 [F] |
| pre-partita (5) | `0x2F79A0` → `0x2F6DD0` | `0x26C310` | texture 0x30097, layout 0x1024D; `game.ovl` aggiunge 0x1024E [F] |
| ingresso (9) | `enter.ovl` `0x90F620` | didascalie con `0x2F9B80`/`0x2F9F20` | [F] |
| risultati | `result.ovl` | | 0x1024B, 0x10250, 0x10344, 0x10385, 0x1003C, 0x10391 [F] |
| scena E `0x262BD0` | | | 0x1038C, 0x1039A, 0x1038D, 0x1039B, 0x1038A, 0x1003F [F]; quale schermata [?] |
| comune | `0x3656E0` | | 0x1003B, banca dei widget comuni (cursori, finestre) [I] |

Aperti: la scheda giocatore (non trovata), gli id di testo nelle tabelle di `select.ovl`.

## 2. Banche di layout e sprite di layout (il grosso dei menu)

### 2.1 Il file [F `0x1D5350`, dati del disco]
- Nessun magic. Testa: 4 offset a directory `{u32 n, u32 offset voci}`: **texture** (nomi C, "common_wind",
  "mo_main00"), **layout**, **gruppi di animazione**, **font** (nomi di 3 lettere, "wkm").
- Rilocazione in loco (offset → base + offset solo se ≤ base, quindi idempotente): testa, array delle directory,
  layout +0xC/+0x10/+0x14, puntatori alle parti, parte +0x10/+0x14 (e +0x18 se ha colori), gruppo +4/+8.
- **Layout** (`LayoutRecord`, 0x18 B): n parti, n slot di testo, n ancore; x, y in 12.4; **z intero** (va nella
  chiave); w; puntatori a parti, testi, ancore.
- **Parte** (`LayoutPart`, 0x1C B): una TRISTRIP texturizzata: flag di cull, flag colori per vertice, indice texture,
  n vertici, RGBA, x/y (12.4), z, vertici `s16 {x, y (12.4), z}` passo 6, **ST normalizzati 4.12**, colori.
- **Slot di testo** (0x18 B): font (indice nei nomi di font della banca), allineamento, x/y, box w/h, contorno,
  indice colore, **id di stringa**. Diventa un `TextObject` (`0x1D6EF0`) attaccato allo sprite.
- **Ancora** (0xE B): id, x/y (12.4), z, w/h. Punto dove il codice dei menu appende figli (`0x1D7A20`).
- **Gruppo di animazione**: n chiavi, fine (1 = ferma sull'ultima, altrimenti ricomincia), texture da tenere residenti;
  **chiave = {indice di layout, durata in frame}**. Nessuna interpolazione: ogni chiave è un layout intero.

### 2.2 La banca in memoria [F `0x1D51F0`]
`LayoutBank` (44 B), lista `0x3E9944`: id, file, directory dei layout, `BankResource[]` = {handle `0x1E6660(nome)`, nodo
texture `0x1E6E10`: +8 texture, +0x10 TEX0}, indici dei font (`0x1DD420`), istanze.
**Le texture non stanno nella banca**: la banca ne ha solo i nomi, risolti nel registro `0x52B124/0x52B128` riempito dai
pacchetti di texture (`0x1E75A0`, file `0x3nnnn` per lingua). Ogni draw rinfresca il TEX0 con `0x138C10` (che rende
residente la texture in VRAM).

### 2.3 Lo sprite (`LayoutSprite`, 176 B) [F `0x1D83E0`, `0x1D9430`, `0x1D88B0`]
- Creato da `0x1D7F90(banca, gruppo)` (con callback per frame `0x1D9420` che lo rimette in lista) o `0x1D7F80` (senza).
- Campi: banca, layout corrente (+0x1C), chiave (+0x20), istanze delle parti (+0x24/+0x28, 0x14 B: XYZ e ST già in
  formato GS, flag "girato" dal test di faccia), chiave di lista +0x38, gruppo +0x44/+0x48, timer +0x4C, indice chiave
  +0x4E, RGBA +0x54 (255 → 0x80), moltiplicatori +0x5C, pos +0x70, scala +0x80, **rotazione +0x90**, scorrimento ST
  +0x9C, visibile, layer, direzione e stato di riproduzione, **modo colore +0xA9**.
- Figli (+0x10..+0x18, voci di 40 B): testo (`0x1D6EF0`), `PrimList` (`0x1D6820`), sprite figlio (`0x1D6640`),
  ognuno con la sua ancora e una funzione di riposizionamento: se il layout cambia, i figli seguono l'ancora.
- Ogni frame (`0x1D9430`): avanza il timer, cambia chiave a fine durata (`0x1D7D80`), ricalcola i vertici se sporco,
  aggiunge l'oggetto alla lista con chiave +0x38.

### 2.4 Chiave di lista [F codice `0x1D97E0`; sonda §6]
`chiave = pos.z + layout.z`. La z della parte entra solo nella profondità dei vertici. La sonda `2d+` di fase 1 vedeva
4450 contro pos.z 4200 (layout z 250) e sprite con pos 0,0,0 e chiave 600, 525, 4500, 15000: sono le z dei layout.

### 2.5 Dal layout al GIF [F `0x1D8750`, `0x1D88B0`, `0x1EB5C0`]
1. A+D `CLAMP_1` = `*0x52AB68`; texture del gruppo rese residenti; `0x103538`.
2. Tag GIF da `0x1E63D0(3)`: PACKED, NREG 1, A+D, PRE, **PRIM 0x5C = TRISTRIP, IIP, TME, ABE, FST 0 (ST)**.
3. Per ogni parte non girata: `TEX0_1` dal nodo texture; per vertice `RGBAQ` (Q = 1,0), `ST`, `XYZ3` per i primi due
   e `XYZ2` dopo (strip).
4. `CLAMP_1` = 5 di nuovo.
- **Colore** (saturato a 128): modo 0 colore della parte (o per vertice) × moltiplicatori; 1 solo quello dello sprite;
  2 RGB della parte e alfa dello sprite; 3 RGB dello sprite e alfa della parte. Il colore della parte sostituisce
  l'RGBA dello sprite, non lo moltiplica.
- **Trasformazione**: M = rotazioni x, y, z con righe scalate; `v' = M·(vx/16, vy/16, vz) + pos + layout.xy/16 +
  part.xy/16`, z = pos.z + layout.z + part.z (ogni parte ruota sul proprio punto). Via rapida `0x1EB9B0` senza
  rotazione né scala.
- **GS**: X = 2048 + x, Y = 2048 + y·`*0x3E74B4` (1,1429), quindi x, y **dal centro dello schermo** (XYOFFSET 1792:
  pixel 256 + x); Z limitata a `[*0x52B100, *0x52B104]`, poi `*0x52B108 + *0x52B10C / z`. Impacchettamento con
  `*0x3E996C` = `0x1EB380`: X−8, Y−8 in 12.4 (mezzo pixel).

## 3. Testo e font

### 3.1 Oggetto testo (`TextFull`, 124 B) [F `0x1DFAD0`, `0x1E1BE0`, `0x1DEA50`]
- Costruttori `0x1DF8D0`/`0x1DF940` (con contorno e colori), `0x1DF9C0`/`0x1DFA30` (senza); 940/A30 si registrano
  per il submit automatico. I testi dei layout vengono da `0x1D6EF0`.
- Campi: font (slot, alias, id), testo (copia sull'heap, sostituzioni `\x11` espanse), x/y dal centro, box, spaziatura
  carattere e riga, scala, pagine dell'atlante, motore di impaginazione (per carattere o per parola), RGBA, alfa,
  **chiave = z** (+0x54), riempimento e contorno, effetto **macchina da scrivere** (+0x68..+0x72), allineamento
  orizzontale (+0x75: sinistra/centro/destra, bit 4 = una riga, rimpicciolisci per stare nel box) e verticale (+0x76).
- Un nodo glifo (176 B) per carattere: cella dell'atlante, 4 angoli locali e trasformati (`0x1EBF50`), RGBAQ, codice.
- Nessun clip per oggetto e nessuna ombra: il "bordo" è il contorno del font.

### 3.2 Font [F `0x1DDAE0`, `0x1DCFE0`, `0x1E06D0`; dati del disco]
- 32 descrittori a `0x3D1120` (12 B: id file, lista di ripieghi, nome), 31 usati: ars atl brm bri chm chi edm frm fri
  gcs gcm gcl kkm kki mcs mcm nem nei sem sei sfs sfm wkm wkl wkb blm gnl gnm ipl ipm bll. File `0x10219..0x10237` di
  `0_TEXT.AFS` (+ 0x10034/0x10035 per wkm/wkb). 8 alias a `0x52B260` (scala, nome).
- File: n glifi, cella w×h, 54 secchi {n, offset} (ricerca binaria), CLUT, colori (16 o 256). Glifo 16 B: codice,
  avanzamento, bitmap w/h, offset (bitmap compressa, `0x1E14C0` → `0x150190` [?]).
- CLUT a 16 colori: 0..7 bianco con alfa 0..0x7F (il corpo antialiasato), 8..15 nero alfa 0x80 (il contorno). Per i
  testi con contorno colorato `0x1E0DF0` rifà la CLUT dai colori +0x60/+0x64.
- **Atlante dinamico**: i glifi usati vengono decodificati in pagine 128×128 (16 colori) o 128×64 (256 colori) da
  `0x1515E0`, una cache per font e modo di contorno (`0x3E9960`). Cella 64 B con gli UV dei 4 angoli.

### 3.3 Codici [F `0x1DCD80`/`0x1DCE30`]
- Il testo è **UTF-8**; la chiave del glifo sono i byte in big-endian (é = 0xC3A9). wkb ha anche kanji.
- Controlli: 0x0A a capo, 0x09 + s8 spostamento, 0x0D [?], **0x11 + lettera**: `c` + 8 cifre esadecimali colore,
  `m` + nome font, `w` + 2 cifre spaziatura, `j k l p n o q` sostituzioni con callback (`0x268718`, `0x1F4590`): nomi
  di tasti/icone [I]. Codici U+E000..U+E0B8: icone senza contorno [I].
- Crenatura per alcuni font (`0x1E4560`, coppie su A–Z, a–z, punteggiatura).

### 3.4 GIF di un testo [F `0x1DEA50`/`0x1DEB60`]
- Per pagina `TEX0` da `0x138C10`; tag `0x1E63D0(1, FST 1)`: **PRIM 0x154 = TRISTRIP, TME, ABE, FST (UV)**, piatto.
- Per glifo (saltati alfa 0, spazio, fuori schermo) 10 qword A+D: TEX0, RGBAQ, 4 × (UV, XYZ3/XYZ3/XYZ2/XYZ2): un quad
  indipendente per glifo. Nessun ALPHA/TEX1/CLAMP qui: vengono da un `GsStateObject` precedente [I].

### 3.5 Stringhe [F `0x1F00C0`/`0x1F0670`]
- Contenitore {n, offset}, ogni voce compressa; tabella: n, id tabella, voci di 12 B {id, id alternativo (più corto,
  usato quando il testo non sta nel box), byte, caratteri, offset}. Id stringa = tabella << 16 | id.
- La lingua: indice `D_00529AA0[1]` → `0x1DE9F0` [?]; le lingue 5–7 usano l'impaginazione per carattere.

## 4. Gli altri oggetti 2D dei menu

- **`PrimList`** (`GAME_2D.md` §2): pannelli, barre, cursori, bandiere; texture e UV per elemento, nessuna animazione
  propria (la fanno i chiamanti). `0x1EE0D0` = autonoma (lista di submit `0x52B148`), `0x1EDFC0` = figlia di un layout
  o di un nodo 9.
- **Nodi generici** (`0x1F4140`): +0 tipo, +2 visibile, +0x1C item, +0x28 genitore, +0x2C/+0x38 figli/fratello, +0x40
  draw. Il genitore disegna i figli (per questo nella sonda `2d+` compaiono "fuori lista"):
  radice (76 B, `0x1F1F10`), 1 gruppo (96 B, `0x1F2050`, draw `0x1F2110`), 2 stato GS + quad propri + figli (608 B,
  `0x1F0AF0`, draw `0x1F0C50`), 8 testo, 9 `PrimList`, 11 [?] (624 B), 13 stato GS, 15 sprite di layout. Li usano i
  widget `mn*` (sottomenu, scorrimento, finestre di dialogo `0x2EF260`, cursore) e l'HUD.
- **Cursore comune** `mnCmncsrSetSub` `0x2DFEC0`: alfa a seno (stile 0: 146 − 83·sin, periodo 50 frame; 1: 141 −
  39·sin, 70; 3/4: 128 − 127·sin e box che cresce di 8 + 1,5·sin); fermo quando selezionato. Le voci di menu non sono
  oggetti: sono testi e sprite ancorati; la selezione cambia la sequenza dello sprite (`0x1D7D80`) o il colore.
- **Icone** `0x1DB410`/`0x1DB120` (layer 0): atlante condiviso a conteggio di riferimenti di `0x265BF0`, nodo 224 B,
  strip di 4 vertici; alcune icone (stemmi/bandiere modificati) vengono dai dati di edit (4 KB pixel + 1 KB palette).
- **`GsStateObject`**: ALPHA/CLAMP/TEST/TEX1/ZBUF/SCISSOR fra gli oggetti; valgono per i testi e le `PrimList` che
  seguono nell'ordine di disegno.

## 5. Fuori dalle quattro liste

- **Dissolvenza globale** [F]: stato a `0x50D480` (+0 direzione, +4 stato, +8 livello s16, +0xA passo); parte con
  `0x152130` (`0x1F87E0(1, n)` verso il nero; `0x1F87E0(0, n)` chiude "Now Loading" `0x1BE4D0` e schiarisce);
  aggiornata dal task `0x152220` → `0x13B6A0` (luminosità `0x4FD158`, 0..128); disegnata da `0x13B0D0` nel pacchetto di
  fine frame `0x13BE40` come **un solo SPRITE a tutto schermo** (ALPHA, TEST, RGBAQ da `0x4FD164..0x4FD16C`, alfa =
  128 − luminosità, Z = 0xFFFF), accodato con `0x144CA0`. Ordine dei task (`0x3D8FD0`, priorità crescente [I]):
  submit 2D `0x1EB280` (6), layer 2 (0x11), layer 0 (0x16), dissolvenza (0x17), layer 3 (0x1A), quad di
  dissolvenza (0x1B), **layer 1 (0x1C) sopra la dissolvenza** [I].
- **Filmato** [F]: `0x1354E0` (thread di decodifica, prio 41), ciclo `0x135840`; IPU/libmpeg in `title.ovl`; per
  immagine `0x1381A0` → 2 × `0x1349C0`: upload immagine (BITBLTBUF/TRXPOS/TRXREG/TRXDIR), TEXFLUSH, TEX1, TEX0, uno
  SPRITE texturizzato (PRIM 0x116), più FRAME/ZBUF/XYOFFSET; DMA GIF proprio [I]. `0x134F80` pulisce dopo.
- Pacchetto di display `0x13E310`; `NTGUI2EU.ELF` (rete) ha pacchetti GS propri.

## 6. Verifiche

**Dal disco [F]** (`tools/afs.py` + `tools/konami.py`, voci di `0_TEXT.AFS` decodificate col formato del §2.1):
- 0x10388 (menu): 7 texture (`tex_credit00..06`, `credit_bg1/2`), font wkm/wkb/wks/edm, 1.233 layout, z {0, 2875, 3000,
  15000}: il 15000 è lo sfondo a tutto schermo visto dal vivo con chiave 15000 e pos.z 0.
- 0x1029E: texture `common_wind`, `mo_main00`, `lc_icon_m`; layout 0 con 15 parti, 21 testi, 3 ancore, **z 250**:
  è il 4450 = 4200 + 250 della sonda di fase 1 (§2.4).
- 0x1024D (pre-partita/pausa): `pause`, `common_wind`, `game_01`, z 2250..4000. 0x10239/0x10238 (formazione):
  `formation_opd_00/01`, z 4575..6225. 0x103D6 (memory card): `common_wind`, `ol_softkey`. 0x1003B: solo
  `common_wind`, 184 layout di una parte (cornici e finestre).
- I layout con chiave 4500/600/525 della selezione squadre non sono in una banca singola fra 0x10238..0x103DF: stanno
  probabilmente in un pacchetto di banche (`0x1D5D80`) [?].

**Dal vivo [F, `PES6_GAME_PROBE=2d+`, run deterministica `mc_to_match_noentrance.txt` fino a vb4300, 30/11]**
- Scene ed elementi per frame: boot/memory card 1–7 elementi sul layer 0; title 1; menu 17–48 (fino a 110 KB di GIF);
  pre-partita 67 sul layer 0, poi 3–6 sul layer 1; ingresso layer 1 + 3; partita layer 3.
- Selezione squadre (vb3027, 36 elementi): sfondo sprite chiave 15000; 5 sprite a 4500 con pos 0,0,0; testi "Select
  Team" (475), nomi delle squadre e "Europe A" (4425/4375), "TWK/DEF/TEC/SPD/ATT" (4300) col radar dei valori (due
  `PrimList` piatte da 10 elementi, 4300), le due colonne con `PrimList` texturizzate da 40 e 14 elementi (bandiere e
  stemmi, 4375), nodi generici 4374 che disegnano i loro figli, "Random" e "???" in basso (400).

**Sonda `PES6_MENU_PROBE` dal vivo [F, 30/11]** (`pes6_menuprobe.cpp`; run deterministica `mc_to_match_noentrance.txt`
fino a vb4400 con `PES6_MENU_PROBE=250 PES6_GAME_PROBE=2d+`, 835 righe; scene 1, 2, 3, 4, 5, 9; 103 sprite e 111 testi
in dettaglio):
- **Chiave di lista = pos.z + layout.z: 19.545 sprite su 19.545** (tutte le scene). Chiave dell'item = chiave dello
  sprite ovunque tranne la scena 5 (pre-partita): 1.205/1.511 e 1.345/1.549. Gli sprite diversi hanno l'item con
  chiave 0 (es. due sprite a 4675 del layer 0): sono disegnati come figli da un nodo, non dalla propria voce [I].
- Banche, gruppi, chiavi, layout, posizioni, colori, numeri di parti/testi/ancore: tutti coerenti con il §2.
  **La banca della selezione squadre a 4500 è `0x08010392`**: la banca 8 del pacchetto 0x10392 (`0x1D5D80`), risolto
  l'aperto del §6.
- Vertici delle parti: **GS = pos + layout.xy + part.xy + v**, con y × 1,1429 (`*0x3E74B4`) e −0,5 px (il −8 in 12.4
  di `0x1EB380`): es. parte 1 di `0x10383` x −244,50 / y −147,94 contro atteso −244,00 / −147,43. Nessuno sprite
  ruotato o scalato nei menu della run (uno solo con scala 0,5×1), nessuno scorrimento ST, modo colore sempre 0.
- Sprite con pos.z −65535 (loghi `d_logo` di `0x10040`, layer 1, alfa 0): vertici mai calcolati (XYZ tutti 0), fuori
  dall'intervallo di Z [I].
- Testi: font `wkm` (descrittore 23, file 0x10035, cella 16×16, 16 colori) 96 volte, `0x10219` (12×12) 15; motore
  sempre 0; allineamenti 0x0/0x1/0x2/0x10/0x11/0x12 con valign 0/1; contorno 0 o 2; scala diversa da 1 in 52 su 111;
  macchina da scrivere mai accesa.

**Correzioni a `pes6_menu_types.h` dalla sonda:**
- `FontDescriptor::name` (+8) è un **puntatore** alla stringa ("wkm"), non 4 caratteri in linea (letto anche dall'ELF:
  24 = wkl 0x10237, 25 = wkb 0x10034, 26 = blm, 27 = gnl).
- `GlyphNode::screen` (+0x50) non sono 4 `Vec4` float: sono **4 × s32 {X GS, Y GS (12.4 con l'offset 2048, senza il
  mezzo pixel), Z GS, chiave}**; es. "Current Video Mode" x −180,00..−168,00, y −106,31..−88,00 (= −93 × 1,1429), Z 2800,
  chiave 1098. Gli angoli locali +0x10 sono float come scritto.

## 7. Piano della fase 2c

Principio, come la 2b (`pes6_hud.cpp`): **le funzioni di disegno del gioco girano sempre** (texture rese residenti,
pacchetto scritto, stato GS identico); prima che il pacchetto parta (ingresso della draw successiva del layer o di
`0x1F5040`) i blocchi degli oggetti che disegniamo noi vengono marcati, non tolti. La RAM del gioco resta identica,
pacchetti compresi tranne i bit che il GS ignora.

1. **Dove agganciarsi.** Le funzioni di disegno, non il "dopo" di `0x1EC140` (trappola di `GAME_2D.md` §1):
   `0x1D8750` sprite, `0x1DEA50` testo, `0x1ECAA0` `PrimList` (già usata dalla 2b: un solo wrapper condiviso, che smista
   per tipo), `0x1E5970` stato GS, `0x1DB050` icone, `0x1F2110`/`0x1F0C50` nodi (disegnano figli fuori lista: il
   wrapper del figlio li vede comunque). In uscita da ogni draw il cursore del pacchetto (`DrawItem` +0x1C) dice dove
   sta il blocco dell'oggetto: [inizio, fine) da marcare.
2. **Istantanea per frame.** Una lista di comandi 2D per layer, in ordine di disegno (chiave decrescente), riempita dai
   wrapper: tipo, chiave, layer, intervallo del pacchetto e i campi:
   - sprite: banca (id), per parte i vertici di layout già trasformati (o rifatti con la matematica di `0x1EB5C0`, §2.5),
     ST, colori col modo colore, **nome della texture** (`BankResource` → nome nella directory della banca) e TEX0;
   - testo: stringa UTF-8, font per nome (wkm, ...), pos, box, scala, allineamenti, colori di riempimento e contorno,
     alfa e macchina da scrivere; e i quad dei glifi del gioco (per la ricaduta);
   - `PrimList` e icone: i quad come nella 2b; stato GS: i registri.
   La lista viaggia col pacchetto (marca nel qword A+D di TEX0, bit 72..127, come la `'HUD6'` della 2b: lo stesso
   canale va esteso con un indice d'oggetto) e il renderer la legge allo stesso punto del flusso PATH2.
3. **Disegno nostro, un tipo alla volta, con ricaduta sul GIF.** Un oggetto non gestito resta coi byte del gioco.
   - `PrimList`, icone, stato GS: quad nostri con le texture del gioco (cache del renderer), blend/scissor tradotti.
   - Sprite: strip nostre alla risoluzione d'uscita, stessa texture; **sostituzione per nome di texture** (`mo_main00`
     → PNG in HD), più stabile dell'hash dei texel (`PES6_TEX_REPLACE`).
   - Testo: prima l'atlante del gioco ai nostri quad (identico a 1×); poi un font nostro per nome di font (TTF/SDF scelto
     per wkm/wks/wkb, ...), impaginato con le regole del gioco (allineamento, box, spaziatura, a capo `0x3D29B0`) a
     partire dalla stringa: testo nitido a ogni risoluzione. Gli escape `\x11` sono già espansi nella copia +0x18;
     i codici U+E000..U+E0B8 restano glifi del gioco (icone).
   - Dissolvenza (`0x13B0D0`) e filmato (`0x1349C0`): fuori dalle liste; la dissolvenza va allargata a tutto il quadro
     largo, il filmato resta 4:3 al centro (o allargato a scelta).
4. **Ancoraggio 16:9 / 16:10** (fattore orizzontale 4/3 → 16/9 = 1,333; 16/10 = 1,2), per oggetto invece che per
   triangoli:
   - si decide per **sprite radice** (quello senza genitore) e si eredita lungo i figli (+0x10..+0x18) e i nodi: un
     pannello si sposta intero con testi, bandiere e cursori;
   - sfondi a tutto schermo (layout che coprono 640 di larghezza; chiavi alte, 15000) si allargano;
   - gli altri si ancorano a sinistra, al centro o a destra secondo il centro del loro rettangolo (|x| > 128 → lato),
     con eccezioni per banca/layout in una tabella (id banca + indice layout) quando la regola sbaglia;
   - i testi senza sprite (es. "Select Team") seguono la propria x; quelli dei layout seguono lo sprite.
5. **Verifica.**
   - Interruttore di controllo (come `PES6_HUD_CHECK`): a 1× il renderer disegna il frame una volta dal GIF del gioco e
     una dai nostri comandi; differenza per pixel entro l'antialias, per i frame di menu dello script
     `mc_to_match_noentrance.txt` (title vb~1024, menu, selezione squadre vb3027, formazione, pre-partita vb3544):
     PNG a metà risoluzione a coppie (al massimo 10, poi cancellate) e una riga per frame con pixel diversi per tipo.
   - Contatori per tipo: oggetti disegnati da noi / ricaduti sul GIF.
   - `tools/port_check.sh` IDENTICO con l'interruttore spento; con l'interruttore acceso, stato del gioco identico
     (la RAM non cambia) nel profilo `base`.
6. **Ordine di lavoro.** (a) istantanea + controllo senza cambiare l'immagine; (b) `PrimList`, icone, stato GS;
   (c) sprite; (d) testi con l'atlante, poi col font nostro; (e) ancoraggio; (f) dissolvenza e filmato.

## 8. Aperti

- Scheda giocatore e scena E: non ancora attribuite a una schermata.
- Pacchetti di banche della selezione squadre: la 4500 è `0x08010392` (§6); 600/525 da attribuire.
- Formato compresso delle bitmap dei glifi (`0x1E14C0` → `0x150190`), PSM esatto delle pagine dell'atlante.
- Indice della lingua (`D_00529AA0[1]`), controllo 0x0D nei testi.
- Scrittori di `0x52B100..0x52B10C` (z) e di `0x52AB68` (CLAMP); campi `LayoutSprite` +0x6C, +0xAA..; parte u8+0.
- Nodo generico tipo 11; ordine esatto dei task 2D rispetto alla dissolvenza.

## 9. Fase 2c fatta (30/11): `PES6_MENUS=own`, le immagini 2D nel nostro target in formato largo [F]

Codice: `recomp/runtime/pes6_menus.cpp` (gioco: ancore), `menuMark`/`menuCheck`/`menuDump` in
`gs_fast_own_class.inl`, il giro dei draw in `gs_fast_metal.mm` (`menuLean`), `own_ms_vs`/`own_scene_colour` in
`gs_fast_own.inl` (renderer, ext). Interruttori: `PES6_MENUS=own` (opt-in), `PES6_MENUS_LOG`, `PES6_MENUS_CHECK`,
`PES6_MENUS_CHECK_DUMP`, `PES6_MENUS_DUMP` (`SWITCHES.md`). Profilo `menus` di `tools/port_check.sh`.

### 9.1 Come

- **Immagine 2D** = un'immagine del gioco senza draw nostri (nessuna parte nativa, nessuna corsa MSAA): menu, title,
  loghi, memory card, selezione squadre, formazione, opzioni, caricamenti. Il renderer la riconosce da solo
  (`menuMark`, all'inizio di ogni submit): i draw fra una copia al display e la successiva, se nessuno è nostro.
  Bersaglio dell'immagine = la sorgente dell'ultima copia al display (DecodeRT di un target ≥ 256×192).
- **Ogni draw GS lean** dell'immagine nel bersaglio va **due volte**: nel target GS come sempre (che resta esatto: il
  gioco può rileggerlo, e un'immagine che non entra si mostra da lì) e nel nostro target da una copia dei vertici. La
  copia è tagliata in sotto-draw con la stessa pipeline (test, Z, blend, frame), quindi nessun draw rifiutato per stati
  misti; restano rifiutati solo gli stati che il passaggio non sa fare (`ownSceneOk`). Un draw non preso dopo la prima
  corsa dell'immagine la fa ricadere sull'immagine GS (contatore).
- **Le corse** usano `ownTargetRun` come la partita (seme dal target GS alla prima corsa, MSAA, risoluzione d'uscita),
  con un parametro in più per `own_ms_vs`: la x di ogni triangolo segue l'**ancora** nel tag del suo stato
  (`GSW_FOGCOL` bit 24..26, lo stesso canale `'HUD6'` della 2b): 1 lato sinistro, 2 lato destro, 3 4:3 centrato (un
  vertice sul bordo del 4:3 va al bordo largo: una barra che parte dal bordo dello schermo continua a farlo), 5
  allargato su tutto il quadro, 6 4:3 centrato così com'è (testi). Lo scissor GS si valuta sulla x GS originale
  (`gx`), più il bordo del frame (una scritta che scorre resta tagliata dove il gioco la taglia).
- **Senza tag** (dissolvenza `0x13B0D0`, oggetti fuori dalle funzioni avvolte): un draw che copre tutta la larghezza
  è allargato, il resto centrato.
- **4:3** (`PES6_WIDE=0`): ancore ignorate; il nostro target è l'immagine GS ridisegnata alla risoluzione d'uscita.

### 9.2 Le ancore dal gioco (`pes6_menus.cpp`)

Le funzioni di disegno degli oggetti 2D (sprite `0x1D8750`, testo `0x1DEA50`, `PrimList` `0x1ECAA0`, stato GS
`0x1E5970`, icone `0x1DB050`, nodi `0x1F2110`/`0x1F0C50`) e l'invio `0x1F5040` sono avvolti; il blocco di pacchetto di
un oggetto è [cursore all'ingresso, cursore all'ingresso della draw successiva o dell'invio) (cursore = `DrawItem`
+0x1C; l'item sta a +0x34 sprite e stato GS, +0x58 testo, +0x0C `PrimList`, +0x20 icone, +0x1C nodi [F codice]). Il
tag va in **ogni qword A+D** del blocco (bit 72..127, ignorati dal GS): la RAM del gioco cambia solo lì.
Regola, sul riquadro dei vertici visibili dell'oggetto (XYZ2/XYZ3 del blocco; parti oltre ±300 px, es. righe di una
lista scorse via, ignorate):
1. tutta la larghezza (x0 ≤ −250 e x1 ≥ 250): allargato;
2. tabella di eccezioni (banca + layout): oggi solo il menu principale (banca `0x0C010392`) centrato;
3. dentro un riquadro già disegnato nell'immagine (il più piccolo, non allargato, < 85% dello schermo): la sua ancora
   (testi, icone, cursori di un pannello);
4. tocca solo il bordo sinistro (x0 ≤ −224) → sinistra; solo il destro (x1 ≥ 224) → destra;
5. altrimenti centrato (testi: ancora 6).
Nelle scene 5 (pre-partita), 8 (partita) e 9 (ingresso), che alternano immagini 2D (formazione del pre-partita,
schermate di fine partita) e immagini con il 3D, il tag si mette solo mentre l'ultima immagine del renderer era 2D
(`gsHwLastFrame2D`, scritto da `menuMark` a ogni copia al display): il 2D sopra il 3D resta del presentatore
(`finalPublishHud`, che ora tratta anche l'ancora 5 come tutto schermo) e l'HUD della partita della 2b.
Nel nostro target un draw dei menu tiene il colore dei vertici fino a 255 come il GS (le parti nostre illuminate lo
limitano a 128): senza, la dissolvenza dal bianco dei loghi era grigia.

### 9.3 Verifiche

- `tools/port_check.sh` con l'interruttore spento: base, user, wide, hud, native, replay IDENTICO (prima del commit).
- **4:3 contro il GS a 1×** (`PES6_MENUS_CHECK=1`, `PES6_WIDE=0 PS2X_GS_SCALE=1 PES6_OT_MAXH=512`, run
  `mc_to_match_noentrance` fino a vb4400, ogni immagine 2D): 3.717 immagini; **901 identiche** (dialogo PAL, memory
  card, loghi, title, nere), 2.486 con meno dell'1% di pixel oltre 16 livelli, 899 fra 1 e 3%, 332 oltre il 3%
  (massimo 8%: "Player Settings", impostazioni squadra, formazione: griglie fitte di celle). Le immagini delle
  differenze mostrano **solo i contorni** di pannelli, celle e glifi: MSAA ×4 del nostro target contro il GS senza
  antialias. Un'immagine isolata (passaggio al pre-partita) tutta diversa: **causa trovata**. È la prima immagine del
  pre-partita: i suoi primi draw (in un submit) sono presi come immagine 2D, il 3D arriva in un submit successivo, e le
  corse 3D non disegnano la copia GS della scena quando l'immagine precedente era entrata nel nostro target (scelta di
  costo della 3.7). Il nostro target era giusto, il target GS no: il confronto lo vedeva, e se l'immagine fosse
  ricaduta sul GS si sarebbe vista senza il 3D. Corretto: un'immagine con corse 2D e 3D disegna anche la copia GS del
  3D; `menuCheck` scrive "it also has 3D runs" per queste immagini.
- **0 immagini 2D ricadute sul GS** su 3.500 (run `mc_to_match_noentrance`), 0 draw rifiutati dopo i sotto-draw.
- Immagini d'uscita a mezza risoluzione, 16:9 (nostro target): dialogo PAL e memory card (centrati), loghi KONAMI
  (fondo bianco allargato), title, menu principale (lista centrata, barra della categoria fino al bordo), "Player
  Settings" (tabella centrata, "OK" a sinistra), selezione squadre (colonne ai lati, radar e bandiera al centro),
  divise, formazione (pannelli delle due squadre ai lati), opzioni ("MODE SELECT", lista a sinistra), copia su memory
  card, dissolvenze su tutto il quadro.

### 9.4 Cosa è nostro, cosa resta del gioco, cosa non è verificato

- **Nostro**: dove sta ogni oggetto 2D nel quadro largo (ancore dal gioco), il disegno nel nostro target alla
  risoluzione d'uscita con MSAA, lo scissor e il bordo del frame rifatti sulla x GS, il passaggio da un tipo di
  immagine all'altro (2D dal nostro target, 3D come prima).
- **Del gioco**: i quad (vertici, UV, colori) sono quelli del pacchetto GIF, con le texture del gioco (anche l'atlante
  dei font): non rifatti dalle strutture del §2/§3 (che servono alle ancore). Font nostro (TTF/SDF) e sostituzione delle
  texture per nome non fatti: il testo è nitido solo quanto l'atlante del gioco ingrandito (poi fatti, §10).
- **Ricade sul GS** (4:3): un'immagine 2D con un draw che il passaggio non sa fare (`ownSceneOk`: maschera di colore,
  Z a 32 bit) dopo la prima corsa; 0 nelle run fatte. Il filmato introduttivo (saltato di default) non è stato visto.
- **Verificato dopo (30/11 sera)**, immagini d'uscita 16:9 a mezza risoluzione:
  - **risultati** (fine della partita completa `full_match_entrance.txt`, vb≈68.000, scena 8): immagine 2D presa dal
    nostro target, pannello "Result" centrato, bandiere ai lati del pannello, "0 PES" al bordo destro (tocca il bordo
    destro del 4:3);
  - **formazione del pre-partita** (seconda partita, scena 5, vb68.874): ora ancorata (pannelli delle squadre ai lati,
    menu al centro) grazie al tag condizionato a `gsHwLastFrame2D`;
  - **Master League** (MODE SELECT, Load Data con la memory card) ed **Edit** (Edit, Edit player con le bandiere e
    l'elenco dei giocatori): ancore coerenti con la regola;
  - tempo reale con la config dell'utente (220 s): 3.000 immagini 2D, 0 ricadute, 0 draw rifiutati.
- **Non verificato**: intro della partita e scheda giocatore (immagini con il 3D, restano del presentatore come prima;
  la scheda giocatore non è attribuita, §8), Edit con il giocatore in 3D, Coppe/League, il filmato (fase 2d,
  GAME_MOVIES.md), l'interpolazione dal vivo con la finestra vera.

## 10. Testi nitidi, sprite filtrati, texture per nome, Edit largo (1/12) [F]

Codice: `gsHwMenuOptions`/`gsHwMenuTexName` e il registro dei nomi in `gs_fast_metal.mm`, `menuCopyState`,
`menuTexByName`, `menuTexDumpEncode` e il ramo "frames with 3D" di `menuMark` in `gs_fast_own_class.inl`,
`own_menu_sample` e l'ancora nelle corse miste in `gs_fast_own.inl`; lato gioco `pes6_menus.cpp` (tag `'MN6'`,
`texNameFor`); front end GS (`GSDrawState::hostFlags/hostName`). Profilo `menushd` di `tools/port_check.sh`.

**Interruttori** (solo con `PES6_MENUS=own`; i primi tre accesi di default, `SWITCHES.md`):
- `PES6_MENUS_TEXT=crisp|game`, `PES6_MENUS_FILTER=smooth|game`, `PES6_MENUS_MIXED=wide|off`;
- `PES6_MENUS_TEX=<dir>` (sostituzione per nome, spento), `PES6_MENUS_TEX_DUMP=<dir>` (diagnostica);
- con tutti spenti (o senza `PES6_MENUS=own`) i pacchetti e le immagini sono quelli di prima (`'HUD6'`, profilo `menus`).

### 10.1 Il canale
Con le opzioni il blocco di ogni oggetto porta `'MN6'` nei bit 104..127 del qword A+D (invece di `'HUD6'`): ancora
nei bit 72..79 come prima, flag nei bit 80..87 (bit 0 oggetto dei menu, bit 1 testo) e, sul TEX0 di ogni parte di uno
sprite di layout, l'id del **nome della texture** (bit 88..103). Il nome viene dalla banca: la `BankResource` il cui
nodo texture (+0x10) ha lo stesso TEX0 (indirizzo, larghezza, formato, misure, CBP) del pacchetto, e il nome dalla
directory delle risorse del file (§2.1). Il front end tiene flag e nome nello stato del draw (`hostFlags`, `hostName`,
nel padding: tracce e dimensioni invariate); il renderer li tiene accanto allo stato (`m_stAux`).

### 10.2 Le copie degli stati
Ogni triangolo dei menu nel nostro target ha già una copia del proprio stato (l'ancora, §9.1). Con le opzioni la
copia porta anche (bit 15 di `GSW_FLAGS`, mai scritto dal front end; parole che il nostro passaggio non legge):
`GSW_CLUT` = modo (1 ancora in una corsa con il 3D, 2 glifi nitidi, 4 texture filtrata), `GSW_CLAMP0/1` = il
rettangolo di texel del triangolo (in 1/32768 della texture: vale anche per una sostituzione più grande). Il
rettangolo è il riquadro UV del triangolo (per un quad allineato agli assi è quello del quad): le letture restano
dentro i texel della parte, nessun bordo preso dalle celle vicine dell'atlante. Una texture ripetuta (UV fuori da
[0,1]) tiene il campionatore del gioco.

### 10.3 Testi nitidi (`own_menu_sample`, modo 2)
Solo per i testi (flag del lato gioco) su pagine a 16 colori (T4: i font; le icone dei tasti a 256 colori seguono il
modo 4). La pagina dell'atlante è la bitmap del glifo del gioco già decodificata (CLUT: 0..7 corpo bianco con alfa
0..0x7F antialiasato, 8..15 contorno alfa 0x80, §3.2): ingrandirla dalla bitmap invece di decodificare di nuovo i 31
font (formato compresso ancora aperto, §8) dà gli stessi glifi, per costruzione nelle stesse posizioni (stessi quad,
stessi UV), anche per testi colorati e contorni ricolorati. Due strati: contorno (alfa = 128) e corpo; ognuno è un
campo interpolato fra i centri dei texel e **tagliato a metà della sua altezza locale** (il massimo dei 2×2 texel
attorno): un tratto di un texel con alfa a resta largo un texel con alfa a (l'inchiostro si conserva), un bordo
resta dove la bitmap lo mette; il taglio è sfumato su un pixel d'uscita (pendenza analitica × texel per pixel); corpo
sopra il contorno. Ai centri dei texel torna il texel (a 1× quasi la bitmap).

### 10.4 Sprite (modo 4)
Bicubico Catmull-Rom su texel premoltiplicati (niente frange chiare/scure ai bordi trasparenti), limitato fra minimo e
massimo dei 2×2 texel attorno (niente aloni), dentro il rettangolo della parte. È il massimo che texture a 1× danno
senza asset nuovi; i bordi dei pannelli e delle icone sono più puliti, le immagini non diventano più dettagliate.

### 10.5 Texture per nome (`PES6_MENUS_TEX`)
`<dir>/<nome>.png` (qualsiasi dimensione con le stesse proporzioni, alfa come il gioco: 128 = opaco, come
`PES6_TEX_REPLACE`) sostituisce la texture con quel nome per i draw degli sprite (nel target GS e nel nostro, con un
campionatore lineare); `PES6_MENUS_TEX_DUMP=<dir>` scrive ogni texture con nome una volta (`mo_sub_bg.png`,
`topmenu_logo.png`, `common_wind.png`, ...). Solo il meccanismo: nessun asset nostro. Una texture con nome condivisa da
più sprite (il logo e la scritta "MATCH" evidenziata stanno in `topmenu_logo`) cambia per tutti. I testi non hanno
nome (pagine dell'atlante dinamico).

### 10.6 Edit con il giocatore 3D (`PES6_MENUS_MIXED`, modo 1)
In un'immagine con il 3D i draw dei menu (flag del lato gioco) ricevono copie dei vertici con l'ancora; quelli che
entrano in una corsa della scena (lo sfondo prima del giocatore, `sceneLean`) sono disegnati dalle copie
(`ownSceneDraw`) e `own_ms_vs` li piazza come nelle immagini 2D: lo sfondo (ancora 5) su tutto il 16:9, il giocatore
com'era. Il 2D dopo il 3D resta del presentatore (`finalPublishHud`, già con le ancore). Nella partita le ancore ci
sono solo dopo un'immagine 2D e con la proiezione larga (`pes6WideSource`) il fattore è 1: nessun effetto.

### 10.7 Verifiche
- **4:3 contro il GS a 1×** (`PES6_MENUS_CHECK=1`, `PES6_WIDE=0 PS2X_GS_SCALE=1 PES6_OT_MAXH=512`, run
  `mc_to_match_noentrance` fino a vb4400, 3.717 immagini 2D, senza `PES6_GS_NORASTER`):

  | | identiche | < 1% oltre 16 livelli | > 3% | differenza media | pixel oltre 48 (media / max) |
  |---|---|---|---|---|---|
  | opzioni spente | 936 | 2.488 | 330 | 0,73 | 0,44% / 3,5% |
  | solo testi nitidi | 936 | 2.314 | 907 | 0,95 | 0,59% / 3,8% |
  | testi + sprite | 936 | 1.728 | 1.058 | 1,60 | 0,67% / 4,1% |

  Le immagini delle differenze (a coppie) mostrano solo i bordi dei glifi e dei pannelli: testi nelle stesse
  posizioni, nessun glifo mancante o in più, il corpo più pieno (i texel antialiasati del corpo diventano tratto
  pieno, il bordo resta dove era). Le 936 identiche sono le immagini senza testo (dialogo PAL, carta, loghi).
- **16:9** a piena risoluzione (ritagli con `PES6_MENUS_DUMP_CROP`): "Player Settings", "HOME/AWAY", "OK" con
  bordi netti invece dei blocchi dell'atlante ingrandito; icone e pannelli puliti.
- **Texture per nome**: run fino al menu principale con due sostituzioni sintetiche (colori invertiti, 2×, fatte
  dal dump, in `work/`): il logo cambia, 1.656 draw sostituiti, nessun altro cambiamento.
- **Edit** (script `edit` = menu principale, 5 × DOWN, CROSS ogni 200 vb fino al giocatore): con `MIXED` lo sfondo
  riempie il 16:9, il giocatore è identico; senza, bande nere.
- `tools/port_check.sh` (build dal worktree pulito al commit, opzioni spente): base, user, wide, hud, menus, native,
  replay, patch IDENTICO; riferimento nuovo del profilo `menushd` (opzioni di default).
- Tempo reale headless con `settings.txt` dell'utente (letto, non toccato) e una copia della carta, script
  `toward_goal_usercard` fino a vb9000 (menu, ingresso, partita): 2.750 immagini 2D dal nostro target, 0 ricadute,
  0 draw rifiutati; 5.000 immagini della partita dal nostro target, 0 ricadute; `PES 6.app` aggiornata con lo stesso
  binario (il precedente in `work/app-backups/`).
- **Non verificato**: testi sopra il 3D (pre-partita, risultati, Edit dopo il giocatore: passano dal presentatore,
  restano l'atlante ingrandito); l'HUD della partita non usa font (cifre da un atlante proprio, `GAME_HUD.md` §3):
  invariato; i font a 256 colori (se ce ne sono oltre alle icone) restano col filtro degli sprite.

## 11. La logica dei menu: il menu di pausa e la schermata "Camera Type" (5/12)

Finora (§1–§10) sapevamo come i menu sono **disegnati**; qui come **funzionano**: voci, cursore, valori, dove finisce
un valore scelto e quando ha effetto. Partenza dalla camera (pausa → "Camera Type"), poi quello che vale per le altre
schermate della pausa. Strumenti: script pad headless (`work/menus_cam/*.txt`), `PS2X_HEADLESS_FRAME_DIR` (il frame
presentato del GS, che contiene anche il 2D sopra il 3D), `PES6_PROBE`, `PS2X_WATCH_CHANGES` + `PES6_WATCH_MEM`,
`PS2X_STATE_DUMP_AT`, `ext/pes6decomp`.

### 11.1 Come è fatto un menu della partita [F salvo dove indicato]
- **L'overlay**: in partita a `0x8F6000` c'è `training_free.ovl` (caricato dopo `enter.ovl`; nonostante il nome è
  l'interfaccia della partita: pausa, sotto-schermate, anteprime). Le schermate stanno in parte lì, in parte nel main
  (unità `0x2684E0`: pausa e camera), e usano i widget di `game.ovl` (`0xC74xxx`).
- **Le voci sono dati**: liste di coppie `{funzione che apre la voce, id della stringa}` chiuse da `{0, 0}`; una lista
  di liste a `0x92DA00` sceglie la variante (partita, con "Game speed", Master League con "Stock This Formation",
  "To Mode Select menu", allenamento). Partita (`0x92D620`): Resume Match `0xC000D` → `0x8FACC0`, Formation Settings
  `0xC0004` → `0xC76360`, Set Piece Taker `0xC001C` → `0x8FE610`, Change Player `0xB002E` → `0x9029A0`, Player
  Settings `0xC0019` → `0x8FF2C0`, Sound Settings `0xC001B` → `0x900F60`, **Camera Type `0xC0021` → `0x26A230`**,
  Screen Settings `0xF0000` → `0x900930`, Button Configuration `0xC001A` → `0x8F9AF0`, Command List `0xC0053` →
  `0x8F8D80`, Replay `0xC001D` → `0x8FF590`, Quit Match `0xC000F` → `0x92CAC0`. Una voce non disponibile resta in lista
  in grigio (Set Piece Taker, Replay a inizio partita: foto). Dal vivo: `0x26A230` chiamata con ra `0x1BB040`.
- **L'input sono callback**: `0x1BC3D0(pad, tasto logico, modo, funzione)` mette la funzione in uno slot della tabella
  `0x524A50` (640 slot da 32 B: +0 a2, +2 occupato, +4 pad, +8 a1, +0xC funzione); `0x1BAFB0(slot)` chiama
  `funzione(pad, a1, a2)`. Una sotto-schermata registra un array di gestori con `0x26B610(pad, slot[], gestori[], n)` e
  la tabella dei tasti `0x3AB4C0` (8 B: tasto logico, modo): 5 CROSS, 6 TRIANGLE, 0 su, 1 giù, 3 sinistra, 2 destra,
  7 L1, 8 R1; modo 0 alla pressione, 1 con ripetizione (dal vivo: RIGHT → il gestore 5).
- **La schermata è un processo**: `Pes6PauseEvSet_Start` `0x26B4F0(poll, chiusura, valore)` [D] crea un processo che
  chiama `poll` a ogni frame finché ritorna 1, poi `chiusura`. Tutte le sotto-schermate della pausa usano lo stesso
  puntatore d'oggetto `*0x3AE9D0` (una sola aperta per volta) e lo stesso schema (`0x26B610`, `0x26B4F0`).
- **Il disegno** (§2–§4): sprite della banca `0x1024D` (§6), testi con i widget di `game.ovl` (`0xC74FA0(widget,
  stringa)` → `0x1DF820`, che **copia** la stringa nel `TextFull`; `0xC74BF0` acceso/grigio; `0xC74CC0` posizione),
  `PrimList` (il ventaglio dell'angolo, `0x268ED0`). Le stringhe da `0x1F08B0(id)` (§3.5): quelle della camera sono la
  tabella `0xE` (`E_TEXT` voce `0x9A`, sotto-tabella 2), quelle della pausa le `0xC`/`0xD`, i dialoghi la `0x6C`.

### 11.2 La schermata "Camera Type" (main `0x26A230`, unità `0x2684E0`) [F codice + run]
- **Stato** (una copia di lavoro, non il valore vivo): tipo `0x3AE97A`, telecamera che segue `0x3AE97B` (8 = "Ball",
  0..7 = "P%d"), angolo di panoramica `0x3AE97C` (0 = "Default", 1..9), sporco `0x3AE97D`, anteprima `0x3AE978`.
  Oggetto (208 B): +0x20 riga del cursore (0 tipo, 1 segue), +0xC0..+0xC5 flag (+0xC5 = 2: ridisegna), +0xCC dialogo.
- **Gestori** (`0x3AB420`, nell'ordine dei tasti): CROSS `0x269840` conferma, TRIANGLE `0x269720` annulla, su/giù
  `0x2694C0` (riga ±1 con `0xC99C50`), sinistra `0x269480` / destra `0x269440` → `0x2691E0(∓1)`, L1 `0x269140` / R1
  `0x2690A0` angolo −/+1 (0..9), solo se il tipo ha il flag `0x3AB410[tipo]` = 1 (tipi 0–3 e 8; per gli altri il
  riquadro "Camera angle" è grigio: foto).
- **Sinistra/destra** `0x2691E0(dir)`, riga 0: `tipo = (tipo + dir + 13) % 13`, saltando 12 (Player) se `0x246550(169)` = 0,
  `0x26AD80()` ≠ 1 o l'oggetto +0xC0 ≠ 0, 4 (Bird's-eye) se `0x246550(168)` = 0 o `*0x3AE970` ≥ 11, 7 (Broadcasting 3) se `*0x3AE970` ≥
  11 [F codice; `0x246550(n)` = oggetto n sbloccato nel PES Shop [I], la card di prova non ha Bird's-eye: foto];
  riga 1: `segue = (segue + dir + 9) % 9` saltando i pad senza giocatore (`0x592800`, 8 × 40 B). Poi suono
  `0x26E840(0x8400F803)`, +0xC5 = 2, sporco = 1, ridisegno `0x269DF0`.
- **Il valore a schermo** `0x269DF0`: etichetta da `0x3AB440[tipo]` = {id, id secondo} → `"%s%s%s"` (`0x3D9A58`) con
  `" "` in mezzo se c'è il secondo ("Normal" + "Long"), altrimenti solo il primo ("Wide"); "Ball" `0xE0017` o "P%d"
  `0x6C0067`; angolo "Default" `0x6C0038` o "%d". Le frecce ai lati con `0xC74BF0`.
- **Da dove viene, dove va**:
  - apertura `0x26A230`: la copia = la telecamera **viva** (`0x592743` tipo, `0x592744` angolo, `0x592750` segue);
  - CROSS `0x269840`: la copia nel **blocco opzioni** (`Pes6OptionData` `*0x530C40` + `0x304`: +5 tipo, +6 angolo, +7
    segue; è il file opzioni salvato sulla memory card) e chiude;
  - TRIANGLE `0x269720`: se la copia è diversa dal blocco, dialogo "Settings will not be applied. Continue?"
    (`0x6C0084`, Yes/No `0x6C0006/7`, `0xC99E60`, cursore su No): Yes → `0x269680` ricarica la copia dal blocco,
    poi `0x269590` chiude; No → `0x269600`, resta [F sonde];
  - `0x269900(tipo)` scrive tipo nel blocco e nella copia (dall'overlay: la camera Player tornata a 2 quando i giocatori
    cambiano, `0x8FEEB0`).
- **Quando ha effetto**: **subito, come anteprima**. A ogni frame della pausa, se anteprima e sporco, l'overlay
  (`training_free.ovl` `0x8F9EBC`) copia la copia di lavoro nella telecamera viva (`0x592743/44/50`), chiama
  `0x272370(3)` e azzera lo sporco: il fondale della pausa cambia camera mentre si sfoglia [F: `PS2X_WATCH_CHANGES`
  `0x592743` 2 → 3 a vb4724 dopo RIGHT, → 5 a vb4784, foto]. Annullare ricarica dal blocco e rifà l'anteprima. A
  inizio partita `0x26C310` (chiamata alla fine del pre-partita, vb3898, e all'avvio della partita, vb4189) copia il
  blocco nella telecamera viva e nella copia (`GAME_CAMERA.md` §7).

### 11.3 Etichetta → tipo della camera [F tabella `0x3AB440` + run]
| Tipo (`0x592743`) | Etichetta | Funzione (`0x1FDF00`, tabella `0x3D3F60`) |
|---|---|---|
| 0 / 1 / 2 | Normal Close / Medium / Long | `0x1FE124` laterale |
| 3 | Wide | `0x1FE124` |
| 4 | Bird's-eye (da sbloccare) | `0x1FE124` |
| 5 | Broadcasting 1 | `0x1FE124` |
| 6 / 7 | Broadcasting 2 / 3 | `0x200120` |
| 8 | Zoom | `0x1FE124` |
| 9 / 10 / 11 | Vertical Close / Medium / Long | `0x1FF444` (il radar e lo schermo girati: `0xC99810` & co.) |
| 12 | Player (da sbloccare) | `0x1FD160` |

- Card di prova: tipo 2 = "Normal Long" (foto), angolo 0 = "Default", segue 8 = "Ball". RIGHT → "Wide" (3), RIGHT →
  "Broadcasting 1" (5, Bird's-eye saltato), e `0x592743` = 5 dopo CROSS (dump della RAM a vb4860).
- "Camera angle" (il menu lo chiama "Camera Panning Angle") è N = `0x592744`, che nella camera laterale divide quanto
  l'occhio segue la x della palla (`occhio.x = 128·X/(P8 + 16·N)`, `GAME_INTERNALS.md` §4.2c) [I]: non c'è uno zoom né
  un'altezza a parte; distanza e altezza dipendono dal tipo (righe `0x3A89F0`).

### 11.4 Le altre schermate [F schema, I dettagli]
Le sotto-schermate della pausa nell'overlay usano gli stessi pezzi (`0x26B610`, `0x26B4F0`, `*0x3AE9D0`) e lo stesso
blocco opzioni: Screen Settings (`0x900930`) blocco +8 (u16) ↔ `0x591DEE` (radar e indicatori; i bit `0x40`/`0x80`
letti da `0xC999D0` secondo che la camera sia verticale), Game speed (`0x901400`) blocco +3 ↔ `0x591BCE`. Il menu
principale e le opzioni fuori dalla partita (`select.ovl`, `Pes6SelectMenu_Update` `0x931A70`) hanno liste di soli id
di stringa (es. le voci del PES Shop `0x2D00xx`, fra cui "Camera angle") e non sono stati studiati qui [?].

### 11.5 "Super wide" come voce del menu del gioco (`PES6_CAM_MENU=1`, `pes6_camera.cpp`)
- **Dove**: riga "Camera Type", fra "Wide" e "Bird's-eye" (RIGHT da Wide; LEFT da Bird's-eye o, se è bloccato, da
  Broadcasting 1). È il valore **13** della sola copia di lavoro `0x3AE97A` (uno oltre le 13 righe del gioco).
- **Mai nei dati del gioco**: nella telecamera viva e nel blocco opzioni (quindi nel file opzioni della memory card)
  è **2 "Normal Long"** (la camera su cui superwide è stata tarata, `GAME_CAMERA.md` §7): CROSS (`0x269840`) scrive 2;
  l'anteprima che copia 13 in `0x592743` è corretta all'ingresso di `0x272370` (e di `0x200080`; `0x1FDF00` salterebbe
  fuori dalla sua tabella di 13). Che la scelta confermata sia "Super wide" è un flag nostro nel file
  `PES6_CAM_MENU_FILE` (`superwide=0|1`; di default `pes6_camera.txt` accanto alla cartella della memory card, cioè
  accanto a `settings.txt` nell'app; mai in `settings.txt` né nella card). Il flag vale solo se il blocco dice 2: un
  file opzioni con un'altra camera vince. Scelta: il salvataggio del gioco resta byte per byte quello di "Normal Long".
- **Il testo**: la riga 13 della tabella delle etichette (`0x3AB440[13]`) sono altri dati (due "id" che non sono
  stringhe, e un secondo id ≠ 0: il ramo "%s%s%s"). Le due ricerche di `0x269DF0` per la riga 13 (ra `0x269F18` e
  `0x269F34`) chiedono invece "Wide" `0xE000A` (nella lingua del disco), e la copia nel testo del gioco
  (`0xC74FA0` → `0x1DF820`, ra `0xC74FF8`) del buffer locale "Wide Wide" diventa "Super wide": è il testo del gioco,
  col suo font, impaginazione e contorno, nel GS emulato e nel nostro renderer (stessi pacchetti). Solo inglese [?].
  Il flag dell'angolo per la riga 13 è un byte di riempimento dopo la tabella `0x3AB410` (13 byte + 3 a zero, nessun
  lettore): ci copiamo quello di 2, così L1/R1 e il riquadro "Camera angle" funzionano come per Normal Long.
- **Una trappola**: una funzione del gioco avvolta può tornare al suo wrapper **non finita**: una chiamata al suo
  interno che aspetta (es. il lock dello heap di `0x1DF820`, pc `0x14AE60`) torna allo scheduler e il resto gira dopo
  [F: `ctx->pc` ≠ ra all'uscita di `0x26A230`, `0x2691E0`, `0x269DF0`, `0x1DF820`]. Un ripristino "dopo" la chiamata
  originale gira quindi troppo presto (prima versione: riquadro dell'angolo grigio, apertura che perdeva la scelta).
  I wrapper agiscono solo all'ingresso; ciò che va fatto "dopo" una funzione si fa all'ingresso della chiamata
  successiva che essa fa, riconosciuta dal suo indirizzo di ritorno: il ridisegno da apertura (ra `0x26A854`), scarto
  (`0x2696D8`), passo (`0x269430`) o annulla senza modifiche (`0x2697FC`), `0x272370` dal calcio d'inizio
  (`0x26C488`), il "No" del dialogo `0x269600` o la fine della schermata `0x269960`. CROSS fa eccezione: legge e scrive
  la copia prima di ogni chiamata che possa aspettare (solo foglie: `0x308400`, `0x2211C0`).
- **I passaggi**: passo `0x2691E0` (da 13: il gioco fa il passo da Wide o da Bird's-eye, coi suoi salti; verso 13: il
  passo del gioco da Wide a destra, o verso Wide da sopra a sinistra, diventa 13), apertura `0x26A230` (viva 2 con
  superwide accesa → 13), annulla `0x269720` (13 con "Super wide" salvato non è una modifica, 2 lo è: il dialogo del
  gioco chiede come per le sue voci), scarto `0x269680` e calcio d'inizio `0x26C310` (blocco 2 e flag → 13),
  `0x269900` (13 resta 13 se il gioco rimette 2). Con `*0x5EFDB0` ≠ 0 (`0x308400`) i gestori del gioco non fanno nulla
  e i nostri nemmeno.
- **Quando**: superwide (`PES6_CAM=superwide`, stessi parametri) è accesa mentre la camera viva è 2 e la copia di
  lavoro è 13: dal calcio d'inizio se la scelta salvata è "Super wide"; in pausa subito, come anteprima, come per le
  camere del gioco. `PES6_CAM=superwide` la forza accesa, `PES6_CAM=off` spenta. Riga `[pes6:cammenu]` a ogni cambio,
  all'apertura e al calcio d'inizio.

**Update 6/12: three entries, on by default.** `PES6_CAM_MENU` is on unless `=0` (and off with `PES6_CAM=off`):
port_check identical on every profile with it (PORT_STATUS §7.12). The working copy has **13 "Super wide", 14 "Close
behind", 15 "First person"** (`GAME_CAMERA.md` §8): RIGHT from Wide → 13 → 14 → 15 → Bird's-eye (or Broadcasting 1),
LEFT the other way. A step between two of ours lets the game step from Wide (its sound, redraw) and puts the next of
ours at the redraw. The panning-angle flag is copied only for 13 (the padding bytes 14/15 stay 0: "Camera angle" grey,
it does not apply to the close cameras). The label lookups return "Wide", the text set writes our words (one word or
"Wide Wide"). TRIANGLE: the stored one of ours is no change, another of ours or 2 is one (the game's dialog asks).
The file now holds `mode=game|superwide|player3rd|player1st` (plus `superwide=0|1`, the only line older binaries
read). Run `v7` (deterministic, `PES6_SKIP_INTRO=title`): RIGHT ×5 from Normal Long through Wide, Super wide, Close
behind, First person to Broadcasting 1, LEFT back to First person (each a preview: `[pes6:cammenu] camera ...`), CROSS
→ `mode=player1st`, Quit Match, Save Option File: the option file rewritten **byte-identical** to the card's; labels in
the game's font (GS picture, `v7gs`); `v8`: start with that card and file: `kick-off: ... menu 15, stored choice
player1st`, first person from the kick-off.

### 11.6 Verifiche (5/12, build privata `work/harness-build-camenu`, worktree pulito di e46cdd1 + questa modifica)
Run headless deterministiche (`work/menus_cam/run.sh`, card = copia di `work/optsave/cards/good`, GS emulato e
`PS2X_HEADLESS_FRAME_DIR` ogni 20 vblank), script in `work/menus_cam/` (pausa a vb4400, 5 × DOWN, CROSS):
- **v1** (`PES6_CAM_MENU=1`, nessuna scelta salvata): apertura "Normal Long" (2); RIGHT → "Wide"; RIGHT → **"Super
  wide"** (foto: stessa riga, stesso font e contorno delle voci del gioco, riquadro dell'angolo attivo), superwide accesa
  come anteprima (vb4783); RIGHT → "Broadcasting 1" (Bird's-eye bloccato), spenta; LEFT → "Super wide", accesa; CROSS →
  `superwide=1` nel file; partita ripresa con la camera più lontana (foto); seconda pausa: la schermata si apre su
  "Super wide"; LEFT → "Wide", spenta; CROSS → `superwide=0`; partita con Wide (foto).
- **v2** (file `superwide=1`, card con tipo 2): `kick-off: camera type 2, menu 13` e `superwide on` a vb3898 (fine del
  pre-partita), rampa della nostra camera dal calcio d'inizio (stato 2, vb4335).
- **v3/v3b** (file `superwide=1`): apertura su "Super wide"; RIGHT → "Broadcasting 1"; TRIANGLE → il dialogo del
  gioco (foto); No → resta su Broadcasting 1 (CROSS poi salva `superwide=0`); Yes → `0x269680`, la camera torna "Super
  wide"; riaperta e chiusa con TRIANGLE senza modifiche: nessun dialogo, la scelta resta.
- **Memory card** (v5, copia della card): "Super wide" confermato, Quit Match → To Mode Select menu → OPTIONS → PES
  Data control → Option File → Save Option File → Overwrite: il file opzioni riscritto è **identico byte per byte**
  all'originale (tipo 2); v6: avvio con quella card e il file `superwide=1`: stesse scene (partita a vb4179), superwide
  accesa al calcio d'inizio.
- `tools/port_check.sh check patch base menus menushd user` con questa build, interruttore spento: **IDENTICO** su
  tutti.

### 11.7 Aperti
- Il menu principale e le opzioni fuori dalla partita (`select.ovl`, `0x931A70`): liste di id di stringa, logica non
  studiata; le altre schermate della pausa solo nello schema (§11.4).
- `0x246550(n)` (oggetti sbloccati, n = 168 Bird's-eye, 169 Player) e `*0x3AE970` (≥ 11 toglie Bird's-eye e
  Broadcasting 3): [I].
- Il ventaglio del riquadro "Camera angle" (`0x2699D0`, `0x268ED0`): cosa disegna esattamente.
- "Super wide" solo in inglese (le altre lingue del disco: stessa parola); in pausa la nostra camera parte quando il
  gioco ricalcola la vista (anteprima con `0x200080`), non è stata guardata dal nostro renderer (la pausa sopra il 3D
  passa dal presentatore: foto solo dal GS emulato, stessi pacchetti).

## 12. Il flusso dei menu fuori dalla partita (12/12, primo giro)

Run headless deterministiche (`tools/rewrite_run.sh`, build `work/harness-build-aistudy`), script del pad con il
percorso fino alla partita (`mc_to_match_noentrance.txt`) e un giro del menu principale; `PS2X_WATCH_CHANGES`,
`PES6_STATE_RAMDUMP` (diff tra dump dopo ogni DOWN), `PES6_WATCH_MEM` + `PES6_RANGE_TRACE`, foto del GS ogni 25-50
vblank.

- **Lo smistatore di `select.ovl`** `0x931A70` (`Pes6SelectMenu_Update`) salta su una delle 15 funzioni secondo
  la **fase** s16 `0x53C302` [F codice]. Non è la pagina del menu principale: è la fase del flusso verso la partita.
  Visti dal vivo [F]:

  | Fase `0x53C302` | Quando | Schermata |
  |---|---|---|
  | 0 | dal title fino alla conferma di "Exhibition" | tutto l'albero dei menu: menu principale, MODE SELECT, i sottomenu di Master League, Allenamento, Edit (foto) |
  | 1 | 1 vblank (vb2410) | passaggio |
  | 5 | vb2411-3461 | **Select Team** (casa/ospiti, continenti, club) |
  | 3 | da vb3461 | **impostazioni della partita** (formazioni, "Match Start", Simple/Auto/Manual Settings) |

  La metà bassa della parola (`0x53C300`) è una sotto-fase (1, 2, 4, 7 visti) [?].
- **Il menu principale** (MATCH, MASTER LEAGUE, LEAGUE, CUP, TRAINING, EDIT, OPTIONS, INTERNATIONAL CHALLENGE, RANDOM
  SELECTION MATCH, NETWORK): **cursore in `0x3E9A8C`** (u32, 0 = MATCH ... 9 = NETWORK) [F: diff di 5 dump con
  DOWN, DOWN, DOWN, UP → 0, 1, 2, 3, 2]. Nessun accesso statico a quell'indirizzo: è un campo di un oggetto lista. Lo
  scrive `0x23F240` (main, una lista generica [I]) chiamata da `select.ovl` con ra `0x9340DC`, dentro **`0x933F40`**,
  che è quindi il gestore della fase 0 [I: è anche il primo salto dello smistatore].
- **Scene**: menu = scena 4 (`select.ovl`), Edit = scena 6 (cambio a vb4757 entrando in Edit) [F scene log].
- TRIANGLE non riporta sempre al menu principale: dal MODE SELECT della Master League resta lì (giro del menu).

Aperti: la tabella delle 15 fasi completa (quale funzione per quale fase), come una voce del menu principale porta
alla sua schermata, dove finiscono le squadre scelte in Select Team.
