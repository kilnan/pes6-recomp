# Port nativo del rendering, fase 1: attribuzione e palla nativa (26 novembre 2026)

Segue `NATIVE_ROADMAP.md` §2.3-2.4 (R0 attribuzione, R3 palla). Legenda come lì: **[F]** verificato, **[I]** dedotto,
**[?]** aperto.

## 0. In breve

- **Strumento di attribuzione [F].** Ogni parte di modello costruita da `0x1435B0` riceve nel proprio pacchetto VIF1
  un tag di inizio e uno di fine. Il runtime richiama il livello di gioco quando incontra i tag, a ogni corsa del VU1 e
  a ogni primitiva GS, sul thread che fa il lavoro. Tempo VU1, primitive e pixel finiscono così sull'oggetto che li ha
  prodotti, anche con `PS2X_VU1_THREAD=1`. In partita resta non attribuito lo 0,6% del tempo VU1.
- **Mappa per immagine in partita [F]** (§3): giocatori 55% del VU1, ombre skinned 31%, campo e stadio 12%, palla 1,3%.
- **Palla nativa [F]** (`PES6_NATIVE=ball`, spenta di default). L'host rifà in C++ quello che fanno i tre programmi VU1
  della palla e manda il pacchetto GIF dove l'avrebbe mandato il VU1. I VU1 della parte vengono saltati.
  - Vertici: su 3,8 milioni di vertici confrontati, il 99,97% ha xy identico (al massimo 1/16 di px di scarto), z il
    99,998% (scarto ≤1), rgba il 99,9998% (scarto ≤1), fog il 100%. STQ differisce al massimo di 3,6e-7 in relativo.
  - Immagini: 188 su 188 identiche al pixel, a ×1 e a ×2, sullo stesso stato di gioco.
  - Fallback per parte: se qualcosa è inatteso, la parte resta emulata.
- **Prossimi oggetti:** ombre della palla, poi ombre dei giocatori (stessi programmi 0x150/0x130, senza texture), poi i
  giocatori, poi campo e stadio a livello B. L'HUD (2D) è su una pista separata (§5).

## 1. Architettura del livello nativo

### 1.1 Dove sta il codice

| File | Cosa |
|---|---|
| `recomp/runtime/pes6_native.{h,cpp}` | hook sulle funzioni di disegno, tag nei pacchetti, attribuzione (`PES6_ATTRIB`), dump |
| `recomp/runtime/pes6_native_objects.cpp` | gli oggetti nativi (`PES6_NATIVE=ball,ballshadow,shadows,players,all[,verify][,log]`); fino alla fase 1 si chiamava `pes6_native_ball.cpp` |
| `recomp/CMakeLists.txt` | opzione `PES6_NATIVE_LAYER` (default OFF): aggiunge i due file e `-DPES6_NATIVE_LAYER` |
| `recomp/harness/main.cpp` | `installNative`/`finishNative` sotto `#ifdef PES6_NATIVE_LAYER` (stesso binario per headless e finestra) |
| `recomp/play.sh` | con `PES6_NATIVE` impostato usa da solo `work/harness-build-native` + `work/ps2runtime-build-native` (finestra di gioco) |
| `recomp/patches/native-wip.patch` | 4 file del runtime, diff contro l'istantanea di `ext/PS2Recomp` del 26/11 10:22 |
| `tools/native_attrib.py` | mappa per immagine da un file `PES6_ATTRIB` |
| `tools/native_trace_swap.py`, `tools/native_frame_cmp.py` | confronto a immagini emulato/nativo sulla stessa traccia |

Build separata, che non tocca `work/harness-build`:
- runtime: `work/native/PS2Recomp`, cioè l'istantanea più la patch, compilato in `work/ps2runtime-build-native`;
- harness: `cmake -S recomp -B work/harness-build-native -DPES6_NATIVE_LAYER=ON -DPS2RECOMP=… -DPS2RT_BUILD=…`;
- script: `work/native/run.sh`, una sola istanza alla volta (lock), headless, carta privata, kill del gruppo al timeout;
  `killafter.sh` ferma una run quando la registrazione GS è finita.

### 1.2 Hook nel runtime (patch di 4 file, tutti no-op se non impostati)

`include/runtime/ps2_native_hooks.h` (nuovo): `g_ps2xNativeHooks`.

| Hook | Chiamato da | Uso |
|---|---|---|
| `vif1TaggedNop(code, &gif, &bytes)` | `processVIF1Data`, VIFcode NOP con num/imm ≠ 0 | tag di origine; se il gioco restituisce un pacchetto GIF, va al GS lì come un DIRECT (PATH2) |
| `vu1Skip(pc)` | callback MSCAL/MSCNT in `ps2_runtime.cpp` | `true` = non eseguire quel microprogramma |
| `vu1Run(pc, ns)` | idem, dopo l'esecuzione | tempo VU1 per origine |
| `gsPrim(batch, ns)` | `GS::vertexKick`, attorno a `Submit` | primitive, pixel, tempo di submit per origine; verify |

Nessuna struttura dati del runtime cambia. Il costo a hook spenti è un test di puntatore nullo per NOP con payload,
per MSCAL e per primitiva.

### 1.3 Tag nei pacchetti

`0x1435B0(model, part, cursor, a3) → cursor` costruisce nello scratchpad il pacchetto DMA/VIF1 di una parte. Il gioco
lo copia poi nel ring `0x43C880` e lo spedisce più tardi.
- L'hook scrive in `cursor` un qword `DMA CNT qwc=0 | NOP(tag) | NOP`, fa costruire la parte al gioco da
  `cursor+16` e scrive un tag di fine sul cursore restituito.
- Il tag è un VIFcode NOP con `num = 0xA0|seq[19:16]` (inizio) o `0xB0|…` (fine) e `imm = seq[15:0]`.
- Funziona anche se il pacchetto viene spedito molto dopo, perché il tag viaggia con i dati: è la soluzione al rischio
  "il ring parte dopo" di `NATIVE_ROADMAP.md` R0.
- Il limite di 6.144 byte con cui il gioco svuota lo scratchpad resta valido: i 32 byte in più sono contati.
- Fuori da `0x1435B0` (draw list 2D, upload di texture) il lavoro va nel secchio "other", per vblank.

### 1.4 Convivenza con il GS emulato (oggetto nativo, livello A+)

- Il gioco costruisce **lo stesso pacchetto di sempre** per la parte nativa. Gli upload di texture e CLUT
  (`0x146CF0`) e gli upload in memoria VU restano, quindi lo stato GS e VU resta quello che il resto del frame si
  aspetta.
- Fra i due tag il runtime **salta i microprogrammi** (`vu1Skip`). Sono attesi solo 0x10, 0x70 e 0xD0; un contatore
  segnala gli altri.
- Al tag di fine inietta il pacchetto GIF costruito dall'host, che contiene:
  - i 7 registri del materiale in A+D (TEX0, TEX1, MIPTBP1/2, CLAMP, ALPHA, FOGCOL), copiati byte per byte dal blocco
    che `0x143EA0` ha messo nel pacchetto (cercato come DMA CNT con UNPACK V4-32 num 9);
  - una triangle strip STQ/RGBAQ/XYZF2 con gli ADC.
- Ne segue che:
  - **stesso target e stessa depth**: le primitive entrano nel frontend GS come quelle del VU1 e il renderer (fast
    Metal, esatto, CPU) le disegna nel frame buffer e nello Z16 correnti con gli stessi test (`TEST=0x5000d`, ZTST
    GEQUAL);
  - **stesso ordine**: il pacchetto entra nel flusso VIF1 esattamente dove sarebbe arrivato l'XGKICK;
  - il registratore GS e `gs_replay` lo vedono come qualunque altra primitiva.
- Perché non disegnare direttamente in Metal (livello B) già ora: il punto d'ingresso sarebbe in `gs_fast_metal.mm`,
  il file su cui sta lavorando l'altro agente. Il livello B (§4) cambia solo l'ultimo passo, cioè il pacchetto GIF
  diventa una draw call Metal sul target del renderer fast. Il calcolo dei vertici resta lo stesso.
- Il **costo EE** resta quasi uguale perché il pacchetto della parte viene ancora costruito. Si risparmia il VU1, cioè il
  thread worker, che è il collo di bottiglia (`NATIVE_ROADMAP.md` §1). Il passo successivo per un oggetto nativo è far
  saltare al gioco anche la costruzione del pacchetto, tenendo solo upload e materiale.

### 1.5 Fallback

Una parte resta emulata (contatori in `[native:ball]`) se:
- non è disegnata da `Pes6Model_Draw` con ra `0x17BCEC` al primo livello;
- il tipo di parte ≠ 3, oppure il byte +0x41 ≠ 0;
- il gioco ha scelto un altro kernel o un'altra via: byte `0x4FDFBC`, `0x4FDFBD` (clipping completo 0x140), `0x4FDFB0`/
  `B1` o parte +0x44 (kernel 0xE0), `0x4FDF10` con parte +0x58 > 0 (passata extra `0x143D30`);
- il blocco dati non ha esattamente il formato atteso (§2.1);
- W ≤ 0 o coordinate fuori dal range del kernel.

In 24.360 parti di una run intera (`verify2`, pre-partita e partita) non c'è stato nessun fallback, e nessun
microprogramma inatteso è stato saltato.

## 2. La palla

### 2.1 Dati del gioco [F]

- Chiamata: `Pes6Model_Draw(model, …, matrix, …)` da `0x17BCEC`. Il modello sta nell'heap e cambia indirizzo tra una
  run e l'altra, quindi si riconosce dal chiamante.
- 3 parti di tipo 3, con 107/106/31 vertici e 65/76/15 triangoli per immagine. Le 4 ombre della palla sono lo stesso
  modello disegnato da `Pes6Model_DrawSkinned` (ra `0x142E88`), senza texture.
- Blocco dati della parte (`part + part[8]`, `part[12]` qword) = flusso VIF:
  - header V4-16 all'indirizzo 0: `(0,0,4,fine vertici)`, `(0,0,inizio indici,fine indici)`;
  - poi `STCYCL 4/1`: posizioni V3-16 a 4 (fixed 12.4), normali V3-16 a 5 (4.12), UV V2-16 a 7 (4.12);
  - indici V4-16 (STMOD 1): ogni voce è l'indirizzo VU del vertice, con bit 15 = ADC.

### 2.2 Cosa fa il VU1 [F, letto dal microcodice con `work/native/ana/vudis2.py`]

1. **0x10** (setup, 0x160): legge l'header e fa `JALR` alla routine 0x578.
   - Posizione: `ITOF4` e poi matrice 4×4 locale→vista.
   - Normale: `ITOF12` e poi la stessa 3×3.
   - Il programma costruisce una lista collegata dei vertici. La matrice è `draw matrix × camera 0x3FB230`, con la
     colonna w uguale alla colonna z.
2. **0x70** (luci, 0x1630, loop a 0x16C0). Il blocco luci si trova in `*(0x3E9808)+0x400`, 13 qword, più `part+0x60`,
   `part+0x70` e `(*0x3FBB60, *0x4FDFC0, part+0x48, part+0x4C)`. Per ogni vertice:
   - `d = L0·nx + L1·ny + L2·nz`, con le righe L scalate da q12, e `.w × p.z·p.x`;
   - `c5 = C0·max(d+(1−s),0) + … − B0·min(d−(1−s),0) − …`;
   - `rgb = 128·ambiente + c5·materiale`, `a = p.w·p.x + d.w` (speculare per TFX HIGHLIGHT2).
3. **0xD0** (kernel 0x1C30, prologo 0x3D30), costanti da `0x4FDFD0…0x4FE010`:
   - `Q = 1/W`; `x = 2048 + 1430·X·Q`, `y = 2048 + 1906,67·Y·Q`;
   - `z = −192 + 3,29e6·Q`, `fog = clamp(233 + (11225+1)·Q, 0, 255)`;
   - guard band `CLIP(k31 + k30·P)` sulle ultime 3 voci → ADC;
   - `FTOI4`/`FTOI0` troncano;
   - colore clampato a (128, 128, 128, 255);
   - STQ = (u·Q, v·Q, Q).

L'host fa le stesse operazioni nello stesso ordine: moltiplicazioni e addizioni separate (`-ffp-contract=off`),
arrotondamento verso zero, denormali a zero. Restano piccole differenze perché la matrice locale→vista la calcola
l'host e non l'EE, e per il `DIV` del VU.

### 2.3 Metrica di confronto (definita qui) [F]

**Metrica 1, vertici, stessa run** (`PES6_NATIVE=ball,verify`):
- il VU1 gira come sempre e le sue primitive tra i due tag vengono catturate (`gsPrim`);
- il pacchetto dell'host viene decodificato negli stessi triangoli (strip + ADC) e confrontato vertice per vertice:
  numero di triangoli, xy in px, z, rgba, STQ in relativo, fog.

Run `verify2`, tempo reale, thread VU1, ×2, dal boot alla partita:

| | valore |
|---|---|
| parti confrontate | 24.355 (0 con un numero di triangoli diverso) |
| vertici | 3.799.602 |
| xy identico | 99,968% (max 0,0625 px = 1/16) |
| z identico | 99,998% (max 1) |
| rgba identico | 99,9998% (max 1 livello) |
| STQ | max 3,6e-7 relativo (1-3 ULP) |
| fog identico | 100% |

**Metrica 2, immagini, stesso stato di gioco** (le run in tempo reale non sono deterministiche: due run separate
divergono, `det1`):
1. Run in verify con `PS2X_GS_RECORD` (traccia con la palla del VU1) e `PES6_NATIVE_SWAP=<sidecar>`, che per ogni
   triangolo della palla scrive i 3 vertici del VU1 e i 3 che il frontend costruirebbe dal pacchetto dell'host.
2. `tools/native_trace_swap.py`: copia della traccia con i triangoli della palla sostituiti da quelli dell'host. Tutto il
   resto resta identico byte per byte.
3. `gs_replay` di entrambe con `--frames` (×1 e ×2) e `tools/native_frame_cmp.py`. Per ogni immagine riporta i pixel
   diversi, il loro bounding box, la differenza massima per canale, e se tutte le differenze stanno in un box piccolo
   (la palla) o no.

Run `swap1`, partita, 200 vblank:
- 18.926 triangoli della palla sostituiti; di quelli del sidecar, il 35% ha almeno un vertice diverso (quasi solo STQ);
- **188/188 immagini identiche al pixel**, sia a ×1 sia a ×2 (`hframe`).

Cosa conta come regressione: un'immagine con differenze fuori da un box di 48 px (96 a ×2) attorno alla palla. Dentro
il box sono accettabili scarti di ±1 livello sui bordi; oggi non ce ne sono.

**Criterio di accettazione (dal 26/11 sera, valido per tutti gli oggetti):**
- l'immagine deve essere identica al pixel (metrica 2);
- nella metrica 1 l'**unica eccezione ammessa** sono i triangoli ad area nulla (prodotto vettoriale degli spigoli =
  0 sulle coordinate GS a 1/16 di px), che non disegnano pixel. Se i conteggi differiscono, `verifyCompare` li toglie
  da entrambe le parti e confronta il resto. Questi casi si contano a parte ("differing only in zero-area triangles"):
  succede solo con il clipper dello stadio (§2.7);
- ogni altra differenza (conteggio dei triangoli che disegnano, xy, z, rgba, STQ, fog) è una regressione.

### 2.4 Uso

```
# build (una volta): runtime con la patch, poi
cmake -S recomp -B work/harness-build-native -G Ninja -DPES6_NATIVE_LAYER=ON \
  -DPS2RECOMP=$PWD/work/native/PS2Recomp -DPS2RT_BUILD=$PWD/work/ps2runtime-build-native -DPES6_IMAGES="…come work/harness-build…"
ninja -C work/harness-build-native pes6_headless gs_replay

PES6_NATIVE=ball            # palla nativa
PES6_NATIVE=ball,verify,log # VU1 acceso, confronto per vertice, contatori ogni 2000 parti
PES6_NATIVE_SWAP=<file> PES6_NATIVE_SWAP_FROM=<vblank>   # (con verify) sidecar per native_trace_swap.py
PES6_ATTRIB=<file> PES6_ATTRIB_SCENE=8+600 PES6_ATTRIB_VBLANKS=250   # attribuzione; tools/native_attrib.py <file>
PES6_ATTRIB_DUMP=<file> [PES6_ATTRIB_DUMP_RA=17bcec]     # dump di parte, matrici, luci e memoria VU1 vicino alla palla
```

Guadagno della palla da sola: ~0,2 ms di VU1 per immagine (1,3%). Non si misura in immagini/s; serve a fissare il
metodo.

### 2.5 Fase 2: ombre e giocatori (26/11 pomeriggio)

Lo stesso schema è stato generalizzato in `pes6_native_objects.cpp` (una parte = un'esecuzione "host" dei
microprogrammi). Cosa si è aggiunto [F, dal microcodice]:

- **Immagine VU della parte ricostruita dall'host.** Un piccolo interprete degli UNPACK del blocco dati:
  STCYCL cl/wl, STMASK (dati e protect), V4/V3/V2/V1 a 32/16/8 bit, indirizzi relativi a TOPS. A questo si aggiungono
  le matrici delle ossa, prese dalle liste della parte:
  - `part+0x20` (numero a `+0x1C`) → palette `*(0x3E97FC)` → VU `part[11]+4i`;
  - `part+0x28` (numero a `+0x24`) → palette `*(0x3E97FC+4)` → VU `part[12]+4i`;
  - indice di partenza `*(0x3E981C)`.
  La matrice della palla e quelle dei giocatori vengono quindi dai dati dell'EE, non le ricalcola l'host.
- **Header (0x10 / 0x150)**, voci `(_, y, primo, fine)` + indirizzi delle ossa.
  - `y` pari: 0/2/4/6 = 1/2/3/4 ossa con pesi ITOF12 nello slot 2 (routine 0x578, 0x610/0x708, 0x888/0x9C8,
    0xBF8/0xD80).
  - 8/10/12/14 = 1/2/3/1 ossa più un colore per vertice dalla tabella a `TOP + pos.w` (ITOF0; 0x1060, 0x1118, 0x1218).
  - I record dei vertici partono dopo le voci dell'header (non sempre a 4).
