# Telecamera e proiezione del gioco (fase 1, 30/11)

Cosa fa il gioco per passare dal mondo allo schermo, chi scrive e chi legge ogni dato, e come si allarga la vista
"alla fonte" per il 16:9. Tipi C++: `recomp/runtime/pes6_game_types.h` (`CameraModule`, `CameraWork`, `DrawProjection`,
offset con `static_assert`). Verifica dal vivo: `PES6_GAME_PROBE=cam` (`recomp/runtime/pes6_gameprobe.cpp`).
Le basi sono in `GAME_INTERNALS.md` §4.

Legenda: **[F]** verificato (codice letto e/o sonda dal vivo), **[I]** dedotto, **[?]** aperto.

## 1. Flusso per frame

```
0x120E80 task del frame
 ├ 0x1A4150 Pes6Camera_UpdateFrame (da 0x120E90)             aggiorna CameraWork 0x520570 e la copia in 0x5203C0/0x520490
 │   in partita: 0x204D90 -> 0x200080 -> modo 0x592743        scrive occhio e bersaglio (GAME_INTERNALS §4.2c)
 │   0x1A3940 (se 0x520560)                                   CameraWork -> modulo camera: near 0x129E70, far 0x129E50,
 │                                                            focale 0x129EB0, assi 0x129DD0, matrice 0x12A0D0 (byte sporco)
 ├ 0x17B2C0 / 0x17B010 / 0x142A60 (una volta per camera)
 │   0x142B80  DrawProjection 0x4FDFD0                        costanti dei kernel VU1, frustum "schermo", banda di guardia,
 │             (legge viewScreen con il getter 0x129BA0)      matrice delle parti, TEX1 K dalla focale
 │   0x1AFDD0 -> 0x1A6B10 -> 0x143040 per nodo                pre-test dei modelli con scheletro con la clip 0x3FB330;
 │                                                            scrive anche la posizione a schermo del nodo (+0x1CC)
 │   per modello 0x142ED0 / 0x1428B0                          copia DrawProjection nel contesto *(gp-0x5B74), test 0x1420F0
 │   per parte 0x144470 -> 0x142090 -> 0x1435B0               test della scatola, pacchetto VIF1, kernel VU1 0xD0/0x140...
 └ effetti 0x185DA0 (bit di 0x51FFC8 & 0x51FFD8)              0x1839A0 (test sfera, clip 0x3FB330), 0x19A080 (bit 0x1000),
                                                              0x19B160 (bit 0x800), 0x183590 (focale/z per le dimensioni)
```

Il modulo camera `0x3FB0A0` (0x370 byte) è pigro: ogni setter alza il byte sporco `0x3FB402`; il primo getter che lo
trova alzato chiama **`0x12A110`**, che ricostruisce tutte le matrici [F, disassemblato `work/dis/main.dis`]. Getter:
`0x129B60` clip, `0x129BA0` view-screen, `0x129BE0` inversa, `0x129C20` world-screen, `0x129C60` vista. Dal vivo circa
una ricostruzione per frame (460–557 ogni 500 vblank) [F].

## 2. Cosa calcola 0x12A110 [F]

Ingressi (campi di `CameraModule`): focale `0x3FB0F0` (o, col modo `0x3FB404` = 1/2, da FOV orizzontale `0x3FB0F4` /
verticale `0x3FB0F8`: `320/tan(fov/2)` / `240/tan(fov/2)`), viewport `0x3FB0FC/0x3FB100` (dal modo video, `0x140868`),
dimensione di clip `0x3FB104/0x3FB108` (`0x2DB294`), near/far `0x3FB10C/0x3FB110`, centro `0x3FB114/0x3FB118`, z del
buffer `0x3FB11C/0x3FB120`, assi `0x3FB0E0`.

| Uscita | Formula | Dal vivo (partita) |
|---|---|---|
| `viewScreen` 0x3FB1B0 | `sceVu0ViewScreenMatrix(focale, ax = W/512, ay = 640·H/(480·512), cx = 2048+centroX, ...)`, righe / assi | vs00 1430, vs11 1906,667, cx = cy = 2048 |
| `viewScreen0` 0x3FB1F0 | uguale, centro senza 2048 | |
| `view` 0x3FB270 | camera (0x3FB230), righe per `0x3FB3F0` se `0x3FB403` | |
| `worldScreen` 0x3FB2B0 / `worldScreen0` 0x3FB2F0 | `view × viewScreen(0)` | |
| `clip` 0x3FB330 | m00 `2·f/clipW`, m11 `2·f·640·H/(480·W·clipH)`, m22 `(F'+N)/(F'−N)`, m23 1, m32 `−2F'N/(F'−N)`, `F' = far+1024` | 5,5859 / 7,4479 / 1,0059 / −100,29 |
| `viewport` 0x3FB370 | da NDC a schermo: `clipW/2`, `clipH/2`, `(zMin−zMax)/2`; riga 3 = (2048+cx, 2048+cy, (zMin+zMax)/2) | 256 / 256 |
| `cameraInverse` 0x3FB3B0 | `sceVu0InversMatrix(camera)` | |

E `0x142B80` da `viewScreen` [F]: `0x4FDFD0` = {vs00, vs11, vs32, nebbia B}, `0x4FDFE0` = {cx, cy, vs22, nebbia A},
frustum schermo `0x4FDFF0` = {2·vs00/W, 2·vs11/H, ...}, banda di guardia `0x4FE010` = {2·vs00/4080, 2·vs11/4080},
matrice delle parti `0x4FE030` (m00 = 2·vs00/W), TEX1 `0x4FE070` con K = −16·log2(focale).

Valori dal vivo [F, `PES6_GAME_PROBE=cam`, run deterministica boot → partita]:
- prima della prima costruzione (vb124): focale 512, near 128, far 100000 (i valori di init `0x129CA0`), matrici a zero;
- logo, titolo, menu, pre-partita, partita: viewport **512×512**, clip **512×512**, centro 0, near 50, far 16000,
  z 1..65535, assi 1, **focale 1430**; ingresso in campo (scena 9) focale 850,39;
- frustum schermo 5,5859/7,4479 = la clip; banda di guardia 0,7010/0,9346; i rapporti "valore / formula del gioco"
  della sonda sono 1,0000 per vs, clip, cull e kernel.
- Per 250 vblank di partita: ~5.740 test di nodi (3.350–4.060 nascosti), 6.200–7.900 test di modelli (15–90 scartati),
  65.000–86.000 test di parti (6.000–17.000 scartate), 1.500 test di sfere di effetti (tutti scartati), effetti
  `0x19A080`/`0x19B160` mai chiamati (solo nel pre-partita: 14–15 chiamate ogni 500 vblank).

## 3. Chi legge cosa [F salvo dove indicato]

| Dato | Lettori |
|---|---|
| `clip` 0x3FB330 (getter 0x129B60) | **solo test di visibilità** `|x|,|y| ≤ w`, nessuno proietta per disegnare: `0x143040` (nodi con scheletro, giocatori), `0x1839A0` (8 angoli di un cubo attorno al punto di un emettitore di effetti, 1 = scartato), `0x19A080` e `0x19B160` (due sistemi di effetti, bit 0x1000 e 0x800 del gestore `0x185DA0`) |
| `viewScreen` (0x129BA0) | `0x142B80` (tutto il 3D), `0x13C340`, `0x1CEDC0`, `0x1D4450`, `0x1D4600`, `0x1D47E0` [I: oggetti 2D ancorati al 3D] |
| `worldScreen` (0x129C20) | `0x17B2C0`, `0x17B6B0`, `0x182620`, `0x1AFDD0` (posizione a schermo dei nodi: segnalino del giocatore, cancello ±128 degli attori `0x27AE7C`), `0x1D47E0`, `0x2B7F40` |
| focale 0x3FB0F0 direttamente | `0x142B80` (TEX1 K), `0x17B1B0` (tabella a `0x511000`, LOD/mip), `0x183590` (focale/z: dimensione a schermo degli effetti), `0x1CE940` |
| `DrawProjection` 0x4FDFD0 | kernel VU1 (tramite il contesto di disegno), test `0x1420F0`/`0x142090`, layer nativo (`pes6_native_objects.cpp` legge `0x4FDFD0`) |

