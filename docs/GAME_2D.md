# Menu e schermate 2D: le liste di disegno del gioco (fase 1, 30/11)

Tutto il 2D del gioco (menu, schermate, HUD, didascalie, dissolvenze) passa da quattro liste di disegno. Per ogni
oggetto 2D il gioco conserva campi già pronti: posizione, rettangolo UV, colore, testo, texture. Si può quindi
ridisegnare il 2D dagli oggetti invece che dal GIF.
- Tipi C++: `pes6_game_types.h` (`DrawLayer`, `DrawItem`, `PrimList`, `PrimElement`, `TextObject`, `SpriteNode`,
  `GsStateObject`).
- Sonda: `PES6_GAME_PROBE=2d` (conteggi) o `2d+` (un rigo per oggetto ed elemento, più l'ordine di disegno).
- HUD di partita: `GAME_HUD.md`.
- Menu e schermate 2D in dettaglio (banche di layout, testi e font, file, piano della fase 2c): `GAME_MENUS.md`.

Legenda: **[F]** verificato (codice letto e/o sonda dal vivo), **[I]** dedotto, **[?]** aperto, **[D]** nome da
`ext/pes6decomp`.

## 1. Liste di disegno [F]

- **Layer.** `0x52B170` contiene 4 layer da 36 byte (`DrawLayer`):
  - +0 numero di elementi, +4 testa, +8 coda;
  - +0x14 array di ordinamento, +0x1C byte totali, +0x20 spazio rimasto nel pacchetto.
- **Tutti i frame.** Ogni oggetto visibile si rimette in lista: `0x1EC390(item, layer, byte, f12 chiave)`, oppure
  `0x1EC450(item, chiave)` per il layer 0.
- **Disegno.** `Pes6DrawList_Render` `0x1EC140(layer)` [D] (task `0x1EC100/0x1EC110/0x1EC130/0x1EC120` per i layer
  0/1/2/3) fa tre cose:
  - ordina con un merge sort (`0x1EC650`);
  - per ogni elemento imposta il cursore del pacchetto e chiama `item.draw(item.arg)`;
  - spedisce pacchetti da 8.192 byte (`0x1F50A0`/`0x1F5040`, VIF1 DIRECT, cioè PATH2, senza VU1 [D/I]).

  Poi svuota il layer.
- **Ordine di disegno: chiave decrescente**, cioè dallo sfondo verso il davanti. Misurato dal vivo con le funzioni di
  disegno avvolte:
  - menu: 15000, 4500, …, 4250, 600, 599, 525, 475, 400, 400;
  - partita: 65536, 4266, 4251, 4250, 0.
- **Attenzione per gli hook [F].** La `0x1EC140` ricompilata restituisce il controllo al dispatcher a metà
  (dal vivo pc = `0x1EC6A8` nel merge sort, o `0x144D6C`, al posto del ritorno a `0x120EF0`). Il resto del render,
  draw compresi, gira dopo che un wrapper "intorno" a `0x1EC140` è già tornato. Per vedere i draw bisogna agganciare le
  funzioni di disegno stesse, come fa la sonda `2d+`, non il "dopo" di `0x1EC140`. Lo stesso vale per qualunque
  override che legge risultati dopo la chiamata originale di una funzione con chiamate indirette.
- **`DrawItem`** (32 byte, `0x1EC540`): +0 chiave, +4 oggetto, +8 funzione di disegno, +0xC/+0x10 precedente e
  successivo, +0x14 layer, +0x18 byte, +0x1C cursore.

## 2. Tipi di oggetto

| Funzione di disegno | Oggetto | Costruttore → submit | Campi verificati dal vivo |
|---|---|---|---|
| `0x1ECAA0` | **`PrimList`**, lista di quad (64 B) con elementi `PrimElement` (288 B) | `0x1EE0D0`/`0x1EDFC0` → `0x1EFB90` | posizione +0x20 (pos.z = chiave), numero +0x34, tipo +0x10; per elemento offset +0x10, 4 angoli +0x20, RGBA per vertice +0xA0, texture +0xD0, UV +0xD8, visibile +0x11C [F] |
| `0x1DEA50` | **`TextObject`**, stringa in un font bitmap (124 B) | `0x1DF8D0/940/9C0/A30` → `0x1E1BE0` | testo +0x18, x/y +0x1C/+0x20, RGBA +0x48, chiave +0x54, visibile +0x78 [F: "Select Team", "Austria", "Europe A", "TWK/DEF/TEC/SPD/ATT", "Random"] |
| `0x1D8750` | **`SpriteNode`**, nodo di un layout bank (176 B) | `0x1D83E0` (via `0x1D7F90`) → `0x1D9430` | layout +0x1C, pos +0x70, scala +0x80, RGBA +0x54 (128 = 1,0), visibile +0xA4, layer +0xA5, frame +0x4C [F]; chiave della lista ≠ pos.z (4450 contro 4200, 4425 contro 4375) [?] |
| `0x1E5970` | **`GsStateObject`** (64 B): A+D di ALPHA/CLAMP/TEST/TEX1/ZBUF/SCISSOR secondo la maschera | `0x1E6020`/`0x1E5F60` → `0x1E5990` | maschera +0x3C, chiave +0x38 [F: 0x104, 0x110, 0x1FF in partita] |
| `0x1DB050` | lista di quad texturizzati, solo layer 0 (48 B) | `0x1DB410` (da `0x265BF0`) → `0x1DB970` | [I] |
| `0x1F2110` / `0x1F0C50` | nodo gerarchico generico, tipo 1 (96 B) e tipo 2 (608 B); il tipo 13 è un gruppo con stato GS | `0x1F4140` → `0x1F3C00` → `0x1F3BB0` | [I]; nei menu disegna figli che non stanno nelle liste (ordine "−1" nella sonda) |

- **Coordinate.** Trasformazione comune `0x1EBF50`:
  - x dal centro dello schermo, GS = 2048 + x (pixel 256 + x);
  - y in unità di 448 righe, GS = 2048 + y·`*(f32*)0x3E74B4` (1,1429 dal vivo);
  - z limitata a `[*0x52B100, *0x52B104]` e mappata come `*0x52B108 + *0x52B10C / z` [F codice, scala dal vivo].
  - Esempi dal vivo: "Select Team" a (−232, −212), in alto a sinistra; i nomi "Austria" a −237 e 78, le due colonne
    della selezione squadra.
- **GIF** [F codice].
  - PACKED, NREG = 1, REGS = A+D, con PRIM per tipo: 0 TRISTRIP piatta, 1 texturizzata, 2 gouraud, 3 gouraud
    texturizzata, 4 LINESTRIP gouraud.
  - Sempre ABE = 1 e FST = 1, quindi coordinate UV e non STQ.
  - Ogni quad è TEX0, RGBAQ, poi 4 × (UV, XYZ): 160 byte. La texture dell'elemento dà il TEX0 (+0x10 del record
    texture, chiave della cache +0x08, `0x138C10`).