- **Ombre** (byte `0x4FDFBC`, palette attiva, header 0x150, kernel 0x130):
  - una passata per ognuna delle 4 luci: `0x144470` manda a VU 492 la matrice di vista di quella luce (REF
    `0x6C0401EC`; un hook su `0x1440E0` ne registra l'indirizzo);
  - la matrice di ogni osso viene moltiplicata per la vista;
  - alpha dalla routine 0x358: altezza dell'osso, con i parametri di VU 1007, cioè `0x376480`/`0x376490`;
  - colore costante dai byte di `0x4FDFB8`;
  - materiale: 5 qword (template RGBAQ+XYZF2, A+D PRIM/RGBAQ/ALPHA/FOGCOL).
- **Giocatori e altri modelli illuminati** (tipo 2 → programma 0x60, tipo 3 → 0x70):
  - stesso blocco luci; 0x60 non scala per q15.x, applica il bias (1 − scala) su 4 corsie e ha alpha costante q15.y;
  - programma **0x90**: matrice 2×3 delle UV (kit e atlante). Si attiva quando `*(*(a3+0xC) + part[13])` ≠ 0; blocco in
    `*(a3+0x20) + part[13]·64`.
- **Aritmetica bit-esatta.** Il VU1 del runtime (`ps2_vu1_fast.h`) fonde MADD/MADDA/MSUB con `fmaf`/`vfmaq`, con
  arrotondamento verso zero. L'host ora fa lo stesso: `fmadd`/`fmsub`, separati da MUL e ADD.

**Metrica 1, run `verify8`** (tutti gli oggetti, verify, tempo reale, thread VU1, ×2): **0 differenze**.

| Oggetto | Parti | Vertici | xy | z | rgba | STQ | fog |
|---|---|---|---|---|---|---|---|
| palla | 7.293 | 1.103.385 | 100% | 100% | 100% | identico | 100% |
| ombre della palla | 28.496 | 4.308.348 | 100% | 100% | 100% | — | 100% |
| ombre dei giocatori | 43.533 | 3.707.748 | 100% | 100% | 100% | — | 100% |
| giocatori e modelli illuminati | 282.245 | 31.357.713 | 100% | 100% | 100% | identico | 100% |

Prima della correzione FMA (`verify7`) gli scarti erano gli stessi della palla in fase 1: 1/16 px su ~0,02% dei
vertici. Con lo swap nella traccia (`swap2`) davano 1-20 pixel diversi a ×2 in 59 immagini su 155, quindi la
correzione serviva.

**Metrica 2, run `swap3`** (palla, ombre e giocatori; traccia di 200 vblank in partita):
- 729.174 triangoli su 761.221 sostituiti con quelli dell'host;
- **183/183 immagini identiche al pixel**, a ×1 e a ×2.

**VU1 per immagine** (`work/native/vustages.sh`: attribuzione, partita, tempo reale, ×2, thread VU1). Le tre run
native sono cadute sullo stesso momento della partita (39.988 parti, 250 immagini), quindi sono confrontabili tra loro.
La run senza oggetti nativi è caduta altrove.

| `PES6_NATIVE` | VU1 ms/immagine | Cosa resta sul VU1 |
|---|---|---|
| (nessuno; altro momento: 74.411 parti, 229 immagini) | 12,11 | giocatori 7,2, ombre 2,9, stadio 1,6, palla 0,16 |
| `ball,ballshadow` | 5,39 | giocatori 3,16, ombre dei giocatori 1,18, stadio 1,04 |
| `ball,shadows` | 4,24 | giocatori 3,20, stadio 1,03 |
| `all` | **1,03** | stadio/campo `0x1826C8` 1,02 (tipo 6, 0x140) |

Prova dell'utente in finestra con `PES6_NATIVE=all` (dati riportati da main):
- ×1: 49,9 immagini/s in partita, 66 Mcicli per immagine (prima 108), 3,4 W, stato termico quasi sempre nominal;
- ×2: 49,7 immagini/s, 3,9 W;
- 231.398 parti dei giocatori native, nessun "no material".

**Copertura** (`verify7`, run intera):
- ombre: 100% delle parti;
- giocatori e modelli illuminati: 83,5%. Il fallback cade su:
  - 14,6% parti di tipo diverso da 2/3 (campo/stadio tipo 6, tipo 1/4);
  - 1,9% parti con la lista a 6 byte (`part[5]` ≠ 0, probabilmente volti/morph);
  - kernel 0xE0/0x140 nei primi piani (fallback per parte).

### 2.6 Fase 3: copertura completa (26/11 sera)

- **Volti** (`part[5]` ≠ 0): lista `{u16 offset, u16 record, u16 count}` a `part + part[6]`.
  - Ogni voce è un REF di `count` qword da `*(0x4FDF04) + offset·16`, UNPACK V4-32 con mask `0xC0C0C0C0` (x, y, z; w
    resta), STCYCL 4/1, verso il record stesso. L'immediato vale record + 0x8000 (FLG), non +1.
  - Sono le posizioni morphate dal VU0 per i volti; al momento dell'hook sono già in RAM e non cambiano fino al DMA:
    controllato, 0 differenze su 5.652 parti.
- **Kernel 0xE0** (back-face): segno del prodotto vettoriale 2D degli ultimi due spigoli sullo schermo. Gli spigoli si
  scambiano sulle posizioni dispari, cioè l'avvolgimento della strip. È il flag S di MSUBAy.x, fuso, calcolato come lo
  calcola il runtime.
- **Kernel 0x140** (clipping completo; campo e stadio, primi piani):
  - stessa guard band, presa però dal blocco del modello (`+0xF0/+0x100`, cioè lo schermo, quando c'è `0x4FDFBD`;
    altrimenti `+0x110/+0x120`);
  - un triangolo che attraversa il piano vicino o la guard band (non rifiutato e non scartato) va nel clipper.
- **Clipper** (0x3160/0x35A0/0x3858/0x3948), portato e bit-esatto:
  - Sutherland-Hodgman su −z, +z, −x, +x, −y, +y in clip space;
  - interpolazione di posizione di clip, colore (clampato prima), UV e posizione di vista, con `t` da
    `1/(|dA|+|dB|)`, fusa;
  - uscita a zig-zag (V0, V1, Vn−1, V2, …) con ADC sui primi due e back-face;
  - colore + 0,5 prima di FTOI0;
  - un pacchetto GIF per poligono, mandato *prima* del blocco di 4 vertici del kernel che lo contiene, seguito dagli
    ultimi due vertici del blocco precedente con ADC (ripristinano la coda della strip);
  - i quattro gestori per corsia passano il triangolo come (k−2, k−1, k) sulle posizioni pari e (k−1, k−2, k) su
    quelle dispari.
  - Fallback: clip nel primo blocco (i vertici di ripristino verrebbero dalla parte precedente), W = 0, D0/E0 con
    W ≤ 0.
- **Parti non illuminate** (tipo 6/1): il colore è quello per vertice (formati 8..14, ITOF0), senza 0x60/0x70.
- **Interprete UNPACK:** V1 scrive il valore su tutte e quattro le corsie (poi la maschera decide).

Run in modalità verify, VU1 acceso, 0 differenze:
- `verify15` (giocatori): 242.386 parti, 25.253.886 vertici; nessun fallback.
- `verify18` (stadio): 82.353 parti, 2.135.892 vertici. Copertura 84,6%; fallback: 7.759 per W, 7.217 per un clip nel
  primo blocco.

### 2.7 Integrazione e stato attuale (26/11 sera)

- **Runtime.** I ganci (`native-wip.patch`) sono in `ext/PS2Recomp` e nella patch locale: `regen_local_patch.sh`, 70
  file.
- **Build.** `PES6_NATIVE_LAYER` è ON di default in `recomp/CMakeLists.txt`, quindi `work/harness-build` (il binario
  di `play.sh`) e `PES 6.app` (ricostruita con `step_app`, `work/vu1fast/make_app48.py`) hanno il livello nativo.
- **Default in `play.sh` e nel launcher dell'app:** `PES6_NATIVE=all`, cioè palla, ombre della palla, ombre dei
  giocatori, giocatori/modelli illuminati, campo e stadio; `PES6_NATIVE=off` torna tutto emulato. Nel pannello c'è la voce
  "Rendering nativo (giocatori, palla, ombre)" Sì/No.
- **Stadio:** nel default `all` dal 26/11 sera, perché è identico al pixel. Nelle run con lo stadio le differenze sono
  **solo triangoli ad area nulla**: `verify25`, 226.499 parti, 91 con un triangolo degenere in più o in meno, tutti gli altri triangoli identici.
  - Viene da una scheggia lasciata dal clipper, il cui segno di culling dipende dall'ultimo bit.
  - Un triangolo ad area nulla non disegna pixel, ma il conteggio delle primitive non coincide. Per metterlo in "all"
    serviva la prova a immagini (§2.3, metrica 2). `swap5` (tutti gli oggetti + stadio): 779.497 triangoli su
    810.357 nativi (96%), **139/139 immagini identiche a ×1 e ×2**.
  - Fallback dello stadio: W ≤ 0 (dietro l'occhio), clip nel primo blocco, poligoni con due vertici uguali.
- **Verifica della build integrata** (`swap4`):
  - verify su tutti gli oggetti di "all": 0 differenze;
  - 731.058 triangoli su 759.357 nativi;
  - 142/142 immagini identiche a ×1 e ×2.
- **Run headless nativo** (`nat2`, ×2):
  - parti native per immagine: 790.008 dei giocatori, 146.321 delle ombre, 68.183 delle ombre della palla, 17.352
    della palla;
  - nessun "no material";
  - ~50 immagini/s con ~17.000 primitive per immagine.
- **Tutti i run** di `work/native/run.sh` hanno `PS2X_AUDIO=0`.
- **Verifica finale sul binario di gioco** (`verify26`, `all` con lo stadio):
  - 0 differenze su palla, ombre e giocatori: 384.637 parti;
  - stadio: 93.190 parti, di cui 17 con soli triangoli ad area nulla in più o in meno.
- **App ricostruita** con `step_app`.
- **Contatore difettoso:** "VU1 runs skipped" nel log resta 0; il contatore non viene incrementato.

### 2.8 Fase 4: il GS senza pacchetto GIF (in corso)

Approvati i passi 1, 2 e 4 della proposta, che restano bit-esatti; il passo 3 (trasformazione sul GPU) è solo un
progetto (§2.9).

- **Misura prima** (`work/native/bench.sh`: `PS2X_BENCH=4400:4900`, build di gioco, ×1, `PS2X_AUDIO=0`, due run per
  lato):

  | | Mcicli/vblank | Minstr/vblank | mJ/vblank |
  |---|---|---|---|
  | `PES6_NATIVE=off` | 57,2 | 299,7 | 66,6 |
  | `PES6_NATIVE=all` (fasi 1–3) | 47,7 | 230,2 | 52,1 |

- **Profilo con `all`** (sample di 7 s nella stessa finestra), campioni attivi sui thread di gioco:
  - calcolo dell'host delle parti native (`objectPrepare`, kernel, luci): ~330;
  - frontend GS e disegno del renderer fast per le loro primitive: `writeRegisterPacked`, `vertexKick` e `draw` ~210;
  - `processVIF1Data` ~100: gli UNPACK delle parti native girano ancora;
  - VU1 rimasto ~200;
  - IOP ~550.
- **Passo 1+2 (codice nella build separata):**
  - il NOP di fine manda per GIF solo i registri del materiale;
  - i vertici vanno a `GS::nativeStrip`, che scrive gli stessi registri packed e la stessa coda di vertici, ma raccoglie
    i triangoli e li passa al backend con una sola chiamata, `GSRasterBackend::SubmitStrip`;
  - il default di `SubmitStrip` equivale a una `Submit` per triangolo, quindi registratore, renderer esatto e CPU
    vedono le stesse primitive: la traccia GS resta uguale e `gs_replay` continua a verificare;
  - il renderer fast lo sovrascrive: un lock, poi `draw()` per triangolo (stesse barriere e invalidazioni per pagina);
  - `PES6_NATIVE_STRIP=0` torna al pacchetto GIF intero, e con il renderer esatto si usa comunque il GIF.
- **Ottimizzazione del calcolo dell'host:** immagine VU e record dei vertici riusati per thread, azzerando solo ciò
  che la parte precedente ha scritto (prima: 17 KB + 100 KB azzerati e allocati per parte).
- **Registrazione GS:** `GSRecordBackend::SubmitStrip` registra le primitive che lo strip rappresenta, come farebbe il
  percorso GIF, poi passa lo strip intero al backend interno. La traccia è quindi la stessa e qualunque backend la
  riproduce.
- **Verifica [F]:**
  - `verify27`: tutti gli oggetti, 0 differenze; stadio solo triangoli ad area nulla in 63 parti;
  - `strip2`: partita registrata dal vivo con lo strip e il renderer fast, riprodotta con il renderer esatto: 199/199
    immagini identiche; fast 199/199; a ×2 gli hash dell'esatto e del fast coincidono.
- **Misura [F]** (×1, `PS2X_BENCH=4400:4900`, build separata, 2 coppie):

  | | Mcicli/vblank | Minstr/vblank | mJ/vblank |
  |---|---|---|---|
  | `all`, strip spento (`PES6_NATIVE_STRIP=0`) | 45,8–46,1 | 226,8 | 40,9–41,3 |
  | `all`, strip acceso | 45,3–45,6 | 224,1–224,3 | 41,2 |

  Rispetto alla build di gioco precedente (230,2 Minstr), l'ottimizzazione delle allocazioni vale −1,5% e lo strip
  −1,2%. Il grosso rimasto non è grafica: IOP ~550 campioni, EE ~330, VIF ~100.
- **Integrazione:** in corso al momento della pausa. `ext` e la patch locale sono aggiornati, `work/ps2runtime-build`
  è ricompilato; la ricompilazione di `work/harness-build` è stata interrotta.
- **Prossimi:**
  - `draw` a lotti nel renderer fast: stato, target, texture e pagine una volta per strip; stima ~1%;
  - passo 4 (il gioco non costruisce il pacchetto delle parti native), con un rischio da studiare prima: i toggle di
    doppio buffer in RAM (`0x500EC0`, `gp-23396`) e il DBF del VIF devono restare coerenti per le parti emulate che
    seguono.

### 2.9 Passo 3 (progetto): trasformazione sul GPU (primo pezzo fatto, §2.10)

Decisione da prendere con l'utente, perché rinuncia all'identità al bit.

- **Cosa:** per palla, ombre, giocatori e stadio il GPU riceve una volta i dati statici del modello (posizioni int16,
  normali, UV, indici strip, pesi) e per immagine solo le matrici (palette ossa × vista), il blocco luci, i parametri
  della nebbia/proiezione e il materiale. Un vertex shader (o compute) rifà 0x578/0x708…, le luci 0x60/0x70 e il kernel
  D0/E0 (proiezione, nebbia, ADC per guard band e back-face).
- **Clipping:** la guard band e il near plane li fa il GPU (clip space vero, `w > 0`). Il clipper Sutherland-Hodgman
  del VU non serve più: i triangoli tagliati escono diversi da quelli del VU (stessi pixel salvo i bordi).
- **Dove si guadagna:** niente calcolo per vertice sull'EE (oggi ~8% dei campioni attivi), niente frontend né setup per
  triangolo sul worker, geometria residente sul GPU. Si apre anche la strada a interpolare le pose tra due passi di
  logica (50 immagini/s vere), MSAA e risoluzione libera.
- **Cosa si perde:** il GPU non ha l'arrotondamento verso zero né la FMA identica al VU in ogni operazione, quindi
  posizioni a 1/16 di px e colori possono cambiare di 1. La verifica diventa la metrica della fase 1: pixel diversi
  solo nella zona dell'oggetto, PSNR, nessuna differenza fuori.
- **Rischi:**
  - lo z-fighting con il resto della scena emulata (Z a 16 bit: uno scarto di 1 su z cambia l'ordine con campo e
    linee);
  - l'ordine dei draw dentro un pass;
  - le texture e la CLUT devono essere già decodificate quando parte il draw (oggi il renderer fast le decodifica per
    primitiva);
  - una seconda pipeline di shader da mantenere accanto a quella GS.
- **Primi passi, se approvato:**
  1. Le ombre (niente texture, colore costante) sotto `PES6_NATIVE_GPU=shadows`, misurate contro il percorso bit-esatto
     con la metrica della fase 1.
  2. La palla.
  3. I giocatori con la palette.

### 2.10 Passo 3, primo pezzo fatto: disegno diretto delle strip native (`PES6_NATIVE_GPU`, 26/11 notte)

Opt-in, **spento di default** (voce del pannello "Disegno diretto su GPU (più veloce ad alta risoluzione, non identico
al bit)"). La trasformazione resta sull'EE (bit-esatta, §2.5–2.7); cambia solo il disegno delle strip native nel
renderer fast (`gs_fast_metal.mm`):
- pipeline `lean_vs`/`lean_fs`: posizione in clip space con w = 1/q (interpolazione prospettica hardware di UV),
  colore/z/nebbia `noperspective`, `tex.sample` su una copia RGBA8 della texture (`lean_expand`, CLUT e TEXA applicati),
  poi lo stesso `gs_combine`, test scissor/alpha/Z e commit del percorso esatto (framebuffer fetch);
- ammessi: triangoli/strip non FST, senza DATE, frame CT32/CT24, clamp REPEAT/CLAMP, texture non disegnata da noi a ×N
  (`hiTex`); il resto torna al percorso esatto (contatore `fallback`);
- le copie RGBA8 restano in cache tra un invio e l'altro (chiave: generazione della decodifica + TEX0/TEXA + hash della
  CLUT), budget 192 MB con espulsione delle meno usate.

**Misure** (traccia `gpu1`, 199 immagini, macchina libera, ms GPU di `gs_replay`, esatto → diretto):
×2 1719 → 1197 (−30%), ×3 2970 → 2050 (−31%), ×4 4525 → 2857 (−37%). Scena pesante (`alias`, Metal System Trace,
somma encoder): 32,7 → 25,3 ms/immagine a ×3. Immagine a ×3: 4,3% dei pixel diversi, PSNR 46,7 dB, nessuna differenza
visibile (`work/native/shots/x3_exact_gpu_diff_004884.png`: esatto | diretto | differenza ×8).

**Bug trovato e corretto:** il wrapper `PS2X_GS_OPSTATS` (`gs_stats_backend.cpp`) non inoltrava `SubmitStrip`, quindi
con `play.sh` (OPSTATS=fps di default) le strip native arrivavano al renderer triangolo per triangolo: fase 4 passi 1+2
e il disegno diretto non agivano. Ora in modalità "fps" la strip passa intera. Nota: anche `PS2X_FRAMESKIP` disattiva
le strip (GS::nativeStrip torna ai registri).

**Crollo a ×3 (non dovuto al disegno diretto):** in alcune scene (casuali, ~metà delle run) il gioco disegna in CT16S
sopra il proprio Z16S a 6144 (riempimento dello Z come colore) e il renderer fast alterna i due target a ogni immagine
(store + load, `newOverlap`), con decodifiche da target ripetute e ~40 passate per immagine: 12–15 img/s per decine di
secondi, GPU al ~50%. Succede anche con `PES6_NATIVE_GPU` spento. Riprodotto offline con
`PS2X_GS_RECORD_START=armed PS2X_GS_RECORD_ON_ALIAS=1` (registrazione che parte al primo draw di quel tipo); la variante
live più pesante (decodifiche da target ~35/immagine) non è ancora stata catturata. Diagnostica: `PS2X_GS_FAST_TGTLOG`,
`PS2X_GS_FAST_DECLOG`, `PS2X_GS_FAST_LABELS` (etichette delle passate per Instruments).

**Altro nel renderer:** le decodifiche dirette da un *altro* target (DecodeRT) vengono anticipate prima della passata
come le altre (`PS2X_GS_FAST_HOIST_RT=0` per spegnere); immagini identiche sulle tracce `gpu1`, `alias`, `nostrip`.

**Aggiornamento (26/11 notte, integrato):**
- *Conversione tra layout a 16 bit.* La scena dell'alternanza è l'**esultanza dopo un gol** (per questo compare solo in
  alcune run). Quando un target viene riletto allo stesso indirizzo in un altro formato a 16 bit (CT16/CT16S/Z16/Z16S,
  stessa larghezza, pagine intere) il renderer lo converte sul GPU (`fast_convert`, tabella 64×64 per coppia di
  formati) invece di store + load. Traccia `alias` a ×3: load 602 → 3, store 1146 → 564, immagini identiche al bit
  (×1 e ×3 composte). `PS2X_GS_FAST_CONVERT=0` per spegnerla.
- *`PES6_NATIVE_GPU=all`:* il disegno diretto vale anche per i triangoli texturizzati emulati che passano gli stessi
  criteri (la rete, i cartelloni, lo stadio tagliato vicino alla telecamera). Draw lean consecutivi con stessi target,
  texture e sampler diventano una sola chiamata. Replay del gol (`late`, ×3, somma encoder): esatto 4019 ms, nativi 3630,
  all 3074 (−24%); 2,5% dei pixel diversi, PSNR 38,8 dB (`shots/readable_replay_all_009863.png`). In partita normale
  (`gpu1`) "all" = "1". Resta sul percorso esatto la copia frame → display a ×3 (sprite che legge i piani).
- *Crollo a ~110 s:* dopo il gol (esultanza → replay) le primitive per immagine passano da 5–10k a ~16k; insieme al
  throttling termico osservato dall'utente (fair a 92 s, CPU a 1,7–1,9 GHz da 110 s) porta a ~33 img/s a ×3.
- Diagnostica in più: `PS2X_GS_FAST_AREALOG` (area disegnata per texture/stato, percorso esatto).

**Sprite 2D sul percorso diretto (26/11 notte, integrato, solo con `PES6_NATIVE_GPU=all`):**
- gli sprite diventano due triangoli lean (UV FST o STQ, mezzo pixel di correzione: il GS campiona all'angolo del
  pixel, `PES6_LEAN_SPRITE_SHIFT`, default −0,5); ammessi anche frame CT16/CT16S e FST;
- una texture CT32 disegnata da noi (letta dai piani a ×N) è campionata direttamente dal pool decodificato (vista
  RGBA8 sul buffer, nessuna espansione): è la copia frame (CT32) → buffer di display a 4096 (CT16S, 16 strisce da 32 px)
  che il gioco fa a ogni immagine; anche il clear a sprite passa dal percorso diretto;
- GPU a ×3 (somma encoder, Metal System Trace), esatto → nativi (`1`) → `all`:
  `gpu1` 3162 → 2421 → 1857 ms (−41%), replay `late` 3968 → 3692 → 1786 (−55%), esultanza `alias` 9059 → 6973 → 5374
  (−41%);
- immagine contro l'esatto: `gpu1` 5,1% px / 37,6 dB, `late` 2,6% / 36,9 dB, `alias` 3,4% / 38,9 dB
  (`shots/readable_all_sprite_*.png`). Il percorso esatto resta identico al bit.
- Profilazione: `PS2X_GS_FAST_LABELS=2` (un encoder per kernel), `PS2X_GS_FAST_AREALOG=2` (stato degli sprite).

**Effetto dopo il gol: sprite che leggono il proprio pixel (27/11, integrato, percorso esatto e diretto):**
- Causa del crollo nell'esultanza (catturata live, poi riprodotta con `PS2X_DETERMINISTIC=1`: il gol della CPU cade a
  vb5893 con `mc_to_match_noentrance`; traccia `runs/fb.trace.gz`, innesco `PS2X_GS_RECORD_ON_FEEDBACK=1`): strisce di
  sprite FST da 16 px che leggono come texture il frame su cui disegnano (U = X, V = Y; scrivono solo l'alfa,
  FBMSK 0xFFFFFF). Ogni sprite cambiava la versione del target: decodifica dell'intero frame 1536² e chiusura della
  passata a ogni sprite (~35 per immagine).
- Ora (`readsOwnPixel`, flag di stato `FAST_FBTEX`) il texel è il valore del pixel stesso letto dall'attachment
  (framebuffer fetch): niente decodifica, niente cambio di passata. Identico al bit sul percorso esatto (traccia `fb`,
  ×1 230/230, ×3 460/460 file). Passate 5578 → 2375, decodifiche da target 4092 → 887; replay ×3 74 → 46 s.
  `PS2X_GS_FAST_FBTEX=0` per spegnerlo. Questi sprite restano sul percorso esatto anche con `PES6_NATIVE_GPU=all`.
- GPU a ×3 su `fb` (somma encoder, con l'altro agente attivo in parallelo, valori indicativi): esatto ~25,7 s, `all`
  ~8,6 s (12,5 ms/immagine). Immagine `all` contro esatto: 3,4% px, PSNR 38,2 dB (`shots/readable_gol_all_worst.png`).

### 2.11 objectPrepare più leggero (27/11, integrato)

Profilo (Time Profiler, bench vb4400–6400, ×1): objectPrepare era il 15,5% del GameThread (≈3 Mcyc/vblank). Tre
modifiche, tutte a uscita identica:
1. `ftz` con un test in virgola mobile (`|f| < FLT_MIN && f != 0` → +0) invece di `std::fpclassify`;
2. niente allocazioni per parte: pool di buffer (vertici, pacchetto GIF) restituiti da `dispatchTag`, vettori per
   thread nel kernel (`mv` e `out` si scambiano la memoria), copie di morph e `clipKs` solo in verify;
3. `unpackCached`: cache di `unpackBlock` per indirizzo del blocco, con il confronto di tutti i byte a ogni uso (un
   byte diverso = miss e rimpiazzo). `PES6_NATIVE_UNPACK_CACHE=0` per spegnerla.

Risultato: objectPrepare 15,5% → 11,5% del GameThread (≈ −25%); istruzioni del processo ~179 → ~173 Minstr/vblank.
Verifiche: `PES6_NATIVE_OUTHASH=<file>` (una riga per parte, FNV dei vertici emessi) a vblank fissi con
`PS2X_DETERMINISTIC=1`, 300.410 parti identiche al codice precedente (anche con la build di gioco); verify vertice per
vertice contro il VU1: 100% esatto su giocatori, stadio, palla e ombre.

### 2.12 Evoluzione: da emulato puro (25/11) a oggi (27/11) [F]

Bench a vblank fissi (`PS2X_BENCH=4400:4900`, ×1, build di gioco del giorno, `PS2X_AUDIO=0`):

| Data | Build | Mcicli/vblank | Minstr/vblank | mJ/vblank |
|---|---|---|---|---|
| 25/11 | emulato puro (`PES6_NATIVE=off`) | 57,2 | 299,7 | 66,6 |
| 26/11 | fasi 1–3 (`all`) | 47,7 | 230,2 | 52,1 |
| 26/11 | + fase 4, strip diretto | 45,3–45,6 | 224,1 | 41,2 |
| 27/11 | oggi, `off` (IOP/timer, scheduler, dispatch inline) | 50,6 | 253,7 | 53,3 |
| 27/11 | oggi, `all` (+ objectPrepare, conversioni, ecc.) | **35,8** | **161,2** | **24,4** |

Dal vivo (tempo reale, headless, partita da `mc_to_match_noentrance`):

| Data | Configurazione | img/s | Processo | Note |
|---|---|---|---|---|
| 25/11 | ×1 emulato puro (prova utente) | ~50 | — | 108 Mcicli/img |
| 26/11 | ×1 `all` (prova utente) | 49,9 | 3,4 W | 66 Mcicli/img; ×2: 49,7 img/s, 3,9 W |
| 26/11 sera | ×3 `all`, GPU spento | ~48 → 33 | 4,3 W | da ~110 s scena pesante + throttling; esultanza 12–15 img/s |
| 26/11 notte | ×3 `PES6_NATIVE_GPU=all` + sprite | 48,3 media | 3,2 W | 50 fissi dopo l'esultanza (12–14 img/s per ~14 s) |
| 27/11 | **×1 `all`, GPU spento, 300 s** | **50,0 fissi** | **2,21 W**, 0,79 core | 51 Mcicli/img (fase pesante 58 a 3,36 GHz), sempre nominal |
| 27/11 | **×3 `PES6_NATIVE_GPU=all`, 300 s** | 50 → **42** | 5,37 W, 1,22 core | da ~+130 s scena pesante (16,5k primitive/img): un thread al ~90%, 110 Mcicli/img (×1: 58), limite CPU; fair da 266 s, 37,6 negli ultimi 10 s |

GPU sull'esultanza (traccia `fb`, ×3, somma encoder): esatto 36,1 → con lettura dal framebuffer 31,8 → `all` 10,7 ms
per immagine.

Prossimo collo di bottiglia a ×3 con `all`: nella scena pesante il costo CPU per immagine raddoppia rispetto a ×1
(110 contro 58 Mcicli), con un solo thread saturo. Probabile causa: il percorso diretto dei triangoli emulati
(`drawLean` un triangolo alla volta, con `leanEligible`, preparazione e ricerca della texture per triangolo). Da
profilare.

### 2.13 Fase pesante a ×3: gli upload delle texture (27/11, integrato) [F]

Profilo live della fase pesante (~16,5k primitive/img) a ×3 con `all`: il thread VIF1/GS era saturo e il 68% era
`UploadImage`. In quella fase il gioco carica ~0,7 MB di texture T4/T8 per immagine (~160 upload, quasi mai ripetuti),
e a ×N ogni upload veniva scritto dalla CPU N² volte (memoria locale + piani). Il percorso diretto (`drawLean`) pesava ~9%.

- **Piani via GPU** (`fast_mirror`): la CPU scrive l'upload solo nella memoria locale; un kernel copia gli stessi texel
  in tutti i piani leggendo i byte dell'upload messi da parte per command buffer (nessuna dipendenza dalla memoria
  locale, nessuna attesa). Le op sono anticipate fuori dalle passate come le decodifiche. Gli accessi CPU ai piani
  (copie locale→locale dei backend dei piani, clear, `WriteVram`, presentazione sincrona) aspettano le op in sospeso; le
  shadow copy ×N non si fanno su pagine con op in sospeso (`mirrorPending`). `PS2X_GS_FAST_MIRROR_GPU=0` = come prima.