## 4. La domanda: si può allargare la proiezione alla fonte? Sì, in forma anamorfica

**Due strade alla fonte.**
1. **Buffer più largo** (viewport/clip 683×512, scissor e frame buffer allargati). Il gioco disegnerebbe davvero un
   16:9, ma frame buffer, Z, copia al display (16 sprite) e posizione delle texture nella VRAM del GS sono calcolati su
   512. Toccarli vuol dire spostare la mappa della VRAM. **Scartata.**
2. **Anamorfica** (come le patch widescreen di PCSX2): la scala x della proiezione si moltiplica per `k = (4/3)/aspetto`
   (0,75 a 16:9). Il gioco disegna un campo visivo 16:9 compresso nei suoi 512 pixel, e chi presenta l'immagine allarga
   il 3D di `1/k`. **Tutto il resto segue da solo**, perché il gioco ricava ogni cosa da `viewScreen`:
   - le costanti dei kernel (`0x4FDFD0`);
   - il frustum di culling e clipping (`0x4FDFF0`, `0x4FE030`, `2·vs00/W`);
   - la banda di guardia;
   - le posizioni a schermo dei nodi;
   - la camera automatica del replay (±210 px) e il cancello degli attori (±128 px), che lavorano sullo stesso schermo
     compresso e quindi coprono il 16:9.

   L'unico dato che non deriva da `viewScreen` è la clip `0x3FB330`, che usa la focale. Va scalata a parte, ma è la
   stessa riga di codice.

**Prototipo della fase 1** (allora `PES6_WIDE_SOURCE=<aspetto>`; dalla fase 2a è la via predefinita di `PES6_WIDE`, §6).
- **Cosa fa.** Dopo `0x12A110` moltiplica per `k` gli m00 di `viewScreen`/`viewScreen0`, la colonna x di
  `worldScreen`/`worldScreen0` (`P[i][0] += view[i][0]·Δ`) e m00 della clip. Non va usato insieme a `PES6_WIDE`.
- **Verifica dal vivo [F]** (run deterministica, partita):
  - vs00 1072,5, clip m00 4,1895, frustum schermo 4,1895, banda 0,5257, parti 4,1895: tutto ×0,75 da un solo punto;
  - rapporti della sonda: vs 0,75 e clip 0,75, mentre cull e kernel restano 1,0000, cioè il gioco li ha ricavati da sé;
  - immagini del nostro target (`PES6_OT_DUMP`) allargate di 4/3: campo e cerchio di centrocampo in proporzione,
    giocatori interi fino ai bordi, nessun oggetto che compare tardi ai lati.
- **Costo.** Nella stessa finestra di partita (250 vblank × 3):
  - modelli disegnati 20.422 → 21.035 (+3%), parti 176.500 → 184.453 (+4,5%), nodi visibili 6.137 → 6.794 (+11%);
  - è quanto costa una vista 16:9 qualunque, e in linea con il 3–5% già misurato per il pre-test dei giocatori
    (`NATIVE_PORT.md`).
  - Le due camere divergono dopo il calcio d'inizio (vedi sotto), quindi il confronto è statistico, non frame per frame.

**Perché "allargare 0x3FB330 per sempre costava ~40%".** Non lo riproduco.
- Gli altri tre lettori della clip sono test di emettitori di effetti, non disegno:
  - in partita `0x1839A0` fa 6 test per frame, tutti scartati, anche con la clip allargata del 25% (1.500 su 1.500 in
    entrambe le run);
  - `0x19A080`/`0x19B160` non girano in partita.
- Allargare la clip in modo permanente aggiunge quindi solo il lavoro dei nodi visibili nelle bande (pochi per cento).
- La misura "88 → 48 Hz" era una sola coppia di sessioni. Poi si è visto che due sessioni della stessa configurazione
  davano 85 contro 51 Hz per scene diverse (ombre native 42 contro 12,7 per immagine, `NATIVE_PORT.md`): è la
  spiegazione più probabile [I].
- Resta da escludere una scena con molti effetti attivi (pioggia, coriandoli, fuochi: bit del gestore `0x185DA0`).
  Lì l'allargamento potrebbe far passare più emettitori e quindi più particelle: da misurare con la sonda `cam`
  (contatori fx) in una partita con il meteo [?].

**Effetto collaterale da sapere [F].** Ogni cambio di ciò che il gioco disegna sposta il suo tempo emulato: più
pacchetti VIF/GS spostano il vblank di un frame.
- Nelle run deterministiche lo script dei tasti cade quindi su frame diversi e la partita diverge (qui da vb4209,
  `PES6_STATE_DUMP` confrontati).
- Non è il gioco che reagisce alla proiezione, ma vale per qualunque modifica del culling, compreso `PES6_WIDE`.
- Per verificare un cambio di resa si confrontano immagini e contatori, non lo stato. Lo stato si confronta solo a
  interruttori spenti (`port_check`).

## 5. Piano per la fase 2a (16:9 dalla proiezione del gioco)