## 3. Uso per scena [F, sonda `2d`, run deterministica `mc_to_match_noentrance.txt`]

| Scena | Layer usati | Elementi per frame | Tipi |
|---|---|---|---|
| 2 boot / memory card | 0 | 2 | `PrimList` |
| 3 titolo | 0 | 1 | `PrimList` |
| 4 menu (selezione squadra) | 0 (in apertura 1) | 26–36, 69–110 KB | 10–12 sprite di layout, 11–12 testi, 5–10 `PrimList`, 2 nodi |
| 5 pre-partita | 1 | 3 | sprite, `PrimList` |
| 9 ingresso / caricamento | 1, 3 | 4 | sprite, `PrimList`, stato GS |
| 8 partita | 3 | 5, 48 KB | 2 `PrimList` (l'HUD), 3 stati GS |

**Menu** [F codice, I per la struttura].
- Le schermate sono **layout bank**: sprite di layout creati con `0x1D7F90` dentro gli helper `0x365340`/`0x3655D0`.
- Sopra c'è un livello "schermata" `0x2F9xxx`:
  - `0x2F9370` dà il nodo radice;
  - `0x2F9320`/`0x2F96F0` danno il figlio i;
  - `0x2F9040` imposta la visibilità.
- `0x2F9B80` ("draw frame", `include/pes6/match_sprite_frame.h` [D]) mette su un elemento di `PrimList` texture e UV e
  lo posiziona sull'ancora di una parte del layout (`0x1D7A20`).
- Le scritte sono oggetti testo.
- La geometria degli sprite di layout viene dalle parti del bank (`include/pes6/image_layout.h` [D]): è l'unico tipo
  che non porta i suoi quad nei campi.
- ntgui (`NTGUI2EU.ELF`, rete) è un sistema separato con pacchetti GS propri [D/I].

## 4. Piano per la fase 2c (menu e schermate dalle liste del gioco)

1. **Istantanea del 2D per frame.**
   - Il percorso della sonda (`renderThunk`) diventa un servizio: a ogni `0x1EC140` raccoglie gli oggetti del layer
     in ordine di disegno (chiave decrescente).
   - Per ogni oggetto tiene tipo e campi: quad con angoli, UV, RGBA, texture/TEX0; testo con stringa, posizione,
     colore e font; stato GS.
   - L'istantanea va al renderer come lista di comandi 2D, allo stesso punto del flusso in cui oggi arriva il PATH2.
2. **Disegno nostro in alta risoluzione.**
   - Le `PrimList` diventano quad nostri con le texture del gioco dalla cache del renderer, oppure sostituite
     (`PES6_TEX_REPLACE`).
   - I testi si disegnano con un font nostro o con l'atlante del gioco a risoluzione d'uscita. Si parte dalle
     stringhe, già leggibili.
   - Gli stati GS si traducono in stato di blend/scissor.
   - Gli sprite di layout vengono dopo, quando sarà decodificato il layout bank (`image_layout.h`).
   - Per ogni oggetto non gestito si torna al GIF del gioco, quindi si può introdurre un tipo alla volta.
3. **16:9 per oggetto.** Sostituisce l'euristica a triangoli "HUD agli angoli".
   - Ogni oggetto ha la sua x dal centro: si ancora a sinistra, al centro o a destra secondo dove sta (|x| > 128) e
     secondo il gruppo del layout (il genitore).
   - Gli sfondi a tutto schermo (sprite di chiave alta, 15000) si allargano.
4. **Sopprimere il GIF del gioco** per gli oggetti disegnati da noi.
   - Override della loro funzione di disegno che non scrive nulla nel pacchetto, con lo stesso spostamento del
     cursore a 0 byte. Va verificato che il pacchetto si chiuda bene (NLOOP `0x103790`).
   - La RAM di gioco resta identica, tranne i pacchetti.
5. **Verifica.**
   - Con il renderer esatto a 1×, immagine del solo 2D dal GIF del gioco contro quella dai nostri oggetti, per i frame
     di menu dello script `mc_to_match_noentrance.txt`: differenza per pixel entro l'antialias.
   - Contatori per tipo della sonda: oggetti gestiti / ricaduti sul GIF.
   - `tools/port_check.sh` IDENTICO a interruttore spento.

## 5. Aperti

Aggiornamento 30/11 (`GAME_MENUS.md`): risolti formato delle banche di layout, chiave degli sprite (`pos.z +
layout.z`), font e testi, nodi generici, `0x1DB410` (atlante delle icone). Il §4 è sostituito da `GAME_MENUS.md` §7.


- Formato del layout bank e geometria delle parti degli sprite; perché la chiave degli sprite differisce da pos.z.
- Font del testo (risorsa, glifi a +0x08) e caratteri non ASCII.
- Nodi generici `0x1F4140`: tipi e figli.
- `0x1DB410`: chi lo usa (`0x265BF0`).
- Didascalie e schermate di partita (pausa, replay, sostituzioni) non ancora osservate con la sonda.