- **Ciclo di upload del backend CPU** senza divisioni per pixel (stesse scritture, stesso stato del trasferimento;
  `PS2X_GS_UPLOAD_SLOW=1` = il ciclo vecchio). Guadagno piccolo.
- Esattezza: immagini identiche al bit su `heavy`, `fb`, `gpu1`, `alias` (×3), e con `all` identiche con e senza.
- Replay `heavy` ×3: CPU 16,3 → 11,8 s (−28%).

A/B live ×3 `PES6_NATIVE_GPU=all`, 300 s ciascuna, 5 minuti di raffreddamento in mezzo (le scene non coincidono: in
tempo reale il gioco non è deterministico):

| | img/s | processo | fase pesante | termico |
|---|---|---|---|---|
| prima (`ab_old`) | 49,3 media | 3,18 W | 12,9k prim/img: 45,6 img/s, thread al 94%, 103 Mcicli/img (breve, poi scena leggera) | nominal |
| dopo (`ab_new`) | **49,9 media** | **2,98 W** | 16,5–16,8k prim/img: **50,0 img/s**, thread al ~45%, 66 Mcicli/img (per ~3 minuti) | fair da 246 s |

### 2.14 GPU della fase pesante a ×3 (27/11) [F]

Traccia deterministica `heavy` (489 immagini, ~10,6k primitive/img), ×3, `all`, somma encoder: ~13 ms/img. Passata
principale ~6,8 ms, `fast_mirror` 1,9 → **1,2 ms** (indirizzo calcolato una volta per texel invece che per piano;
identico al bit, integrato), copia frame→display 1,1 ms, Store del display 0,9 ms, decodifiche ~1,5 ms.

Passata principale contro la scala (stessa traccia): ×1 0,89 s, ×2 2,0 s, ×3 3,24 s → ~0,6 s fissi + ~0,29 s per
unità di area: a ×3 l'~80% è costo per pixel (lean_fs/fast_fs: framebuffer fetch su colore e Z R32, test e blend
nello shader, quindi niente early-Z).

**Esito negativo: presentare dai target** (`PS2X_GS_FAST_PRESENT_TARGET=1`, opt-in). Quando i circuiti di display
leggono per intero un target vivo, l'immagine ×N è composta dalla texture del target (`fast_present_hi_t`) senza
write-back né copia dei piani. Immagini presentate identiche (heavy, fb, gpu1, alias, con
`PS2X_GS_FAST_SNAP_WAIT=1` che fa presentare ogni immagine), ma GPU +0,7 s su 489 immagini (2 coppie): sparisce lo
Store del display (−0,47 s), però il target resta sporco e ogni immagine si scrive lo Z16S a 6144 (+0,3 s), e la
composizione dalla texture costa +0,45 s. Spento di default.

### 2.15 Studio: Z hardware per il percorso diretto (27/11) [F]

Domanda: un depth buffer hardware (early-Z, frammenti nascosti scartati prima dello shader) per i draw lean, oggi con
lo Z emulato in un attachment R32 letto e scritto da `lean_fs` (framebuffer fetch)? Misure sulla traccia `heavy`
(×3, `all`, passata principale ~3,2 s su 489 immagini):

| Esperimento | Passata principale | Cosa dice |
|---|---|---|
| normale | 3,17–3,29 s | |
| `PES6_LEAN_DISCARD_ALL=1` (ogni frammento lean scartato all'ingresso, solo misura) | 0,48 s | lo shading dei frammenti lean è ~85% della passata |
| `PES6_LEAN_ZSTATS=1` (contatori) | — | 1,48 G frammenti lean con test Z (≈3,0 M/immagine, ~1,3× lo schermo ×3), **20,3% lo fallisce** |
| test Z anticipato in `lean_fs` (`LEAN_EARLY_Z`) | −2% | i frammenti che falliscono lo Z saltano texture e pipeline |

Stima: anche con un early-Z hardware perfetto si risparmierebbe al più lo shading del ~20% dei frammenti con test Z,
≈0,5 s su 489 immagini ≈ **~1 ms/immagine su ~13 (≤ 8%)**, probabilmente meno (parte del costo resta nel
fetch/commit dei frammenti visibili). Il prezzo è strutturale: un depth attachment hardware da tenere coerente con lo
Z emulato che leggono e scrivono i draw esatti, i Load/Store e le conversioni (Z16S/CT16S), in ogni passata mista.
**Conclusione: non conviene; nessun prototipo.** Il costo è nello shading dei frammenti visibili.

Integrato invece (di default, identico al bit su `heavy`, `gpu1`, `alias`, `fb`): il test Z anticipato in `lean_fs`
(`PES6_LEAN_EARLYZ=0` per spegnerlo), ~2% della passata principale. Diagnostica: `PES6_LEAN_ZSTATS`,
`PES6_LEAN_DISCARD_ALL` (solo misura).

### 2.16 Bilancio del filone ×3 e prossimo passo (27/11) [F]

**Ultimo esperimento, esito negativo:** variante opaca di `lean_fs` (`lean_fs_opaque`: nessuna lettura del colore per
i draw CT32 senza blend, FBMSK, DATE e alpha test). Immagini presentate identiche su `heavy`, `gpu1`, `alias`, `fb`,
ma la passata principale non migliora (2 coppie A/B: 3,29/4,21 s con contro 3,24/3,93 s senza; rumore entro ±5%).
Non integrata (sorgente dell'esperimento: `work/native/gs_fast_metal_opaque_experiment.mm`).

**Bilancio ×3 con `PES6_NATIVE_GPU=all`** (dal crollo del 26/11 a oggi):

| Problema | Causa | Rimedio | Effetto |
|---|---|---|---|
| esultanza dopo il gol: 12–15 img/s | alternanza CT16S/Z16S; sprite che rileggono il proprio pixel (decodifica + cambio di passata per sprite) | conversione GPU dei target (§2.10); lettura dal framebuffer (`FAST_FBTEX`) | identico al bit; GPU esultanza 36 → 11 ms/img con `all` |
| strip native mai arrivate al renderer | wrapper OPSTATS senza `SubmitStrip` | inoltro | fase 4 attiva anche da `play.sh` |
| fase pesante (16k prim/img): 42 img/s | upload texture scritti 9 volte dalla CPU | piani via GPU (`fast_mirror`) | thread GS 94% → 45%, 50 img/s, identico al bit |
| costo GPU per immagine | copia piani, composizione | indirizzo unico in `fast_mirror`; test Z anticipato in `lean_fs` | ~1 ms/img, identico al bit |

Stato a ×3: 50 img/s nella fase pesante; il termico va in *fair* dopo ~4 minuti di fase pesante sostenuta, accettato per
un Air senza ventola. A ×1: 50 img/s fissi, ~2,2 W, nominal. Esiti negativi documentati: presentazione dai target
(§2.14), Z hardware (§2.15), lean_fs opaco (sopra). Il resto del costo GPU è shading di frammenti visibili.

**Prossimo passo verso il port (proposta, non iniziato): rendering a livello di stato di gioco.** Oggi l'host
ricalcola ciò che il VU1 avrebbe prodotto (vertici GS per parte di modello) e lo passa al GS emulato o al percorso
diretto. Il passo successivo è disegnare dallo *stato* del gioco invece che dai suoi pacchetti:
1. **Inventario dello stato per immagine** (solo lettura, verificabile): per ogni oggetto 3D in partita, da dove
   vengono modello, palette di ossa, materiale, luci, camera (`Pes6Model_Draw` 0x142ED0, `Pes6BonePalette_Build`
   0x141C90, blocchi luce 0x60/0x70); una "scena" host per immagine costruita accanto al percorso attuale e confrontata
   con le parti che il layer nativo già vede (stessi oggetti, stesse matrici).
2. **Modelli residenti sulla GPU**: vertici/indici/UV dei modelli caricati una volta (oggi `unpackCached` li ricava
   per parte a ogni immagine) e skinning in un vertex shader (opt-in, non bit-exact come il percorso diretto); la CPU
   passa solo matrici e materiali. Misura attesa: objectPrepare (11,5% del GameThread) quasi azzerato e meno lavoro sul
   thread GS.
3. **Poi** gli oggetti 2D (HUD, radar) dalle draw list (0x1EC140) e lo stadio come mesh statica; il GS emulato resta
   per tutto il resto, con lo stesso criterio "un oggetto alla volta, sempre con fallback" (§2.4 di
   `NATIVE_ROADMAP.md`).
Criterio di verifica: metrica §2.3 (PSNR e differenze localizzate) contro il percorso esatto, perché da qui in poi
nulla è bit-exact.

### 2.17 Inventario dello stato per immagine (sola lettura) e design dei modelli residenti (27/11)

**Strumento.** `PES6_SCENE=<file>` (`PES6_SCENE_SCENE=8+600`, `PES6_SCENE_VBLANKS=250`), negli hook già presenti del
layer nativo (`recomp/runtime/pes6_native.cpp`, integrato il 27/11: build di gioco e app; uscita del layer nativo identica, `PES6_NATIVE_OUTHASH` su 300.410 parti): per vblank camera (hash di
w2v `0x3FB230` e traslazione, v2s `0x3FB1B0`) e luci (`0x4FDFC0`); per ogni `Pes6Model_Draw` modello, chiamanti,
matrice (hash e traslazione); per ogni parte (`0x1435B0`) tipo, flag, blocco dati (`part+part[2]`, `part[3]` qword),
liste ossa (`part[5]/[7]/[9]`), palette (`*0x3E97FC`, offset `*0x3E981C`), a3 del materiale, se il layer nativo l'ha
preparata, e per le parti fuori da `Pes6Model_Draw` (giocatori via `0x144470`) il chiamante. Nessun effetto sul
rendering. Report: `tools/scene_report.py <scene> [<attrib>]`; con `PES6_ATTRIB` sulla stessa finestra (run
deterministiche, `PS2X_DETERMINISTIC=1`, layer nativo spento per contare le primitive del VU1) dà la copertura in
primitive GS.

**Copertura [F]** (partita, vb4778–5027, 250 immagini):

| Categoria | Parti/img | Preparate dal layer nativo | Ossa/parte | Modelli | Primitive GS |
|---|---|---|---|---|---|
| giocatori (`0x17BB70`) | 125,0 | 100% | 7,9 | 5 | 41,0% |
| giocatori, teste/volti (`0x142860`) | 55,6 | 100% | 1,0 | 18 | 33,7% |
| ombre (`0x17B4F0` → `0x142E88`) | 46,5 | 100% | 3,2 | 2 | 20,4% |
| campo/stadio/folla (`0x1826C8`) | 25,3 | 82,6% (4,4/img di tipo 6 restano al VU1: fallback del clipper) | 1,2 | 8 | 2,8% |
| palla (`0x17BCEC`) | 3,0 | 100% | 1,0 | 1 | (iniettate) |
| fuori dall'inventario (2D, upload, setup) | | | | | **2,1%** |

- Per immagine: 19 `Pes6Model_Draw`, 242 parti, 239 preparate dal layer nativo.
- **L'inventario copre il 97,9% delle primitive GS della partita**; il resto è 2D (HUD, radar, testi) e setup.
- Residenza: **206 blocchi dati distinti, 236 KB in totale** sull'intera finestra (127 per immagine); 477 palette
  distinte (le matrici cambiano a ogni immagine); ossa per parte: mediana 4, massimo 22.
- Camera: una matrice w2v diversa per vblank; luci: un solo blocco su tutta la finestra.
- Non ancora nell'inventario: il materiale completo (TEX0/CLUT calcolati da `Pes6TexCache_Bind` nel blocco di
  `0x143EA0`: oggi c'è solo a3) e gli oggetti 2D (draw list `0x1EC140`).

**Design del punto 2 (non implementato): modelli residenti e skinning nel vertex shader.**
1. *Cache dei modelli sulla GPU*, chiave = indirizzo del blocco dati + contenuto (lo stesso controllo byte per byte di
   `unpackCached`): all'arrivo di una parte mai vista, l'host spacchetta il blocco (UNPACK già in `unpackBlock`) in un
   buffer di vertici residente (posizioni int16/float, normali, UV, pesi/indici ossa, liste strip con ADC). 236 KB di
   dati PS2 → stima ~1–2 MB sulla GPU: trascurabile.
2. *Per immagine la CPU invia solo*: camera e proiezione (una volta), blocco luci (una volta), per parte la palette
   ossa (≤22 matrici, prese da `*0x3E97FC` come fa oggi `objectPrepare`), la matrice UV (programma 0x90) e il
   materiale (registri GS del blocco di `objectFinish`). Niente vertici: oggi objectPrepare li calcola (11,5% del
   GameThread) e il frontend GS li ri-raccoglie.
3. *Vertex shader*: replica in float di 0x578/0x708 (skinning), luci 0x60/0x70, UV 0x90 e kernel D0/E0 (proiezione,
   nebbia, back-face/ADC). Non bit-exact (come il percorso diretto); il clipper 0x140 dello stadio resta all'host o
   diventa clipping hardware (near plane) con fallback.
4. *Disegno*: una draw call per parte con lo stesso stato GS di oggi (stesse regole di `drawLean`: target, Z, blend,
   scissor), nello stesso punto della sequenza GS — l'ordine rispetto al 2D e agli oggetti emulati non cambia.
5. *Verifica*: metrica §2.3 contro il percorso esatto (PSNR, differenze localizzate per oggetto) e, prima ancora,
   confronto vertice per vertice in float tra vertex shader e `objectPrepare` su una traccia (readback, tolleranza).
6. *Opt-in* (`PES6_NATIVE_GPU=skin`), un oggetto alla volta (prima la palla, poi le ombre, poi i giocatori), sempre
   con fallback al percorso attuale.
Stima: objectPrepare quasi azzerato (≈ −2,5 Mcyc/vblank sul GameThread), meno lavoro sul thread GS (niente
`nativeStrip` per i vertici), GPU in più per lo skinning trascurabile (~8.400 primitive, ~10.000 vertici per immagine).

### 2.18 Punto 2: trasformazione dei modelli sul GPU (`PES6_NATIVE_SKIN`, opt-in, 27/11) [F]

**Integrato il 27/11** in ext (hook versione 3, patch locale 81 file), build di gioco (ricompilazione completa) e
`PES 6.app`. Spento di default: con `PES6_NATIVE_SKIN` non impostato l'uscita del layer nativo è identica
(`PES6_NATIVE_OUTHASH`, 300.410 parti) e le immagini presentate della traccia `heavy` coincidono con la build
precedente; con `PES6_NATIVE_SKIN=ball,players` la build di gioco trasforma 191.251 parti sul GPU.

**Cosa fa.** Con `PES6_NATIVE_GPU=all` e `PES6_NATIVE_SKIN=ball|players|stadium|all` le parti scelte non passano più
da `runHeader`/`runLighting`/`runKernel` sull'host: `objectPrepare` costruisce l'immagine VU della parte (unpack in
cache + ossa, come prima) e un blocco di costanti (`SkinConsts`, 336 byte: proiezione e guard band `0x4FDFD0`,
blocco luci già preparato come in `runLighting`, matrice UV di 0x90, tipo, kernel, range della lista indici). Il layer
nativo lo passa al GS (`Ps2xNativeOut::skin`, hook versione 3 → `GS::nativeSkin` → `GSRasterBackend::SubmitSkin`);
il renderer fast lo mette in coda come op `Skin` (kernel `native_skin`, anticipata fuori dalle passate) che scrive i
vertici lean di ogni triangolo della strip (zero-area per ADC: riavvio, fuori guard band, back-face con 0xE0, W ≤ 0),
seguita da un draw lean da quel buffer. Lo stato GS è quello dei registri del materiale (`buildDrawBatch`). Il
rettangolo per la contabilità dei target è lo scissor dentro il frame buffer (i vertici non sono noti sulla CPU).

**Copertura.** Ricadono sull'host: ombre (0x150/0x130), stadio con il clipper 0x140, parti con morph (volti),
formati con colore per vertice. Run deterministica `ball,players`: **191.251 parti sul GPU**, 7.153 sull'host per
morph (le teste); nessun altro motivo.

**Esattezza (metrica §2.3).** Run deterministiche ×3 con immagini presentate ogni 100 vblank, `ball,players` contro
la stessa build senza skin: a parità di stato (le immagini catturate a fasi diverse dalla presentazione sincrona
differiscono ovunque anche senza skin) le differenze sono **9–200 pixel** per immagine a ×3, PSNR 62–83 dB, solo sui
contorni di giocatori e palla; nel menu la palla rotante 9–12k pixel, PSNR ~57 dB. Visivamente uguali.

**Misura** (bench vb4400–6400, ×3, `all`, 2 coppie): Minstr/vblank 166,4/166,1 → **158,4/158,3 (−4,8%)**,
Mcicli 41,9/40,8 → 40,2/40,1, energia del processo 27,7/26,1 → 24,6/24,7 mJ/vblank (prima versione, con l'immagine
VU intera copiata due volte per parte).

**Residenza (versione integrata).** La mesh (immagine spacchettata, statica) resta sul GPU in uno slot di 16 KB
(`m_meshBuf`, 1024 slot) con chiave = generazione della voce di `unpackCached` (nuova a ogni byte cambiato del blocco
dati); per parte viaggiano solo le righe delle ossa (le due liste che `objectPrepare` copia in `part[11]`/`part[12]`,
lette dal kernel al posto della mesh in quei range) e le `SkinConsts` (352 byte). Immagini identiche alla prima
versione a parità di stato. Bench ×3 `all`, 2 coppie: Mcicli/vblank 40,65/41,06 → **38,17/38,08 (−6,6%)**,
Minstr 166,1/166,2 → **157,1/157,1 (−5,4%)**, energia del processo 25,7/26,4 → **22,7/22,5 mJ/vblank (−13%)**.

**Ombre, morph e stadio (integrati il 27/11, sera).** Nuove parole chiave di `PES6_NATIVE_SKIN`: `shadows`, `morph`
(`stadium` ora copre anche il kernel 0x140); `all` le comprende tutte. Solo `gs_fast_metal.mm` e
`pes6_native_objects.cpp` (header degli hook invariato, niente ricompilazione completa). `SkinConsts` 448 byte.
- *Ombre* (0x150/0x130): le ossa moltiplicate per la vista (`view0..3`), alfa dalla colonna y del primo osso con la
  tabella 0x376480/0x376490 (VU 1007), colore costante 0x4FDFB8, niente UV.
- *Morph* (volti): l'immagine cambia a ogni parte, quindi la parte manda l'immagine intera come overlay.
- *Stadio*: parti unlit (tipi 6 e 1) con colore per vertice (formati 8..14, voce della tabella a `pos.w`). Per il
  kernel 0x140 il clipper dell'host è sostituito dal clipping di Metal al viewport: la guard band contiene lo schermo,
  quindi per x/y gli stessi pixel. Le parti con un vertice dietro l'occhio (W ≤ 0) o fuori da un piano z restano
  all'host (controllo sulla CPU su z/w della posizione di vista, "behind the eye" nel contatore).
  Dal 4/12 con `PES6_NATIVE_ZCLIP=1` (opt-in) quelle che anche l'host rifiuta vanno sul GPU con i piani z del clipper
  nello shader (`skin_zclip`, PORT_STATUS.md §7.8).
- *Copertura* (run deterministica ×3, `all`, 140 s): **762.472 parti sul GPU**, 39.029 sull'host (stadio dietro
  l'occhio / fuori z); nessun altro motivo.
- *Esattezza* (§2.3, contro la stessa build senza skin, a parità di stato): ombre+morph come players (21–214 px, PSNR
  62–82; palla del menu ~9,5k px, 57 dB). Con lo stadio il prato differisce di 135k–290k px per immagine a 43–46 dB:
  quasi tutto ±1–8 livelli (rumore di campionamento della texture sui triangoli enormi del campo, che l'host spezza
  col clipper); ~1k px per immagine oltre 8, che a occhio sono **buchi dell'host**: pixel neri isolati lungo i bordi
  dei poligoni del clipper, assenti sul GPU (crop in `work/native/shots/stadium_max_*.png`), più un bordo sub-pixel
  in cima ai cartelloni (`stadium_crop_005000.png`). Niente crepe né z-fighting delle linee: lo stadio resta in `all`.
- *Misura* (bench vb4400–4900, ×3, 2 coppie): `ball,players,shadows,morph` Mcicli 36,49/36,11, Minstr 145,4/145,4,
  energia 20,4/19,9 mJ/vblank → `all` 36,25/33,84, 142,6/134,0, 22,0/18,5 (rumoroso; −3…−8% di istruzioni).
- *Verifica dell'integrazione*: con `PES6_NATIVE_SKIN` non impostato `PES6_NATIVE_OUTHASH` identico alla build
  precedente (213.843 parti), immagini presentate della traccia `heavy` identiche; build di gioco con `all`: 224.830
  parti sul GPU in 100 s. `PES 6.app` ricostruita (step_app).
- Diagnostica: `PES6_SKIN_DBG=1` stampa a fine run le parti GPU per tipo/kernel/formati.

**Pronto per l'interpolazione.** Per ogni parte trasformata il layer nativo tiene il tick precedente e quello corrente
(vblank, `SkinConsts`, righe delle ossa) — non ancora usati.

**Piano per l'interpolazione (proposta, non implementata).**
1. *Presentazione legata al display*: un thread di presentazione guidato da `CAMetalDisplayLink` (60/120/144 Hz,
   anche sul Gigabyte M28U) separato dal tick di logica a 50 Hz. Il gioco e il GS emulato restano a 50 Hz.
2. *Scena per tick*: il renderer conserva la lista di op del tick N (draw emulati, upload, effetti) e per ogni parte
   GPU il riferimento alle costanti di N-1 e N. A un istante di display t tra T(N-1) e T(N) (si mostra un tick
   indietro: +20 ms di latenza, più quella del display) ri-esegue la lista con, per le parti GPU, ossa e camera
   interpolate (righe delle matrici in lerp + ri-ortonormalizzazione, o quaternioni per osso; camera: posizione lerp,
   orientamento slerp), e il 2D/HUD dell'ultimo tick.
3. *Oggetti non coperti*: ombre, morph e stadio sono ora sul GPU (sopra); restano solo le parti dello stadio con un
   vertice dietro l'occhio o fuori z (~5%): o clip distances nel vertex shader (piano vicino), o disegnate al tick N
   (lieve scatto relativo), con un indicatore di copertura per immagine.
4. *Effetti dipendenti dall'immagine* (copia frame→display, buffer 16 bit, effetti del gol): rieseguiti dalla lista,
   quindi coerenti; costo GPU ×(display Hz / 50) — a ×3 e 144 Hz va misurato; a 60 Hz +20%.
5. *Misure*: latenza input→immagine, jitter dei tempi di presentazione, costo GPU per immagine interpolata.

### 2.19 Interpolazione: immagini tra due tick (`PES6_INTERP=1`, 27/11) [F]

Opt-in, richiede `PES6_NATIVE_SKIN=all` e `PES6_NATIVE_GPU=all` (`play.sh` e l'app li accendono da soli con
`PES6_INTERP=1`; nel pannello: Prestazioni → «Immagini intermedie (144 Hz)», no di default). **Integrato il 27/11
sera** in ext (patch locale 83 file), build di gioco (incrementale: header degli hook invariato) e `PES 6.app`.
Verifica: con `PES6_INTERP` spento `PES6_NATIVE_OUTHASH` identico alla build precedente (213.843 parti) e immagini
presentate di `heavy` identiche; con `PES6_INTERP=1` nella build di gioco 0 flash (sotto).

**Tick.** Il frontend GS segnala la fine di un'immagine del gioco (prima draw fuori dal buffer mostrato dopo draw
dentro: per PES6 dopo la copia frame→display; `gsHwFrameEnd`, header privato `gs_hw_present.h`, niente modifiche
all'header degli hook). Il renderer fast registra per ogni tick: le op dei suoi submit con i buffer di vertici/stato
(tenuti vivi dal tick invece di tornare al pool), una copia di ogni target che il tick tocca com'era prima del tick, e
la richiesta di presentazione con i target del display (`presentTarget`).

**Stato precedente delle parti.** Il layer nativo accoda alle `SkinConsts` (448 byte) un trailer: magic, flag, "salto"
(spostamento dell'origine del primo osso in spazio vista diviso per la profondità), range dell'overlay da interpolare
(per i volti con morph solo le liste delle ossa), poi `SkinConsts` e overlay del tick precedente della stessa parte.
Identità della parte: (modello, parte, occorrenza nel vblank), perché lo stesso indirizzo di parte serve tutti i
giocatori di una squadra. Stato precedente valido solo se di 1–3 vblank prima, stessa mesh, stessi campi interi.

**Immagine ad alpha ∈ [0,1].** Copia dei target di partenza, poi le op del tick: le `Skin` con costanti e righe delle ossa
interpolate linearmente (tick precedente → corrente; proiezione e luci comprese), i draw (lean, skin, esatti) dai buffer
del tick, `DecodeRT`/`Load`/`Convert` sulle copie; `Store`, `Decode`, `Expand`, `Mirror`, `Snapshot` non si rigiocano
(memoria emulata intatta; i loro risultati sono già nel pool/nelle texture). Composizione dai target del display
rigiocati (`fast_present_hi_t`). 2D/HUD, parti dell'host (le ~900 dietro l'occhio) e tutto il resto: come al tick N.
- Parte senza stato precedente (compare) o che salta (> 0,25): disegnata com'è. Più del 30% delle parti che saltano o
  nessuna con stato precedente: **taglio** (camera, replay, cambio scena), il tick si mostra com'è (alpha 1).
- Non rigiocabile (si mostra l'ultima immagine normale): pool delle texture o slot delle mesh azzerati durante/dopo il
  tick, display non disegnato nel tick, tick senza parti GPU.

**Presentazione.** Finestra: un `CAMetalLayer` sopra la view di raylib, `CAMetalDisplayLink` su un thread suo alla
frequenza del display (144 Hz sull'M28U; `PES6_INTERP_HZ`), alpha = (istante di presentazione − fine del tick) /
periodo del tick (un tick indietro: lo stato N si raggiunge un periodo dopo la fine di N), scalatura con un kernel nel
drawable; raylib non carica più la sua immagine. Al massimo 2 immagini in volo: se il GPU non tiene il passo si
scartano (non si accodano, che rallenterebbe il gioco). `PES6_INTERP_OFFSCREEN=<hz>`: lo stesso disegno ritmato da un
thread su una texture offscreen (misure senza display visibile). `PES6_INTERP_DUMP=<dir>` (+`_FROM` vblank, `_N`
tick, `_HZ`): sequenza deterministica di immagini (i_), tick rigiocato (t_) e tick originale (r_).

**Esattezza.** Run deterministica ×3 (vblank 4500, 50 tick): il tick rigiocato ad alpha 1 è **identico al pixel**
all'immagine del tick originale (50/50, confronto `r_`/`t_`). Le immagini intermedie vanno in modo monotono dal tick
precedente al corrente (PSNR verso N−1 da 35 a 27 dB, verso N da 27 a 40 dB al crescere di alpha). Su 7.000 tick
(fino a vblank ~7.250) 32 tagli riconosciuti (cambi scena e di camera); non rigiocabili 3.816, quasi tutti nei menu
(3.665 senza parti GPU), 149 per reset del pool, 2 per reset degli slot mesh.

**Pool delle copie da target** (cambia anche il percorso normale): una copia di un target ridisegnato (la frame→display,
9 MB a ×3) riusa il range del pool della copia precedente invece di uno nuovo per immagine (riempiva i 96 MB ogni ~10
immagini, e ogni reset è un'attesa del GPU). Immagini presentate identiche su `heavy`, `fb`, `gpu1`, `alias`
(`PS2X_GS_FAST_RT_REUSE=0` = come prima). I tick non rigiocabili per reset del pool scendono da 845 a 149 su 7.000. Le
copie rigiocate vanno in un pool a parte (`m_iPool`, 96 MB), così non corrono con l'immagine successiva.

**Video**: `work/native/shots/interp_144hz.mp4` (1 s a 144 Hz, a sinistra le immagini del gioco a 50/s, a destra
`PES6_INTERP`), `interp_144hz_lento6x.mp4` (la stessa a 24 img/s), `interp_144hz_seq/` (6 immagini consecutive).

**Costo** (headless deterministico, scena leggera vb4500 / pesante vb6000; ms di GPU per immagine):

| | tick emulato | immagine interpolata |
|---|---|---|
| ×1 vb4500 | 3,1 | 3,0 |
| ×2 vb4500 | 4,5 | 4,3 |
| ×3 vb4500 | 7,5 | 7,1 |
| ×3 vb6000 | 13,5 | 7,2 |

Un'immagine interpolata costa circa quanto il disegno del tick (senza store/mirror), quindi il GPU fa il tick più
(Hz/50) immagini.

**Tempo reale** (gioco in tempo reale, immagini offscreen ritmate a 60/120/144 Hz, `PES6_INTERP_OFFSCREEN`; schermo
bloccato: il `CAMetalDisplayLink` si ferma dopo 3–4 drawable se la finestra non è visibile, la prova in finestra resta
da fare; 14 finestre da 5 s in partita; "età" = istante di presentazione − istante di gioco mostrato):

| | img gioco/s (min) | immagini/s mostrate | scartate | GPU/imm. | età |
|---|---|---|---|---|---|
| ×3 senza interp. | 49,9 (47,1) | — | — | — | — |
| ×3 60 Hz (senza limitatore) | 45,4 (29,0) | 57,5 | 4% | 11,0 ms | 27,0 ms |
| ×3 120 Hz (senza limitatore) | 35,8 (14,4) | 77,7 | 35% | 16,5 ms | 30,0 ms |
| ×3 144 Hz (senza limitatore) | 47,8 (20,4) | 106,8 | 26% | 12,2 ms | 21,8 ms |
| ×3 144 Hz, limitatore | 49,9 (46,6) | 71,8 | 50% | 11,6 ms | 20,6 ms |
| ×3 60 Hz, limitatore | 49,8 (46,0) | 42,7 | 29% | 9,3 ms | 24,9 ms |
| ×2 senza interp. | 49,8 (47,2) | — | — | — | — |
| ×2 60 Hz | **50,0 (48,8)** | **60,0** | 0% | 8,7 ms | 24,5 ms |
| ×2 120 Hz | 49,8 (46,2) | 109,2 | 9% | 8,0 ms | 21,0 ms |
| ×2 144 Hz | 49,8 (45,8) | 123,4 | 14% | 7,9 ms | 20,6 ms |
| ×1 144 Hz | **50,0 (49,0)** | **140,8** | 2% | 4,5 ms | 20,6 ms |

(GPU/imm. = durata del command buffer sul GPU, condiviso con l'emulazione: sovrastima.) Limitatore ("il gioco prima"):
se le immagini del gioco arrivano in ritardo (periodo > 21 ms) il ritmo delle immagini intermedie scende (token
bucket); `PES6_INTERP_GOVERNOR=0` lo spegne. Esito: **a ×3 il GPU dell'M3 non ha margine** (il tick emulato occupa già
gran parte dei 20 ms nella fase pesante): l'interpolazione o rallenta il gioco o scende sotto i 60 Hz. **A ×2 60 Hz
pieni senza perdite, a ×2 120/144 Hz ~110–125 immagini/s con il gioco a 50; a ×1 144 Hz pieni.**

**Latenza.** Il disegno è un tick indietro per costruzione: lo stato mostrato ha sempre un tick (20 ms) di età
all'istante di presentazione (misurata 20,6–25 ms; di più a 60 Hz, dove gli istanti cadono meno fitti). Mostrando
invece l'ultimo tick appena pronto (`PES6_INTERP_LAG=0`, stesso percorso, ×2 144 Hz) l'età media è 16,3 ms (da ~7 a ~27
ms secondo la fase): l'interpolazione aggiunge in media **~5 ms** e rende l'età costante. Non misurata la latenza
ingresso→fotone (servirebbe una fotocamera); il ciclo di raylib a 60 Hz senza interpolazione aggiunge in più il
caricamento dell'immagine sulla CPU e fino a 16,7 ms di attesa.

**Prova dal vivo (utente, M28U 144 Hz).** ×2 e ×1 in finestra: a ×1 137–143 Hz mostrati, 97–99% interpolate, quasi
nessuno scarto, GPU 3–5,7 ms per immagine. Problemi trovati e risolti:
- *Finestra nera a ×1*: il ripiego sull'immagine normale prendeva solo l'immagine ×N (composta solo a scala > 1); a ×1
  usa l'immagine nativa (righe da 640: passo di riga nel kernel di uscita).
- *Costo della presentazione* (menu a ×2: 55–115 Hz, WindowServer 58%): coda Metal dedicata alla presentazione (prima
  ogni immagine aspettava in coda dietro il lavoro dell'emulazione; un `MTLSharedEvent` per tick ordina il rigioco
  dopo il suo lavoro), niente `wantsLayer` sulla view GL di raylib e niente disegno/swap di raylib mentre presenta il
  layer (solo eventi a 60 Hz), nessun present se l'immagine non cambia, drawable al massimo 2560 px di lato (il resto
  lo scala il compositore), layer opaco.
- *Flash* ("giocatori in altre posizioni per un millisecondo"): abbinamento sbagliato allo stato precedente. Il corpo
  dei giocatori è un solo modello disegnato 8 volte, le teste sono modelli a parte condivisi; l'ordine dei disegni
  cambia tra un vblank e l'altro (46.809 parti su 2,19 M nella prova live). Ora: un *disegno* di modello (tutte le sue
  parti, finché il modello non cambia o una parte si ripete) si abbina a un disegno del vblank precedente dello stesso
  modello (ombre a parte) per vicinanza dell'ancora (origine del primo osso in spazio vista), poi ogni parte prende lo
  stato della stessa parte. Accettato se ≤2% della profondità, o ≤15% e ≤35% della distanza del secondo candidato,
  o con un solo candidato ≤5% (palla calciata ~2,5%); altrimenti la parte non ha stato precedente. (Un giocatore
  che entrava in vista prendeva lo stato di un vicino, lasciando il vicino con uno sbagliato: vb5516, vb5591.) Un
  ripiego sull'immagine normale mentre a schermo c'è un'immagine intermedia non si mostra più (salterebbe avanti di
  un tick e poi indietro): si tiene l'ultima finché alpha non arriva a 1.
- Verifica offline dei flash: immagini a 144 Hz e un rilevatore di "deviazioni" (blocco 16×16 che cambia da k−1 a k e
  torna a k+1). Due finestre di 3 s a ×2 (vb5500, vb6600): abbinamento per ordine 25 immagini con deviazioni,
  per parte e vicinanza 13, per disegno 8, con le soglie **0** (415 + 402 immagini), anche nella build di gioco.

**×3.** Il crollo a ×3 (gioco fino a 1–5 img/s dopo un minuto) viene da un GPU senza margine: il tick emulato occupa
quasi tutti i 20 ms e ogni immagine in più accumula lavoro in coda e tick tenuti vivi. Rimedio: se le immagini del
gioco arrivano in ritardo (> 22,5 ms) per 2 s l'interpolazione si **sospende** (nessun tick registrato, nessuna
copia, si mostrano le immagini normali) e riprende dopo 5 s in orario. ×3 144 Hz offscreen per 200 s: 109,5 Hz mostrati,
gioco 49,4 img/s (min 38,2), due sospensioni riprese, nessun crollo. Consigliato comunque ×1/×2.

**Da fare.** Parti
dietro l'occhio sul GPU (clip distance); lerp delle ossa con ri-ortonormalizzazione (oggi lineare sulle matrici: a 50
img/s le rotazioni per tick sono piccole); a ×3 servirebbe ridurre il costo del rigioco (es. rigiocare solo le passate
fino alla copia frame→display e comporre il resto dal tick).