1. **Renderer, modo anamorfico.**
   - Il nostro target ha larghezza `512/k`.
   - I disegni 3D (PATH1, uscita dei kernel VU1 e del layer nativo) vanno mappati con `x' = c + (x − c)/k`, con
     c = 2048.
   - Il 2D (PATH2, liste `0x1EC140`, `GAME_2D.md`) resta in 4:3, al centro o ancorato ai bordi come oggi ("HUD agli
     angoli").
   - Lo scissor del gioco (512) vale per il 2D. Per il 3D si usa tutta la larghezza del target, e non serve più
     `wideRect`.
2. **Gioco.** Con `PES6_WIDE` si accende `PES6_WIDE_SOURCE` e si tolgono le toppe di `pes6_camera.cpp`:
   - scala x dopo `0x142B80`;
   - m00 temporaneo in `0x143040`;
   - margine separato.

   Il margine di culling per le immagini intermedie resta, come fattore in più solo su `0x4FDFF0`, `0x4FE030` e sulla
   clip, mai su `viewScreen`.
3. **2D ancorato al 3D.** Il segnalino del giocatore controllato (`GAME_HUD.md` §4) è posizionato dal gioco sullo
   schermo compresso: lo si sposta con la stessa mappa `x'` del 3D, senza scalarne la dimensione.
4. **Effetti.** Gli effetti dimensionati con focale/z (`0x183590`) usciranno larghi `1/k`. Va controllato a occhio su
   una partita con meteo e, se serve, si compensa la loro x come il 2D ancorato [?].
5. **Verifica.**
   - `tools/port_check.sh` dà IDENTICO a interruttori spenti.
   - Profilo nuovo `wide` con riferimento proprio (immagini del target + `PES6_GAME_PROBE=cam`: rapporti vs/clip = k,
     cull/kernel = 1).
   - Foglio di 8 immagini allargate contro le attuali `PES6_WIDE` dello stesso vblank (2 run).
   - Costo GPU A/B nella stessa run, come `PES6_WIDE_PLAYERS_AB`.

## 6. Fase 2a fatta (30/11): `PES6_WIDE` dalla proiezione del gioco [F]

**Gioco** (`pes6_camera.cpp`, `installWideSource` + `wideSourceHandler`).
- Con `PES6_WIDE` e il target nostro, dopo `0x12A110` le scale x di `viewScreen`/`viewScreen0`, le colonne x di
  `worldScreen`/`worldScreen0` si moltiplicano per `k = (4/3)/aspetto` (`PES6_WIDE_ASPECT`, stesso calcolo del
  renderer); la clip `0x3FB330` per `k/(1+margine)`.
- Solo nel pre-partita e in partita (livello 0 della pila delle scene = 9 o 8): un iscritto al dispatcher delle scene
  accende/spegne, alza il byte sporco `0x3FB402` (le matrici si ricostruiscono subito) e lo dice al renderer
  (`gsHwSetWideSource(k)`). Menu e titoli restano 4:3 come prima.
- Il margine di culling (`PES6_WIDE_CULL_MARGIN`, 0,15) resta solo sul culling: `0x4FDFF0`/`0x4FE030` dopo `0x142B80`
  (fattore `1/(1+m)`) e la clip; mai su `viewScreen`. Il pre-test dei giocatori (`0x143040`) non ha più toppe.
- Dal vivo (sonda `cam`): rapporti vs 0,7500, clip 0,6522 (= 0,75/1,15), cull 0,8696 (= 1/1,15), kernel 1,0000.
- La via vecchia resta dietro `PES6_WIDE_SOURCE=0` (toppe di `0x142B80` e `0x143040`, `x·k` nel renderer).
  `PES6_WIDE_SOURCE_AB=<vb>` alterna le due vie nella stessa run (misura).

**Renderer** (`gs_fast_metal.mm`, `gs_fast_own_class.inl`, `gs_fast_interp.inl`), quando il gioco dice `k > 0`:
- il 3D nel target largo con la x di clip com'è (niente `x·k`): l'immagine compressa del gioco si stira di `1/k`;
- seme dal target GS stirato su tutta la larghezza; niente `wideRect` né dissolvenze/sfondi allargati a mano (un draw a
  tutto schermo copre già tutto, anche lo sfondo sfocato dei primi piani);
- HUD: gruppi nelle bande come prima (lati / centro in 4:3); in più i gruppi in mezzo (segnalino del giocatore,
  didascalie) tengono la dimensione 4:3 ma il loro centro va dove il 3D sotto di loro è mostrato (`x' = x` nel quadro
  stirato), i gruppi centrati restano al centro;
- un'immagine GS (primi secondi dell'intro, eventuale fallback) è anch'essa compressa: la si mostra nel rettangolo
  largo, il suo HUD non ancorato nel rettangolo 4:3.

**Verifica.** `tools/port_check.sh`: profili esistenti IDENTICO (il profilo `user` fissa `PES6_WIDE_SOURCE=0`);
profilo nuovo `wide` (immagini del target + contatori, riferimento in `work/portcheck/ref/wide`). Dettagli e misure in
`NATIVE_PORT.md` §3.10d.


## 7. La camera della partita e la camera "super larga" (5/12)

**Chi calcola la camera in partita** [F codice + `PES6_CAM_LOG`, salvo dove indicato]:
- Opzione del menu: blocco opzioni `*0x530C40` +5/+6/+7 → copiato a inizio partita (`0x26C440`) in `0x592743` (tipo),
  `0x592744` (zoom N) e `0x592750` (GAME_INTERNALS §4.2c). Card di prova: tipo 2, zoom 0.
- Ogni frame il dispatcher `0x204D90` sullo stato `0x592730` chiama **`0x200080`** (la camera del menu) negli stati
  2 (calcio d'inizio), 3 (gioco, anche la pausa), 4 (palle ferme, salvo una camera propria se `*0x5E19A0` ≠ 0 →
  `0x2A6B20`), più `0x2049D0`; gli altri stati (replay, primi piani, esultanze, intervallo) hanno camere proprie.
  Visti dal vivo con la camera del menu: stati 2, 3, 8, 12, 31 (sotto-stato `0x592742` 0/1/3); senza: 1, 5, 6, 23, 31
  (focale 497–3000).
- `0x200080` legge occhio/bersaglio di `CameraWork`, chiama `0x1FDF00` → salto per tipo (tabella `0x3D3F60`): tipi
  0–5 e 8 → `0x1FE124` (camera laterale, focale 1430 fissa a ogni frame, cioè FOV orizzontale ~20°), 6–7 →
  `0x200120`, 9–11 → `0x1FF444`, 12 → `0x1FD160`. Parametri per tipo: 9 s16 a `0x3A89F0` (18 byte per riga), con
  P3 = altezza dell'occhio (−2432 … −23552), P4 = distanza in z (7417 … 16512). Tipo 2: occhio (x, −5800, 12426)
  sopra un bersaglio (x, −100, 0): distanza 13.671, pitch 24,6°. Etichette [F, `GAME_MENUS.md` §11.3]: 0–2 Normal
  Close/Medium/Long, 3 Wide, 4 Bird's-eye, 5–7 Broadcasting 1–3, 8 Zoom, 9–11 Vertical Close/Medium/Long, 12 Player
  (tipo 2 della card = "Normal Long"). Il menu della pausa cambia la camera subito (anteprima: la copia di lavoro
  finisce in `0x592743/44/50` a ogni modifica, `GAME_MENUS.md` §11.2), non solo al calcio d'inizio.
- Poi `0x1A4150` (angoli, matrice `sceVu0CameraMatrix`) → copia nel doppio buffer → `0x1A3940` → modulo camera
  (`SetMatrix`, `SetFocal`, `SetFar`) → `0x12A110` (§2).
- **Unità** [F]: `CameraWork` è in unità di gioco, il modulo e la scena in unità di render = (−0,2x, 0,2y, 0,2z) (la
  stessa conversione di `0x1AFDD0` per i nodi). L'asse verticale è y, in alto = y negativa.
- **LOD** [F codice]: `0x1AADC0` sceglie il livello del modello da `n+0x1D4` = z a schermo / focale di `CameraWork`
  contro `pitchDepth` e la tabella del modello; il mip delle texture (`0x17B1B0`, K = −16·log2(focale·c)) dalla focale
  del modulo. Il modulo vede la nostra focale, quindi il mip segue; il LOD dei modelli segue la profondità.

**`PES6_CAM=superwide`** (`pes6_camera.cpp`, `installMatchCamera`; anche nel pannello, «Telecamera della partita»).
- Il tracciamento del gioco resta (segue la palla, smorzamento, cambio di inquadratura vicino alle porte): si scala
  solo la sua uscita. Dopo `0x1A3940` l'occhio del modulo si sposta rispetto al bersaglio (distanza orizzontale ×
  `PES6_CAM_DIST`, altezza × `PES6_CAM_HEIGHT`), la camera ruota per guardare lo stesso bersaglio (rotazione minima,
  rollio conservato), la focale si divide per `PES6_CAM_FOV` e il far si allunga di quanto l'occhio arretra.
  `CameraWork` non si tocca: niente ritorno nello smorzamento del gioco, né nel "quarto di camera" `0x59274A` che
  orienta la levetta (GAME_PLAYERS §4).
- Culling e clipping (`0x142B80`, clip `0x3FB330`, pre-test dei giocatori, `PES6_WIDE_CULL_MARGIN`), il layer nativo
  (legge `0x3FB230`/`0x4FDFD0`), le posizioni a schermo dei nodi (segnalino, nomi) e il mip seguono da soli, perché
  derivano tutti dal modulo. Il radar non dipende dalla camera. Vale anche in 4:3; con `PES6_WIDE` le due cose si
  sommano (k sulla x dopo `0x12A110`).
