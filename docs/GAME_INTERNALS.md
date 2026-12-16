# PES 6 (SLES-54203, PAL): come funziona il gioco dentro

Documento di sintesi per chi lavora sul renderer nativo, su 11 giocatori, online e rollback. Raccoglie quello che
sta in `MEMORY_MAP.md`, `NATIVE_PORT.md`, `NATIVE_ROADMAP.md`, `PHASE2_STATUS.md`, `LOADING_TIMES.md`,
`DESIGN_OVERLAYS.md` e nel runtime (`recomp/runtime/*.cpp`), più alcune letture dirette del codice generato
(`work/gen/<immagine>/raw/func_<addr>_0x<addr>.cpp`). Non sostituisce quei file: per ogni dato c'è la fonte.

Legenda: **[F]** verificato (c'è una prova: file, indirizzo nel codice generato, log, misura); **[I]** ipotesi o
deduzione dalla forma del codice/dei dati; **[?]** aperto. Dove la fonte è un progetto esterno (`ext/pes6decomp`,
nomi tipo `Pes6...`) e non l'abbiamo verificato, lo scrivo (**[D]**, come in `MEMORY_MAP.md`). Gli indirizzi sono
della build PAL SLES-542.03: sotto 0x900000 ELF residente e BSS, 0x930000-0xCCD980 `game.ovl`, da 0xE07000 l'heap.

Convenzioni di unità (da `MEMORY_MAP.md`, tutte [F]): unità logiche ~255/metro, x lungo il campo, y verticale con
**negativo = su**; angoli u16 (0x10000 = giro); coordinate di render `render = (-x, y, z) / 5`; schermo
`px = X/W - 1792` nel buffer 512x512 (centro GS 2048).

---

## 1. Stack delle scene

**Stack a 3 livelli a `0x510FD0`**: 3 coppie `{u32 id, u32 frames}` (`MEMORY_MAP.md` §1; letto in
`pes6_scene.cpp` con `memcpy(t.st, rdram+0x510FD0, ...)` e in `pes6_state.cpp`). Il livello 0 è la scena corrente;
`0x510FD8` è il sotto-stato della scena 0 (boot a 10 passi, `PHASE2_STATUS.md` Session 2) [F].

**Dispatcher `0x17A3C0`** [F: `work/gen/main/raw/func_0017a3c0_0x17a3c0.cpp`]: una catena di `beq` sul valore di
`0x510FD0` che fa un `jal` alla funzione di quella scena, una volta per giro del main loop (§2). Mappa letta dal
disassemblato:

| id scena | funzione | cosa è | prova |
|---|---|---|---|
| 0 | `0x1B4850` | boot (10 passi, caricamento file, upload suono); passa a 1 | [F] disasm + `PHASE2_STATUS.md` Session 2 |
| 1 | `0x2CBE20` | dialogo PAL 50/60 Hz (`bootset.ovl`); passa a 2 | [F] disasm; `PHASE2_STATUS.md` ~l.1184-1195, `pes6_scene.cpp` commento "level 0 = 1" |
| 2 | `0x17AA60` | boot/memory card/logo: carica `defaultdataset`, `memorycard`, `ime` | [F] `LOADING_TIMES.md` ("2 boot/memory card"), Session 3 |
| 3 | `0x17A780` | titolo (`title.ovl`: logo KONAMI/JFA, "PRESS ANY BUTTON") | [F] `pes6_scene.cpp` ("3 title.ovl") |
| 4 | `0x2404C0` | menu (principale, impostazioni, selezione squadra) | [F] `LOADING_TIMES.md`, `MEMORY_MAP.md` |
| 5 | `0x2F79A0` | selezione/pre-partita (select1, formazione); anche livello 1 sotto la 9 | [F] stack `(9),(5),(0)` in `PHASE2_STATUS.md` Session 23 |
| 8 | `0x1F8860` | **partita** (anche calcio d'inizio, intervallo) | [F] `MEMORY_MAP.md` §1 ("8 = match"), `pes6_state.cpp` |
| 9 | `0x237E90` | ingresso in campo / pre-partita (`enter.ovl`, poi caricamento) | [F] `PHASE2_STATUS.md` Session 4, 23 |
| 6, 7, A, B, C, D, E, F, 0x64, 0x65 | `0x2D4D00`, `0x210E70`, `0x20B4D0`, `0x2684E0`, `0x3618F0`, `0x23A910`, `0x262BD0`, `0x308410`, `0x17AC60`, `0x17AFE0` | non esplorate | [I] dai siti di load overlay in `work/overlays/module_table.md`: `0x210E70` installa/carica `league_common`/`leaguecup`/`masterleague` (campionato/ML), `0x23A910` carica `ending`, `0x2D4D00` `ime`/`edit`, `0x20B4D0` `game.ovl` |

Sequenza tipica osservata [F] (`LOADING_TIMES.md`, `PES6_SCENE_LOG=1`): 0 -> 1 -> 2 -> 3 -> 4 (menu) -> 5 -> 9 (con
livelli 1 = 5 e 6: "9/5 -> 9/6" è il caricamento pre-partita) -> 8. Il valore a `0x3E9988` (`Pes6MatchScene_Phase`)
vale 8 per tutta la partita [D]/[F]. Il livello 1/2 dello stack non è decodificato oltre i casi 9/5, 9/6 [?].

Uso nel runtime: `PES6_SCENE_LOG`, `PES6_SKIP_INTRO`, `PES6_GS_RECORD_SCENE`, `PES6_LOAD_TURBO` (turbo dei
caricamenti su scene 0/2/9, non 1) e `pes6_state.cpp` (match = livello 0 == 8; `PES6_STATE_MATCHREL`) leggono tutti lo
stack nel dispatcher o nel frame start. Dopo l'ingresso (9) il tempo di avvio pre-partita misurato: 261 vblank a 50 Hz
(`LOADING_TIMES.md`).

Altro: tabella per-scena di funzioni di frame a `0x374910[ *(u8*)0x3FAE64 ]`, chiamata da `0x1210E0` [F] (disasm:
`lbu 0x3FAE64`, `lw 0x374910+4*idx`, `jalr`); in partita l'indice è 0 [I, `MEMORY_MAP.md`].

---

## 2. Ciclo principale e tick

### 2.1 Il giro del main loop [F]

`func_001201b0` (`work/gen/main/raw/func_001201b0_0x1201b0.cpp`) è il main loop. Ricostruito dal disassemblato:

```
init 0x120290
repeat while byte 0x3F77A5 == 0:           # flag di uscita
    0x153E20                               # pre-frame: tra l'altro 0x17A670, 0x145BB0, 0x2D7590, 0x154110 (pad), 0x2CE1C0 ...
    if byte 0x3F77A4 == 0:  0x17A3C0       # dispatcher delle scene (§1)
    0x120E80                               # Pes6Task_RunFrame: lista di task a 0x3FAE50 (nodi +8 funzione, +0xD flag draw) [D]
    0x1210E0                               # "frame start" (vedi sotto)
    0x120450
cleanup 0x120240
```

- **`0x1210E0`** [F, disasm]: chiama `0x1814C0`, `0x2FB2B0`, `0x1CDB60`, poi la funzione di frame della scena
  `0x374910[*(u8*)0x3FAE64]`, poi, secondo il bit 0 del byte `0x3FAE65`, `0x13EA20` o `0x13E310`
  (`Pes6Display_SendFramePacket` [D]). Sessione 2: fa `WaitSema(sem[0])` (`PHASE2_STATUS.md` l.1157). **Nota sul nome**:
  nei documenti si chiama "inizio frame" ed è l'aggancio di `pes6_state.cpp`, ma nel main loop viene *dopo*
  `0x120E80` (i task di disegno); è una convenzione di nome, non di ordine [F, disasm] (l'ordine esatto rispetto a
  quando viene costruita la lista del frame è da chiarire, §10).
- **`0x13EA20`** [F, disasm: legge `0x4FDC12`/`0x4FDC11`, chiama ripetutamente `0x14AAA0`] è l'attesa: il main loop
  aspetta che siano passati `interval` vblank dall'ultimo frame. `0x14AAA0` legge il contatore vblank; il runtime lo
  sostituisce per limitare il byte (`PES6_FRAME_INTERVAL_MAX`, `pes6_pacing.cpp`). Byte `0x4FDC11` = intervallo,
  `0x4FDC12` = modo, setter `0x13E2D0` [F, `PHASE2_STATUS.md` Session 39].
- **Handler vblank `0x134750`** (`Pes6Vblank_Handler`, swap dei buffer [D]); chiamate osservate: `0x101EF8`, `0x1388D0`,
  `0x101D18`, `0x101098`, `0x102228` [F, disasm]. Il thread principale cede ai thread di caricamento a ogni frame
  (`WaitSema` in `0x1210E0`, thread 8 prio 28 / 9 / 10) [F, `PHASE2_STATUS.md` Session 2].

### 2.2 Relazione frame di gioco / vblank / 50 Hz

| Fatto | Valore | Prova |
|---|---|---|
| Video PAL, 512x512 interlacciato (SMODE2 = 1, field mode) | 50 Hz di vblank | [F] `PHASE2_STATUS.md` Session 38 (SMODE2) |
| Intervallo di frame in menu | 1 vblank | [F] `PES6_FRAME_INTERVAL_LOG`, Session 39 |
| Intervallo di frame in partita | **1** (50 img/s); il **prepartita/ingresso** usa 2 (25 img/s): `game.ovl` `0xC394FC-0xC3952C` imposta 2x e modo 2, poi il modo 2 torna a 1 prima del calcio d'inizio | [F] misura del 28/11 (sotto); Session 39 aveva attribuito il 2 alla partita |
| Passo di logica in partita | **1 per vblank (50 Hz)**: il loop `0x13AE70` gira `interval` volte per frame disegnato; orologio `0x591E0C` -1 per vblank in gioco | [F] `MEMORY_MAP.md` (orologio contro HUD), Session 40; test `runs/fa` (30.800 passi = 10,3 min) |
| Passo di movimento | `speed/256 * 1.2` per vblank (dt = 1,2: PAL scalato su velocità NTSC) | [D]; [F] su 191 campioni |
| `PES6_FRAME_INTERVAL_MAX=1` | disegna la partita a 50 img/s, stessa velocità di gioco | [F] Session 39 |
| `PES6_SKIP_ENTRANCE=1` | aggira il raddoppio: l'intervallo resta 1 (bug noto) | [F] `PHASE2_STATUS.md` ~l.2660, `NATIVE_ROADMAP.md` l.295 |
| NTSC 60 Hz | The PAL dialog sets `0x529AA8` to 0 for NTSC or 1 for PAL. Start writes ticks/s at `0x591BE4`. Movement uses dt = 60 / Hz. The launcher follows `SetGsCrt` with `PS2X_VBLANK_HZ=auto`. | [F] `runs/n60`, `PORT_STATUS.md` §7.38 |
| Pipeline: la lista del frame n va al GS durante il frame n+1 | 20,0 ms da inizio frame a fine disegno | [F] `NATIVE_PORT.md` §2.20 |

**Misura del 28/11 (risolve l'incoerenza) [F].**
- Run deterministiche, con `PES6_STATE_LOG` (una riga per chiamata di `0x1210E0`), `PS2X_FRAME_END_LOG` (una riga per
  fine di immagine del gioco, alla FINISH) e l'orologio `0x591E0C` letto a ogni vblank.
- Due percorsi: con `PES6_SKIP_ENTRANCE` e con l'ingresso vero (`mc_to_match.txt`).

| Fase | intervallo (`0x4FDC11`) | immagini | `0x1210E0` | orologio |
|---|---|---|---|---|
| prepartita/ingresso (scena 9), es. vb5560–5770 | **2** (ogni tanto 1 per pochi vblank) | 0,50 per vblank (25/s) | **una per immagine** (105 in 210 vb) | fermo |
| partita (scena 8), es. 1000 vb dopo l'inizio | **1** per tutta la partita (`vb8230 frame interval 1` subito prima della scena 8; nessun cambio fino a vb15000) | 1,00 per vblank (50/s) | una per vblank (1000 in 1000) | −1 per vblank |

- **Quindi `0x1210E0` è l'inizio del frame del main loop, non della logica.** Gira una volta per immagine disegnata.
  `MEMORY_MAP.md` ("una volta per vblank in partita") ha ragione per la partita perché lì l'intervallo è 1.
- Il passo di logica resta **uno per vblank**: il loop `0x13AE70` gira `interval` volte per immagine.
- L'intervallo 2 "della partita" (sessione 39) è in realtà del **prepartita**. Il modo 2 a `0x4FDC12` passa da solo da 1 a
  2 e viceversa (adattivo [I]: su PS2 vera la partita potrebbe scendere a 2 quando il frame non sta in 20 ms; da noi la
  CPU emulata finisce sempre in tempo).
- Il ritorno a 1 a inizio partita avviene anche con l'ingresso vero, non solo con `PES6_SKIP_ENTRANCE`.

**Per interpolazione e rollback:**
- **One logic tick per vblank** at 50 Hz (PAL) or 60 Hz (NTSC).
- At frame interval 1, `gsHwFrameEnd` supplies an image every 20 ms or 16.67 ms respectively.
- Se l'intervallo salisse a 2, un'immagine coprirebbe 2 tick di logica. Lo snapshot di rollback va preso per tick
  (vblank), non per immagine; l'interpolazione resta per immagine.

Stato di determinismo [F]: due run x1 con `PS2X_LOCKSTEP=1` sono identiche dai menu al calcio d'inizio
(`NEURAL_UPSCALE.md` §7, citato in `NATIVE_ROADMAP.md` §5.2); le run lunghe divergono intorno a vblank 7200-8000 se
non ci sono fermate (l'IOP avanza in tempo host) [F/I, `NATIVE_ROADMAP.md` §5.2]. `PS2X_DETERMINISTIC=1` e
`PS2X_STATE_HASH_EVERY=<n>` esistono per verificare.

---

## 3. Liste di disegno e oggetti

### 3.1 Percorso del 3D [F salvo dove indicato]

```
0x120E80 Pes6Task_RunFrame  (task in lista 0x3FAE50, ciascuno con flag draw a +0xD)
 ├ 0x17B2C0 Pes6World_DrawTask (prio 0x0B)                                    [D]
 │   ├ stadio: 0x17B6B0 -> 0x142EC0 / 0x1428B0 -> Pes6Model_Draw
 │   └ per voce di Pes6World_ModelList 0x510FF4 (next +304, modello +52): Pes6Model_DrawSkinned 0x142E10 [D]
 │         ├ Pes6BonePalette_Build 0x141C90 (palette = vista x ossa, 64 B/matrice, nel ring grafico) [D]
 │         └ Pes6Model_Draw 0x142ED0 -> 0x144470 -> per ogni parte 0x1435B0
 │               ├ pacchetto VIF costruito nello scratchpad 0x70000000 (helper 0x1440E0), copiato nel ring 0x43C880
 │               ├ 0x143EA0: scelta del kernel (clipping) + materiale (TEX0 da Pes6TexCache_Bind 0x146040)
 │               └ morph di volti/mani su VU0: 0x141470 -> 0x141660 (VIF0 MSCAL)
 ├ 2D: Pes6DrawList_RenderLayer0..3 0x1EC100-0x1EC130 -> Pes6DrawList_Render 0x1EC140 (4 layer a 0x52B170) [D]
 │     -> Pes6VifPacket_EndAndSend 0x1F5040: GIF via VIF DIRECT (PATH2), senza VU1                [D/I]
 ├ upload texture: Pes6GsPacket_AppendImageUpload 0x138F00, slot VRAM a 0x507A90 (24 B)            [D]
 └ ring di pacchetti: Alloc/Commit/Reset 0x1398B0/0x139C70/0x139E40, ring 0x43C880, sync su VIF1_MARK [D]
display: 0x13E310 SendFramePacket, copia frame -> display in 16 sprite [D/F Session 39]
```

I nomi `Pes6...` e gli indirizzi segnati [D] vengono da `ext/pes6decomp`; quelli sotto [F] sono stati usati e verificati
dagli hook del layer nativo (`recomp/runtime/pes6_native.cpp`: "hooks on 0x142ED0/0x142E10/0x142EC0/0x1428B0/0x143410/0x1435B0").

### 3.2 Hook e firme [F: `pes6_native.cpp`]

- `Pes6Model_Draw(model=a0, a1, matrix=a2->r6, a3, a4, a5)` a **`0x142ED0`** (hook `hookModelDraw`). Il chiamante `ra`
  identifica l'oggetto, perché i modelli stanno nell'heap e cambiano indirizzo tra le run.
- **`0x1435B0(model, part, cursor, a3) -> cursor`**: costruisce nello scratchpad il pacchetto DMA/VIF1 di una parte. Il
  limite con cui il gioco svuota lo scratchpad è 6.144 byte (`NATIVE_PORT.md` §1.3). Il layer nativo vi inserisce due
  tag (VIFcode NOP con `num` 0xA0|seq per inizio, 0xB0 per fine) che viaggiano con i dati.
- `0x143EA0`: scelta del kernel e blocco materiale; un DMA CNT con UNPACK V4-32 num 9 contiene i 7 registri A+D del
  materiale (TEX0, TEX1, MIPTBP1/2, CLAMP, ALPHA, FOGCOL) [F, `NATIVE_PORT.md` §1.4].

### 3.3 Record della parte (`part`, il secondo argomento di 0x1435B0) [F da `pes6_native*.cpp`, `NATIVE_PORT.md`]

| Offset | Significato | Prova |
|---|---|---|
| +0x00..0x2C (parole) | `pw[2]` = offset del blocco dati; `pw[3]` = numero di qword; `pw[5]` = n. voci morph (volti); `pw[6]` = offset della lista morph; `pw[7]`, `pw[9]` = conteggi liste ossa; `pw[8]` = offset dati (`part + part[8]`) | `pes6_native_objects.cpp` `objectPrepare`, `NATIVE_PORT.md` §2.1, §2.5-2.6 |
| +0x1C / +0x20 | numero e puntatore lista ossa 1 -> palette `*(0x3E97FC)` -> VU `part[11]+4i` | `NATIVE_PORT.md` §2.5 |
| +0x24 / +0x28 | numero e puntatore lista ossa 2 -> palette `*(0x3E97FC+4)` -> VU `part[12]+4i` | idem |
| **+0x40** | tipo di parte (1/6 = non illuminata campo/stadio, 2 = illuminata prog. 0x60, 3 = illuminata prog. 0x70, 4) | `pes6_native_objects.cpp` ~l.1712-1767 |
| **+0x41** | flag; != 0 = via non supportata dal layer nativo | idem |
| **+0x44** | kernel alternativo (0xE0 back-face) se `0x4FDFB0` == 0 | idem |
| +0x48/+0x4C, +0x60, +0x70 | parametri luce/materiale usati dal programma 0x70 | `NATIVE_PORT.md` §2.2 |
| **+0x58** | float; > 0 con `0x4FDF10` != 0 = passata extra `0x143D30` | `pes6_native_objects.cpp` ~l.1722-1735 |
| (istanza parte, altro oggetto) | header `fffe0003`; **+0x1C = palette di 19 matrici** (stride 0x40), +0x20 fine | `MEMORY_MAP.md` §5 |

Byte di stato globali che cambiano il comportamento di una parte [F, `pes6_native_objects.cpp` `objectWants`]:
`0x4FDFBC` (modo ombra: header 0x150, kernel 0x130), `0x4FDFBD` (clipping completo = kernel 0x140),
`0x4FDFB0`/`0x4FDFB1` (kernel 0xE0), `0x4FDF10` (passata extra), `0x4FDF04` (puntatore al buffer dei vertici morphati dal
VU0), `0x3E97EC` (palette ossa attiva, `Pes6BonePalette_Active` [D]), `0x3E97F0`, `0x3E97FC` (palette), `0x3E981C`
(indice di partenza), `0x3E9808` (blocco luci: `*(0x3E9808)+0x400`, 13 qword), `0x4FDFC0` (luci), `0x4FDFD0...0x4FE020`
(costanti di proiezione, nebbia, guard band).

### 3.4 Programmi VU1 [F salvo la colonna "contenuto" = I]

| Entry (VU addr) | Quando | Contenuto |
|---|---|---|
| **0x10** | header parte rigida (palette non attiva) | setup: ILW header, 4 righe matrice, JALR a routine di formato (0x578...) |
| **0x150** | header parte skinned (palette attiva) | skinning con matrici indicizzate (`Pes6BonePalette` già vista x osso); sempre in coppia con 0x130 |
| **0x60 / 0x70** | tipo 2 (e 4) / tipo 3: luci | luci: blocco in `*(0x3E9808)+0x400`; 0x60 non scala per q15.x, 0x70 sì |
| **0x90** | matrice UV 2x3 (kit e atlante) | attivo se `*(*(a3+0xC)+part[13]) != 0`, blocco `*(a3+0x20)+part[13]*64` |
| **0xD0** | kernel standard | `Q=1/W`, `x=2048+1430*X*Q`, `y=2048+1906,67*Y*Q`, `z=-192+3,29e6*Q`, fog `233+(11225+1)*Q`, guard band, FTOI4, STQ |
| **0xE0** | back-face | segno del prodotto vettoriale 2D degli ultimi due spigoli |
| **0x130** | kernel ombra | alpha dalla routine 0x358 (altezza osso, VU 1007 = `0x376480/0x376490`); 4 passate, una per luce |
| **0x140** | clipping completo (campo, stadio, primi piani) | clipper Sutherland-Hodgman (0x3160/0x35A0/0x3858/0x3948) |
| 0x80, 0xA00, 0x700, 0x480, 0x680 | MSCAL osservati nelle prime sessioni (`PHASE2_STATUS.md` ~l.1268) | non classificati [?] |

Dimensione microcodice: 15.816 byte, blob a `0x3BF698`, 15 blocchi MPG [F, `NATIVE_ROADMAP.md` §2.2].
Frequenze in partita ogni 20.000 programmi: 0x10 ~5-9k, 0x140 ~3-8k, 0x130 = 0x150 ~0,5-4k, 0xD0 0,4-2,8k (`PS2X_VU1_PROGSTATS`).
Il VU1 è software-pipelined e dipende dalle latenze (Q, flag CLIP): un modello senza orologio non è esatto [F].
Il VU0 fa solo macro mode (morph di volti/mani); il VU1 ha 5-8 microprogrammi [F, `PHASE0_REPORT.md`].

### 3.5 Tipi di oggetto in partita e peso [F, `NATIVE_PORT.md` §2.17 e attribuzione `attrib1`]

Chiamante (`ra`) che identifica l'oggetto, parti per immagine (partita, vb4778-5027, 250 immagini), quota di primitive GS:

| Oggetto | Chiamante | Parti/img | Primitive GS | VU1 |
|---|---|---|---|---|
| giocatori (corpi, 5 modelli condivisi tra squadre) | `0x17BB70` -> `0x144470` | 125,0 | 41,0% | 55% (con teste) |
| teste/volti (18 modelli, morph su VU0) | `0x142860` -> `0x144470` | 55,6 | 33,7% | |
| ombre (skinned, 4 luci; 40 giocatori + 4 palla) | `0x17B4F0` -> `Pes6Model_DrawSkinned` `ra 0x142E88` | 46,5 | 20,4% | 31% |
| campo, stadio, folla, rete, cartelloni (tipo 6) | `0x1826C8` (8 modelli) | 25,3 | 2,8% | 12% |
| palla (3 parti di tipo 3, 107/106/31 vertici) | `0x17BCEC`, profondità 1 | 3,0 | iniettata | 1,3% |
| 2D: HUD, radar, testi, setup | draw list `0x1EC140` | | **2,1%** | 0 |

Totale: 19 `Pes6Model_Draw` e 242 parti per immagine; 97,9% delle primitive GS è coperto dall'inventario.
Arbitri e guardalinee hanno istanze proprie (`MEMORY_MAP.md` §5 [I]).

### 3.6 Ordine dei disegni in un'immagine di partita [F, log abbinamenti vb5591, `NATIVE_PORT.md` §3.1]

1. stadio (5 modelli) -> 2. **tutte le ombre** (40 dei giocatori + 4 della palla, già sul prato) -> 3. altro stadio ->
4. **i giocatori in un blocco contiguo** (corpo `01b34120` x N, ciascuno seguito dalla sua testa) -> 5. palla ->
6. un ultimo modello dello stadio -> 7. HUD/2D -> 8. copia frame -> display (16 sprite).
Le ombre sono dunque disegnate prima dei giocatori ed entrano nella depth GS Z16/Z24 (`TEST=0x5000d`, ZTST GEQUAL).

### 3.7 Stato del layer nativo (per orientarsi) [F, `NATIVE_PORT.md`]

- Oggetti nativi (`PES6_NATIVE=ball,ballshadow,shadows,players,all`): ricostruiscono le primitive del VU1 in C++ e le
  iniettano come GIF nello stesso punto; palla, ombre, giocatori, stadio identici al pixel in verifica (183/183 e
  139/139 immagini; solo triangoli ad area nulla differiscono).
- `PES6_NATIVE_SKIN`/`PES6_NATIVE_GPU`: skinning e proiezione sul GPU, mesh residenti (206 blocchi, 236 KB).
- `PES6_RENDERER=own[:players][:msaa][:shadows][:stadium]`: shader nostro (luce per pixel, mipmap, MSAA), pannello
  "Giocatori ridisegnati"; `PES6_TEX_DUMP/REPLACE` (texture pack per hash dei texel). Il target GS e la Z restano
  emulati (formato GS): niente HUD o camera propri finora.
- `PES6_INTERP=1`: interpolazione tra tick (ossa, camera) a 144 Hz.
- Non ancora nell'inventario: materiale completo (TEX0/CLUT di `Pes6TexCache_Bind`) e gli oggetti 2D.

---

## 4. Telecamera

> Dettaglio (30/11): `GAME_CAMERA.md` (chi scrive/legge ogni matrice, valori dal vivo con `PES6_GAME_PROBE=cam`,
> proiezione allargata alla fonte `PES6_WIDE_SOURCE`, piano fase 2a); tipi in `recomp/runtime/pes6_game_types.h`.

### 4.1 Modulo camera (unità di render) `0x3FB0A0-0x3FB410` [F, `MEMORY_MAP.md` §4]

Ricalcolato da `func_0012A110` quando il byte sporco `0x3FB402` è impostato; getter `0x129B60-0x129C60`; la camera
world-to-view è scritta da `0x12A0D0`.

| Indirizzo | Contenuto | Conf. |
|---|---|---|
| `0x3FB230` (copia `0x3FB270`) | world -> view (vettori riga, unità di render). Usata come "camera" dal VU1: matrice parte = `draw matrix x 0x3FB230` | [F] (occhio -> (0,0,0), bersaglio -> (0,0,dist)); usata dal layer nativo |
| `0x3FB3B0` | inversa (view -> world); riga di traslazione = occhio | [F] |
| `0x3FB1B0` | view -> screen (`sceVu0ViewScreenMatrix`, `0x104398`): focale 1430 (x) / 1906,67 (y), centro 2048 | [F] |
| `0x3FB2B0` | **world -> screen**: `[xr yr zr 1]·M -> (X/W, Y/W)` in coordinate primitive GS | [F] (tutti gli overlay su frame catturati) |
| `0x3FB2F0`, `0x3FB330`, `0x3FB0F0` | world->screen senza offset 2048; **clip** (m00 = 2·focale/larghezza di clip: 5,586 / 7,448, test di visibilità); focale 1430 | [F] (`GAME_CAMERA.md` §2) |

FOV: orizzontale 2·atan(256/1430) = 20,3 gradi, verticale 15,3 gradi sul buffer 512 linee [I, derivato]: è una camera
telefoto, tipica del gioco. Costanti `near 50`, `far 16000`, `focal 1430` a `0x520570` [I].

### 4.2 Stato camera di partita (unità di gioco) `0x520540` (corrente) / `0x520460` (frame precedente) [F]

`0x520590` occhio, `0x5205A0` bersaglio, `0x5205B0` distanza, `0x5205C0` vettore avanti (assi render), `0x5205D0` pitch/
yaw/roll (rad), `0x5205E0` matrice camera -> mondo passata a `0x12A0D0` ogni frame (sessione 17).

### 4.2b Culling per oggetto (frustum) [F lettura statica + misura dal vivo, `NATIVE_PORT.md` §3.9]
- `0x142B80` (per camera) costruisce dalle matrici `0x3FB1B0` le scale di culling: x `2·focale/larghezza` in `0x4FDFF0`
  (frustum "schermo", blocco `0x4FDF00 +0xF0/+0x100`), 4×4 per le parti in `0x4FE030`, banda di guardia `0x4FE010/0x4FE020`
  (`2·focale/4080`, non scarta: serve ai kernel di clipping).
- Modello intero: `0x1420F0` (da `0x142ED0` e `0x1428B0`), `vclipw` sugli spigoli delle sotto-scatole con la copia nel
  contesto `*(gp-0x5B74) +0xF0`; flag AND/OR in `0x4FDF0C..0x4FDF0F`, ritorno 1 = scartato.
- Parte: `0x142090` → `0x134120` (AND dei flag di clip degli 8 spigoli), da `0x144470` e `0x143410`.
- Clip space semplice `|x|,|y| <= w`: per il 16:9 basta scalare le x di `0x4FDFF0` e `0x4FE030` (fatto con `PES6_WIDE`).
- **Nessun altro test 4:3 lato EE** (lettura statica del 28/11 sera, ~85%): solo `0x142B80` scrive `0x4FDFF0`/`0x4FE030`;
  `0x142ED0` e `0x1428B0` ricopiano a ogni modello il blocco `0x4FDFD0..0x4FE070` nel contesto `*(gp-0x5B74)`
  (+0xD0/+0xE0 proiezione, +0x90..+0xC0 matrice parti, +0xF0/+0x100 schermo, +0x110/+0x120 banda di guardia), poi
  `0x1423D0` fa `ctx+0x50 = ctx+0x90 × locale`. I giocatori passano da `0x17B2C0` → `0x142E10` → `0x142ED0` (non da
  `0x1428B0`, che è palla/oggetti di `0x17B6B0`); il filtro della lista modelli di `0x17B2C0` (lista `0x510FF4`, passo
  0x130, campi +0x114/+0x118) non guarda lo schermo. Nell'overlay game nessuna proiezione dei giocatori con confronto
  sulla larghezza. Misura dal vivo (`PES6_WIDE_CULL_LOG`): il test per parte scarta ~69.000 parti ogni 5 s a 4:3 e
  ~56.000 a 16:9 (13.000 in più disegnate).
- **Il "pop-in" ai lati in 16:9 era nostro, non del gioco:** il percorso lean del renderer (`drawLean`) scartava i
  triangoli fuori dallo scissor del GS (512 di larghezza, cioè il 4:3); un oggetto tutto nella banda laterale spariva e
  compariva appena toccava il 4:3. Corretto in `gs_fast_metal.mm` (`wideRect`, solo con `PES6_WIDE` e il target nostro).

### 4.2c Camera di partita: chi la scrive, tipo, FOV (29/11) [I = statico, F dove indicato]

- **Correzione a `MEMORY_MAP.md`:** la camera di lavoro è **`0x520570–0x52063F`**; `0x5203C0`/`0x520490` sono i due
  buffer (indice `0x5203B0`, puntatore `0x5203B4`) in cui `Pes6Camera_UpdateFrame` (`0x1A4150`, chiamata da `0x120E90`)
  copia il blocco di 0xD0 byte dopo `0x1A3C90` e `0x1A3AC0` (matrice con `sceVu0CameraMatrix` e roll).
  | Indirizzo | Campo | Scritto da |
  |---|---|---|
  | `0x520570` / `0x520574` | near (50) / far (16000) | `0x1A56D0` |
  | `0x520578` | **focale in pixel**: 1430 in gioco [F], ~497 nelle inquadrature scriptate [F] | `0x1A5670` |
  | `0x520590` | **occhio** xyz | `0x1A55F0`/`0x1A5620`, `0x1A4210` |
  | `0x5205A0` | **bersaglio** xyz (la domanda aperta) | `0x1A5520`/`0x1A5550`, `0x1A4210` |
  | `0x5205B0` / `0x5205C0` | distanza / vettore avanti | ricalcolati |
  | `0x5205D0..D8` | pitch / yaw / roll | `0x1A3C90`, `0x1A48A0` |
  | `0x5205E0` | matrice camera→mondo (→ `0x12A0D0`) | `0x1A3AC0` |
- **In gioco:** dispatcher `0x204D90` sul byte di scena `0x592730` → `0x200080` legge occhio/bersaglio, chiama
  `0x1FDF00` (modo della camera da **`0x592743`**, tabella `0x3D3F60`) e li riscrive (`0x2000E8`, `0x200108`).
  Modi 0–5 e 8 → `0x1FE124` (camera laterale che segue la palla; FOV fisso: focale 1430 a ogni frame, cioè FOV
  orizzontale 2·atan(256/1430) ≈ 20,3° sul buffer da 512); zoom = distanza e altezza dell'occhio (righe di 9 parametri
  a `0x3A89F0`, 18 byte per modo; il modo 2 è la camera di default, broadcast/"Wide"?). Modi 6/7 → `0x200120`
  (verticali?), 9–11 → `0x1FF444`, 12 → `0x1FD160`. Formula: bersaglio = (X palla, P1, Z), occhio = (128·X/(P8+16·N),
  P3, Z+P4), con N = `0x592744`, smorzati.
- **Opzione "Camera"** (dal menu): blocco opzioni `*0x530C40` +772+5/+6/+7, copiato a inizio partita
  (`0x26C440..0x26C478`) in `0x592743` (tipo), `0x592744` (N, distanza/zoom), `0x592750` (pad della camera sul
  giocatore, 8 = nessuno). Dal vivo [F]: `0x592743` = 2, `0x592750` = 8. Quale etichetta del menu corrisponde a quale
  indice non è verificato.
- **Test 4:3 legati alla camera** (oltre al culling, che è allargato da `PES6_WIDE`):
  - `0x27AE7C` (in `0x27ADB0`): x schermo del nodo (`+0x1CC`, da `0x1AFDD0`) entro ±128 dal centro, se no niente
    cambio di animazione per gli **attori animati** (oggetti di scena, non i giocatori di partita): in 16:9 la banda
    resta quella; effetto al più cosmetico ai lati.
  - `0x206650`, `0x205BC0`: la **camera automatica del replay** tiene tre giocatori entro x ±210, y ±180 (e uno spread
    ~420 px); in 16:9 inquadra come in 4:3 (i giocatori non escono: è solo più "stretta"). Per usare la larghezza:
    ±280 (210/0.75), non provato.
  - Il gate della lista modelli (`+0x114`/`+0x118`, `0x1AFDD0`) è una dissolvenza per distanza, non per posizione sullo
    schermo; il LOD (`0x1AADC0`) è per profondità. **Nessun test 4:3 che nasconda i giocatori in partita** trovato:
    la pista dei "giocatori al bordo" resta aperta (serve una cattura F9).

### 4.3 Cosa sappiamo e cosa no

- [F] Ogni vblank in partita cambia la w2v (camera "viva" a 50 Hz): 250 matrici diverse in 250 vblank (`NATIVE_PORT.md`
  §2.17). La luce no (un solo blocco in tutta la finestra).
- [F] Il layer di interpolazione mette in lerp posizione e ri-ortonormalizza le matrici di camera tra due tick; i tagli
  (camera, replay, cambio scena) sono riconosciuti da salti > 0,25 su più del 30% delle parti (`NATIVE_PORT.md` §2.19).
- [?] Chi scrive la camera (regole di inquadratura: laterale, "wide", alta, azione, replay), la tabella delle
  modalità camera e la logica di inseguimento: non esplorata. Proposta: watch di `0x5205A0` con
  `PES6_STATE_POKE` (scrive un valore a ogni frame) e `PES6_WATCH_MEM=<addr>` (`pes6_images.cpp`, riporta tra quali
  dispatch cambia una parola) per trovare il writer; poi disassemblare il writer in `work/dis/game.dis`.
- [?] Camera per replay e primi piani (gol, esultanza): usa lo stesso modulo? Probabile ([I], visto in `verify` x3
  nei primi piani con kernel 0x140), ma non tracciato.

---

## 5. Giocatori: posizioni, stato, animazioni

### 5.1 Tabella dei giocatori di partita `Pes6MatchPlayers` `0x58E5B0`, 23 x 0x240 B [F, `MEMORY_MAP.md` §2]

Indice = id di oggetto % 23; **id 1-11 = squadra 0 (casa), 12-22 = squadra 1**; entry 0 è un oggetto separato (arbitro [I],
in (0,0,-2560) al calcio d'inizio). Arbitro e guardalinee come oggetti 23-26 da `0x299FE0` [D]. Verificato su tutti i 22
(`work/mmap/verify_players_ball.png`).

| Offset | Campo | Conf. |
|---|---|---|
| +0x00 | id oggetto | [F] |
| +0x04 | ptr `info` (0x80 B in `0x58DA30 + id*0x80`): +0x00 -> record modello (stride 0x380 a `0x1D8F010...`), il cui **+0x10 = istanza modello** | [F] |
| +0x11 / +0x12 | slot squadra (0-10 titolari) / squadra 0-1 | [F] |
| +0x14 | direzione di porta +1/-1 (squadra 0 = +1 nel primo tempo) | [F] |
| +0x16, +0x18 | classe d'azione e sotto-azione (u8): cambiano insieme al clip dell'animazione nel 92% dei cambi (12/13) | [I] |
| +0x1C | **velocità**, 1/256 unità per tick; passo = v/256 x 1,2 | [F] (191 campioni, errore < 1) |
| +0x28 | direzione di movimento (u16); +0x26 direzione con palla ai piedi [D] | [F] 85% dei campioni |
| **+0x47** | **controllore: pad 0-7, 8 = AI** | [F] |
| **+0xE0** | **posizione** (float x3, unità di gioco, piedi, y = 0 a terra) | [F] (overlay) |
| +0xB0/+0xB4/+0xB8, +0xFC/+0xFE, +0x100/+0x101 | "intento" per giocatore (tasti, direzioni, angoli stick, intensità), scritto da umano e AI | [D/I] `NATIVE_ROADMAP.md` §4.1 |
| +0x1D8 | contatore frame per giocatore | [I] |

Rosa `Pes6MatchSquads` `0x592980` ([2][32] x 0x348): numero maglia -1 a +0x10 [F], id giocatore nel database opzioni a
+0x46 [F] (nomi risolti da `*(0x530C40+5*4)` + id*124), abilità a +0x96 [D], energia/stamina a +0xD8 (16.16) [I]. Allineamenti:
`Pes6MatchLineups` `0x58CE10`, `Pes6MatchPlayerState` `0x5F1E14` [D].

### 5.2 Istanza modello e scheletro [F, `MEMORY_MAP.md` §5]

Catena: giocatore `+0x04` -> info `+0x00` -> record modello `+0x10` -> istanza (heap, indirizzo variabile).

| Offset istanza | Contenuto | Conf. |
|---|---|---|
| +0x50 | matrice radice (unità di render): rotazione y + traslazione = posizione mappata `(-x,y,z)/5` | [F] |
| +0x140 | 4 x {ptr pose, ptr descrittore}: **strato 0 = la posa disegnata**, 1-3 sorgenti di blend | [F] strato 0 |
| +0x160 | 5 x {ptr modello parte, ptr istanza parte} (corpo, testa, ...) | [I] |

Posa per strato: **19 ossa x 0x110 B**; matrice ossa in spazio modello a +0x00 (riga 3 = posizione giunto; anca ~(-4,-445,-26),
piedi ~y -40, testa ~y -650), quaternioni a +0x50..., link a +0x104 (osso successivo) e +0x108 (padre). Posizione mondo di un
giunto = `[t*s, 1]·root`, con s ~0,125 x fattore altezza (0,123-0,13) [F]. Palette che arriva al VU1: istanza parte `+0x1C`,
19 x float[4][4] stride 0x40 = matrici ossa x scala per asse (una immagine disegnata indietro per i giocatori in
movimento) [F]. I nomi delle 19 ossa non sono assegnati [?].

### 5.3 Animazioni

Descrittore di strato (es. `0x1D8F940`): `+0x00` posa, `+0x04` puntatore al clip, `+0x08` tempo in secondi (+0,02 per vblank),
`+0x0C` peso, `+0x10` durata [I]. I clip vivono nei banchi motion intorno a `0x0772000`, `0x10265EC`, `0x11C9xxx` [I].
Frame = tempo x 50 (o x 30 nella frequenza propria del clip [?]).

### 5.4 Cosa manca per i giocatori

- tabella valori `+0x16`/`+0x18` -> azione reale (passaggio, tiro, contrasto, esultanza ...) [?]: dump densi + log del
  clip di strato 0 (`PES6_STATE_RAMDUMP` con burst) e correlazione con frame;
- nomi delle 19 ossa e scala per giocatore esatta [?]: `work/mmap/bonetrace.py` è pronto, serve una `PS2X_VU1_PROGDUMP`
  sull'entry 0x10;
- arbitro/guardalinee (id 0, 23-26) e oggetto 28 (`0x5E1A20`) non decodificati [?];
- da dove l'AI scrive l'intento (`0x96F290` AI, `0x99E470` umano) [I, `NATIVE_ROADMAP.md` §4.1].

---

## 6. Palla

`Pes6Ball_Current = *(u32*)0x3E7574` (**0x5A0B90 in tutte le run**) [D/F]. Struttura (`MEMORY_MAP.md` §3):

| Offset | Campo | Conf. |
|---|---|---|
| +0x10 | **posizione** (float x3); +0x20 posizione al tick precedente | [F] / [D] |
| +0x30 | velocità verticale, 1/256 unità per tick (negativa = su) | [F] |
| +0x50 | velocità orizzontale s32; +0x58 direzione u16 (`vz = -v sin`) | [F] |
| **+0x62** | stato: 0 morta, 1 aria, 2 rotola, 3 ai piedi, 4 piazzata; la partita conta solo con la palla in gioco | [F] 0/1/2; [D] 3/4 |
| +0x6A/+0x6C, +0x74 | effetto: contatore/direzione, spin | [D] |
| +0x84 / +0x88 | ultima azione / frame da allora (0x5 dopo passaggi, 0x1 tiri, 0xF palla morta) | [I] |
| **+0x96** | **id degli ultimi 10 giocatori che l'hanno toccata**, più recente per primo (0xFF nessuno) | [F] |

Il "possessore" non esiste come campo (`0x591E18` valeva il battitore del calcio d'inizio poi 0 [?]): si usa
`touchActors[0]` e, a stato 3, i piedi di quel giocatore. Nel rendering la palla è l'oggetto di `0x17BCEC` con le
sue 3 parti; ombre = lo stesso modello disegnato da `0x142E88` [F]. Liste a `0x591E4C-0x591E56` = giocatori che seguono la
palla [I], ultimo tocco `0x591E57` [D/F]. Orologio: `0x591E0C` (ticks rimasti del tempo, -1 per vblank solo a palla in
gioco) [F]; `0x591DB8` ticks per tempo (15000 = 5 min) [I]; supplementari `0x591E10` [D].

Punti **[?]**: fisica (rimbalzi, attrito, deviazioni sui pali), stati di gioco (fallo, rimessa, corner, rigore, gol, replay,
pausa; candidati `0x591F2C`, `0x591DB7`, `0x591F2E`) e il punteggio mostrato dall'HUD (`0x591EF8[team]` è il contatore per codice
ma scriverlo non cambia l'HUD).

---

## 7. HUD / 2D

> Dettaglio (30/11): `GAME_2D.md` (liste, tipi di oggetto con campi verificati, ordine di disegno, uso per scena,
> piano fase 2c) e `GAME_HUD.md` (componenti in `game.ovl`, punteggio/cronometro/radar/segnalino verificati dal vivo,
> piano fase 2b). Le domande aperte di questa sezione sono risposte là.

- Tutto il 2D passa dalle **draw list**: 4 layer a `0x52B170`, ciascuno con item che hanno la propria funzione di draw a +8;
  `Pes6DrawList_RenderLayer0..3` `0x1EC100-0x1EC130` -> `Pes6DrawList_Render` `0x1EC140`; invio con
  `Pes6VifPacket_EndAndSend` `0x1F5040` come GIF via VIF1 DIRECT (PATH2), **senza passare dal VU1** [D; I per il VIF DIRECT,
  `NATIVE_ROADMAP.md` §2].
- Il 2D è il 2,1% delle primitive GS in partita (`NATIVE_PORT.md` §2.17) e va nel secchio "other" dell'attribuzione perché
  non passa da `0x1435B0`.
- Nell'ordine di un'immagine il 2D viene **dopo** l'ultimo modello 3D e prima della copia frame -> display (§3.6) [F].
- Visibile in partita (catture GS, `PHASE2_STATUS.md` ~l.1563): orologio ("1st 00:00"), punteggio con bandiere, radar con i
  punti dei giocatori, nome del giocatore controllato (carta con il nome, `verify_controller_cursor.png`), didascalie.
- Non fatto [?]: attribuire gli item 2D alla funzione che li crea (quali layer e quali item sono HUD/radar/testo), il formato
  del vertice 2D, e la sorgente di dati di ciascun elemento (il punteggio dell'HUD ha una copia propria: vedi §6). Come
  fare: hook su `0x1EC140` con registro dei chiamanti di item (come `PES6_SCENE`, `NATIVE_PORT.md` §2.17 "oggetti 2D"),
  poi confronto con i campi di `MatchState`.
- Gli upscaler e il renderer fast trattano l'HUD come texture 1:1; l'HUD non è mai interpolato (`NATIVE_PORT.md` §2.19: "2D/HUD
  come al tick N").

---

## 8. Overlay e caricamento

### 8.1 Fatti [F, `PHASE0_REPORT.md`, `DESIGN_OVERLAYS.md`, `work/overlays/module_table.md`]

- Immagini di codice: ELF residente + 26 overlay di codice `MWo3` (37 overlay in `OVER.AFS`), non compressi, caricati
  verbatim a indirizzi fissi, senza rilocazione. 27 immagini di codice in un unico binario nativo.
- Header `MWo3` (`pes6_images.cpp` `activateFromHeader`): `+0x00` magic "MWo3" (0x336F574D), `+0x04` id, `+0x08` indirizzo di
  caricamento, `+0x0C` testo, `+0x10` dati, `+0x14` BSS, `+0x18/+0x1C` tabella inizializzatori statici (vuota in tutti e 37),
  `+0x20` nome (32 B). Tutto il file (header incluso) è copiato all'indirizzo di load; il codice inizia a `+0x80`
  (`PHASE0_REPORT.md`). Fine = `load + 0x40 + text + data + bss`.
- **Tabella slot `0x3E7300`** (`kSlotTable`): 14 indirizzi base: `0x100000, 0x61F800, 0x61F800, 0x802800, 0x8B2800, 0x8F6000, 0x930000,
  0x930000, 0xAE1800, 0xB8F800, 0xCCE000, 0xD07000, 0xE07000, 0x3000000` (impostata da `0x1FC960`).
- **Tabella overlay `0x3A88A0`**: 38 x {file id, slot}; id `0x0004nnnn` = archivio 4 (`OVER.AFS`) voce nnnn; registrata da `0x1FCD30`.
- Richiesta di overlay: `0x1FC840` -> `0x1FCBE0` (lettura asincrona via loader `0x17F9A0`, callback `0x1FCDE0`);
  installazione da memoria `0x1FC830` -> `0x1FCB10`. **`0x1FCEE0`** (`kOverlayPostLoad`) fa BSS, FlushCache, inizializzatori: è
  l'unico punto di aggancio per sapere quale immagine è attiva. `0x1FC850(slot)` (`kSlotRelease`) azzera uno slot.
- Dispatch del runtime: una tabella densa `0x100000-0xD40000` (`kTableBase/kTableEnd`, `pes6_images.h`) con un puntatore host per
  indirizzo; l'attivazione evince le immagini sovrapposte e scrive le voci della nuova; `activeAt(addr)` dice a quale immagine
  appartiene un indirizzo.

### 8.2 Slot e immagini che li condividono [F, `module_table.md`]

| Slot | Base | Immagini (code/data) |
|---|---|---|
| 0 | `0x100000` | ELF residente |
| 1-2 | `0x61F800` | `memorycard`; `gameanime2_dummy` (BSS riservato 0x1E2800) |
| 3 | `0x802800` | `netlib`, `leagueWork` (BSS/heap), `training_situation`, `training_challenge`, `training_explanation` |
| 4 | `0x8B2800` | `select1`, `formation` |
| 5 | `0x8F6000` | `enter`, `title`, `bootset`, `result`, `training_free`, `ending`, `mc_conv` |
| 6 | `0x930000` | **`game.ovl`** (testo 0x36A2C0, ~3,7 MB), `league_common`, `select`, `defaultdataset` |
| 7 | `0x930000` | `lobby` (stessa base di `game.ovl`) |
| 8 | `0xAE1800` | `leaguecup`, `masterleague`, `connect` |
| 9 | `0xB8F800` | `edit`, `https` |
| 10 | `0xCCE000` | `training_common`, `realcondition*` (dati: nomi stringhe per lingua) |
| 11 | `0xD07000` | `ime` |
| 12 | `0xE07000` | `dlheaparea` (heap 0xF83000) |

Nota: il testo di `game.ovl` copre anche gli slot 8 e 9 (`0xAE1800`, `0xB8F800`), quindi caricare uno di quelli lo evince
[F, `DESIGN_OVERLAYS.md`].

### 8.3 Quali overlay sono attivi in partita [F]

In partita (scena 8) risultano caricati: **`game.ovl`** (slot 6, `0x930000`), `enter.ovl` (resta in `0x8F6000` dopo l'ingresso,
poi evinto da un nuovo caricamento), `formation.ovl`, `realconditionE.ovl` (dati), più i moduli 2, 7, 17, 30 nello stato della
Session 23 (`PHASE2_STATUS.md` l.1965: gameanime2_dummy, enter, game, realconditionF [?: indici di `module_table.md`]).
`netlib` resta residente in partita (251 chiamate da `game.ovl` nel suo range) [F, `NATIVE_ROADMAP.md` §5.1]. Il dato
completo "quali immagini sono attive in un frame di partita" è stampato da `pes6::dumpState` (`activations=... active:`) a
fine run; non c'è un'istantanea scritta nei documenti [?]: ottenerla con una run headless che termina nel match.

### 8.4 Caricamenti e tempi [F, `LOADING_TIMES.md`]

- Le letture disco (`sceCdRead`) sono HLE dall'ISO, senza tempi di seek. Il caricamento è legato ai vblank (fade, attese
  fisse, `WaitSema`): a 120 Hz boot + pre-partita passano da 83,8 a 37 s. `PES6_LOAD_TURBO=1` (300 Hz) porta boot -> titolo da
  18,5 a 4,4 s e pre-partita da 5,2 a 1,3 s, con pad e audio silenziati solo nelle scene 0/2/9.
- `PES6_SKIP_ENTRANCE=1`: `enter.ovl` -> override di `0x9087F0` (controllo di skip) che risponde Start [F].

---

## 9. Input (pad, multitap)

- Pad manager `0x155510`: `sceMtapInit` (`0x154CB8`), `scePadInit`, `sceMtapPortOpen(0)`/`(1)` (`0x154DD8`), poi
  `scePadPortOpen(port, slot)` per 2 porte x 4 slot in 8 record da 320 B a **`0x50D8C0`** (indice port*4+slot). Allo start-up
  (`0x2E9380`) apre anche le porte libmtap 2 e 3 (lato memory card) [F, `PHASE2_STATUS.md` Session 41; `pes6_mtap.cpp`].
- Maschera degli slot connessi: `0x155140` (gp-0x5B38): per porta, `sceMtapGetConnection == 1` -> slot A-D (`0xF << 4*port`),
  altrimenti A. Rieseguita dai menu (`0x24A418`, `0x26B804`, `0x26BA7C`) [F].
- Ogni frame `0x154550` legge 8 controller logici tramite `0x1551D0`; mappa logico -> record `0x3C73A0 = {0,4,1,2,3,5,6,7}`:
  **controller 1 = porta 1 slot A, 2 = porta 2 slot A, 3-5 = porta 1 slot B-D, 6-8 = porta 2 slot B-D** [F]. Record per pad
  `0x50D4B0 + i*0x58` (raw, edge, held, repeat, 24 B analogici), stato per pad `0x50D8C0 + i*0x140`, maschera multitap
  `0x3E9838` [D, `NATIVE_ROADMAP.md` §4.1].
- Modo pad: `0x155680` richiede digitale (`scePadInfoMode`, `scePadSetMainMode`); il runtime risponde ID 0x73 analogico [F,
  `PHASE2_STATUS.md` ~l.2491].
- Il runtime emula libpad per porta e slot e libmtap (`PS2X_MULTITAP=both|1|2|none`, `PS2X_PAD_KEYBOARD`,
  `PS2X_PAD_SOURCE=gc`) e gestisce hot-plug; script `P<n>:` per i controller 1-8 [F].
- **In partita** (`game.ovl`, ogni tick da `0x271BA0`) [D da C sollevato, `NATIVE_ROADMAP.md` §4.1; non tracciato a runtime]:
  - `0x99DCB0`: per pad un "controller virtuale" a `0xCB62B0 + pad*0x18` (maschere tasti dopo la configurazione tasti `0x2B9280`,
    6 B analogici a +0x10); `0x99EDE0`: stick sinistro `0xCB6390 + pad*4` (angolo u16, intensità 0..8, ottante), destro `0xCB6370`;
  - per giocatore `0xACFAB0 -> 0xAD0720` (assegna il cursore, scrive +0x47) -> salto in tabella `0xCAB3E0`: modo 1..8 -> `0x99E470`
    (umano sul pad modo-1), 9/10 -> `0x96F290` (AI), 0 selezione. Umano e AI scrivono lo stesso **intento** (+0xB0...+0x101).
  - Tabella cursore per pad `0x592800` (8 x 0x28): +0x10 = id giocatore sotto il cursore (0xFF nessuno), verificato 4/4 [F];
    impostazioni per pad `0x591970` (8 x 0x24) [D]; `Pes6PadAssign` `0x3AA200` (8 x 0x34) solo nei menu [D].
- Il limite di 8 sta in poche tabelle e cicli `<8` (`0x154550`, `0x99DCB0`, `0x99EDE0`, `0xAD0720`; `+0x47 < 8` in `0x99E470`, `0xA06F90`, `0xA6FCB0`,
  `0x9F2940`, `0xB2A080`) [I da C sollevato]. Prova di 6 cursori (4 casa + 2 trasferta) con 8 pad [F, Session 41].
- Latenza: tasto -> schermo ~20 ms di gioco + 12 ms (`PES6_LOWLAT`) [F, §2.20 di `NATIVE_PORT.md`].

---

## 9b. Chi controlla chi, stato della partita, cronometro (29/11) [F = statico + confermato dal vivo, I = solo statico]

Base per "11 giocatori umani". Solo analisi statica (`work/gen`, `work/dis`) e osservazione della memoria in headless
(`PS2X_WATCH_CHANGES`, `PS2X_WATCH_RARE`, sotto), nessuna patch al gameplay. Partita di prova: `work/native/pads/
match_cross_long.txt` (script fino alla partita, poi CROSS ogni 150 vblank), realtime, 1000 s.

### Decisione umano/CPU per giocatore
- **Giro per tick** [I]: `0x271BA0` (tick di partita) → in gioco `0xAD0A20` scorre i 23 giocatori di `0x58E5B0`
  (passo 0x240) e per ogni attivo chiama `0xACFAB0(player)`, che chiama **`0xAD0720(player)` → modo 0..15** e
  smista con la tabella `0xCAB3E0`: modi 1..8 = umano sul pad (modo−1) → `0x99E470` (comandi dal pad) al posto
  dell'AI `0x96F290`; 9/10/11 = AI (9: compagno di una squadra con umano); 0 = caso portiere; 14 = rete.
- **Byte di controllo `player+0x47`** [F]: 0..7 = pad che lo comanda, 8 = CPU. Dal vivo: tutti a 8 dal calcio
  d'inizio (vb4225), il giocatore id 6 (`0x58F374`, byte alto della parola +0x44) passa a 0 (pad 0) quando il
  cursore del pad 0 va su id 6 (`0x592810` = 6). Il limite 8 è nel codice: `+0x47 < 8` in `0x99E470`, `0xA06F90`,
  `0xA6FCB0`, `0x9F2940`, `0xB2A080`; tabelle da 8 (`0xCB62B0` pad virtuali 8×0x18, `0x591970`, `0x3AA200`).
- **Tabella dei cursori `0x592800`**, 8 voci × 0x28, una per pad [F]: +0 pad (0xFF libera), +1 squadra (0 casa,
  1 ospiti), +3/+4 modi, +0x10 id del giocatore sotto il cursore (0xFF nessuno). Dal vivo: voce 0 = pad 0 casa,
  `+0x10` cambia a ogni cambio giocatore (0x0a, 0x0b, 6, 3, 4, …); le voci 1..7 a 0xFF dopo l'assegnazione
  (vb5051). Costruita a inizio partita da `0x24D1B0` dai record dei pad `0x3AA200` (8 × 0x34). `0x592940[squadra]`
  = primo pad di ogni squadra; `0x591F2C` = maschera dei lati con un umano.
- **Cambio giocatore** [I]: `0x999150` (per frame: per ogni cursore, tasto `0x400` del pad virtuale = L1 → nuovo
  bersaglio) e `0x9983C0(player, motivo)` (~52 chiamanti: passaggio, tiro, contrasto, palla ferma) che scrive
  `+0x10` del cursore. La scelta "il più vicino alla palla" passa da helper non ancora seguiti.
- **Il cancello di `0xAD0720`**: `0x591F24` (sotto) deve essere < 8; 4 e 7 = nessun umano; `0x591F14 != 0` forza
  l'AI.

### Stato della partita [F]
- **Macchina a stati gerarchica `0xCBBDE0`** (10 byte, uno per livello; getter `0x9E1C90`, setter `0x9E1D30`).
  Livello 0: 0 prepartita, 1 preparazione, 2 init, 3 pre-calcio d'inizio, **4 in partita**. Livello 1 (in partita):
  **1 = gioco**; a ogni palla ferma la sequenza **10 → 12 → 13 → 14 → 1** (vista dal vivo a ogni interruzione,
  livelli 2/3 come sottopassi). Altri valori (5, 8, 11, 12 indiretto) dallo statico.
- **Tipo di palla ferma `0x591F24`** (0 in gioco). Attribuito dal vivo fotografando la palla (`0x5A0BA0` x, `+4` y,
  `+8` z) quando il byte cambia (`PS2X_WATCH_ALSO`) e dove riparte il gioco; il campo va da x ≈ −13.500 a +13.500
  (linee di porta) e z ≈ ±8.450 (linee laterali):
  | Valore | Significato | Prova |
  |---|---|---|
  | 1 | **punizione** (fallo) | palla dentro il campo, ripartenza vicino al punto (3 casi) |
  | 3 | **calcio d'angolo** | palla fuori dalla linea di porta, ripartenza a (−13.433, ±8.457) (4 casi) |
  | 6 | **rimessa dal fondo** | palla fuori dalla linea di porta, ripartenza a (−12.217, ±2.088), angolo dell'area piccola (7 casi) |
  | 7 | **calcio d'inizio / gol / fine tempo** | prepartita; gol con la palla in rete (x = −13.549, z = −721, run deterministica, `work/native/shots/gi_goal_deterministic.png`); fine del 1° tempo dopo il recupero |
  | 2 | **rimessa laterale** | palla oltre la linea laterale (z = −8.759) con lo script `work/native/pads/throwin.txt` (corri in su), run deterministica, vb9486 |
  | 5 | visto, non attribuito (probabile fuorigioco o rigore) | |
  | 4 | solo statico (`0xB78E00`, tabella `{7,2,6,3,1,4}`, indice 4 → 1 dal gestore del fallo `0xB28BF8`) | |
  Gli stessi tempi degli eventi in due run realtime con lo stesso script (`gi3`, `rs1`): il gioco è riproducibile
  anche in realtime finché lo script è lo stesso.
- **Cronometro**: `0x591F12` = 1 mentre il tempo scorre (si azzera a ogni interruzione); `0x591E0C` = tick che
  mancano alla fine del tempo, parte da **15.000** (0x3A98) e scende di 1 per vblank (`0x270C50`); `0x591E10`
  recupero; `0x591DB8` tick per tempo; `0x591DCD` tempo (periodo); `0x591F13` = 1 a tempo scaduto (visto a
  vb20932, poi recupero fino a vb23442 → `0x591F24` = 7, intervallo). Formula in `0x9A0430`.
- **Punteggio** [F, 29/11]: struttura delle statistiche per squadra a **`0xCBD8E0`**, 756 byte (0x2F4) per squadra
  (puntatore statico in `0xCB3300`, azzerata da `0xC10C0C`): `+0..+6` gol per periodo (`s16` ×4, indice periodo da
  `0xCCAF55`), **`+8` totale** → casa `0xCBD8E8`, ospiti **`0xCBDBDC`**. Confermato dal vivo (run deterministica
  `work/native/pads/goals2.txt`): gol degli ospiti a vb5565 → `0xCBDBDC` 0→1 e `0xCBDBD4` (periodo 0) 0→1; secondo
  gol a vb26266 → 2. L'HUD ne tiene una copia a `0xCCBD04`/`0xCCBD08` (sinistra/destra, scambiate secondo
  `0x591DCC` = lato, tempo pari/dispari) e disegna le cifre in `0xC70A50` (divisione per 10). Scrittori (statico):
  gestore degli eventi `0xC0F230` (registrato da main `0x2BC7EC`, tabella `0xCB3230`): evento 5 autogol `0xC10AB0`
  (accredita l'altra squadra), 6 gol `0xC10B20`, 7 variante `0xC109C0` (anche `+0xA`). La lega legge i totali in
  `0x322600`/`0x30C6BC` (punti 3/1). `0x591EF8` resta il contatore delle sostituzioni; `0x3AFCAC` è un record
  dell'ultimo evento (cambia anche a fine tempo).
- Il gol porta al **visore del replay** (`0xCBBDE0` liv. 1 = 12, liv. 2 = 2): esce con START (lo script lo preme ogni
  300 vblank), poi il calcio d'inizio aspetta un tasto della squadra che lo batte.
### Strumenti di osservazione (runtime, opt-in)
- `PS2X_WATCH_CHANGES=<hex>[,…]`: ogni cambio di quelle parole a ogni vblank (`[watch] vbN addr: old -> new`, al
  massimo `PS2X_WATCH_MAX` righe; attenzione: il cronometro ne produce una per vblank).
- `PS2X_WATCH_RARE=<hex>:<hexlen>[,…]` (+ `_FROM`, `_MAX`): i byte che cambiano poche volte, con vblank e valori,
  ogni 5.000 vblank.
- `PS2X_WATCH_ALSO=<hex>[,…]`: a ogni cambio della prima parola di `PS2X_WATCH_CHANGES`, anche quelle parole (hex e
  float): per fotografare la palla all'evento.

## 10. Cosa manca / prossimi passi (domande aperte)

| # | Domanda | Perché serve | Come scoprirlo |
|---|---|---|---|
| 1 | **Chi scrive la camera di partita** e come sceglie le inquadrature (laterale/wide/replay/primi piani)? | camera propria, camera libera, interpolazione senza "tagli" | `PES6_WATCH_MEM=0x5205A0` (writer tra due dispatch) o `PS2X_WATCH32`; disassemblare il writer in `work/dis/game.dis`; confronto delle matrici `0x3FB230` nei replay |
| 2 | **Quali item della draw list 2D sono HUD/radar/testo** e da quali dati leggono (orologio, punteggio, nomi, radar, barre stamina)? | HUD nostro, risoluzione propria | hook su `0x1EC140` + registro dei chiamanti item (stile `PES6_SCENE`); poi correlare con `MatchState` (`pes6_state`) |
| 3 | **Punteggio e stati di gioco** (gol, fallo, rimessa, corner, rigore, replay, pausa): dove sono? `0x591EF8` scritto non cambia l'HUD | lockstep/rollback (sapere cosa va in sync), HUD nativo, regole 11 giocatori | dump RAM densi attorno ad ogni evento (`PES6_STATE_RAMDUMP=<dir>,<from>,<to>,<every>,<burst>`), diff; run con un tiro scriptato che segna |
| 4 | **Determinismo a lungo** (divergenza a vblank 7200-8000, IOP in tempo host) | prerequisito di rollback/lockstep | scadenze IOP in cicli guest in `EeScheduler` (`m_deadlines`, §5.2 roadmap); `PS2X_STATE_HASH_EVERY` + `PS2X_WATCH32` su parole sospette; confrontare due run lunghe |
| 5 | **Quale stato va nel rollback**: tutta la RAM EE + SPR + VU + IOP (save state già fattibile: 13-26 ms salva, 10-15 ms carica, verificato bit per bit) o solo lo stato di gioco `0x58E5B0...0x5F1E14`? | rollback fine (per ogni vblank) | misurare i byte che cambiano tra due vblank con `PES6_STATE_RAMDUMP burst`; verificare se si possono salvare solo le regioni di `game.ovl` (BSS `0x930000...`) + heap giocatori; tenere fuori memory card |
| 6 | Quale funzione decide tra umano e AI in partita e come si estende a 22 pad? | 11 vs 11 | tracciare i lettori di `+0x47` (elenco in `MEMORY_MAP.md` §6), override di `0xAD0720`; test "un giocatore fisso per pad" tenendo `0x592800+pad*0x28+0x10` e `+0x47` |
| 7 | Tabella `+0x16/+0x18` -> azione e clip di animazione per ognuna | rendering con animazioni nostre, interpolazione ossa migliore | dump densi + correlazione con le frame; estrazione del banco motion (`0x0772000`...) |
| 8 | Formato dei dati esatto di materiali/texture (`Pes6TexCache_Bind` -> TEX0/CLUT) | texture native, shader veri, pack HD senza GS | hook su `0x146040`; ordine in `NATIVE_PORT.md` §2.17 "materiale completo" |
| 9 | Il main loop con intervallo 2: quante volte vengono chiamati `0x1210E0` e la lista dei task per vblank? | tick di rollback e snapshot corretti (§2.2) | `PES6_STATE_LOG=<from>,<to>` con e senza `PES6_FRAME_INTERVAL_MAX=1`, e `PES6_RANGE_TRACE=0x120E80-0x120E84` |
| 10 | Quali overlay sono attivi nel frame di partita e quali slot cambiano durante intervallo/replay? | save state coerenti, dispatch | `pes6::dumpState` a fine run in partita; `PES6_SCENE_LOG` + `PES6_RANGE_TRACE` |
| 11 | Protocollo e sincronizzazione del netcode originale (`netlib`, modo 5 `0x5E3810-0x5E3950`) | solo riferimento (strada B consigliata) | lettura statica di `netlib.ovl`; non prioritario |
| 12 | Arbitro, guardalinee, oggetto 28 (`0x5E1A20`), e il resto dei dati per-giocatore (`+0x10C-0x1B0`) | completezza del renderer | scan di matrici 4x4 (`work/mmap/matscan.py`), diff dei dump |

### Dove stanno gli strumenti [F]

- Lettore di stato: `recomp/runtime/pes6_state.{h,cpp}` (`PES6_STATE_DUMP`, `_EVERY`, `_ALL`, `_RAMDUMP`, `_LOG`, `_POKE`, `_MATCHREL`);
  `pes6::readState(rdram, MatchState&)` utilizzabile da altri thread senza lock.
- Mappa fisica: `docs/MEMORY_MAP.md`; script `work/mmap/*.py` (`overlay.py`, `skel.py`, `matscan.py`, `absrefs.py`, `bonetrace.py`).
- Layer nativo e inventari: `PES6_ATTRIB`, `PES6_SCENE` (`tools/scene_report.py`), `PES6_NATIVE_OUTHASH`; save state `PS2X_SAVESTATE`,
  `PS2X_SAVESTATE_SCRIPT`, `PS2X_STATE_HASH_EVERY`, `PS2X_WATCH32`.
- Codice generato: `work/gen/<immagine>/raw/func_<addr>_0x<addr>.cpp` (con il disassemblato MIPS nei commenti); disassemblati in `work/dis/main.dis`,
  `game.dis`.