### 2.20 Latenza: dal tasto allo schermo (28/11 notte) [F]

**Strumenti.** `PS2X_HEADLESS_FRAME_FROM/_TO` (cattura solo in una finestra di vblank, anche ogni vblank); nel
dispatcher delle scene (0x17A3C0, subito dopo la lettura del pad) l'inizio di ogni frame del gioco
(`gsHwNoteFrameStart`); la fine del disegno di quel frame nel frontend GS; nel presentatore (finestra o ritmatore
offscreen a 144 Hz) l'"età" dell'immagine = istante di presentazione − fine del disegno della sua immagine di gioco.

**Fine del frame del gioco: rilevata al FINISH.** Prima la fine di un'immagine si vedeva solo alla prima draw
dell'immagine successiva (fino a un frame dopo); ora un registro FINISH dopo le draw nel buffer mostrato chiude
l'immagine subito (in partita 6.144 su 6.145 fini dal FINISH). Vale per `PES6_INTERP` e `PES6_LOWLAT`.

**Scomposizione** (×1 e ×2, gioco a 50 img/s, tempo reale, presentazione a 144 Hz):

| Tratto | Misura | Note |
|---|---|---|
| gioco: lettura del pad → menu cambia | 1 vblank | menu (cattura ogni vblank intorno a un tasto, vb2250) |
| gioco: inizio frame (pad) → fine del disegno di quel frame | **20,0 ms** | identico con il thread VU1 spento (19,8): è la pipeline del gioco (la lista del frame n va al GS durante il frame n+1), come su PS2 |
| fine del disegno → schermo, percorso normale (immagine del ciclo finestra) | 24,1 ms a 144 Hz | ultima copia di memoria completata al momento del latch (latch a 60 Hz); nella finestra raylib si aggiungono l'attesa del ciclo a 60 Hz e lo swap GL: stimato ~35–40 ms |
| fine del disegno → schermo, `PES6_LOWLAT=1` | **11,9 ms** (×1), 14,2 ms (×2) | composizione subito alla fine del frame dai target vivi (sulla coda del GPU dopo il suo lavoro), mostrata al refresh successivo |
| fine del disegno → schermo, `PES6_INTERP=1` | 20,8 ms | un tick indietro per costruzione, ma 137 Hz di movimento |
| PS2 originale, per confronto | ~10 ms + scansione TV | il frame va a schermo al vblank dopo il disegno |

**Dal tasto allo schermo** (in partita): ~20 ms del gioco + ~12 ms con `PES6_LOWLAT` (≈32 ms, come la console a meno
della scansione TV), ~41 ms con l'interpolazione, ~55–60 ms col percorso normale della finestra.

**`PES6_LOWLAT=1`** (opt-in, pannello Prestazioni → «Bassa latenza»; con `PES6_INTERP` vale quello): alla fine di
ogni immagine del gioco la composizione del display dai target vivi (`fast_present_hi_t`, come
`PS2X_GS_FAST_PRESENT_TARGET`) in un anello di 3 buffer; il presentatore (stesso layer + `CAMetalDisplayLink` di 2.19,
o il ritmatore offscreen) mostra la più nuova completata, una volta sola. Costo GPU ~0,7 ms per immagine. Immagini
identiche a quelle normali (stessa composizione dei target). Se il display non legge un target vivo intero (alcuni
menu), il presentatore mostra l'immagine normale.

### 2.21 Save state veloci: studio di fattibilità (28/11 notte) [F]

Obiettivo: salvare/ripristinare in memoria lo stato completo dell'emulazione, base comune per run-ahead e rollback
online. Prima di scrivere codice di salvataggio: cosa compone lo stato, cosa vive su stack o thread dell'host, dove si
salva in sicurezza, quanto costa.

**Il punto critico (stack host): risolto dal disegno dello scheduler EE.** I thread del guest non sono thread né
coroutine dell'host: `EeScheduler::run()` è un dispatcher; il codice ricompilato gira finché un'attesa, un'uscita o la
fine della fetta di tempo lancia `EeDispatcherTransfer` (un "longjmp" al dispatcher) e lo stack dell'host si srotola.
Lo stato di un thread è solo dati: `GuestThread` (registri `R5900Context`, priorità, attesa) più le invocazioni
annidate (interrupt, alarm, callback) come contesti salvati. Ciò che resta "in volo" sono `std::function` di completamento
(`EeWaitState::completion`, `resumeCompletion`, `GuestInvocation::onComplete`): copiabili in memoria (bastano per
run-ahead/rollback nello stesso processo), non serializzabili su file. Lo IOP è un interprete R3000A con kernel e
moduli HLE in C++: anche lì stato solo dati, nessun thread host. **Punto sicuro: la cima del ciclo del dispatcher**
(dopo `processPendingEvents()`, nessun codice guest sullo stack), con il worker VU1/GIF svuotato
(`Vif1Async::sync`) e il GS a riposo.

**Thread dell'host** (tutti da fermare o rendere indifferenti al punto sicuro): thread EE (esecutore, è lui che salva),
worker VIF1/VU1 (svuotato con `sync`), GPU (lavoro in coda), presentazione (finestra/display link: legge solo immagini
finite), audio (legge un ring; lo stato SPU2 è nello IOP), headless/pad (applicato dal thread EE in deterministico).

**Inventario dello stato** (ordine di grandezza; ✱ = richiede codice di copia esplicito perché le classi hanno
riferimenti incrociati, mutex o callback):