- **Le parti dello stadio** [F]: `0x20E3A0` (registrata con `0x1A58D0`, chiamata da `0x1A3C90` a ogni frame; salto
  per stadio `0x3D42D0`) dopo `0x181C90` (tutti i 27 gruppi `*0x51FF38`, 96 byte, +81 visibile) nasconde gruppi
  (`0x181FE0(g, 0)`) e parti (`0x181F20(g, parte, 0)`, es. `0x210C10` con una maschera di 8 bit: 4 lati × 2) secondo i
  segni della direzione di vista (`0x1A5100`/`0x1A4F00`, dal `CameraWork` di lavoro) e della x dell'occhio
  (`0x1A55B0`): tribune, pubblico e pista che la camera stretta del gioco non vede. Con la nostra camera: vicino alle
  porte il lato lontano restava nero sopra il campo, e le tribune ai lati vuote (seggiolini senza pubblico). Spostare
  l'occhio di lavoro non basta (le decisioni seguono la direzione, che resta quella del gioco). Quindi, mentre la nostra
  camera è accesa, dentro `0x20E3A0` quelle chiamate "nascondi" si saltano (`PES6_CAM_STADIUM=0`: come il gioco).
  Nessuna tribuna vicina davanti all'occhio nelle immagini guardate (la camera resta dietro il bordo del campo).
- **Quando**: solo se- **Quando**: solo se `0x200080` ha girato per questo frame (calcio d'inizio, gioco, palle ferme con la camera del
  menu). In pausa `0x200080` non gira ma la camera è ferma (occhio/bersaglio/focale invariati): resta la nostra.
  Quando il gioco passa a un'altra camera (replay, primi piani, scene, camere proprie delle palle ferme) si taglia con
  lui; al ritorno sulla camera del menu (sempre dopo un taglio) si passa alla nostra in `PES6_CAM_RAMP` immagini (12).
  Scelta: i replay e i primi piani restano del gioco (sono inquadrature d'autore, vicine; allargarle non serve).
- Valori consigliati (predefiniti): `DIST=1.1`, `HEIGHT=1.25`, `FOV=1.4` → pitch ~27°, circa il doppio del campo
  inquadrato, tribuna di fronte e cartelloni visibili. Più "dall'alto": `HEIGHT=1.5 FOV=1.3 DIST=1`.

**Verifica** (5/12, build privata `work/harness-build-cam`).
- `tools/port_check.sh check patch base wide user` con la build, interruttore spento: **IDENTICO** su tutti e quattro.
- Run nostre (tutte deterministiche, CPU contro CPU `cpu_vs_cpu_full.txt`, target nostro, 16:9, x2, 50 fps
  `PES6_FRAME_INTERVAL_MAX=1`), immagini `PES6_OT_DUMP_VB` ogni 250 vblank da vb6.800 a vb16.550 (40 per run), stessa
  run con e senza: calcio d'inizio, gioco nelle due metà, vicino alle linee laterali e di fondo, palle ferme, pausa
  (tiene la nostra camera), replay/primi piani (restano del gioco). Le due partite divergono dopo ~vb7.300 (il disegno
  sposta il tempo emulato, §4): il confronto è per situazione, non frame per frame.
- Guardato: nessun oggetto che compare ai bordi, giocatori interi fino ai lati, segnalino e nomi al loro posto,
  LOD dei giocatori lontani più basso ma leggibile (scende con la profondità/focale come nel gioco); tribune e pubblico
  completi dopo la correzione delle parti dello stadio.
- **Costo** [F, contatori `PES6_GAME_PROBE=cam`, vb6.600–16.800, partite diverse quindi statistico]: nodi visibili
  +34%, modelli disegnati +54%, parti disegnate +63% (2,81 → 4,59 M), parti testate ×2,9 (3,8 → 11,0 M); senza la
  correzione dello stadio +26% modelli, +45% parti. Tempo della run headless (x2, renderer compreso) 337 → 406 s
  (+20%; con macchina condivisa, indicativo). La GPU sul Mac non è misurata qui: si stima nello stesso ordine delle
  parti disegnate (stadio e pubblico in più).
- [?] Altri stadi (la run usa quello della card) e meteo; le camere 6–12 (verticali/giocatore) non provate; la
  camera automatica del replay non è toccata.

## 8. Close cameras: behind the player and first person (6/12) [F unless marked]

`PES6_CAM=player3rd` / `PES6_CAM=player1st`, or "Close behind" / "First person" in the game's own Camera Type menu
(values 14/15 of the working copy, next to "Super wide" = 13; `GAME_MENUS.md` §11.5). Code: `pes6_camera.cpp`
(`closePose`, `applyPose`, `installMatchCameraGame`).

### 8.1 The game's locked "Player" camera (type 12, `0x1FD160`)
- Picks the player under the first pad cursor (`0x592800`, +0x10 id, cursor +0 = 8 or +0x10 = 0xFF skipped; none:
  id 1), reads its position through `0x270530` (`MatchPlayer` +0xE0) and writes eye/target into CameraWork.
- Seen live with `PES6_CAM_GAMETYPE=12` (run `gt12`): a chase camera that turns with the player, eye ~4,700 units
  (18 m) behind and 900 (3.5 m) high, target on the ground ahead, focal 600 (horizontal FOV ~56°). It sets the camera
  quarter `0x59274A` to 0x4000 every frame and the pad code has a branch of its own for it (`0x99E7D0`, GAME_PLAYERS §4).
- A close branch (`0x1FD3B4`, under a flag of the table `0x592A78`) puts the eye 1,104 behind and 806 high with the
  target 2,048 ahead, along a fixed 0x4000/0xC000 angle. Not a first-person view; the game never comes closer.
- So the type-12 camera is a far follow camera, not what was asked: ours are built from scratch, as below.

### 8.2 One pose, one writer (`closePose` → `applyPose`) (player3rd below = `PES6_CAM_P3_ORBIT=0`; default since 6/12: §11.6)
- **Inputs** (game units, ~255 per metre; x along the pitch, z across, up = −y): the followed player = the first pad
  cursor with a player (as 0x1FD160), else (CPU against CPU) the active player nearest the ball with 300 units of
  hysteresis; its position +0xE0, its team's attacking direction `MatchPlayer` +0x14 (±1 on x, flips at half time by
  itself), the ball `*(0x3E7574)` +0x10. The body's direction = its movement, smoothed (0.12 s), kept while it stands.
- **player3rd**: look point = player + attack direction × `P3_AHEAD` (1,400) + (ball − player) × `P3_BALL` (0.35); the
  view turns at most 35° off the attacking axis; eye = player − view direction × `P3_DIST` (900) at height
  `P3_HEIGHT` (430); with the ball behind the player the eye backs off up to 2,500 (and rises 0.3 × that) so the ball
  stays in front. Eye and target smoothed with `P3_LAG` (0.3 s). FOV `P3_FOV` 60° (4:3; ×4/3 wider in 16:9).
- **player1st**: eye = player + body direction × 25 at `P1_HEIGHT` (440) above the ground (a jump lifts it); the head
  turns towards the ball by at most `P1_HEAD` (60°) and pitches to look at it (×0.8, −28°…+20°), else 8° down. Only the
  look is smoothed (`P1_LAG` 0.15 s); the eye stays on the body. FOV `P1_FOV` 75°, near plane `P1_NEAR` 12 render units
  (~24 cm; the game's is 50 ≈ 1 m). The player's own model is not drawn in practice: its head is behind the near
  plane, its body below the view (no body parts seen in the pictures).
- **`applyPose`** writes the module only (matrix 0x3FB230, focal, near, dirty byte), after `0x1A3940`, like superwide:
  the game's own matrix gives the axis conventions (the rotation from the game's view frame onto ours is applied to
  its axes), so handedness and screen axes stay the game's. CameraWork is never written.
- **When**: as superwide (§7), only while the menu camera drives the view (0x200080 ran, or the camera is frozen in
  the pause); a cut to a game camera (replay, close-ups, cutscenes, set pieces with their own camera) cuts with it, the
  way back is a cut too (no ramp: the filter restarts from the instant pose).
- Stadium hides skipped as for superwide (`PES6_CAM_STADIUM`).

### 8.3 The stick
With a camera along the pitch the side cameras' stick frame is 90° off. The pad commands (`0x99E470`, game.ovl, hooked
at each activation of the overlay) get the camera quarter `0x59274A` of the attacking axis on entry: **0 when the view
looks towards +x, 0x8000 towards −x** [F: runs `st1` (0x8000 for +x: stick up ran towards the camera) and `st2` (0:
up = +x, down = −x)]. It follows the attacking axis, not the view, so a first-person view that turns does not turn the
controls (stick up = towards the goal the team attacks). `PES6_CAM_STICK=0` leaves the game's quarter. Since 6/12 (§11.1)
first person turns the stick further, into the player's frame (`PES6_CAM_STICK=goal` keeps the attacking axis).

### 8.4 Verified (6/12, private build `work/harness-build-cam3`, headless, our target 16:9 ×2, pictures looked at)
- `p3a`, `p1a` (`mc_to_match_noentrance` + stick/shot script, vb4,300–6,000): camera behind/inside the cursor player
  from the kick-off, players, ball, boards and stands in place, LOD fine up close.
- `p1long` (user card copy, `toward_goal_usercard`, to vb14,500): goal, celebrations, replay viewer (states 31, 7, 18,
  19, 10) stay the game's cameras, ours comes back at the restart (state 2/3); 0 fallbacks of our target, no crash.
- `v7` (camera menu, card save; see GAME_MENUS §11.6), `v8` (kick-off from the stored "First person").
- **HUD**: our HUD (radar, names) is 2D and unchanged; the player marker follows its node's screen position, so in
  first person the own marker is behind the eye and not drawn [I].
- **Black wedges at the bottom, found and fixed (6/12 night)**: on the user card's stadium the pitch close under the
  eye was missing in 12 of 32 first-person pictures (`p1long`) and in 4 of 5 third-person ones (`p3user`; none on the
  port_check stadium). Not the camera's culling (forcing the model or part tests to "visible", or the game's near
  plane 50: same pictures). The cause is the kernel: the stadium/pitch objects are drawn by `0x182620`, which sets
  the full-clipping byte `0x4FDFBD` (`0x141C40`) only for objects with the flag bit 0 of +0x50; the others are drawn
  with `0xD0`, which drops a triangle with a vertex out of the guard band or behind the eye (ADC), the native layer
  keeping that rule. The game's far cameras never meet it; a low eye over big pitch triangles does. **Fix**
  (`PES6_CAM_FULLCLIP`, on): while a close pose is on, the byte is set on entry of `0x182620`, so every stadium object
  takes the clipping kernel `0x140` (native GPU path with its z-plane test, then the host, then `PES6_NATIVE_ZCLIP`
  on the GPU); `0x141C30` clears it after each draw as before, so players and ball are not affected. Results on the
  user card's stadium: first person `p1fix` **1 of 32** (vb5400, a game close-up with our camera off, black in both
  runs), third person `fix_player3rd` **0 of 5**, superwide `fix_superwide` 0 of 19 (not affected: superwide keeps the
  game's kernels). Cost: the stadium parts clipped on the GPU with the z planes rise (417,290 in `p1fix` against 56,970
  in `p1long`'s equal stretch [I: counters cover different run lengths]); live control match in PORT_STATUS §7.13.
- The emulated GS picture (without "Match at screen resolution") has the same holes and the sky glare cut in halves.

### 8.5 Precedence
1. `PES6_CAM=superwide|player3rd|player1st` (environment, or `settings.txt` from the panel; the environment wins in the
   launcher): that camera in every match; the menu entries are there but do not change it.
2. `PES6_CAM=off` (panel "The game's only"): the game's camera, no entries in the menu.
3. Unset (panel "From the game's menu", default): the Camera Type menu decides; entries on unless `PES6_CAM_MENU=0`.
The stored menu choice (`pes6_camera.txt`, `mode=...`) only counts while the option block's type is 2 "Normal Long".

### 8.6 Towards stereo 3D (feasibility, nothing built)
- **What is ready**: one pose per frame (`ClosePose`: eye, target, focal, near) and one writer (`applyPose(pose,
  eyeOffset)`), whose `eyeOffset` moves the eye along the camera's x axis (`PES6_CAM_EYE_OFFSET`, game units: ~16 for a
  6.4 cm interpupillary distance). Near plane tunable (`P1_NEAR`). A per-eye pair = two `applyPose` calls with ±ipd/2.
- **Where to draw twice**: the game builds one frame for one camera on the EE (model × view composed per object,
  culling, the VU1 kernel constants 0x4FDFD0); running the game twice per frame is not an option. The renderer already
  re-plays a recorded tick with other constants: `PES6_INTERP` (`NATIVE_PORT.md` §2.19) re-runs the tick's ops with the
  `Skin` constants and bone rows interpolated. Stereo = re-play each tick twice with a per-eye correction. For the
  native parts (players, ball, shadows, pitch, stadium on the GPU: `native_skin` in `gs_fast_metal.mm`, constants
  `SkinConsts` from `pes6_native_objects.cpp`), a pure eye shift is a constant matrix in view space: clip' =
  P · T(∓ipd/2 along x) · P⁻¹ · clip, i.e. one 4×4 per eye applied to the vertex output, same for every part.
- **What gets no per-eye view**: what the renderer gets as screen-space GS vertices: the emulated VU1 draws left on the
  host (morph faces, 0x140 parts the host clips, effects/particles, light glares, the sky), the lean/exact GS draws of
  the scene pass, and all 2D (HUD, menus, player marker, captions). Options: 2D at zero parallax (on the screen plane,
  fine for HUD and menus); for screen-space 3D draws a per-vertex parallax shift x' = x ∓ (ipd/2)·focal/w using the
  vertex depth (GS Z is monotonic in view depth; the mapping from vs22/vs32 inverts it) [I]: good enough for effects.