| Parte | Contenuto | Dimensione | Note |
|---|---|---|---|
| EE RAM, scratchpad | `PS2Memory` | 32 MB + 16 KB | memcpy |
| Contesto EE principale, syscall override, heap guest | `PS2Runtime` | piccolo | ✱ (mutex, mappe) |
| Scheduler EE | thread (9 in partita), semafori (14), event flag, alarm, handler INTC/DMAC, code ready, eventi e scadenze, vsync, ciclo EE | KB | ✱; le scadenze in tempo host vanno rese relative; `std::function` copiate |
| Registri I/O, timer EE, DMA/VIF/GIF in sospeso, path3, TLB | `PS2Memory` | KB | ✱ (mappa, vettori, callback da non copiare) |
| VU0/VU1 | `VU1Interpreter` ×2: registri, memoria dati/codice (4+16 KB, 16+16 KB) | ~50 KB | ✱ |
| IOP | RAM 2 MB + CPU, kernel (thread, semafori), sysmem, timer, intrman, cdvd, rpc, ioman, loadcore, moduli, callback in sospeso, SPU2 | 2 MB + ~16 oggetti | ✱ (16 classi costruite con riferimenti reciproci: copia campo per campo per classe) |
| GS frontend | registri privilegiati, 2 contesti, PRIM, coda vertici, trasferimenti, GIF arbiter | KB | ✱ |
| Memoria locale GS | `m_vram` (+ piani ×N²−1 a scala N: 3 a ×2, 8 a ×3) | 4 MB (+12/32 MB) | i target vivi del renderer vanno prima riscritti in memoria (o copiati sul GPU) |
| Renderer fast | target, cache texture/lean/mesh, pool | GPU | **non salvato**: al ripristino `dropAll()` (si ricostruisce dalla memoria locale, +qualche ms una volta) |
| Livello nativo | entry per seq, cache unpack (validata dai byte), storie per l'interpolazione | — | da azzerare al ripristino |
| HLE host | CD (letture sincrone dall'ISO), memory card (file: una scrittura dopo il punto di salvataggio non si annulla!), pad, audio | — | per rollback: niente scritture di card nella finestra di rollback (o in memoria) |

**Costo misurato** (`PS2X_QUIESCE_TEST=<vb>`, nel dispatcher, partita, 10 campioni):

| | svuota VU1/GIF | target GS → memoria + GPU a riposo | copia EE + SPR + memoria GS |
|---|---|---|---|
| ×1 | ~0 ms | 5–9 ms | 1,4 ms |
| ×3 | 0 (una volta 5,4) ms | 12–17 ms | 1,1–1,7 ms (+~0,7 ms per i piani) |

La copia è economica (memcpy di 38–70 MB: 0,9–1,7 ms); il costo vero è **aspettare il GPU** (a ×3 il frame in volo).
Rimedio progettato: copia della memoria locale e dei target **sul GPU**, accodata in ordine (blit nella stessa coda,
nessuna attesa della CPU), più la copia CPU dello stato EE/IOP (~1,5 ms + oggetti). Stima: salvataggio ~2 ms CPU +
~1 ms GPU; ripristino simile più la ricostruzione delle cache del renderer al frame dopo.

**Fattibilità.** Sì: nessuno stato guest vive su stack host al punto sicuro; il determinismo c'è già
(`PS2X_DETERMINISTIC=1`, `PS2X_STATE_HASH_EVERY` per verificare). Il lavoro è codice di copia esplicito per ~25
componenti (le classi hanno riferimenti, mutex, callback: niente copia di blocco). Stima: EE + memoria + VU ~2 giorni,
IOP ~2 giorni, GS/renderer ~1 giorno, verifica (salva a vbN, avanza K, ripristina, riavanza con gli stessi tasti →
`[statehash]` identico) ~1 giorno. Per il rollback serve anche un ritmo dei vblank svincolato dall'orologio host durante
la risimulazione (l'override del periodo di `PES6_LOAD_TURBO` è già il meccanismo).

#### 2.21.1 Implementazione, copia privata (28/11, 3:30–8:00) [F]

**Integrato il 28/11 mattina come salvataggio rapido opt-in** (sotto, "Salvataggio rapido"). Prima, nella notte:
**stato: funziona, verificato bit per bit; solo nella copia privata** (`work/native/PS2Recomp`, build
`work/ps2runtime-build-native` + `work/harness-build-native`; patch `work/native/savestate-wip.patch`, 34 file contro
`ext`; lato gioco `work/native/savestate-game.patch`: `work/native/rt/pes6_native.cpp` privato e
`recomp/runtime/pes6_images.cpp`, quest'ultimo sotto `__has_include` e quindi inerte con `ext`, verificato
compilandolo nella build integrata). Niente in `ext`, niente nell'app.

**Dove sono arrivato (8:00):** tutti i componenti dell'ordine (framework, EE, VU/VIF/GIF/DMA, IOP, SPU2, GS + renderer)
salvati e ripristinati, verificati bit per bit in menu, partita, nativo, ×3 e attraverso un caricamento. Prossimi
passi: copie GPU per togliere l'attesa (→ run-ahead), tabella funzioni ridotta all'area overlay, serializzazione su
file (descrittori al posto delle `std::function`), integrazione.

**Framework** (`ps2xRuntime/include/runtime/ps2_savestate.h`, `src/lib/Kernel/ps2_savestate.cpp`):
- `ps2SaveState(runtime)` → `Ps2SaveState` = lista di blocchi `{nome, versione, layout, dati}`; `ps2LoadState()` controlla
  prima di toccare qualsiasi cosa che i blocchi siano gli stessi della build (nome, versione, `layout` = somma dei
  `sizeof` dei campi copiati) e rifiuta altrimenti. Versione globale `kPs2SaveStateVersion`.
- Le copie sono oggetti C++ in memoria (niente serializzazione): rimesse negli stessi oggetti, agli stessi indirizzi,
  così riferimenti reciproci e `std::function` di completamento dello scheduler restano validi. Per un file basterebbe
  (de)serializzare gli stessi campi blocco per blocco.
- Accesso ai campi privati: `friend struct Ps2SaveStateAccess` in 6 classi (`PS2Runtime`, `PS2Memory`, `EeScheduler`,
  `GS`, `VU1Interpreter`, `GifArbiter`); i campi copiati sono elencati in macro per classe (un campo nuovo con stato
  guest va aggiunto lì).
- Componenti esterni al runtime: `ps2RegisterSaveStateExtra(nome, versione, save, load)`.
- Hash di verifica: le righe `[statehash]` hanno un quarto hash `more` = memorie dati e registri VU0/VU1, registri
  VIF1/DMA/GS privilegiati, memoria locale GS e contesti, ciclo EE, thread (stato e priorità).

**Blocchi** (ordine di salvataggio):

| Blocco | Contenuto |
|---|---|
| `iop` | tutto lo IOP: `IopEmulator::Impl` copiato e ricostruito in place (`~Impl(); new(dst) Impl(src)`: i riferimenti tra i ~16 sottosistemi restano legati); costruttori di copia aggiunti a `IopMemory` (copia profonda della SPU2) e `IopCdvd`; servizi HLE (`mcserv`, `dbcman`, `libsd`) con `clone()` virtuale (mutex copiabile), route ricostruite. Rifiuta se lo IOP sta eseguendo |
| `gs` | registri del frontend (contesti, PRIM, vertici in coda, trasferimenti, frame skip), memoria locale 4 MB, stato del backend: nuova coppia virtuale `GSRasterBackend::SaveState/LoadState` (CPU: CLUT, trasferimento in corso, buffer local→host; fast: prima `storeAll` + GPU a riposo, al ripristino `dropAll()` di target e texture, piani ×N ricopiati dalla memoria nativa) |
| `memory` | RAM EE 32 MB, scratchpad, RAM IOP lato EE, codice/dati VU0/VU1 (generazioni del codice VU invalidate), registri I/O, VIF0/VIF1/DMA, GS privilegiati (`memcpy`: atomici), TLB, path3, trasferimenti in sospeso, timer EE, cause DMAC completate |
| `runtime` | contesto R5900, exit handler, syscall override, heap guest, stack delle callback, limiti del fast path dei checkpoint |
| `scheduler` | thread (con contesti e invocazioni annidate), semafori, event flag, alarm, handler INTC/DMAC, code, eventi, scadenze (tempo host ribasato di "ora − istante del salvataggio"), vsync, ciclo EE, più i cicli già dati a timer e IOP (globali in `EeScheduler.cpp`) |
| `vu` | i due `VU1Interpreter` interi (pipeline, flag, xgkick), cache di decodifica invalidata |
| `gif` | coda dell'arbitro GIF |
| `pad` | porte/slot del pad HLE, multitap, input scriptato |
| `functable` | tabella di dispatch delle funzioni ricompilate (overlay caricati dopo il salvataggio) |
| `kernel` | client/server SIF RPC, moduli SIF, TLS, cicli dei timer EE non ancora applicati |
| `memcard` | stato HLE della memory card (file aperti per percorso e posizione, ultimo comando/risultato) |
| `sif` | registri SIF (reg/sreg), handler dei comandi SIF, id DMA |
| `pes6_images` (extra) | lista degli overlay attivi del gestore PES6 (`recomp/runtime/pes6_images.cpp`, sotto `__has_include("runtime/ps2_savestate.h")`: inerte con `ext`) |
| `pes6_native` (extra) | sequenza dei tag nativi (finisce nello stream VIF in RAM) e contesto di disegno (`work/native/rt/pes6_native.cpp`) |

**Driver di test**: `PS2X_SNAP_TEST=<N>:<K>[:<giri>]` (nel dispatcher di `EeScheduler::run()`): salva al primo punto
sicuro del vblank N, ripristina a N+K, per `giri` volte (dopo ogni ripristino salva di nuovo lo stato ripristinato,
così il giro dopo verifica anche "salva dopo un ripristino"); stampa i tempi per blocco. Con `PS2X_DETERMINISTIC=1`,
`PS2X_STATE_HASH_EVERY` e lo stesso script dei tasti le righe `[statehash]` di N+1..N+K si ripetono e vanno
confrontate. Script: `snap.sh` nello scratchpad della sessione (usa `work/iop/run.sh`). Aiuti al debug:
`PS2X_WATCH32=<indirizzo>` (una parola di RAM a ogni riga di hash e dopo il ripristino), `PS2X_STATE_DUMP_AT` ora
scrive anche `ee_ram_<vb>_<n>.bin` al secondo passaggio.

**Verifica** (tutte 0 differenze sugli hash ee/spr/iop/more):

| Run | Finestra | Punti ripetuti |
|---|---|---|
| menu, GS soft | vb500 → 600 → 500 | 9 (ogni 10 vb) |
| menu, renderer fast | vb500 → 600, 2 giri | 19 |
| partita, renderer fast | vb4400 → 4700, 2 giri | 60 |
| partita, `PES6_NATIVE=all` | vb4400 → 4700, 2 giri | 60 |
| partita, `PES6_NATIVE=all` | vb4400 → 4600, 4 giri (salva anche dopo ogni ripristino) | 80 |
| partita, `PES6_NATIVE=all`, renderer fast ×3 | vb4400 → 4600, 3 giri | 60 |
| **dal menu alla partita**, `PES6_NATIVE=all` | salva a vb3700 (menu, prima del caricamento), ripristina a vb4500 (partita iniziata): rifà caricamento di `game.ovl`/`enter.ovl`, ingresso, calcio d'inizio agli stessi vblank | 79 |

Senza ripristini la build con i save state arriva allo stesso stato di prima: a vb4400 ee/spr/iop identici alla run
di determinismo del 26/11 (`work/iop/runs/d3_a`); e la run "dal menu alla partita", dopo il ripristino a vb3700,
arriva a vb4400 con gli stessi quattro hash delle run che non hanno mai ripristinato.

Anche in tempo reale e senza determinismo (`PS2X_REALTIME=1`, 3 ripristini vb1800 → vb1500, `PES6_NATIVE=all`) il
gioco riparte senza errori e arriva alla partita; lì gli hash ovviamente non coincidono (il tempo del guest segue
l'orologio host).

**Bug trovati dal test** (ognuno faceva divergere lo stato dopo il ripristino):
1. cicli EE già consegnati a IOP e timer (`g_iopGiven`…): dopo il ripristino lo IOP girava all'infinito;
2. la tabella delle funzioni degli overlay: un overlay caricato dopo il salvataggio restava, il codice ripristinato
   chiamava un indirizzo non più registrato;
3. cicli pendenti dei timer EE (`g_eeTimerPending/Budget` in `ps2_memory.cpp`);
4. stato HLE della memory card;
5. registri SIF (sreg): un contatore incrementato dallo IOP finiva in RAM EE (`0x385980`) e continuava dal valore
   pre-ripristino (trovato con `PS2X_WATCH32`);
6. livello nativo: la sequenza dei tag finisce nella RAM del guest.

**Costo** (partita, `PES6_NATIVE=all`, renderer fast ×1):

| | salvataggio | ripristino |
|---|---|---|
| ×1, primo salvataggio | 15–23 ms, di cui GS 9–17 (target → memoria + attesa del frame in volo sul GPU), RAM 2,8, tabella funzioni 2,6–2,8 | 8–14 ms, di cui GS 5,5–11 (attesa GPU) |
| ×1, a regime (pagine già toccate, GS appena ripristinato) | 1,7–2 ms (RAM 0,9, tabella 0,6, IOP 0,1) | — |
| ×3 | 23 ms (GS 17) | 17–21 ms (GS 15–18, attesa GPU) |
| menu, GS soft | 3 ms | 1,6–3,6 ms |

La parte CPU è ~2 ms come stimato; il resto è **attesa del GPU** (il frame in volo deve finire prima di leggere i
target o di sovrascrivere la memoria locale). Per il run-ahead serve il rimedio già previsto: copie della memoria
locale e dei target sul GPU nella stessa coda, senza attesa della CPU.

**Limiti e cose da fare prima dell'integrazione:**
- in memoria soltanto; per un file servono serializzatori per blocco (le `std::function` di completamento dello
  scheduler non si serializzano: andrebbero sostituite da descrittori);
- la memory card su disco non torna indietro (una scrittura dopo il salvataggio resta);
- audio: SPU2 inclusa nello IOP, ma il ring dell'host non viene svuotato (verificato solo con `PS2X_AUDIO=0`);
- renderer `own`/interpolazione: storie e cache dell'host non azzerate al ripristino (non verificato; solo un
  artefatto visivo di un'immagine, lo stato guest non dipende da loro);
- presentazione: dopo il ripristino la prima immagine è ricostruita dalla memoria locale (target buttati);
- `functable` copia 25 MB: basterebbe l'intervallo degli overlay;
- `PS2X_GS_THREAD` (backend a bande) non implementa `SaveState`: il salvataggio viene rifiutato;
- integrazione: patch nel runtime (`regen_local_patch.sh`), `pes6_native.cpp` dalla copia privata, voce di pannello
  solo quando ci sarà un uso (run-ahead/rollback).

#### 2.21.2 Salvataggio rapido per l'utente (`PS2X_SAVESTATE=1`, integrato il 28/11 mattina) [F]

Opt-in; pannello: Controlli → «Salvataggio rapido (sperimentale)», no di default.
- **F5** salva, **F8** carica; sul controller 1 **Select+L3** salva, **Select+R3** carica. Un solo salvataggio, in
  memoria (si perde chiudendo il gioco).
- I tasti li legge il thread della finestra (`ps2PadHostSample`, `ps2_pad.cpp`) e li passa come richiesta
  (`ps2xSaveStateRequest`); li esegue il thread EE al punto sicuro del dispatcher (`ps2ServeQuickSave`).
- Log: `[savestate] quick save at vbN (x ms)`, `quick load at vbM: back to vbN`, `nothing saved yet`.
- Con il backend GS a bande (`PS2X_GS_THREAD`) il tasto scrive `quick save ignored: not available with the banded GS`
  e non fa nulla.
- Test senza finestra: `PS2X_SAVESTATE_SCRIPT=<vb>:save,<vb>:load,...`, stesso percorso dei tasti.

**Integrazione:**
- I 35 file della copia privata sono in `ext`: i 34 di 2.21.1, più `ps2_pad.cpp` per i tasti.
- `ps2recomp-local.patch` è rigenerata (97 file); local + audio riproducono `ext`.
- Il layer nativo con il blocco `pes6_native` è in `recomp/runtime/pes6_native.cpp`. La guardia `__has_include` di
  `pes6_images.cpp` ora è attiva.
- Build di gioco `work/ps2runtime-build` + `work/harness-build` (ricompilazione completa, ~7 min) e `PES 6.app`.
- Copia di prima dell'integrazione: `work/native/ext_backup_pre_savestate/`.

**Verifiche (build di gioco):**
- **Opzione spenta, uscita del layer nativo identica alla build precedente:** `PES6_NATIVE_OUTHASH` identico,
  213.843 parti.
- **Opzione spenta, immagini identiche:** le immagini presentate della traccia `heavy` (×3, fast) sono identiche.
- **Audio acceso, copia privata:** `PS2X_AUDIO=1` con WAV, salva a vb4400 e carica due volte.
  - Dopo ogni caricamento il suono ripetuto è identico al campione a quello del primo passaggio.
  - Il punto di giunzione non ha salti fuori dal normale: il massimo salto tra campioni vicini è 8035, sotto il
    percentile 99,99 del brano (8660).
  - Sugli altoparlanti la giunzione arriva dopo i ~100 ms già in coda.
- **Audio acceso, build di gioco:** `PS2X_SAVESTATE=1`, `PES6_NATIVE=all`, audio acceso su WAV, script `4300:load` (risposta: nothing saved yet),
  `4400:save`, `4600:load`, `4700:save`, `4800:load`. Risultati:
  - 30 punti di hash ripetuti, 0 differenze;
  - stesso suono ripetuto identico e stessa giunzione pulita;
  - salvataggio 13–26 ms, caricamento 10–15 ms.
- **Backend GS a bande:** con `PS2X_GS_THREAD=1` i due tasti scrivono il messaggio e non fanno nulla.
- **App:** `PES 6.app` ricostruita con `make_app48.py`; il binario coincide con `work/harness-build/pes6_headless` e il
  pannello ha la nuova voce.



Run `attrib1`: tempo reale, renderer fast ×2, `PS2X_VU1_THREAD=1`, VU1 fast, scena 8 + 600 vblank, 250 vblank, 198
immagini disegnate. Valori per immagine. Il tempo VU1 comprende i submit GS che il VU1 genera; il tempo di misura è
incluso. kpx = somma delle aree dei triangoli in unità frontend (ordine di grandezza).

| Oggetto (chiamante) | Modelli | Parti | MSCAL | Primitive | VU1 ms | % VU1 | GS ms | Programmi |
|---|---|---|---|---|---|---|---|---|
| giocatori e arbitri: `0x144470` chiamato fuori da `Pes6Model_Draw` (in `nat1`: `0x17BB70` con 4 modelli e 107 parti, `0x142860` con 12 modelli e 42 parti) | 20 | 190,6 | 592,6 | 5.958 | 8,44 | 55,0 | 1,48 | 10+60+70+90+D0+130+140+150 |
| ombre skinned (`0x17B4F0` → `Pes6Model_DrawSkinned` `0x142E88`): giocatori + 4 della palla | 2 | 53,3 | 106,5 | 1.724 | 4,74 | 30,8 | 0,34 | 130+150 |
| campo, stadio, folla (`0x1826C8`, tipo 6) | 5 | 14,5 | 29,1 | 195 | 1,88 | 12,2 | 0,18 | 10+140 |
| **palla** (`0x17BCEC`) | 1 | 2,4 | 7,3 | 126 | 0,21 | 1,3 | 0,03 | 10+70+D0 |
| non attribuito (2D, upload, setup di modello) | | | 5,8 | 213 | 0,09 | 0,6 | 0,29 | |
| **totale** | | | | 8.218 | 15,35 | | 2,30 | |

Note:
- Le ombre sono il modello stesso proiettato a terra (le 4 luci dello stadio): `tme=0`, ABE, `TEST=0x31000`. Le
  primitive di ombra della palla hanno lo stesso numero di triangoli della palla, 65/76/15.
- Giocatori: la riga "0 0" di `attrib1` (chiamante non visto) è stata attribuita nella run `nat1`, con gli hook su
  `0x1428B0`/`0x143410` e il chiamante esterno registrato. Escono due chiamanti:
  - `0x17BB70`: 4 modelli, 107,5 parti, 33,6% del VU1;
  - `0x142860`: 12 modelli, 42 parti, 19,8%. Sono probabilmente teste e volti: 12 modelli diversi, molte primitive
    per parte [I].
- Run `nat1` (palla nativa + attribuzione): VU1 13,4 ms per immagine, contro 15,4 di `attrib1`. Le due run sono
  diverse e il carico della macchina varia, quindi conta solo la riga della palla: 0 MSCAL, 0 ms. Le sue primitive
  finiscono nel secchio "other", perché vengono iniettate al tag di fine.
- I dati di alto livello stanno in punti noti:
  - vertici nel blocco dati della parte (`part+part[8]`);
  - matrici: argomento a2 di `Pes6Model_Draw`, palette ossa `part instance +0x1C`, camera `0x3FB230`;
  - luci in `*(0x3E9808)+0x400`;
  - costanti di proiezione, nebbia e guard band in `0x4FDFD0…0x4FE020`;
  - materiale/texture nel blocco di `0x143EA0` (TEX0 calcolato da `Pes6TexCache_Bind`).

### 3.1 Il nostro renderer, fase 1: i giocatori (design, 27/11 notte)

Obiettivo (decisione dell'utente): giocatori più belli, non identici al bit. Opt-in `PES6_RENDERER=own:players`
(richiede `PES6_NATIVE_SKIN` e `PES6_NATIVE_GPU=all`); il resto resta GS emulato.

**Dove stanno i giocatori nell'immagine** (log degli abbinamenti, vb5591, ordine dei disegni di un'immagine):
stadio (5 modelli) → tutte le ombre (40 dei giocatori, 4 della palla) → altro stadio → **i giocatori, in un blocco
contiguo** (corpo `01b34120` ×N, ciascuno seguito dalla sua testa, modelli a parte condivisi tra più giocatori) →
palla → un ultimo modello dello stadio → HUD/2D → copia frame→display. Le ombre sono già sul prato prima dei giocatori;
dopo il blocco vengono solo palla, un modello e il 2D.

**Cosa c'è già.** Le parti dei giocatori sono trasformate sul GPU (`native_skin`, §2.18) e disegnate dal percorso
lean: texture già convertite una volta in RGBA8 e residenti (`m_leanTex`, chiave generazione del decode + TEX0 + CLUT,
invalidate quando cambia il decode, cioè su upload nelle pagine della texture), pipeline GS emulata nello shader
(`lean_fs`: combine TFX, alpha test, Z emulato su un attachment R32 con framebuffer fetch, blend GS) sul target in
formato GS. La luce è per vertice (blocco luci del gioco, 3 direzionali + ambiente) con il colore troncato a 8 bit.

**Tre modi di far convivere il nostro disegno con il resto GS:**

| | come | pro | contro |
|---|---|---|---|
| A. sul posto | stesso punto nell'ordine, stesso target GS e Z emulato, shader nostro al posto di `lean_fs` per le parti dei giocatori | ordine e profondità coerenti gratis; nessuna conversione; piccolo | niente MSAA né depth hardware (il target è R32 in formato GS) |
| B. passata separata composta | all'inizio del blocco: Z GS → depth hardware (Depth32F, MSAA ×4); i giocatori in un target RGBA16F MSAA con depth hardware; risolto e composto nel target GS; la loro Z riscritta nello Z GS per palla/rete che vengono dopo | MSAA sui contorni, depth hardware, formati moderni; libero per luce e materiali | conversioni (Z GS ↔ depth, colore), blend GS dei giocatori da rifare; il blocco deve essere contiguo (lo è) |
| C. tutto nostro | anche il resto della scena | — | non è la fase 1 |

**Scelta: A ora (fase 1a), B dopo (fase 1b).** A dà già il grosso del "bello" (luce per pixel, filtro delle texture)
senza toccare l'ordine; B aggiunge antialiasing e depth hardware ed è una passata separata da validare a parte.

**Fase 1a, cosa cambia per una parte illuminata (tipi 2/3, non ombra):**
1. `native_skin` scrive anche la normale in spazio vista per vertice (nei padding del `LeanVertex`, nessun byte in più).
2. Nuovo fragment shader `own_fs`: luce **per pixel** con la stessa formula del gioco (blocco luci della parte, legato
   per draw a `SkinConsts`), in virgola mobile senza troncamenti a 8 bit; texture con **mipmap** (generate una volta
   per texture residente) e filtro **trilineare + anisotropico ×8** nel modo di wrap del gioco; poi la stessa pipeline
   GS di `lean_fs` (combine TFX, alpha test, Z, blend) così il resto dell'immagine non se ne accorge.
3. Le texture mipmappate: copia della texture lean con mipmap, generata con un blit quando la texture nasce/cambia
   (stessa chiave della cache lean).
4. Confronto: a occhio e PSNR contro `own` spento (aspettato più basso: l'obiettivo è il bello).

**Fase 1a fatta (copia privata, 27/11 notte, non integrata).** `PES6_RENDERER=own[:players]`: `native_skin` scrive la
normale (spazio vista) nei padding del `LeanVertex` per le parti illuminate; i loro draw usano `own_vs`/`own_fs`
(`gs_fast_own.inl`): luce del gioco per pixel con la normale interpolata e rinormalizzata, colore in virgola mobile,
TFX del GS in virgola mobile, texture da una copia **mipmappata** della texture lean (`Op::MipGen`: blit del livello 0
+ `generateMipmaps`, quando la texture lean nasce) campionata **trilineare + anisotropico ×8**; poi la coda di
`lean_fs` identica (scissor, alpha test, Z emulato, blend GS). Le costanti della parte sono legate per draw
(`SkinConsts` all'indice 11). Anche il rigioco dell'interpolazione usa il nostro shader. Ombre e stadio restano come prima; la palla è una
parte illuminata e passa anch'essa dal nostro shader. A ×3, vb5500: ~26k pixel diversi (44 dB), solo sui
giocatori e la palla; a occhio pieghe e sfumature più morbide. Costo: da misurare a macchina alimentata (stanotte il
Mac era a batteria e andava in sleep: bench falsati).

**Costo 1a** (bench ×3 vb4400–4900, real time, 2 coppie, alimentato): Mcicli/vblank 32,9/32,1 → 34,5/34,2 (+5%),
energia 20,0/19,1 → 20,5/20,1 mJ/vblank (+3%); 50 img/s in tutte.

**Fase 1b fatta** (`PES6_RENDERER=own:players:msaa`, 28/11 notte), come progettato sotto, con due correzioni trovate
a occhio: test e scrittura Z **per draw dallo stato GS** (ZTST, ZMSK: i capelli sono disegnati senza scrivere Z; con
la scrittura sempre accesa sparivano le facce) e blend **(Cs−Cd)·As+Cd** del GS per i draw con ABE (pipeline con
blend, alpha in uscita As/128); depth = Z intero del GS (floor) / 2^24 (Z24) o 2^16 (Z16), così le superfici
sovrapposte con GEQUAL risolvono come sul GS. Contorni dei giocatori antialiasati (MSAA ×4), facce e capelli corretti;
differenze contro off 24–31k pixel (42–44 dB), solo sui giocatori; primo piano dell'esultanza visibilmente più
pulito. Costo (stesso bench): Mcicli 31,9/31,8 → 34,6/33,9 (+7%), energia 18,9/18,6 → 21,0/19,6 mJ/vblank (+5…11%);
50 img/s. Limite: le immagini rigiocate dall'interpolazione usano 1a sul posto (senza MSAA).

**Integrati 1a e 1b il 28/11 notte** in ext (patch locale 85 file: `gs_fast_own.inl`, `gs_fast_own_class.inl`), build
di gioco e `PES 6.app`; pannello: Prestazioni → «Giocatori ridisegnati (sperimentale)»: No / Sì / Sì + antialiasing
(`play.sh` e l'app accendono SKIN=all e GPU=all). A renderer spento `PES6_NATIVE_OUTHASH` e immagini presentate di
`heavy` identiche; con `own:players:msaa` la build di gioco dà le stesse immagini della copia privata.

**Dopo l'integrazione (28/11 notte, copia privata):**
- *1b nel rigioco dell'interpolazione*: le immagini intermedie usano la stessa passata MSAA (`ownMsaaRun` con le op e
  gli stati del tick e un secondo set di texture di risoluzione per l'altra coda): tick rigiocato ad alpha 1 identico
  all'originale (39/39), 0 flash.
- *Ombre nella passata MSAA* (`...:shadows`): le ombre dei giocatori e della palla (stato GS: ABE 0x44, ZTST always,
  niente texture) diventano draw nostri con il colore per vertice, in un blocco contiguo (40+4 draw) → seconda passata
  MSAA: bordi delle ombre antialiasati; le sovrapposizioni si scuriscono come sul GS (stessa formula di blend).
  Costo: +3% Mcicli, +5% energia su 1b.
- *Texture pack* (`PES6_TEX_DUMP=<dir>` / `PES6_TEX_REPLACE=<dir>`, per le texture dei draw nostri): chiave = hash
  FNV-1a calcolato sulla CPU dai texel esatti della texture in memoria locale (`ReadVram` texel per texel, solo quando
  la texture è nuova), dalla parte di palette usabile (16 o 256 voci) e da TEXA: stabile (63 texture = 63 nomi in una
  partita; l'hash delle pagine intere no: pagine condivise con altri dati). Dump: PNG RGBA dei texel decodificati (letti
  dal GPU, alpha come il gioco: 128 = opaco). Sostituzione: `<hash>.png` di qualsiasi dimensione, mipmap generate,
  usata subito (verificata con una texture della pelle ricolorata e raddoppiata). Base per texture HD (anche AI).

- *Prato e stadio* (`...:stadium`): le parti unlit (tipi 6/1) disegnate sul posto con `own_fs` (colore per vertice,
  nessuna luce) per avere la texture mipmappata trilineare/anisotropica: il prato lontano non sfarfalla più, cartelloni
  più puliti (`ownMs` = falso: niente passata MSAA, l'ordine resta quello del GS). Costo: +3% Mcicli, +2,5% energia.
- *Texture pack, regole*: dump e sostituzioni sono asset del gioco: solo sotto `work/` (ignorata da git; es.
  `work/native/texpack/dump`, `work/native/texpack/x4`), mai nel repo, mai pubblicati.
- *Prova di upscaling locale* (Real-ESRGAN ncnn x4plus, `~/Projects/video-restore/image-upscale`, niente servizi
  esterni; RGB col modello, alpha bicubico): pelle, kit e prato ×4. Kit e pelle: pieghe e bordi più netti, buono.
  Prato: il modello fotografico toglie la grana dell'erba → piatto, peggio dell'originale filtrato. Per il prato serve
  un modello/trattamento che conservi il rumore (o lasciarlo all'originale con mip). Before/after in
  `work/native/shots/texpack_x4_*.png`.

- *Verifica a occhio ampia* (×3, tutto acceso `own:players:msaa:shadows:stadium`, run deterministica fino a vb9450,
  un'immagine ogni 50 vblank, 189 coppie contro off): menu (sfondo 3D con mip), calcio d'inizio, azione, porta con la
  rete in primo piano, esultanza in primo piano, replay: nessun artefatto (le coppie con molte differenze sono fasi
  diverse dello stesso istante, non errori). Screenshot prima/dopo in `work/native/shots/renderer_*.png`.

- *Tutto insieme dal vivo* (×2, `PES6_INTERP=1` a 144 Hz offscreen, build di gioco): con il renderer
  `own:players:msaa:shadows:stadium` 137,7 Hz mostrati, 97% interpolate, gioco 49,9 img/s (min 48,5); senza
  renderer 135,1 Hz, gioco 50,0 (min 48,9): nessun costo misurabile del renderer a ×2.

**Fase 1b (progetto, fatto come sopra).** All'inizio del blocco dei giocatori (prima draw `own` dopo draw non `own` sullo stesso
target), nella codifica del submit:
1. chiusa la passata GS; Z GS del target → depth `Depth32Float` MSAA ×4 con un triangolo a schermo intero che scrive
   `[[depth(any)]] = zGS / 2^24` (Z24) su tutti i campioni; colore MSAA RGBA8 azzerato;
2. i draw del blocco con `own_ms_fs`: stesso colore di `own_fs`, depth hardware (`less`, valore = z / 2^24 dalla
   stessa interpolazione lineare in schermo), alpha test con `discard`, alpha in uscita come copertura;
3. risoluzione MSAA (colore medio + copertura; depth: minimo per pixel con un kernel);
4. composizione nel target GS: dove la copertura > 0, colore del giocatore sopra il pixel GS (spacchettato,
   miscelato con la copertura, reimpacchettato nel formato del frame); Z GS riscritto con la depth risolta dove la
   copertura ≥ 0,5, così palla, rete e 2D che vengono dopo lo vedono;
5. la passata GS riprende per il resto.
Rischi: i draw del blocco che usano il blend GS con il frame (capelli, ombre sul corpo?) vanno rifatti come blend
nostro dentro la passata; il blocco deve restare contiguo (lo è nei log di vb5591); costo di conversione depth/
composizione ~2 passate a schermo intero per immagine. Guadagno: contorni dei giocatori antialiasati e depth vera.

### 3.2 Fase C: tutta la scena 3D nel nostro passaggio (`...:scene`, 28/11 mattina) [F]

**Cosa fa.** `PES6_RENDERER=own:players:msaa:scene[:grain]` (`scene` accende anche `shadows` e `stadium`): ogni draw
nostro della scena (prato, stadio, pubblico, cartelloni, ombre, giocatori, palla) va in un passaggio MSAA ×4 **seminato**
con il target GS.
- **Semina:** a inizio corsa, un triangolo a schermo intero copia colore e Z del target nei campioni (`own_seed_fs`:
  spacchetta 32/24/16 bit, Z24/Z16 / 2^n).
- **Draw:** ogni draw con test e scrittura Z dallo stato GS. Il blend GS è calcolato **leggendo l'attachment** (framebuffer
  fetch: tutte le formule A/B/C/D/FIX, PABE, FBA) contro quello che c'è davvero sotto. Così si possono mettere nel
  passaggio anche i draw semitrasparenti dello stadio (sono quasi tutti con ABE).
- **Ricomposizione:** risoluzione MSAA (colore medio, depth max) e riscrittura di colore e Z **ovunque**
  (`own_scene_comp_fs`). I pixel non toccati fanno andata e ritorno esatta per 32/24/16 bit e Z24/Z16.
- **Cosa resta sul posto** (`ownSceneOk`): `FBMSK` ≠ 0, DATE, test alfa con AFAIL ≠ KEEP (2 draw dello stadio per
  immagine), Z32.
- **Composizione:** resta nel target GS, come chiesto.

**Sequenza di un'immagine di partita** (`PES6_OWN_OPLOG=<n>`: una lettera per draw; M = nostro nel passaggio MSAA, S =
nostro sul posto, L = draw GS, minuscola = blend):
- submit 1: `L !s !s s×16 L m×32 L s×6 m×111`;
- submit 2: `m×82 s s L L L | L`.

Le `L` sono tutti draw GS non nativi: cielo/sfondo, 2 draw tra i blocchi, il 2D e la copia sul display. Ne vengono
**4 corse MSAA per immagine**, ognuna con semina e ricomposizione (2 passaggi a schermo intero).

**Grana dell'erba** (`:grain[=k]`, default 0,35).
- **Dove:** dove una texture non illuminata e verde è ingrandita (meno di un texel per pixel, cioè a ×2/×3 vicino alla
  telecamera).
- **Cosa:** si riaggiunge la struttura fine della texture stessa a frequenza più alta (strato di dettaglio = campione a
  uv×2,71 meno il suo mip +3, peso k×(1 − texel/pixel)).
- **Perché:** nessun dato nuovo, la grana resta quella del gioco; il prato non diventa una sfocatura liscia (era il
  difetto dell'upscaling AI, che la appiattiva). Non tocca i draw non verdi né il prato lontano (dove i mip fanno già
  bene).
- **Prima/dopo:** `work/native/shots/sceneC_*.png`.

**Costo** (bench vb4400–4900, 2 coppie alternate, Mac alimentato; tutti a 50 img/s):

| | `...:shadows:stadium` (prima) | `...:scene` |
|---|---|---|
| ×1, mJ/vblank | 16,85 / 15,86 | 15,91 / 15,79 |
| ×1, Mcicli/vblank | 32,7 / 31,1 | 31,0 / 30,9 |
| ×2, mJ/vblank | 16,37 / 16,83 | 16,60 / 17,19 |
| ×2, Mcicli/vblank | 32,4 / 32,6 | 32,4 / 33,1 |

Differenza dentro il rumore a ×1, circa +2% a ×2. **Dal vivo** (tempo reale, `PES6_INTERP` a 144 Hz fuori schermo, partita):

| | Hz mostrati | GPU per immagine | interpolate |
|---|---|---|---|
| ×2, `stadium` | 137,6 | 4,50 ms | 97% |
| ×2, `scene:grain`, primo tentativo (tutti i blend con lettura dell'attachment) | 102,9 | 11,45 ms | 96%; l'interpolazione si sospende a tratti |
| ×2, `scene:grain`, finale (blend 0x44 in hardware) | **138,7** | **4,29 ms** | 97% |
| ×1, `stadium` | 133,7 | 4,52 ms | 96% |
| ×1, `scene:grain` (primo tentativo) | 136,9 | 4,16 ms | 98% |

- **Perché il primo tentativo costava:** leggere il colore dall'attachment in un passaggio MSAA fa girare lo shader per
  campione. Il prato e quasi tutto lo stadio hanno il blend acceso (ALPHA 0x44), quindi era 4× il lavoro dei frammenti
  sui draw più grandi.
- **Correzione:** il blend usuale (Cs−Cd)·As+Cd si fa in hardware con **dual source**. L'indice 1 porta As/128 (1 dove
  PABE lo spegne); l'indice 0 porta il colore e l'alfa che il GS salva. La lettura dell'attachment resta per le altre
  formule (`PES6_SCENE_FETCHALL=1` la forza per tutte, per confronto).

**Verifiche.**
- Interpolazione con `scene:grain` a ×2: 0 flash su 402 immagini (`flash.py`).
- Opzione spenta: `PES6_NATIVE_OUTHASH` identico (213.843 parti) e immagini di `heavy` ×3 identiche.

**Integrata il 28/11 mattina.**
- In ext: `gs_fast_metal.mm`, `gs_fast_own.inl`, `gs_fast_own_class.inl`; patch locale 97 file, `--check` passa.
- Build di gioco e `PES 6.app` ricostruite; il binario coincide con `harness-build`.
- Pannello: Prestazioni → «Giocatori ridisegnati» → nuova scelta «Tutta la scena + antialiasing»
  (`own:players:msaa:scene:grain`).
- Nella build di gioco, a opzione spenta, `OUTHASH` e `heavy` sono identici alla build precedente.
- L'immagine `scene:grain` differisce dalla prima versione privata (blend con lettura dell'attachment) di al massimo 9
  livelli, per l'aritmetica in virgola mobile del blend hardware.

### 3.3 Progetto: la composizione finale tutta nostra (28/11, non implementato) [I]

**Oggi.**
- La tela è il target GS (formato GS, risoluzione interna ×N).
- I nostri passaggi sono corse MSAA ricomposte nel target.
- Il 2D è disegnato dall'emulazione GS.
- L'immagine mostrata è la lettura del display GS (PCRTC) dalla memoria locale.

**Obiettivo.** Un grafo di passaggi nostro, a risoluzione libera (quella della finestra), senza target GS in partita. Il
renderer PS2 (esatto o fast) resta come opzione «originale esatto».

1. **Scena 3D** in un target nostro RGBA16F MSAA ×4 con depth vera, alla risoluzione d'uscita.
   - *Nativi:* i draw nativi (oggi `M`/`S`) si disegnano già dai record del layer nativo (vertici da `native_skin`, costanti,
     texture lean/mip); cambia solo il target.
   - *Draw GS rimasti:* cielo, rete?, effetti; da inventariare con `PES6_OWN_OPLOG`. Si **rigiocano** nel nostro target con
     la stessa semantica del passaggio `scene`: primitive già in coordinate schermo GS, scalate; blend GS letto
     dall'attachment; Z GS → depth. Un oggetto alla volta si sostituiscono con draw nativi.
   - *Feedback:* quello che il gioco legge dalla memoria locale (render-to-texture, copia frame→display, letture della CPU)
     va inventariato prima. In partita è attesa solo la copia sul display, da sostituire con il nostro present.
2. **Telecamera.** All'inizio si usano i vertici già proiettati dal gioco (indipendenza dalla risoluzione per scala). Poi
   proiezione nostra dalle matrici del modulo camera (`0x3FB230`…, `GAME_INTERNALS.md` §4), per il 16:9 vero: più campo
   visivo ai lati, con il problema del culling del gioco da verificare.
3. **2D/HUD dalle liste di disegno.**
   - *Cattura:* hook su `Pes6DrawList_Render` `0x1EC140` (4 layer a `0x52B170`) con registro degli item e del loro
     chiamante. I pacchetti GIF del 2D (PATH2 DIRECT) si decodificano in quad testurizzati in coordinate GS.
   - *Disegno:* in un passaggio UI nostro alla risoluzione d'uscita, glifi e icone filtrati bene, texture decodificate una
     volta e sostituibili dal texture pack.
   - *Ancoraggi* per lato e angolo (orologio, punteggio, radar, nomi), per il 16:9 e l'HUD indipendente.
4. **Composizione e uscita.**
   - Scena risolta + UI → tonemap e nitidezza → present diretto nel drawable, senza memoria locale né PCRTC.
   - L'interpolazione (§2.19) registra già le op del tick: il rigioco va spostato nel nuovo target. Il 2D resta al tick N,
     come oggi.
5. **Commutazione.** Per scena: partita (8) nostra, il resto (menu, caricamenti, filmati) sul percorso GS. Alla prima
   immagine dopo il cambio, il target nostro si inizializza dalla lettura del display GS (nessun buco). Opt-in
   `own:...:final`.
6. **Verifiche.**
   - HUD a ×1 contro il GS (differenza solo da filtro).
   - Scena contro `scene` (PSNR alto, differenze solo dove cambia la risoluzione).
   - 0 flash con l'interpolazione.
   - Costo per immagine a ×2/×3 e a 4K.

**Rischi.**
- Draw GS che dipendono da contenuti della memoria locale fuori dal frame (riflessi, effetti dei replay).
- La rete della porta (oggi nativa? da verificare).
- Didascalie e menu in partita (pausa) che mescolano 2D e 3D.
- Il culling del gioco al 16:9.

**Ordine proposto:**
1. inventario dei draw GS in partita e delle letture della memoria locale;
2. target nostro con i nativi e il rigioco degli altri;
3. present diretto;
4. HUD dalle liste;
5. 16:9.

### 3.4 Inventario della partita e primo pezzo: immagine a 32 bit (`PES6_PRESENT_FRAME=1`, 28/11) [F]

**Inventario** (`PES6_OWN_OPLOG=<n>`: per 12 submit dall'n-esimo, la sequenza dei draw, i tipi di op e per ogni draw non
nativo stati, texture e riquadro; `PS2X_GS_FASTSTATS=1`: store per motivo).
- **Letture della memoria locale da parte della CPU in partita: nessuna.** Gli store per cpuRead, cpuWrite, texture e
  overlap sono tutti 0 per tutta la run.
- **Render-to-texture:** uno solo per immagine, la copia finale.
- **Draw GS non nativi in un'immagine di partita.** Tutti triangoli o sprite (via lean), blend 0x44, ZTST always (nessun
  test Z):
  1. pulizia a schermo intero, senza texture (96 vertici);
  2. 2–4 quad testurizzati di sfondo nella scena: cielo, fasce di pubblico/stadio; dipendono dall'inquadratura (es.
     tbp 0x2b20 256×256, 0x2060, 0x2ce0, 0x2080);
  3. **HUD:**
     - pannello in basso (48,410–464,481, 150 vertici, tbp 0x3ba0 256×256);
     - icone (0x2a40/0x2a60);
     - cifre (texture 16×16 a 0x2000–0x20a0) e testo (font 128×128 a 0x20a0);
     - cursore del giocatore (0x3b60, 0x3ba0);
     - radar;
  4. **copia sul display:** 96 vertici a schermo intero dal frame a bp 0 (CT32, 512×512) al buffer mostrato a bp 0x1000
     in **CT16S**, colore 128/128/128/128, uv 1:1.
- **Presentazione** (`PS2X_GS_DISPLOG`): PMODE 0x7F23, **i due circuiti sullo stesso buffer a 16 bit**, DISPLAY1/2 con
  una riga di differenza, ALP 0x7F: il classico filtro antisfarfallio, una sfocatura verticale di mezza riga.
- **Conseguenza:**
  - l'immagine che si vede è quantizzata a 5:5:5 senza dithering (il renderer fast non lo riproduce), quindi banding;
  - è sfocata in verticale;
  - per il §3.3 l'unico ostacolo dentro la partita è questa copia; tutto il resto è disegno diretto nel frame.

**Primo pezzo: l'immagine a 32 bit** (opt-in `PES6_PRESENT_FRAME=1`; pannello: Prestazioni → «Immagine a 32 bit, senza
filtro antisfarfallio»).
- **Riconoscimento** (frontend GS, `gs_frontend.cpp`): per ogni draw nel buffer mostrato si verifica se è una copia
  piena e opaca: texture da un altro buffer, tutti i vertici 0x80. Si somma l'area coperta.
- **Alla fine dell'immagine** (FINISH dopo i draw nel buffer mostrato), se la copia di quell'immagine copre almeno il 90%
  e non c'è stato altro:
  - la richiesta di presentazione usa un solo circuito (EN1);
  - la "sorgente preferita" è il frame a 32 bit (il meccanismo esistente dei presenter, che accetta anche FBP 0).
- Vale per tutti i percorsi che presentano a fine immagine: interpolazione e bassa latenza. Senza questi, la
  presentazione all'ora dell'host non è toccata: lì il frame può essere a metà del disegno successivo.
- **Effetto** (×2, `PES6_INTERP`, stessa run):
  - colori distinti per immagine da ~18–19k a ~30–36k (i gradini spariscono);
  - immagine più nitida in verticale (nessun filtro);
  - luminosità media +1,5 livelli (il troncamento a 5 bit scuriva);
  - le immagini interpolate restano rigiocabili (0 "display not drawn"), 0 flash su 163.
- **Prima/dopo:** `work/native/shots/present32_*.png`.
- **Integrato il 28/11 in mattinata.**
  - In ext: `gs_frontend.cpp`/`.h` e `gs_fast_metal.mm` (log dell'inventario); patch locale 97 file, `--check` passa.
  - Build di gioco e `PES 6.app` ricostruite; il binario coincide con `harness-build`.
  - Opzione spenta: `PES6_NATIVE_OUTHASH` e `heavy` identici.
  - Opzione accesa: immagini identiche a quelle della copia privata, 0 flash.
- **Limiti:**
  - è specifico di PES6 (copia 1:1 piena e opaca);
  - mezza riga di spostamento verticale rispetto al filtro (la finestra resta quella del circuito 1);
  - menu e prepartita: stessa logica, vale dove la copia c'è ed è identica.

### 3.5 Pezzo 1 del §3.3: HUD nitido (texture HD per i draw 2D, 28/11) [F]

**Cosa c'era.**
- L'HUD sono draw GS lean (triangoli) dopo l'ultima parte nativa dell'immagine e prima della copia sul display.
- Le texture sono piccole: font e cifre 128×128 e 16×16, strisce di nomi 64–256×16, pannello 256×256, radar, icone.
- A ×2/×3 sono ingrandite con filtro bilineare: testo morbido e scalettato.

**Cosa fa.**
- Il texture pack (`PES6_TEX_DUMP=<dir>` / `PES6_TEX_REPLACE=<dir>`, §3.1) vale anche per i draw GS lean, non solo per
  i nostri.
  - Chiave: lo stesso hash dei texel esatti.
  - Un rimpiazzo si campiona con filtro lineare. Senza rimpiazzo il draw resta identico: sua texture, suo sampler.
- Nel dump, `hud.txt` elenca le texture dei draw dopo l'ultima parte nativa dell'immagine e prima della copia sul display.
- `work/native/texpack/tools/hud_upscale.sh <dump> <out>`:
  - scarta le texture fotografiche (stadio, prato, fasce);
  - tiene quelle "da interfaccia": almeno il 15% di texel trasparenti, o alte al massimo 16 (strisce di testo);
  - le ingrandisce ×4 con Real-ESRGAN anime in locale, **alfa compreso**: le forme dei glifi stanno nell'alfa, che passa
    dal modello come immagine grigia.
  - Una partita: 47 texture HUD elencate, 40 tenute, ×4 in ~4 s.
- **Uso:** `PES6_TEX_REPLACE=work/native/texpack/hud_x4`. Gli asset restano in `work/`, mai nel repo.

**Effetto** (×3, vb5550, `work/native/shots/hud_x4_*_before_after.png`): orologio, punteggio, nomi, ruoli (CB/CMF) e
radar nitidi. Le linee del radar escono un po' più spesse (effetto del modello).

**Verifiche.**
- Senza le variabili del pack, `OUTHASH` e `heavy` sono identici.
- La build di gioco dà la stessa immagine della copia privata.
- Integrato (ext, build, `PES 6.app`).

**Limite.** L'HUD è ancora disegnato nel target GS: è nitido perché la texture è HD e il target è ×N. Il disegno alla
risoluzione d'uscita viene con il target nostro (pezzo 3).

### 3.6 Pezzo 2 del §3.3: i draw GS della scena nel passaggio MSAA (28/11) [F]

**Cosa fa** (con `...:scene`, attivo di default; `PES6_SCENE_LEAN=0` lo spegne).
- I draw GS non nativi che cadono **tra due draw del passaggio** nello stesso submit e target (quad di sfondo: fasce di
  pubblico, cielo, cartelloni non nativi) entrano nella corsa MSAA invece di spezzarla.
- Vertici dal buffer lean, nessuna costante di parte, normale nulla: niente luce.
- Stessa semantica GS dei draw della scena, più lo **scissor GS** aggiunto allo shader della scena: i quad escono dal
  frame.
- Esclusi:
  - i draw con stati diversi dentro lo stesso draw (test, Z, blend, frame);
  - quelli che `ownSceneOk` non riproduce;
  - quelli prima del primo o dopo l'ultimo draw nostro: la pulizia, i 10 draw AFAIL dello stadio, l'HUD. Una corsa per
    loro soli costerebbe due passaggi a schermo intero in più.
- Primo tentativo, scartato: tutti i draw GS prima dell'ultimo nostro. Creava una corsa in più a inizio immagine
  (pulizia da sola) e costava GPU.

**Misure** (run deterministica, stesso intervallo di partita, ×2):
- passaggi di render per submit **10,73 → 7,73 (−28%)**: le corse per immagine scendono, per esempio `m | LL | m×113`
  diventa una sola corsa;
- immagine con il pezzo contro senza (vb6100, ×3): 66k pixel diversi, nessuno oltre 24 livelli (bordi dei quad
  antialiasati);
- 0 flash con l'interpolazione (402 immagini).
- Le misure dal vivo a 144 Hz di questa mattina sono rumorose: altro lavoro sul Mac. In quattro prove alternate,
  108,8 / 135,4 Hz senza il pezzo e 135,6 / 118,0 Hz con, nessuna tendenza; il conteggio dei passaggi è la misura
  affidabile.

**Integrato.**
- In ext: `gs_fast_metal.mm`, `gs_fast_own.inl`, `gs_fast_own_class.inl`, `gs_fast_interp.inl` (il rigioco
  dell'interpolazione raggruppa gli stessi draw).
- Build di gioco e `PES 6.app` ricostruite; il binario coincide con `harness-build`.
- A renderer spento `OUTHASH` e `heavy` identici; immagine identica alla copia privata.

### 3.7 Pezzo 3 del §3.3, primo passo: l'immagine d'uscita composta da noi (`PES6_FINAL=1`, 28/11) [F]

**Cosa fa.** Vale con `PES6_INTERP` o `PES6_LOWLAT`, cioè con il presenter che disegna ogni immagine d'uscita.
- **HUD fuori dal target GS.** I draw GS dopo l'ultima parte nativa dell'immagine, fino alla copia sul display, vengono
  tolti dal target GS (anche nel rigioco dell'interpolazione). Per ogni immagine se ne registrano vertici e stati; le
  texture si copiano sul GPU, perché la texture lean può essere riusata prima che l'immagine d'uscita sia disegnata. I
  rimpiazzi del texture pack restano come sono.
- **Pubblicazione** alla copia sul display dell'immagine.
- **Scena.** Il presenter scala l'immagine del gioco con un filtro **bicubico Catmull-Rom** (`interp_out_cubic`) invece
  del bilineare. Con `PES6_PRESENT_FRAME`, è il frame a 32 bit senza filtro antisfarfallio.
- **HUD alla risoluzione d'uscita.** Disegnato sopra (`hud_vs`/`hud_fs`: TFX, test alfa, blend As/128), con il viewport
  del rettangolo dell'immagine. A una finestra 2560×1440 testo e icone sono disegnati a 1440 righe, non scalati dal ×N;
  con il pack `hud_x4` sono nitidi.
- **Fuori partita** (nessuna parte nativa nell'immagine) nulla cambia: menu e caricamenti restano disegnati dal GS.
- **Prova:** `PES6_FINAL_DUMP=<dir>` (PNG a mezza risoluzione, al massimo 10 per run; `PES6_FINAL_DUMP_VB`,
  `_FROM`, `_EVERY`). Esempio: `work/native/shots/final_output_1440p_half.png`.

**Verifiche e integrazione.**
- Opzione spenta: `OUTHASH` e `heavy` identici.
- Accesa: 10 immagini d'uscita della build di gioco con l'HUD sopra (prova a 1440p, dump a mezza risoluzione).
- Integrata: ext (`gs_fast_metal.mm`, `gs_fast_own.inl`, `gs_fast_interp.inl`, `gs_fast_interp_objc.inl`), build di gioco
  e `PES 6.app` (binario uguale), pannello: Prestazioni → «HUD alla risoluzione dello schermo».
- Costo dal vivo (×2, 144 Hz, tre coppie alternate): mediana 97,5 Hz spento, 105,3 Hz acceso.
  - Le misure sono **molto rumorose**: lo sfondo animato di macOS usa la GPU, e in alcune prove l'interpolazione si è
    sospesa da sola (contenuto vecchio di secondi), con o senza l'opzione.
  - Nessun costo misurabile. Per costruzione è circa 100 triangoli per immagine d'uscita più circa 10 piccole copie di
    texture per immagine del gioco.

**Limiti.**
- L'HUD mostrato è quello dell'ultima immagine completata. Con l'interpolazione, che mostra un tick indietro, l'HUD
  può essere avanti di un tick (l'orologio cambia un secondo prima); il resto dell'HUD cambia di rado.
- La scena resta l'immagine GS ×N scalata. La risoluzione libera della scena è la proposta sotto.

**Proposta, non iniziata: la scena 3D a risoluzione libera.**
- Oggi tutto il 3D passa dai target del renderer fast: formato GS, memoria locale, piani ×N interi. I nostri passaggi
  MSAA sono seminati da lì e ricomposti lì.
- **Proposta:** un target nostro RGBA16F + depth MSAA alla risoluzione d'uscita (non un multiplo intero del 512×512),
  usato solo in partita.
  1. I draw della scena (nativi `M` e GS di scena, §3.2/§3.6) vanno lì direttamente invece che nei passaggi seminati.
     Coordinate: le loro posizioni sono già in spazio clip, quindi basta cambiare viewport.
  2. La pulizia iniziale e gli sfondi GS prima del primo draw nostro vanno lì anche loro: inventario §3.4, due o tre draw
     semplici.
  3. Restano da risolvere i **draw AFAIL** dello stadio (10 per immagine, test alfa con FB_ONLY/ZB_ONLY) e le
     **texture lette dal frame** (nessuna in partita, §3.4; da tenere controllato).
  4. Il target GS non viene più disegnato in partita. Il gioco non lo legge (nessuna lettura CPU, §3.4), quindi
     l'emulazione non se ne accorge; serve solo per tornare ai menu, dove si riparte dal GS.
  5. L'interpolazione rigioca già le op del tick, quindi si sposta sul nuovo target.
- **Stima:** 3–5 giorni.
- **Rischio principale:** gli effetti che usano il frame come texture fuori dall'inventario (replay, transizioni), da
  ripassare scena per scena.
- **Guadagno:** risoluzione arbitraria (4K o qualunque finestra) senza piani ×N², MSAA vero su tutta la scena, HDR
  interno per tonemap e bloom nostri.

### 3.8 §3.7 in corso: il nostro target della scena (`PES6_OWN_TARGET=1`, 28/11) [F]

**Passo 1, target nostro.**
- Richiede `scene`, `PES6_FINAL` e per ora `PES6_LOWLAT`; con l'interpolazione resta spento fino al passo 3.
- Target MSAA ×4 persistente per l'immagine del gioco, alla risoluzione dell'immagine d'uscita (1440×1440 in una
  finestra 2560×1440).
- **Semina:** alla prima corsa dell'immagine si copia dal target GS (`own_tseed_fs`, lettura alla posizione scalata).
- **Corse:** ogni corsa della scena è disegnata anche lì, con lo scissor GS scalato (nuovo parametro `pxs`, pixel
  d'uscita per pixel GS).
- **Pubblicazione** alla copia sul display; il presenter mostra il target al posto dell'immagine GS, con l'HUD nostro sopra.
- **Confronto** (`PES6_OT_DUMP`, coppie nostro/GS della stessa immagine, PNG a mezza risoluzione, al massimo 4 coppie):
  - colore medio identico (Δ 0,0 sul prato; saturazione 0,411 contro 0,411);
  - differenza media per pixel 2–4 livelli (risoluzione);
  - contrasto di grana sul prato +23% (deviazione della luminosità 6,34 contro 5,17), per la risoluzione maggiore.
  - `work/native/shots/owntarget_step1_*.png`.

**Passo 2, pulizia, sfondi, AFAIL, DATE nel passaggio.**
- **AFAIL:** un draw con test alfa e AFAIL ≠ KEEP si disegna in due passate.
  - Prima i frammenti che passano, normali.
  - Poi quelli che falliscono (shader con `atMode`), con la maschera di AFAIL: FB_ONLY colore senza Z, ZB_ONLY solo Z,
    RGB_ONLY RGB senza alfa e senza Z.
  - Usano la pipeline che legge l'attachment.
  - I 10 draw AFAIL per immagine di PES6 sono le **ombre dei giocatori (quad) e il muro dello stadio**, con
    ATST=NEVER + FB_ONLY: colore senza Z (visti in rosso con `PES6_AFAIL_RED=1`).
- **DATE:** il bit 7 dell'alfa di destinazione letto dall'attachment. I draw GS con DATE passano dal percorso lean
  solo con il target nostro acceso (`lean_fs` lo sapeva già fare).
- **Draw d'apertura:** con il target nostro, i draw GS che aprono l'immagine prima del primo draw nostro (pulizia,
  sfondi) entrano nella prima corsa.
- **Effetto anche senza target nostro** (modalità `scene`): i draw AFAIL e DATE ora sono nel passaggio MSAA; ombre e
  muro antialiasati. Energia 17,83/17,27 → 16,77/16,57 mJ/vblank (corse in meno); 0 flash con l'interpolazione (273
  immagini).

**Passo 4 anticipato, ritorno automatico al GS.**
- Un'immagine si mostra dal nostro target solo se ogni draw nel frame tra l'inizio e l'HUD è entrato nel target.
  Altrimenti il presenter mostra l'immagine GS di quell'immagine e il log scrive il primo draw mancante con la sequenza
  del submit.
- Prima di DATE e del riordino: 25% di immagini al GS.
- Dopo: **3%**. Restano gli effetti di riflesso sulle luci dello stadio, sprite che leggono il frame stesso (percorso
  emulato `readsOwnPixel`), con un draw AFAIL accanto.

**Integrato** (ext, build di gioco, `PES 6.app`; patch 97 file, `--check` passa).
- A opzione spenta `OUTHASH` e `heavy` identici.
- Il target nostro resta spento senza `PES6_OWN_TARGET=1`, e non c'è ancora una voce di pannello: serve il passo 3,
  perché l'utente usa l'interpolazione.

**Passo 3, interpolazione sul target nostro (integrato).**
- **Rigioco:** il rigioco di un tick ridisegna le corse anche in un target nostro di replica (`m_otRep`, thread del
  presenter); l'immagine intermedia mostrata è quella.
- **Copia GS nel rigioco:** saltata quando il tick è entrato tutto nel target. Basta il target GS fino alla prima corsa,
  che fa da semina.
- **Corse senza MSAA in memoria:** ogni corsa riparte dalla risoluzione del target (colore + depth max) in memoria di
  tile (`own_tseed2_fs`), invece di caricare e salvare un MSAA ×4 persistente: 4 volte meno banda.
- **Passata AFAIL senza lettura dell'attachment** quando il blend è 0x44 o assente: le ombre a quad e il muro costavano
  4 volte (shading per campione).
- **Copia GS della scena dal vivo:** disegnata solo mentre l'immagine precedente non è entrata nel target, perché le
  immagini che non entrano vengono a gruppi.
  - Un'immagine che non entra dopo una che entrava ripete la nostra precedente; le altre si mostrano dal GS.
  - Nel rigioco, un tick che non entra rigioca la copia GS ed è corretto.
- **Altezza** limitata a `PES6_OT_MAXH`, di default 1440; il presenter scala oltre.
- **Costo** (run deterministica, ×2, finestra 2560×1440):

| | GS (scene) | target nostro |
|---|---|---|
| immagine intermedia (mediana) | 6,97 ms | 9,0 ms (11,1 prima di correggere AFAIL, 8,96 dopo) |
| tick del gioco (GPU emulazione) | 12,35 ms | 15,1 ms (33,2 nella prima versione, 25,0 con le corse in memoria di tile, 21,5 senza lettura AFAIL) |

- **Dal vivo**, ×2 a 144 Hz, due coppie alternate (rumorose): 119,3 / 96,7 Hz acceso contro 123,9 / 101,7 Hz spento;
  GPU per immagine 6,5 / 6,4 contro 5,1 / 4,1 ms.
- **Immagini che non entrano:** 9–20% secondo la run. Sono riflessi/aloni delle luci, triangoli additivi (ALPHA 0x48,
  AFAIL FB_ONLY) con una texture PSMT8 in pagine disegnate (`m_hiDetail`: il percorso esatto li campiona dai piani,
  quello lean no). È il prossimo blocco da togliere.
- **Verifiche:** 10 immagini d'uscita consecutive con l'interpolazione senza salti (variazione media 0,05–0,27 livelli
  tra immagini). A opzione spenta `OUTHASH` e `heavy` identici.
- **Pannello:** Prestazioni → «Partita alla risoluzione dello schermo (sperimentale)».

**Passo 4: aloni delle luci, replay, transizioni (integrato).**
- **La causa vera.** I draw degli aloni delle luci, i triangoli additivi (ALPHA 0x48), restavano sul percorso emulato
  perché sono **ventagli di triangoli** (PRIM 5, TRIFAN), che `leanEligible` non accettava. Non c'entravano le pagine
  disegnate: `PES6_OT_HIDETAIL` resta come variabile di studio, mai scattata. Diagnosi con `PES6_LEAN_WHY=1` (perché un
  draw non va lean).
- **Correzione:** con il target nostro i ventagli sono ammessi (ogni batch è già un triangolo risolto).
- **Risultato:** in tre run dal vivo (stadio, luci, gol, replay, rimessa) **0 immagini al GS** su 4.000–5.500.
- **Replay e transizioni:** il riquadro "Replay" e le inquadrature del replay escono dal target nostro; gli aloni delle
  luci ci sono (`work/native/shots/owntarget_replay_glare_sheet.png`, 10 immagini d'uscita dal gol al replay alla
  rimessa).
- **Fallback:** il ritorno automatico al GS resta per ciò che non riconosciamo. Il log scrive il primo draw mancante
  con la sequenza del submit e i draw GS emulati vicini.
- **Integrato;** a opzione spenta `OUTHASH` e `heavy` identici.

**16:9:** fatto, opzione `PES6_WIDE=1` (§3.9).

**La sospensione automatica dell'interpolazione nelle misure** (`gs_fast_interp.inl`).
- **Regola:** la media mobile (0,1) del periodo delle immagini del gioco oltre 22,5 ms per 2 s sospende; sotto 20,5 ms
  per 5 s riprende.
- **Causa:** con la GPU condivisa con lo sfondo animato di macOS il gioco scende sotto 50 img/s e la sospensione scatta
  come previsto (prima il gioco).
- **Problema:** la ripresa chiede meno di 20,5 ms, solo il 2,5% sopra i 20 nominali, per 5 s di fila. Con il disturbo
  esterno la media resta tra 20,5 e 22,5 anche quando il gioco va quasi a tempo, quindi **resta sospesa a lungo**: nelle
  misure "contenuto vecchio di secondi" e "interpolate 0%".
- **Applicato il 28/11 pomeriggio (integrato).**
  - Si riprende quando la **mediana** degli ultimi 25 periodi resta sotto 21,0 ms per 3 s, oppure quando il ritmo torna
    a 50 netti (mediana 19,7–20,3 ms) per 1 s.
  - La sospensione è invariata.
  - Prova dal vivo (330 s, sfondo animato acceso): 5 sospensioni e 5 riprese, tutte nei menu e nei caricamenti, ognuna
    ripresa con mediana 20,1–20,2 ms. **In partita nessuna sospensione.**
  - Le cadute di Hz in partita della stessa prova (da 142 a 52–70 Hz) sono il GPU per immagine che sale da 5,5 a
    10–17 ms (carico esterno) e il governatore che abbassa le immagini intermedie, non la sospensione.
- **Prepartita:** l'intervallo 2 (25 img/s) sospende sempre l'interpolazione, che riparte circa 5 s dopo il calcio
  d'inizio.

### 3.9 Il 16:9 vero (`PES6_WIDE=1`, 28/11) [F] (dal 30/11 via vecchia, `PES6_WIDE_SOURCE=0`: §3.10d)

Opzione separata, attiva solo con il target nostro (`PES6_OWN_TARGET=1`); nel pannello "Partita in 16:9 (sperimentale)".

**Frustum allargato, non stirato.**
- Il target nostro è largo `H·16/9`. Nel vertex shader dei draw nostri (`own_ms_vs`) la x di clip si moltiplica per
  `PES6_WIDE_XS` (0,75 = 4:3 su 16:9): è lo stesso campo verticale con 4/3 di campo orizzontale, quindi la geometria
  della proiezione del gioco, solo vista più larga. I draw al GS restano 4:3.
- Lo scissor orizzontale del GS non vale nel target largo (taglierebbe ai bordi del 4:3); il primo seme dal target GS
  rimappa la x.
- Il presentatore mostra il target in un rettangolo 16:9. Solo le immagini uscite dal target nostro: menu, scene senza
  draw nostri e fallback al GS restano 4:3 con il loro HUD (correzione del 28/11: prima, tornati ai menu dopo una
  partita, il presentatore avrebbe mostrato l'ultima immagine del target).

**Culling del gioco, dove si decide** (lettura statica dei sorgenti generati, confermata dal vivo):
- `0x142B80` (per camera, chiamata da `0x17B010` e `0x142A60`) costruisce le matrici di culling dalla matrice vista→schermo
  `0x3FB1B0`: scala x `2·focale/larghezza` in `0x4FDFF0` (frustum "schermo", blocco modello `0x4FDF00 +0xF0`) e in
  `0x4FE030` (4×4 per le parti); banda di guardia in `0x4FE010` (`2·focale/4080`).
- **Test del modello intero:** `0x1420F0`, chiamato da `0x142ED0` (a `0x142F98`) e da `0x1428B0` (a `0x142978`, palla e
  giocatori). `vclipw` sugli 8 spigoli delle sotto-scatole con la copia nel contesto di disegno `*(gp-0x5B74) +0xF0`;
  AND dei flag in `0x4FDF0C`: diverso da 0 = tutto fuori da un piano → il modello non si disegna.
- **Test per parte:** `0x142090` → `0x134120` (scatola della parte, matrice `ctx+0x50` costruita da `0x1423D0` con la
  copia di `0x4FE030`), chiamato da `0x144470` prima di ogni `0x1435B0` e da `0x143410`.
- **Correzione** (`pes6_camera.cpp`, già `pes6_overrides.cpp`; solo con `PES6_WIDE` e `PES6_OWN_TARGET`): dopo `0x142B80` le due scale x
  (`0x4FDFF0`, `0x4FE030`) si moltiplicano per 0,75. Allarga anche il clipping dei kernel a clipping completo (che usano
  lo stesso frustum "schermo"); proiezione e banda di guardia invariate. `PES6_WIDE_CULL=0` tiene il culling 4:3.
- **Pre-test dei giocatori** (29/11, segnalazione dell'utente: "nelle bande laterali i giocatori non ci sono mai,
  compaiono entrando nel 4:3"): la correzione sopra non bastava. I giocatori (e gli altri modelli con scheletro)
  passano prima da `0x1AFDD0` → `0x1A6B10`, che scorre la lista dei nodi (`gp-23260`) e mette il nodo a nascosto
  (`+3 = 1`) quando `0x143040` trova la scatola fuori da un piano di `M = nodo+0x50 × [a1+0x1c] × 0x3FB270 (vista) ×
  0x3FB330`; `0x17B2C0` poi salta il modello (eccezione: entro 100 unità dall'oggetto in `gp-23240`). `0x3FB330` è una
  matrice di clip (`m00 = 2·[0x3FB0F0]/[0x3FB104]`) costruita da `0x12A110`, anche in ritardo dall'accessore `0x129B60`
  (byte sporco `0x3FB402`, comune anche a `0x129C60`). **Correzione:** `m00 ×= 0,75` solo mentre gira `0x143040`
  (prima la matrice si aggiorna chiamando l'accessore con gli argomenti salvati, così dentro nessuno la ricostruisce, e
  dopo si rimette il valore esatto); `PES6_WIDE_PLAYERS=0` per il test 4:3. Una prima versione allargava la matrice per
  sempre (hook di `0x12A110`): la leggono anche `0x183BD8`, `0x19A154`, `0x19B1EC` (test di visibilità `|x| ≤ w` via
  `0x183630`/`0x1838E0`, nessuna proiezione per il disegno) e costava molto di più (una misura: 88 → 48 Hz).
  Misura deterministica a vb6500, scala 0,75: parti di giocatori 337.164 → 517.851, stadio 149.886 → 236.204 (anche
  oggetti dello stadio passano da quel pre-test). Costo dal vivo (144 Hz fuori schermo, 3 coppie alternate, rumorose):
  mediane 60,6/57,8/51,6 Hz con, 66,2/65,9/52,0 senza (circa −10%).
  **Misura migliore** (29/11 sera, `PES6_WIDE_PLAYERS_AB=<vb>`: largo e 4:3 alternati nella stessa run, confronto fra
  periodi vicini): con periodi di 750/1000 vb (44 e 32 coppie, 900 s ciascuna) la differenza della GPU delle intermedie è
  +0,2/+0,4 ms di media (mediana −0,3/+0,6), con periodi di 1500 vb (18 coppie) +1,9 ms: circa 3–5%, Hz invariati.
  Le parti di giocatori in più (+9–12% per immagine) costano poco: il grosso dei frammenti è dello stadio/campo/folla
  (tipo 6, >95% dei frammenti dei draw nativi). Il calo visto dall'utente fra due sessioni (85 Hz/15,0 ms alle 16:30,
  51 Hz/20,6 ms alle 20:14, entrambe in allenamento libero) va con scene diverse (ombre native 42 contro 12,7 per
  immagine), non con il fix. Strumenti di misura nel runtime privato: `PES6_IB_PROF=<1|2>:<vb>` (salta skin o draw
  skinnati nelle intermedie a periodi alterni) e `PES6_OT_BLENDLOG` con i draw skinnati marcati `/skin`.
  Dal vivo (card dell'utente, camera modo 3): giocatori visibili e interi fino al bordo del 16:9, nelle immagini
  principali e intermedie (`work/native/shots/players_bands_fix_sheet.png`; prima: `usercard_mode3_sheet.png`).
- **Misura** (`PES6_WIDE_CULL_LOG=1`: il test `0x1420F0` eseguito con le due scale): in partita, con la camera di
  default, 2–7 modelli ogni 5 s che a 4:3 il gioco scartava e nel 16:9 sono visibili (su 6.000–11.000 test); il test
  per parte non è misurato a parte ma usa la stessa correzione.
- **Stato del gioco:** il risultato del culling serve solo al disegno. Prova deterministica (`PS2X_DETERMINISTIC=1`, 120 s,
  stesso script dei tasti) con e senza la correzione: la x del giocatore 5 (`0x58F1D0`) identica in tutti i 24 punti
  fino a vb6000, partita compresa. L'hash della RAM EE cambia per forza (le scale stanno in RAM).

**HUD agli angoli.** L'HUD (registrato a parte, §3.7) si ancora per triangolo: i triangoli nelle bande in alto e in basso
si raggruppano per scatole che si toccano (pannello, icona e testo insieme); un gruppo fuori dal centro va al lato
del 16:9 (orologio in alto a sinistra, punteggio in alto a destra, pannelli dei giocatori agli angoli in basso); radar,
scritte e indicatori sopra i giocatori restano al centro sulla parte 4:3 della scena; i triangoli a tutto schermo
(dissolvenze) non si spostano né si stringono, così coprono tutto il 16:9 (non ancora vista una dissolvenza in un dump).
**Dissolvenze disegnate nella scena** (29/11, segnalata nella partita di controllo: scheda del giocatore con il centro
nero e il campo nelle bande): il nero a schermo intero arriva prima della fase HUD, dentro il target nostro, e lo
`x · 0,75` del 16:9 lo stringeva al centro 4:3. Ora un draw senza texture, piatto (tutti i vertici alla stessa Z) e che
copre lo scissor intero (90% dell'altezza) ha la x divisa prima per 0,75, così copre tutto il 16:9 (`drawLean`,
`PES6_WIDE_FULLFLAT=0` per spegnere; contatore "full-screen flat draws widened" nella riga delle statistiche).
Prova (config e card dell'utente, 750 s, `PES6_EDGE_WATCH`): senza la correzione 20 immagini "centro nero con bande
accese" (`work/native/shots/fade_black_before_sheet.png`), con la correzione nessuna.
`PES6_EDGE_WATCH=<dir>` (prova): per ogni immagine d'uscita copia le bande, cerca picchi di una sola immagine (B diverso
da A e da C, A uguale a C), li logga e salva le prime 10 strisce A B C; un centro nero con le bande accese chiede
anche un dump completo a `PES6_FINAL_DUMP`.
**Avanti e indietro del presentatore (29/11, sfarfallio ai lati segnalato dall'utente).** Con `PES6_EDGE_WATCH` in
partita (config e card dell'utente) molti picchi sono sequenze snapshot → intermedia → snapshot con le due snapshot
identiche (`h3 h1 h3`, A→C 0): quando il governatore toglie il budget o l'intermedia non si fa, il presentatore mostra la
snapshot (l'immagine più nuova del gioco, un tick avanti) e poi l'intermedia successiva torna indietro di fino a un tick.
Sui bordi ad alto contrasto (cartelloni, spalti contro il campo, che ai lati si muovono di più) si vede come sfarfallio.
`PES6_INTERP_NOBACK=1` (opt-in, voce nel pannello): senza budget dopo un'intermedia lo schermo tiene l'immagine, e
un'immagine più vecchia dell'ultima mostrata (in tempo di gioco) non si presenta. Prova (750 s ciascuna): picchi
`h1 tra h3 e h3` 45 → 0, picchi "tra due h3" 106 → 1, picchi totali 200 → 111; però Hz mostrati 65 → 51 (le snapshot
non riempiono più i buchi del governatore), contenuto più giovane (23,2 → 21,6 ms). Da provare a occhio prima di
accenderla per default. I picchi rimasti non sono ancora classificati.
Resta (visto nella partita di controllo del 30/11, `work/native/shots/control_match_144hz_night_sheet.png`): nella scena
del marcatore la copia sfocata della scena a schermo intero (draw con texture, letta dal target 4:3) resta stretta al
centro, e le bande mostrano la scena sotto la dissolvenza; allargarla vuole una copia della scena larga.
**Pioggia a linee (30/11, card vuota).** Alcuni stadi disegnano la pioggia come migliaia di linee GS senza texture
(`flags` FLAT, test 0x51001: ATST NEVER + FB_ONLY): il percorso lean prendeva solo triangoli, quindi ogni immagine con
pioggia ricadeva sul GS (4:3 con bande; una run: 1.523 fallback su 5.000). Ora con il target nostro le linee (e i punti,
e le linee di lunghezza zero) diventano quad larghi un pixel GS (due triangoli; piatte: il colore dell'ultimo vertice)
(`PES6_LEAN_LINES=0` per spegnere; contatore "lines as quads"). Prova: 0 fallback in tutte le run con pioggia (7.000–
19.000 linee per run); confronto con il target GS tenuto (`PES6_OT_KEEPGS=1`, `PES6_OT_DUMP`): 4 coppie, differenza
media 0,3–1,3 livelli (solo il ricampionamento), nessun pixel con differenza sopra 40. `PES6_LEAN_LINES_AB=<vb>` (prova)
le alterna con il fallback nella stessa run.
**Sfondo sfocato dei primi piani (30/11, opt-in `PES6_WIDE_FULLTEX=1`).** È una copia 256×256 a 16 bit (PSMCT16)
disegnata a schermo intero, piatta: con l'opzione la geometria si allarga come le dissolvenze e le coordinate di texture
si estendono alla stessa densità (il centro 4:3 resta identico, i lati continuano secondo il wrap della texture). Solo
PSMCT16: allargare anche le texture palettizzate a schermo intero (trucchi sulle pagine del frame) rigava tutto il campo.
Non ancora vista su un primo piano, per questo è spenta. `PES6_FULLTEX_LOG=1` elenca i draw con texture a schermo
intero (e chiede un dump alla prima di ogni combinazione).

**Verifiche.** `work/native/shots/wide169_match_sheet.png` (10 immagini d'uscita, 4 minuti di partita): campo e
giocatori nelle bande laterali, HUD agli angoli, radar al centro; 0 fallback al GS su 4.000 immagini. A opzione spenta
`OUTHASH` e `heavy` identici.

**Da sapere.** Le immagini intermedie e i replay usano lo stesso target largo. Da verificare a occhio in finestra: la
barra di "Quick Restart" (in basso a sinistra) sembra un gruppo separato dalla sua scritta.

### 3.10 Correzioni dopo la prima partita vera (28/11 sera) [F]

Partita intera con la configurazione completa (`own:players:msaa:scene:grain`, PRESENT_FRAME, FINAL, OWN_TARGET, WIDE,
×2, INTERP 144 Hz): nessun crash, 0 fallback su 8.500 immagini. Tre difetti visti dall'utente.
- **Crash 18:05/18:07** (`bytesPerRow (8) must be aligned to 16`): texture 2×2 disegnate da noi (entrata in campo) create
  come vista lineare sul pool. Ora la vista solo con righe e offset allineati, altrimenti copia (`lean_copy`).
- **HUD che lampeggia** (`gs_fast_interp.inl`). Cause trovate, tutte corrette:
  - l'HUD di un'immagine era pubblicato durante la codifica, prima che le sue copie di texture (fatte nei comandi
    dell'immagine) fossero eseguite: il presentatore poteva disegnarlo con texture non ancora scritte. Ora si pubblica
    al completamento dei comandi, come la scena del target;
  - le texture dell'HUD che sono viste sul pool (immagini disegnate da noi) non erano copiate: il pool si riusa prima
    dell'uscita. Ora copiate anche loro;
  - una copia al display senza nulla disegnato dalla precedente (stessa immagine due volte) pubblicava un HUD vuoto:
    ora tiene il precedente;
  - un'immagine intermedia la cui ripetizione non arrivava al target nostro mostrava l'immagine GS (4:3, diversa): ora
    la più recente del target nostro.
  Diagnostica: `PES6_HUD_LOG=1` (draw HUD per immagine, copie senza HUD, cosa mostra il presentatore).
- **Giocatori/oggetti che compaiono ai lati in 16:9**: il gioco non ha altri test 4:3 (GAME_INTERNALS §4.2b; il test per
  parte allargato disegna ~13.000 parti in più ogni 5 s). Il taglio era nostro: `drawLean` scartava i triangoli fuori
  dallo scissor del GS (il 4:3). Ora, con WIDE e il target nostro, quelli nella fascia 16:9 restano (`wideRect`);
  contatore nella riga `[own:target]`. Foglio: `work/native/shots/wide169_sides_hudfix_sheet.png`.
- **Entrata in campo**: immagini che ricadevano sul GS (draw GS lean dopo le run, senza un draw nostro dopo: lampi,
  sovrimpressioni) alternavano 16:9 e un'immagine GS 4:3 quasi vuota (senza i draw nostri). Ora quei draw entrano nel
  target nostro come run propria (`PES6_OT_NOTRAIL=1` per il vecchio comportamento): in una prova deterministica
  dell'entrata da 93 fallback a 0. Nota: un overlay 2D finito così nel target largo è stretto a 4:3 al centro.
- `run.sh`: `PES6_SKIP_ENTRANCE=0` ora mostra l'entrata (il gioco guarda solo se la variabile esiste).
- **Sovrimpressione dell'intro in 16:9 (29/11):** la didascalia dello stadio (striscia in basso con il nome, cappucci
  alle estremità, riquadro meteo) passa dall'HUD finale, e l'ancoraggio la spezzava: striscia stretta al centro,
  cappucci spostati ai lati. Ora un triangolo nelle fasce in alto/basso largo almeno metà schermo (una striscia) copre
  tutto il 16:9 come le dissolvenze; testo, cappucci e riquadro restano gruppi propri (centro / lati). Foglio:
  `work/native/shots/wide169_intro_caption_sheet.png`. I menu restano 4:3 come prima.

### 3.10b Dopo la seconda partita vera (29/11 mattina) [F]

L'utente ha giocato sullo schermo integrato (2560×1664, 60 Hz) con l'intro: 2.214 immagini ricadute sul GS su ~4.500,
tutte nella prima parte; «draw (GS, 2000–9000 vertici) not in our target: test=0x51001 alpha=0x44».
- **Causa: dipende dallo stadio (pioggia), non dalle modifiche della notte.** Il draw è la pioggia: strisce con una
  texture CT32 disegnata da noi larga 1 texel (`tw=0`), che `leanEligible` escludeva (`tw >= 4`, per l'allineamento
  delle righe) → draw GS → fallback. Riprodotto in headless (3 run, una con lo stadio con pioggia: 487 fallback).
- **Correzione:**
  - con il target nostro una texture CT32 disegnata di qualsiasi larghezza va lean (le righe non allineate sono
    copiate da `lean_copy`); senza target nostro invariato (`OUTHASH`/`heavy` identici);
  - la pioggia viene dopo l'ultimo giocatore, quindi la fase HUD la prendeva come HUD (disegnata sopra l'immagine,
    con l'ancoraggio 16:9). Ora un draw della fase HUD con il test Z GEQUAL/GREATER è 3D e resta nella scena: il
    target nostro lo prende come draw dopo le run (`PES6_HUD_ZALL=1` per il vecchio comportamento). Il log della
    fase HUD (`PES6_HUD_LOG=1`) elenca i test visti: oltre a 0x51001, 0x50003 e 0x5000d.
- Verifica: run con lo stadio con pioggia, 0 fallback su 2.500.
- Altri due casi trovati nelle prove: un draw che scrive solo l'alfa del frame (FBMSK 0xFFFFFF, il visore del replay
  dopo un gol; 36 immagini) non conta più per il fallback (non cambia nulla di visibile); nelle bande laterali il seed
  della prima run parte dalla profondità più lontana invece di ripetere quella della colonna di bordo del frame GS.
- **Partita di verifica** (29/11): config esatta dell'utente, intro compresa, uscita a 60 Hz, realtime, 1.400 s
  (primo tempo intero, un gol, menu di pausa, intervallo e seconda intro): **0 fallback su 62.500 immagini**, 57,9 Hz
  mostrati su 60, interpolate 97%; foglio `work/native/shots/full_match_60hz_sheet.png`. L'unico passaggio dal GS al
  target è all'inizio dell'intro (circa 5 s disegnati solo dal GS, prima che parta lo strato nativo: 4:3 con bande).
- **Dissolvenza all'arrivo del target nostro** (29/11): con WIDE, quando le immagini passano dal GS (4:3 con bande) al
  target nostro, il target entra in dissolvenza sopra l'immagine GS in 0,4 s invece dello scatto (`PES6_OT_NOFADE=1`
  per toglierla); foglio `work/native/shots/intro_fade_sheet.png`. Partita di controllo (config dell'utente, intro,
  60 Hz, 750 s): 0 fallback su 32.000, 59 Hz su 60, 98% interpolate, due gol visti sull'HUD;
  `work/native/shots/control_match_60hz_sheet.png`.
- **Registratore dei difetti (`PES6_FLIGHTREC=1`, nel pannello):** le immagini mostrate, una ogni 50 ms, a mezza
  risoluzione, in un anello di 60 sulla GPU (~3 s, ~220 MB a 2560×1440); **F9** le scrive in PNG in
  `work/native/flightrec/<data-ora>/` (o `~/Library/Logs/PES6 Recomp/flightrec`, o `PES6_FLIGHTREC_DIR`) con
  `info.txt` (vblank e tempo di ognuna) e le ultime 300 righe di `play.log`; al massimo 10 catture per sessione.
  `PES6_FLIGHTREC_AT=<vblank>` cattura una volta da solo (prove headless).

### 3.10c Aspetto della partita larga e margine di culling (30/11) [F]

- **Proiezione e culling separati.** `PES6_WIDE_XS` era letto sia dal culling sia dal disegno: con 0,65 (messo per
  avere più margine) la scena veniva disegnata con un campo più largo del 16:9, schiacciata in orizzontale. Ora:
  - il fattore del disegno è `4/3 / aspetto` (0,75 a 16:9, 0,833 a 16:10); `PES6_WIDE_XS` resta solo come forzatura
    per le prove;
  - il culling (`0x142B80` e il pre-test dei giocatori `0x143040`) usa quel fattore diviso per `1 + PES6_WIDE_CULL_MARGIN`
    (frazione di mezza larghezza oltre il bordo; default **0,15**). Cambia solo cosa il gioco scarta, non la geometria.
  - Misura del margine (on/off nella stessa run, `PES6_WIDE_CULL_MARGIN_AB`, 700 s, 22 coppie): GPU delle intermedie
    −0,07 ms di mediana (nessun costo misurabile), parti di giocatori +4%, dello stadio +35%. Serve alle intermedie:
    la loro telecamera va oltre quella del tick, e senza margine ai lati comparivano modelli all'ultimo (pop-in).
- **Aspetto generico:** `PES6_WIDE_ASPECT` = `16:9` (default) | `16:10` | `auto` (lo schermo principale all'avvio) |
  `<w>:<h>`; voce «Formato della partita larga» nel pannello. Seguono l'aspetto: larghezza del target, presentatore,
  ancoraggio dell'HUD (spostamento ai lati `1 − fattore`), seme dal target GS, triangoli tenuti nelle bande, dissolvenze
  allargate, culling. A 16:9 i conti danno esattamente i valori di prima (0,75, `H·16/9`, ±0,25), quindi lo stesso
  disegno. Prova a 16:10 (realtime, drawable 2560×1600 con `PES6_INTERP_OFFSCREEN_SIZE`, card dell'utente): nessuna banda,
  HUD agli angoli, cerchio di centrocampo rotondo, 0 fallback, 82,8 Hz; `work/native/shots/wide1610_sheet.png`.
- **`PES6_INTERP_NOBACK` corretto (30/11):** con la GPU satura il governatore resta a 1/s per secondi; la regola "senza
  budget tieni l'immagine" teneva anche attraverso i tick nuovi: 8 Hz mostrati in una partita di controllo. Ora tiene
  solo dentro lo stesso tick (un tick nuovo può mostrare la sua snapshot, in avanti): 44 Hz, sempre 0 passi indietro
  (`h1` tra due `h3` uguali: 0).

### 3.10d Partita larga dalla proiezione del gioco (fase 2a, 30/11) [F]

Da oggi `PES6_WIDE` (con il target nostro) allarga la vista **alla fonte**: il gioco moltiplica la scala x della sua
proiezione per `k = 4/3 / aspetto` (`0x12A110`, solo nel pre-partita e in partita) e ricava da sé culling, clipping,
banda di guardia, pre-test dei giocatori e posizioni a schermo; il renderer stira il 3D di `1/k` e tiene il 2D in 4:3
(`GAME_CAMERA.md` §6 per il come). La via di §3.9/§3.10c resta dietro `PES6_WIDE_SOURCE=0`.
- **Cosa non serve più** (solo via vecchia): `x·k` nel vertex shader, `wideRect` (triangoli tenuti nelle bande),
  dissolvenze e sfondi a tutto schermo allargati a mano (`PES6_WIDE_FULLFLAT`/`FULLTEX`), toppe di `0x142B80` (salvo il
  margine) e di `0x143040`. Lo sfondo sfocato dei primi piani copre ora tutto il 16:9 da solo.
- **HUD:** come prima nelle bande; i gruppi in mezzo (segnalino del giocatore, frecce dei giocatori fuori schermo,
  menu di pausa) tengono la dimensione 4:3 con il centro dove il 3D è mostrato. Il menu di pausa quindi si sposta un
  po' verso sinistra (era nel 4:3 centrale).
  Corretto con `PES6_HUD=own` (fase 2b, `GAME_HUD.md` §9.5): l'HUD porta la sua ancora, il resto del 2D torna nel 4:3
  centrale.
- **Immagini GS** nel pre-partita/partita (primi secondi dell'intro, fallback): compresse anch'esse, mostrate larghe.
- **Verifica.** `port_check`: base/user/native/replay/patch IDENTICO (`user` ora fissa `PES6_WIDE_SOURCE=0`); profilo
  nuovo `wide` con riferimento. Run deterministica (vb5148): rapporti della sonda vs 0,75, clip 0,6522, cull 0,8696,
  kernel 1. Realtime (config dell'utente, carta vuota con intro e carta dell'utente in modo camera 3, 16:9 e 16:10):
  nessuna banda, HUD agli angoli, cerchio di centrocampo rotondo, giocatori interi ai bordi, segnalino sopra il
  giocatore, replay a 16:10 con l'oscuramento su tutto il quadro, **0 fallback** in tutte le run (fino a 29.000
  immagini).
- **Costo.** Contatori deterministici nella stessa finestra (vb4148–4398, prima che le partite divergano): modelli uguali
  (5.339), parti 115.012 contro 115.613; dopo le partite divergono (via nuova 6.582–8.698 modelli/250 vb, vecchia
  7.860–9.286). Area dei draw del
  target (`PES6_OT_BLENDLOG`, ~1.000 immagini): 20,0 M contro 22,0 M (−9%). GPU delle intermedie, alternando le due vie
  nella stessa run (`PES6_WIDE_SOURCE_AB`, 3 run, 32 coppie di blocchi vicini): rapporto nuova/vecchia mediana 1,16,
  ma molto disperso (0,46–3,7): nei tratti a macchina fresca 0,9–1,0, i rapporti alti cadono tutti nel tratto in cui
  l'Air rallenta (Hz da 58 a 1–10 in entrambe le vie). Nessun costo dimostrato, ma la misura dal vivo resta rumorosa:
  da ripetere in finestra/su schermo esterno.
- **Non visto:** pioggia (nessuna run con lo stadio piovoso: "lines as quads" 0), scheda del giocatore e volo
  sullo stadio dell'intro (saltati dai tasti dello script), primo piano del marcatore con lo sfondo sfocato.

### 3.11 Costo del target nostro (28/11 notte) [F, misure dal vivo rumorose]

Misure: run headless realtime alternate A/B con la configurazione dell'utente (×2, INTERP 144, 2560×1440), solo le
finestre "in gioco" (età del contenuto < 120 ms, interpolate ≥ 50%), mediana; la variazione tra round è ±3 ms.
- **Il costo è di riempimento**: `PES6_OT_MAXH=1080` invece di 1440 porta il GPU per immagine intermedia da ~16 a ~8,6 ms
  (due round, 7,9/9,4 contro 15,8/17,4). Proposta: scelta nel pannello della risoluzione del target (1440/1080).
- **Integrato:**
  - profondità conservativa `depth(less)` nei frammenti della scena (la Z scritta è il floor della Z del GS, mai sopra
    quella interpolata, che porta +1 unità): l'hardware può scartare prima i frammenti nascosti. Risultato visivo uguale
    salvo poche centinaia di pixel su 921.600, che sono **cuciture in meno** sui giocatori
    (`work/native/shots/owntarget_depthless_seams_crop.png`: A con le linee sulle maglie, B senza);
  - il resolve del target va direttamente nello slot pubblicato (niente copia di 14 MB per immagine);
  - misura: 12,4 contro 13,9 ms e 14,8 contro 19,5 ms (due round, sempre a favore);
  - con il target nostro mostrato il presentatore non calcola più l'immagine GS scalata (kernel bicubico a piena
    risoluzione). **Ritirato** (regressione del 28/11 23:23, ~1 immagine/s): saltare anche l'immagine GS
    dell'intermedia nella ripetizione lasciava a 0 la sua larghezza/altezza, che il presentatore usa, e ogni
    intermedia diventava un "tieni l'immagine precedente". Ora la ripetizione la costruisce sempre; verificato dal
    vivo: 96% intermedie, 122–130 Hz nei tratti senza carico esterno.
- **Dove non è:** le miscele lette dall'attachment (pipeline "fetch", sample per sample) sono lo 0,4% dell'area
  (`PES6_OT_BLENDLOG=1`: 57–64% opaco, 20–25% ALPHA 0x44 dual-source, 15–18% 0x44 con AFAIL).
- **Pannello (29/11):** "Risoluzione della partita" (`PES6_OT_MAXH`: 1440 predefinito / 1080) e "Antialiasing della
  partita" (`PES6_OT_MSAA`: 4× predefinito / 2×; un solo numero di campioni per tutti i passaggi nostri, pipeline e
  texture). Resa a 2× controllata (`work/native/shots/owntarget_msaa2_crop.png`).
- **Misure del 29/11 notte** (sfondo animato e `mediaanalysisd` attivi; finestre filtrate meno strette):
  - MSAA 2× contro 4×: 8,7 contro 10,2 ms e 10,6 contro 9,6 ms, poi altri 4 round alternati: 4× 9,5 / 11,0 / 7,9 /
    9,4 ms (mediana ~9,4), 2× 9,2 / 9,0 / 9,0 / 8,8 ms (mediana ~9,0): **~5% in meno, poco**. Su Apple (tile memory,
    target MSAA memoryless) i campioni costano poco: il costo è lo shading per pixel, che scala con la risoluzione
    (1080 righe ≈ metà del costo). La scelta resta nel pannello, ma la leva vera è la risoluzione;
  - non salvare la profondità dopo l'ultima run dell'immagine: prova **nella stessa run** (l'opzione accesa e spenta
    ogni 2–3 s, tempi GPU delle intermedie sommati per fase, immune alla deriva del carico): 9,13 contro 8,87 ms e
    9,70 contro 9,72 ms su 1.500–4.500 immagini per fase, **nessun guadagno**: ritirata (meno codice).
  - Il metodo "nella stessa run" è quello da usare per le prossime misure dal vivo (vedi la storia in git, 29/11).
  - **Seed per run** (stesso metodo, togliendo il passaggio in una fase: limite superiore del guadagno, immagine
    sbagliata in quella fase): il seed della prima run dal target GS vale ~1,1 ms su 11,6 (2.800–3.200 intermedie per
    fase), il reseed delle run successive ~0,45 ms su 9,3. Il seed è necessario (sfondi, clear); sostituirlo con un
    clear varrebbe al massimo ~10% e solo nei frame il cui primo draw copre tutto: non integrato. Il reseed
    persistente (MSAA salvato) era già risultato più caro (§3.8).

## 4. Oggetti in ordine consigliato

| # | Oggetto | Perché ora | Lavoro nuovo | Guadagno VU1 |
|---|---|---|---|---|
| 1 | **palla** (fatto) | rigida, 3 parti, 1 istanza | — | 1,3% |
| 2 | **ombre della palla** | stesso modello e stessi dati della 1; senza texture | programmi 0x150 (palette) + 0x130 (kernel ombra) | ~2-3% [I] |
| 3 | **ombre dei giocatori** | stessi programmi della 2; senza texture né luci | skinning con palette (`part instance +0x1C`, 19 matrici) | ~28% [I] |
| 4 | **giocatori e arbitri** | il pezzo grosso | skinning (dalla 3), luci (dalla 1), tipi 2/3 (0x60/0x70), 0x90 (colore?), volti morphati sul VU0 (`0x141660`: restano emulati o si portano), clipping 0x140 nei primi piani | 55% |
| 5 | **campo e stadio** | geometria statica, clipping al near plane 0x140 | conviene il livello B, cioè Metal con clipping GPU | 12% |
| 6 | **HUD/2D** | non usa il VU1 | draw list `0x1EC140` → overlay ad alta risoluzione (R1) | 0 VU1, qualità |

Con 2+3+4 natività il VU1 in partita scende da ~15 ms a ~2 ms per immagine [I]. È lo stesso obiettivo di R2, ma
raggiunto per oggetti invece che per programma.

Livello B, dopo l'integrazione con il renderer fast: un ingresso `drawNative(vertex buffer, stato GS)` in
`gs_fast_metal.mm` che disegna sul target e sulla depth già residenti, nel punto della sequenza dove oggi arriva il
pacchetto GIF. La geometria potrebbe restare sul GPU per più immagini (palla, giocatori, campo), con le trasformazioni
in un vertex shader. Il `vif1TaggedNop` resta il punto di ordinamento.

## 5. Rischi

- **Altre vie del gioco per lo stesso oggetto:** clipping completo (0x140) nei primi piani e nei replay, kernel 0xE0,
  `0x143D30`, bone palette attiva.
  - Oggi danno fallback per parte. Prima di portare un oggetto bisogna misurarne le vie con l'attribuzione nelle scene
    giuste: replay, primi piani, ingresso.
- **Valori calcolati dall'EE che l'host ricalcola** (matrice locale→vista): restano differenze di ULP.
  - Per la palla non cambiano nessun pixel.
  - Per oggetti grandi e vicini (campo) uno scarto di 1/16 px può spostare dei bordi. Si misura con la stessa metrica 2.
- **Stato VU persistente.** Saltare un microprogramma lascia registri e memoria VU diversi; il programma successivo
  potrebbe usarli.
  - Per la palla nessun effetto: le immagini identiche includono tutto ciò che viene disegnato dopo.
  - Per ogni nuovo oggetto va ricontrollato, con la metrica 2 su tutto il frame e non solo nel box.
- **Costo EE invariato** finché il gioco costruisce comunque il pacchetto.
- **Determinismo:** le run in tempo reale non sono ripetibili, quindi il confronto a immagini si fa per sostituzione
  nella traccia (§2.3), non con due run.
- **Integrazione:** la patch del runtime è contro l'istantanea delle 10:22. L'altro agente continua a cambiare
  `ext/`, quindi va riallineata, ma tocca solo 4 punti piccoli.
  - Dal 26/11 sera è integrata (vedi §2.7).
- **ADC al confine tra due liste:** la finestra di 3 vertici del CLIP inizia con la cronologia dei flag del kernel
  precedente. Il controllo che le prime due voci abbiano ADC lo rende innocuo.
- **Heap:** il modello della palla cambia indirizzo tra le run; lo si riconosce solo dal chiamante. Se un overlay
  sposta quel codice (non succede: `0x17BCEC` è nel ELF residente), il chiamante cambia.

## 6. Prossimi passi

1. Riallineare la patch a `ext/` quando l'altro agente ha finito, e mettere la chiamata anche nella finestra.
2. Ombre della palla (`0x150`/`0x130`): stesso schema, con la metrica 1 e la 2.
3. Ombre dei giocatori, poi giocatori. Lo skinning va validato contro la palette (`bonetrace.py` in `work/mmap/`).
4. Far saltare al gioco la costruzione del pacchetto per le parti native, tenendo upload e materiale: guadagno EE.
5. Livello B in `gs_fast_metal.mm`, da concordare.