- **Outputs**: side by side (two half-width viewports of our target, then the presenter: cheapest); anaglyph (two
  targets, one composition shader); a headset path (two full targets per eye at the headset rate, its own projection
  per eye (asymmetric frusta: the game's culling must cover both, already true with the 0.15 wide culling margin for
  a 6.4 cm baseline), head pose fed into `applyPose` at the presenter's rate: low-latency head tracking needs the
  re-play to use the latest pose, not the tick's) [I].
- **Cost** [I, from §3.11 of NATIVE_PORT.md]: our target is fill bound (~8.6 ms GPU per picture at 1080 lines, ~16 at
  1440 on the M3): two eyes at half width ≈ the same pixels (side by side ~ +10–20%, the vertex work twice); two
  full eyes ≈ ×2 GPU (≈17 ms at 1080 lines: 50 Hz game frames fit, in-between frames at 144 Hz do not). EE work
  unchanged (one game frame).

## 9. Stereoscopic 3D prototype (`PES6_STEREO=sbs|anaglyph`, 6/12 night) [F unless marked]

Opt-in, off by default; panel Grafica → «3D stereoscopico» (Spento / Affiancato / Anaglifo rosso-ciano). Needs our
target (`PES6_OWN_TARGET` with `PES6_INTERP` or `PES6_LOWLAT`): the user's settings have it.

### 9.1 How: two eye views from one frame (depth-image warp in the presenter)
§8.6 named two ways: re-play each tick twice with a per-eye matrix, or shift what has no per-eye view by its depth.
The prototype does the second for the whole scene, because it covers everything drawn into our target alike (native
parts, the parts still drawn the console way, effects, glare, sky), with one cheap pass and no change to the game frame:
- **Depth**: our target keeps its resolved depth (`resD`, Depth32Float, max filter); at each publish it is copied with
  the picture (`m_otPubD[3]`, `gs_fast_own_class.inl`); an in-between frame uses its own target's depth (`m_otRep.resD`).
  Depth d = GS Z / zdiv (zdiv of the newest run: 65,536 in the match, a Z16 buffer [F: vs32 = 65,727 × near]).
- **Projection** [F, `pes6_native_objects.cpp` `project`]: screen x = cx + vs00·X/W, GS Z = vs22 + vs32/W, so
  1/W = (d·zdiv − vs22)/vs32 is linear in the depth.
- **Eye shift**: an eye moved by s·e along the camera's x axis sees a point shifted by −s·k·(1/W − 1/Wc) of the width,
  k = vs00·e/512 (the GS frame is 512 columns; with the 16:9 projection vs00 already holds the squeeze); zero at the
  convergence depth Wc. The source column of each output column comes from 4 fixed-point steps
  (`own_tstereo_fs`, `gs_fast_own.inl`); the shift is limited per eye (`PES6_STEREO_MAXDISP`, 1.25% of the width).
- **Game side** (`pes6_camera.cpp`, `installStereo`): after `0x142B80` builds the scene's constants (called from
  `0x142A60`, ra 0x142A8C, in the match [F: run `st_dbg`]) it hands the renderer vs00, vs22, vs32, e, Wc
  (`gsHwSetStereo`). Wc: 4.5 m behind the player / 4 m in first person (the controlled player about at the screen),
  the camera's target for the game's cameras and superwide (`PES6_STEREO_CONV` overrides). e: the one that puts infinity
  `PES6_STEREO_DEPTH` % (2) of the width between the eyes, the same depth feel with any camera; `PES6_STEREO_IPD`
  (metres) gives a real eye distance instead (orthostereo for a headset whose field of view matches the camera's).
- **Outputs**: `sbs` = left eye in the left half, both squeezed to half width (the usual half-SBS input of headsets,
  3D TVs and glasses); `anaglyph` = red from the left eye's luminance, green/blue from the right eye (half-colour
  red-cyan, less retinal rivalry than full colour).
- **HUD/2D at screen depth**: the HUD of `PES6_FINAL` is drawn after the eye views, so it has no parallax; with `sbs`
  it is drawn once in each half, squeezed like the views. Menus (2D frames) and the GS fallback picture are shown flat.

### 9.2 Verified (headless, `play.txt` on the port_check stadium, offscreen presenter 1920×1080, `PES6_FINAL_DUMP`)
- `s1_p1` (first person, sbs), `s1_p3` (third person, sbs), `s1_sw` (superwide, sbs), `s1_ana` (first person,
  anaglyph): every frame of our target shown as two eye views (688 / 908 / 623 / 383 frames), no fallback, no error.
- **Depth looked at and measured** (horizontal shift of the right half against the left that matches best):
  third person: the controlled player 0 px (at the convergence), a player farther down the pitch +5 px, the stands +9 px of 480
  (1.9% of the width, the 2% target), uncrossed = behind the screen; first person: stands +9 px, a player close to
  the eye in front of the screen (crossed; seen doubled in the anaglyph picture [I: not measured]); superwide: everything far from the camera, small differences (+0…2 px): little
  depth, as expected from a far camera with the convergence on its target.
- HUD (clock, score, radar, names) identical in both halves (screen depth).
- **Cost** (`[interp:live]` GPU per presented frame, same script, different moments so noisy [I]): off 10.4 ms,
  first person sbs 12.7, anaglyph 11.6, superwide sbs 10.6 (third person sbs 17.2 in a heavier stretch). The eye pass is
  one full-screen pass with ~10 texture reads per output pixel and a depth copy per published frame (a few MB):
  ≤ 1–2 ms [I]. The game frame and the EE are unchanged (no second render).
- `port_check` all profiles with stereo off: PORT_STATUS §7.14.

### 9.3 Limits and next steps
- A warp, not two renders: where the near eye sees behind an object (its edges) the background is stretched from the
  neighbouring pixels (thin ghost edges on the near players in anaglyph); reflections and transparent parts (net,
  glare, particles) take the depth of what is behind them [I]. Fine for side-by-side at 2%; larger depth shows it.
- Menus and the GS fallback picture are flat; the side bands of the 16:9 picture have no depth (far).
- Not a headset path: no head tracking, no per-eye distortion; a headset that takes SBS video (or an SBS player on a
  phone viewer) shows it.
- The true double render (§8.6, re-play of the tick with two per-eye matrices) is the next step if the warp's edges
  bother: it fixes occlusions for the native parts; the rest would keep this warp.

**What the user needs**: red-cyan glasses (red over the left eye) for `anaglyph`; for `sbs` a 3D TV/monitor in
side-by-side mode, a headset or video glasses that take half-SBS from a Mac (e.g. as an external display), a phone
viewer with an SBS screen mirror, or parallel free viewing (eyes relaxed, each looking at its half).

## 10. Phone VR viewer: StereoView (`PES6_STEREOVIEW=1`, 6/12) [F unless marked]

The side-by-side picture of §9 streamed to an iPhone in a Cardboard-style viewer over the USB cable, the head pose
back. Self-contained code in `stereoview/` (protocol, Mac sender library, usbmux client, iPhone app; setup and use in
`stereoview/README.md`). Opt-in, off by default (no sink registered, no thread, nothing opened).
- **Presenter** (ext, `ps2recomp-local.patch`): `gsHwSetFrameSink(fn, user, w, h)`; at each presented picture
  (`frameSinkOutput`, next to `finalDumpOutput`, also for movies) the drawable is scaled into a pooled IOSurface
  `CVPixelBuffer` (BGRA, `PES6_STEREOVIEW_SIZE`, 1920×1080) by one render pass and handed to the sink when the GPU is
  done; skipped while two are pending.
- **Game side** (`pes6_stereoview.cpp`): opens the sender (USB through usbmuxd; `PES6_STEREOVIEW_HOST` adds a TCP host
  for tests), passes each picture to VideoToolbox (H.264, low-latency rate control, no B-frames, keyframe 2 s) with
  the head pose the camera last used.
- **Head-look** (`pes6_camera.cpp`, `headLook`): in first person, with a phone pose, the look = the body's direction
  (`g_cs.face`) turned by the head's yaw, pitch = head pitch − 8° (±80°); the automatic turn towards the ball is left
  out; eye on the body, unsmoothed, at every camera write. Since 6/12 by default with the comfort mapping of §11.2, and
  the stick in the player's frame (§11.1). Other cameras
  ignore the pose. Latency: the pose enters at the game's camera write (50 Hz) and goes through the presenter, the
  encoder, the cable and the phone's decoder; no timewarp yet (each frame carries its pose for one).
- **Verified** (headless, private build `work/harness-build-sv`, `play.txt` on the port_check stadium, first person +
  sbs, offscreen presenter 1920×1080, the fake phone `stereoview/mac/sv_test recv` on 127.0.0.1): `sv_yaw0` 1,115
  frames streamed and decoded, 0 dropped, the received picture is the match in side by side with the HUD in each half
  (looked at); encode 6.4 ms per picture, end-to-end (sink → decoded on the fake phone → back) 10.4 ms average, 4 Mbit/s.
  Head-look direction: `sv_probe` (screen x axis · d(forward)/d(yaw) = +1: yaw grows towards the screen's right, so
  head left subtracts) and `sv_k0`/`sv_k40` (kick-off, head 40° left: the scene moves right in the picture, the
  goal from the centre to the right edge). (A step test in mid-play, `sv_turn`, was not usable: the body direction and
  the scene change between the two pictures.)
- **Not verified here**: a real iPhone over USB (the usbmux path, the phone's decoder and display, Core Motion's
  axes in the viewer), comfort of the 50 Hz head-look with no timewarp.

## 11. First person that plays: the player's frame, comfortable head-look, one player (6/12) [F unless marked]

The user played first person in a phone viewer (§10) and found it hard: stick up went towards the goal whatever the view
showed, the free head-look kept turning the view, and the game kept switching the controlled player. Three changes, all
in first person only; a fourth makes StereoView work with the user's presenter settings.

### 11.1 The stick in the player's frame (`PES6_CAM_STICK`, default in first person; revised in §11.5)
- **Where**: `0x99EDE0` (game.ovl, once per match tick) turns each pad's two analog sticks into the stick tables
  `0xCB6390 + 4·pad` (the left stick, the one that moves the player [F: run `st1`, LX/LY]) and `0xCB6370 + 4·pad`
  (u16 angle, u8 strength 0..8, u8 direction byte from the octant table `0xCAA2E0`). Right after it, for the pad whose
  cursor is on the followed player, both angles are turned and the direction bytes recomputed from the game's table;
  then the pad commands `0x99E470` turn them by the camera quarter as before (§8.3, attacking axis). Raw angles: right
  = 0, up = 0x4000; the stick angle turns against our yaw (`atan2(z, x)`): turn = −(frame − attack) · 32768/π [F: `st1`].
- **What "forward" is**: the body's direction (`g_cs.face`: the movement, smoothed 0.12 s, kept while standing), the
  view's direction without the head. Not the view with the head (looking around would steer) and not a live body
  direction (holding right would make the player run in circles: each turn would move "right" again). So the frame is
  **latched** when the stick leaves the centre and kept while it is held; it is taken again after 0.1 s at rest (a flick
  through the centre keeps it). Holding the stick within 30° of up, the frame follows the body with
  `PES6_CAM_STICK_STEER` (0.6 s): a slight up-right then steers gently instead of running at a fixed angle. Push right =
  run to the right as seen when pushing; let go and push up = run on where the player now faces.
- **Restarts**: open play only (`0x591F24` = 0). Throw-ins, corners, free kicks and kick-offs keep the attacking axis:
  the game's aiming and its set-piece cameras expect it, and the taker's body direction is not known (it is placed,
  not moved). `PES6_CAM_STICK=goal`: first person keeps the attacking axis everywhere; `=0` the game's quarter.
- **Not turned**: the d-pad / keyboard arrows (digital direction bits of the virtual pad) [I: only matters when no
  stick is used]. Third person keeps the attacking axis (its view stays within 35° of it).
- **Verified** (headless, private build `work/harness-build-fp`, `stick.txt`: kick-off, right 3 s, rest, up 5 s, rest,
  left 4 s, rest, up 4 s; position of the locked player every 25 frames): `st2` (player frame): right → moved at +88°
  (yaw of the attacking axis 0°), then up → **+83…+106°, along his facing** (frame latched at +96°) until the touch
  line; a throw-in followed (left phase in the attacking frame, −90°), then up → **−93°, along the facing** (frame
  −93°). `st2g` (`=goal`, same script): up → +3° both times (towards the goal), as before.

### 11.2 Head-look comfort (`PES6_HEADLOOK`, default `comfort`; the base is the view's yaw of §11.5)
- **Mapping**: view yaw = body + f(head yaw), f(h) = sign(h) · M · tanh(G · max(0, |h| − D) / M): dead zone D
  (`PES6_HEADLOOK_DEADZONE`, 5°), gain G (`_GAIN`, 0.5), soft limit M (`_MAX`, 45°: no wall at the end); pitch = head
  pitch × `_PITCH` (1) − 8°, ±80°. `_RECENTER` (s, default off): the head's straight-ahead drifts to where it points.
  `PES6_HEADLOOK=free`: 1:1 as before; `=off`: the head is ignored (the automatic look at the ball comes back).
- **Why this default**: the view follows the body, so what is in front of you is where the stick takes you (§11.1); a
  look over the shoulder still shows ±45° more, half the head's turn. The dead zone takes out the small head motions
  that made the view swim; looking down at the ball (pitch) stays 1:1 because it does not change where you go. A
  view that turns less than the head is a mismatch in a headset [I: comfort not measured; the phone has no timewarp
  either way], so `free` stays one switch away. Gain 0.5 and 45° are a first guess to tune by playing.
- **Verified** (fake phone `sv_test recv --yaw 40`, `hv_c40`/`hv_f40`/`hv_0`, view offset logged at every pose): comfort
  head 40° → view 16.7° off the body (= 45·tanh(0.5·35/45)), free 40°, yaw 0 → 0. Picture pairs with a head turn were
  not usable headless (the pair lands on a different moment in each real-time run); the direction of the turn is the
  one verified in §10.

### 11.3 One player only (`PES6_LOCK=0:auto`, panel «Controlla un solo giocatore»)
- New short forms of the lock prototype (`ELEVEN_HUMANS.md`, `pes6_input.cpp`): `<pad>:auto` = the player under the
  pad's cursor when open play first starts in the match (the kick-off taker; on the test card the CF, id 11), kept for
  the match (found again at the next activation of game.ovl); `<pad>:<slot>` = that slot of the cursor's team. In open
  play the cursor is set before each per-player decision and the switches (events `0x9983C0`, L1 `0x999150`) are undone.
- **Restarts: the game takes over** (the lock is released while `0x591F24` ≠ 0, the prototype's default):
  `PES6_LOCK_ALWAYS` would make a kick-off taken by someone else wait for ever (seen in the prototype). So on a
  throw-in, corner or free kick of your team the game may give you the taker; you take it, and the cursor goes back to
  your player when play restarts.
- **Camera**: the close cameras follow the locked player (`lockFollowPlayer`); during a set piece they follow the
  player under the pad's cursor instead when he stands within 400 units (1.6 m) of the ball (you are the taker: you see
  what you aim), and the view starts facing a point 27 m out from the goal attacked (into the pitch for throw-ins and
  corners) instead of along the attacking axis. Back to the locked player when play restarts.
- **Verified**: `st2` locked on player 11 at the start of open play, L1/automatic switches undone (`[pes6:lock] ...
  undone`), a throw-in released and restored the lock, play went on. Longer match: §11.5.

### 11.4 StereoView with the user's presenter settings (`PES6_INTERP` off)
- The frame sink lived in the presenter of `PES6_INTERP`/`PES6_LOWLAT` (`interpPresent`, ext); with both off the window
  loop draws the GS picture through raylib, and our target, `PES6_FINAL` and the eye views are off too (they need that
  presenter). So `PES6_STEREOVIEW` now turns **low latency on by itself** when `PES6_INTERP` is off
  (`[lowlat] PES6_LOWLAT: on (for PES6_STEREOVIEW)`; `PES6_LOWLAT=0` prevents it): the user's 3D picture, HUD and
  sink, at the display's refresh. With `PES6_LOWLAT=0` the window loop's picture (`UploadHiResFrame`, and the headless
  `PS2X_HEADLESS_PRESENT` loop) goes to the sink flat (`gsHwFrameSinkPixels`, RGBA → BGRA pixel buffer of its own size).
- **Flat pictures**: the sink now gets a flag (side by side or not): menus, 2D frames, GS pictures and movies are sent
  as `SV_LAYOUT_MONO` (the phone shows a flat screen in front of you), the eye views as SBS. Flat after 3 flat pictures
  in a row, SBS at once; the sender (`sv_set_layout`) starts each change with a keyframe whose CONFIG carries it.
- **Phone app**: when the Mac disconnects the app drops the last picture and shows the waiting grid (with "Waiting for
  the Mac") instead of keeping the frame (`Receiver.onDisconnect` → `Renderer.clear`).
- **Verified** (headless, user-like settings without `PES6_INTERP`, offscreen presenter 1920×1080, fake phone):
  `hv_0` 3,726 pictures received and decoded, title/menus mono from picture 2, SBS from the match (picture 3,201), a
  short mono stretch (~20 pictures) at the kick-off cut; encode 9.3 ms, end-to-end 11 ms. `rl` (`PES6_LOWLAT=0`,
  `PS2X_HEADLESS_PRESENT=1`): 4,446 pictures from the window loop's path, mono, at the GS sizes (1280×896, 1024×1024 ...).
  The iOS app builds (`xcodebuild`, generic iOS, no signing); the disconnect path was not run on a phone [I].

### 11.5 Second round: a calm view, the stick relative to the screen, the right stick looks (6/12 midday)
The user played first person on the screen: "can't tell what I'm doing, the camera moves by itself". Causes: the view's
yaw was the movement direction smoothed 0.12 s (every dribble swung it), the automatic look at the ball (60°, and its
pitch), and the jump at each player switch without the lock.
- **The view's base yaw** (`g_cs.viewYaw`): the movement direction is averaged over ~0.5 s (`heading`); the view stays
  put while that heading is within `PES6_CAM_P1_DEADBAND` (20°) of it, and once past, turns all the way to it with
  `PES6_CAM_P1_TURN` (0.4 s), then rests again (hysteresis). The eye sits on that yaw too. No look at the ball
  (`PES6_CAM_P1_HEAD` default 0; >0 brings it back), pitch fixed at −8°.
- **Left stick relative to the screen**: the frame of §11.1 is now the view's base yaw (no head, no right stick), still
  latched while the stick is held (no running in circles), taken again after 0.1 s at rest; steering off by default
  (`PES6_CAM_STICK_STEER=0`: with it, a body turned by the game dragged "up" along). The game runs players in 45° steps of
  the pitch [F: `dr4`: frame 68°, stick up → ran at 42°], so the frame is snapped to the nearest of the 8 directions: up =
  the one nearest to where you look, and the view then settles on it. **D-pad and arrow keys**: with the stick at rest,
  the held direction bits of the virtual pad (`0xCB62B0 + 0x18·pad`, +0 pressed / +8 held: up 0x10, right 0x20, down
  0x40, left 0x80 [F: `dp1`]) become a full left-stick push (angle, strength 8, octant byte) and are cleared, so they turn
  the same way. Set pieces unchanged (attacking axis).
- **Right stick looks around** (`PES6_CAM_P1_LOOK` 100° yaw, `_LOOK_PITCH` 35°, `_LOOK_LAG` 0.12 s): read from
  `0xCB6370 + 4·pad` after `0x99EDE0` and cleared there, for the followed player's pad only, whenever the first-person
  camera is on; the game would otherwise take it as a second direction (`0xA70990`: the wanted direction from +0xFE for a
  pad with the option `0x591972`) [I]. Springs back when released. It adds to the headset pose (§11.2); neither touches
  the running frame. `PES6_CAM_P1_LOOK=0` leaves the right stick to the game.
- **Player switch without the lock**: the view snaps to the new player's own body direction (`MatchPlayer` +0x26, u16;
  yaw = −a·π/32768 [F: `dp1`, +0x26 = 0xD000 ↔ movement 68°]); in a set piece towards the pitch as before. A cut, not a
  swing. The lock (§11.3) stays the recommended way.
- **Verified** (headless, `dr.txt`: kick-off, 6 s of dribbling "up" with the stick wiggled ±20° every 0.6 s, then up +
  right stick right 2 s, up + right stick left 2 s, up 2 s): `dr5` view base **68° constant for 2.5 s of dribbling**, one
  real turn to 86° (the run settled on the 90° direction), then **86° steady** while the right stick looked −100° and
  +100° (offset logged) and sprang back to 0 within ~0.5 s; the run kept 83…105° throughout (up = forward). Before the
  change (`dr1`) the base wandered 62…85° in the same dribble. `dp1`: d-pad up ran along the view (±25°), d-pad right
  at 130° with the view at 40° (right of the view), right stick alone: view −100°, the player stood still. `ul1` (no
  lock): kick-off switch 10 → 11 snapped to 68° (11's body direction), throw-in switch to player 8 snapped to the
  pitch-facing direction; no swing.


### 11.6 Close third person: an orbit camera (`PES6_CAM_P3_ORBIT`, default with player3rd, 6/12 afternoon)
The fixed "towards the attacking goal" camera of §8.2 did not follow the play. Now (`pes6_camera.cpp`, `closePose`):
- **Right stick** (taken from the human's pad after `0x99EDE0`, as in first person): X orbits 360° around the controlled
  player (`PES6_CAM_P3_ORBIT_SPEED` 180°/s), Y zooms along one curve from 2.5 m behind / 1.6 m high to 15 m / 8 m
  (`PES6_CAM_P3_ZOOM_MIN`/`_MAX` as `m:m`, full range in `_ZOOM_TIME` 1.5 s, start `_ZOOM` 0.25, kept for the match).
  Look point ahead of the player (0.25 × distance + 0.6 m), pulled towards the ball (a quarter of the way, at most 4 m).
- **Auto-follow** after `PES6_CAM_P3_FOLLOW_DELAY` (1.5 s) without the right stick, easing with `_FOLLOW_TURN` (0.8 s):
  behind the run (the calm, dead-banded heading of §11.5), turned just enough to keep a ball in front inside the picture;
  standing (< 0.6 m/s for 0.5 s): behind the player towards the ball; ball off screen (horizontal angle > 0.55 × FOV)
  for `_BALL_TIME` (1 s, 0 = never): towards the ball, held while the ball stays behind the run (without the hold the
  camera hunted between the run and the ball every second [F: run `o2`]).
- **Left stick / d-pad** relative to the camera (the frame of §11.5 is the orbit yaw), latched while held, set pieces as
  before. **Switch**: a cut behind the new player (his body direction), the zoom kept. `PES6_CAM_P3_ORBIT=0`: the old camera.
- **Verified** (headless `orbit.txt`, run `o3`, pictures looked at): right stick right 2 s → yaw 68 → 104 → −167 → −76 →
  14 → 68 (360°); up 2 s → zoom 0 (player close in frame), down 3 s → zoom 1 (half the pitch in view); left 0.6 s → 108°
  back; then idle: turned to the ball once (held, no hunting), later behind the run with the ball in the picture.
