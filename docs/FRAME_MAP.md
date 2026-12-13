# La mappa del frame (12/12)

Che cosa gira, in che ordine e con quale peso, durante una partita intera: lo scheletro per leggere il gioco
dall'alto. Viene da un campionamento e dal codice, non da ipotesi. È il punto 1 di `PORT_PLAN.md` §5.

- **Misura [F]**: `sample` di macOS sul thread del gioco durante una partita intera CPU contro CPU in `LOGIC`
  (`SPEED.md`), menu compresi: 560 s, 282.096 campioni, 3.891 funzioni del gioco viste sullo stack.
- **Albero**: `tools/coverage_from_sample.py <sample> --tree 0.5 --names` stampa l'albero delle chiamate fra funzioni
  del gioco, con la percentuale inclusiva di ogni nodo e il nome o la prima riga che la cita.
- **Nomi**: `docs/function_names.tsv` (indirizzo, modulo, nome, confidenza, ruolo, evidenza). Codex (gpt-6.3-astra)
  li ha proposti leggendo il codice, in lotti con il contesto del campionamento (chiamanti, chiamati, unità di
  traduzione di `ext/pes6decomp`). Verifiche a campione sul disassemblato: `WaitSema` = syscall 68,
  `SleepThread` = 50, `0x181AF0` sulla tabella a `0x51FF38` con i gruppi a `0x397020`, il ciclo `0x1201B0` = le
  cinque chiamate del §2. Le quattro funzioni del tick di partita (`0x271E40`, `0x271DB0`, `0x271BA0`, `0x271080`)
  le ho lette io.
- **Copertura per nome**: il tempo proprio del codice del gioco passa in funzioni con un nome nel progetto. Prima di
  questo lavoro era il **56%**, dopo il primo giro l'**83,5%** (tutte le 551 funzioni sopra lo 0,1% inclusivo hanno
  un nome), dopo il secondo giro (12/12 sera, le 400 funzioni senza nome con più tempo proprio) il **95,1%**:
  718 funzioni in `function_names.tsv`, 499 [F] e 218 [I].

I nomi `Pes6<Area>_<Verbo>` sono descrittivi, non simboli originali. SDK, CRI e zlib portano il nome della
libreria. **[F]** = letto nel codice, **[I]** = dedotto.

## 1. I thread dell'EE

L'albero ha più radici perché il campionatore spezza gli stack dove passano dal codice dell'host (dispatch,
cambi di thread). Le radici vere sono i thread del gioco:

| Thread | Ingresso | Cosa fa | Peso inclusivo [F] |
|---|---|---|---:|
| principale | `0x1201B0` ciclo del frame | §2 | il resto |
| file: lettura | `0x180120` `Pes6File_ReadThread` | richieste 1 → 2: la lettura | 2,1% |
| file: elaborazione | `0x17FEF0` `Pes6File_ProcessThread` | 2 → 3: decompressione zlib (`0x14AD60` → `inflate`) | 2,2% |
| file: completamento | `0x1812D0` `Pes6File_CompletionThread` | 3 → 4 → 0: callback a chi ha chiesto | 1,1% |
| CRI gruppo 2 | `0x15F540` | ADXT riproduzione → ADXSJD → ADXB/ADXPD (decodifica ADX in PCM sull'EE) → DTR/DTX verso l'IOP | 3,5% |
| CRI gruppo 4 | `0x15F648` | ADXF: file system dei flussi (SRD, CVFS, ADXSTM) | 1,8% |
| CRI gruppo 6 | `0x15F738` | terzo gruppo SVM [I] | <0,5% |
| DMA | `0x145120` | completamento della coda DMA (semaforo) | <0,5% |

- **Thread dei file [F]**: creati da `0x17FE20` (3 semafori, 3 thread da 8 KiB, priorità 28–30). Le richieste
  scorrono in code intrusive 1 → 2 → 3 → 4 → 0. Il frame aspetta sul semaforo 0 (`0x17FD60`
  `Pes6File_WaitFrameSync`, 1,7% del tempo in attesa), il lettore sull'1 e l'elaboratore sul 2.
- **Thread CRI [F]**: `0x179E98` `SVM_ExecSvrFunc` esegue fino a 6 callback registrate per gruppo. I thread dormono
  in `SleepThread` tra un giro e l'altro (`0x15F9E8`).

## 2. Il frame del thread principale

```
0x1201B0 ciclo del frame (GAME_INTERNALS.md)
├ 0x120290
├ 0x153E20 pre-frame                                                       3,9%
│ ├ 0x154110 → 0x154550 → 0x1551D0 i pad (PAD.md)
│ ├ 0x1BBCA0 Pes6Menu_RunFrameTasks → 0x1BC080 → 0x1BBD70                  3,0%
│ │   scheduler a 3 fasi (init / update / fine); in partita vi gira il task
│ │   dell'HUD 0xC8AFD0 → 0x1B9250 → 0xC8ADB0 (GAME_HUD.md)                 2,2%
│ ├ 0x26E950 Pes6Sound_UpdateFrame: 7 sottosistemi audio residenti
│ └ 0x17A370 → 0x155A90 → 0x160810 → 0x15EF90: servizio CRI
├ 0x17A3C0 dispatcher delle scene (GAME_INTERNALS.md §1)
│ └ scena 8 = partita: 0x1F8860 → 0x271E40 Pes6Match_SceneFrame           ~12%
│   ├ 0x99DCB0 gli 8 pad virtuali (GAME_INTERNALS.md)
│   └ 0x271DB0 Pes6Match_Update                                            11,2%
│     ├ 0x271BA0 Pes6Match_Tick (×2 con Game speed veloce, 0x591BCE)       §3
│     └ 0x255EF0, 0x24ED10 Pes6Sound_PollCallback
├ 0x120E80 i task del frame (lista a 0x3FAE50)                             12,7%
│ ├ 0x17B6B0 / 0x17B2C0 disegno del mondo e dei modelli                    §4
│ ├ 0x27AA10 Pes6Anim_UpdateMatchActorsTask: animazione dei 23 attori      1,6%
│ ├ 0x182900 / 0x1828D0 / 0x182860 lo stadio in tre passate                 3,4%
│ ├ 0x17C0F0 Pes6World_UpdateModelTransformsTask                           0,9%
│ ├ 0x278610 Pes6Player_UpdateLookTask: dove guardano i giocatori          0,7%
│ └ 0x1EB280 / 0x1EC140 il 2D (menu, HUD)                                   6,5%
├ 0x1210E0 sincronizzazione e display                                      9,3%
│ ├ 0x17FD60 attesa dei thread dei file
│ └ 0x13E310 pacchetto di display, attesa del vblank (0x14AAA0), 0x121490 Pes6Gif_Send
└ 0x120450
```

Le percentuali sono inclusive sull'intera partita, menu compresi. Nei 20 s di sola partita il peso del disegno
sale (§4).

## 3. La partita

```
0x271BA0 Pes6Match_Tick
  salta se lo stato di livello 0 (0xCBBDE0, GAME_INTERNALS.md) è 0–3 e 0x591DD9 > 0
  +1 sul contatore dei tick 0x591DC4 (in moviola, 0x2DCA30: 0x8502B0)
  controlli e AI: 0x9B45F0, 0x9A3210, 0x99EDE0, 0x9B3F60
  per stato di livello 0: 0 0x2719F0, 1 0x271720, 2 0x271480, 3 0x2712A0, 4 (partita in corso) ↓
0x271080 Pes6Match_TickRunning
  in moviola 0x855940; altrimenti per stato di livello 1 (0x9E1C90(1)):
    1  0x9E1DC0 gioco in corso: cursori, giocatori 0xAD0A20, arbitro 0x9B6B90 (GAME_RULES.md)   9,2%
    14 0xBE9C30 riprese: preparazione, piazzamento, presentazione, esecuzione 0xBEA2E0           1,2%
    10 0xBFFA50 fischio · 11 0xBFE430 · 13 0xBF9E80 · 8 0xB28750 · 5 0x9E6140 · 12 *0x5922F8
  poi statistiche (0x2BD8C0), rete della porta, effetti del terreno, registrazione della moviola
```

I meccanismi nuovi visti nel codice da Codex (overlay `game.ovl`) [F salvo dove indicato]:

- **Locomozione**: la classe 7 (`0x97DF20`) manda le sottoazioni 32/33 a `0x97CF20` e la 40 a `0x97D840`.
  Entrambe finiscono in `0x97C490 → 0x930240 → 0x936BC0`. `0x936BC0` legge chiavi di 2 byte (direzione, velocità)
  del moto, specchia la direzione e interpola fra le chiavi. È il ponte fra animazione e movimento.
- **Intercetto**: `0xAAC070` e `0xAABD50` avvolgono `0xAABA00 → 0xAA9F90`. Producono un passo di traiettoria in
  `+0x68` della palla e un punto in `+0x1454/1458/145C`. `0x986DE0` confronta i risultati della squadra.
- **Ricezione**: `0xB17570 → 0xB00DF0 / 0xB13270` sceglie il primo tocco. La geometria del contatto passa da
  `0x9B36C0 → 0x93CD10`, il contatto vero giocatore-palla da `0x9C1230`.
- **Portiere**: `0x9E02F0` valuta la minaccia, `0xC567F0 → 0xC552F0` calcola la posizione,
  `0xC1E6E0 → 0xC20600` sceglie il modo di movimento.
- **Sequenze speciali**: `0xB3C450` mette in scena le reazioni al gol, `0xC35960` la fine dei periodi. Entrambe
  sostituiscono per un po' le azioni normali dei giocatori.
- **Statistiche [F/I]**: `0x2BD8C0` raccoglie formazioni, posizioni e possesso, `0xC13AB0` distribuisce le
  notifiche, `0xC12590` accumula statistiche spaziali. La catena `0xC20F30 / 0xC21050` sembra calcolare i voti dei
  giocatori [I].

## 4. La grafica (pista A: da sostituire, non da riscrivere)

- **Modelli [F]**: `0x142810` `Pes6Model_AppendBatchModel` aggiunge un modello a un lotto aperto (con i morph VU0
  `0x141470`). `0x144200` costruisce i dati delle luci nello scratchpad, `0x144880` li aggancia alla catena e
  `0x1427D0` `Pes6Model_EndDrawBatch` chiude il lotto e lo spedisce (`0x142630 → 0x144CA0` coda DMA). Per ogni
  parte: `0x142ED0 → 0x144470 → 0x1435B0 → 0x143EA0` (clipping) `→ 0x146CF0` (texture).
- **Cache delle texture [F]**: `0x138C70` `Pes6Tex_EnsureResident`, `0x149E40` (voce LRU in VRAM a `0x50AE30`,
  caricamenti base e mip), `0x147D70/0x147D40/0x147DA0` per i pezzi di TEX0, `0x149C20` per MIPTBP1.
- **Stadio [F]**: una tabella di 27 slot (`*0x51FF38`, passo `0x60`) alimenta tre passate: `0x182A10` (slot 0,
  gruppi 1–2), `0x182930` (gruppi 3–7) e `0x182860` (gruppo 8 e le porte, `0x18D640`). Gli effetti sono scelti da
  maschere (`0x51FFC8 & 0x51FFD0`): bandierine `0x1917C0`, particelle del terreno `0x1903C0` [I].
- **Primitive condivise [F]**: `0x1CECC0 → 0x1CEA60 → 0x1D3260 → 0x1CEC70` è un costruttore di pacchetti GS
  generico usato dallo stadio. Codificatori: `0x1D2030` quad, `0x1D1CB0` triangoli, `0x1CF0A0` strisce indicizzate,
  proiezione `0x1D2F90`.
- **2D [F]**: `0x1EC140` smista gli oggetti, `0x1EFBE0` ricalcola gli elementi sporchi di una `PrimList`,
  `0x1ECC80` li emette.
- **Memoria dei pacchetti [F]**: `0x1391A0 → 0x139220` è un allocatore buddy da 256 KiB a `0x3FC880`.

Peso: nei soli 20 s di partita la preparazione della grafica è il grosso del tempo (`PORT_PLAN.md` §4). È tutto
lavoro che il renderer nativo toglie.

## 5. Audio e file (pista A)

- **CRI [F]**: §1. La decodifica ADX avviene sull'EE (`0x158ED0` `ADXB_ExecOneAdx`, `0x16A180` `ADXPD_ExecHndl`).
  Il PCM va all'IOP con `DTR_ExecHndl` (`0x16DA08`) e `DTX_ExecHndl` (`0x16E570`) via SIF DMA. Gli oggetti DTX sono
  a `0x385940`.
- **Suono del gioco [I]**: `0x26E950` per frame; due scheduler di callback temporizzate `0x338D00` e `0x305F60`
  (via `0x342570`); `0x253B80` carica file interi con ADXF.
- **File [F]**: contenitore comune da 32 byte (+2 compressione, +4/+8 lunghezze), zlib 1.1.4 (`0x14AD60`,
  `0x125F90` `inflate`, `0x1259F0` `inflate_fast`).
- **Scelta delle divise [F]**: l'aritmetica in doppia precisione software sotto `0x243930` è il confronto
  percettivo dei colori delle strisce.

## 6. L'animazione (pista B: logica da tenere, in C++)

`0x27AB50` `Pes6Anim_UpdateMatchActors` visita i 23 attori (`0x58E5B0`, passo `0x240`). Poi
`0x27ADB0 → 0x1314F0` `Pes6Anim_EvaluateClip` → `0x130370` trova l'intervallo di chiavi → `0x1304E0` le carica →
`0x1316F0` interpola (quaternioni sull'arco corto, traslazioni lineari) → `0x132500` / `0x1326D0` costruiscono le
matrici gerarchiche. Lo specchiamento passa da `0x131D40 → 0x132280 → 0x1322C0`. Sopra ci sono le rotazioni
procedurali dello sguardo (`0x278610 → 0x27A2A0 → 0x279920 / 0x278C30`) e i morph ausiliari
(`0x1B36A0 → 0x1B3820`) [I]. Il cuore del blocco (da `0x1314F0` alle matrici e allo specchiamento, nove funzioni) è riscritto ed esatto su una partita intera dal 13/12 (gruppo `anim`, `REWRITE.md` §37); restano `0x130BC0`, il giro degli attori e gli strati sopra.

## 6b. Il secondo giro: meccanismi trovati (12/12 sera)

Tre lotti Codex (gpt-6.3-astra, sforzo medio) sulle 400 funzioni senza nome con più tempo proprio. Verifiche a
campione: adler32 `0x125840` (costanti 5552 e 0xFFF1), i gruppi di flussi a `0x588DB0` in `0x252880`, i 10 record
di evento da `0x40` a `0xCB5F20` in `0x30FE30`, la tabella SJ a `0x391448`. **Correzione al primo giro [F]**:
`0x177688` è `SJRBF_UngetChunk` (posto +28 della tabella SJ), non `PutChunk` (+32 = `0x1774B8`).
- **Suoni e telecronaca della partita [F/I]**: `0x271DB0 → 0x255EF0 → 0x305F60` fa girare uno scheduler di
  callback (nodi con la callback a `+0`, il contesto a `+0x18`); `0x342570` lo invoca e svuota la coda `0x332E70`.
  Le callback `0x2FEC10`–`0x3030B0` e `0x31xxxx`–`0x34xxxx` sorvegliano gli eventi della partita (rimesse, angoli,
  cambi di giocatore, recuperi palla, pressione sul portatore) e creano lavori sonori. La storia degli eventi è a
  `0xCB5F20` (record da 64 byte: tipo `+4`, giocatore `+8`, posizione `+0x10/18`, tick `+0x1C`; il tick della
  partita è `0x591DC4`). I suoni effettivi sono ancora da verificare dal vivo.
- **Replay [F/I]**: `0x9B4D70` registra un anello di 300 frame da `0x354` byte, `0x9B5820` lo azzera; `0xBC71E0`
  cattura i momenti nei sei posti a `0xCBD390`.
- **Storia dell'input [F/I]**: `0x9A3210`/`0x9A3110` avanzano e riavvolgono un anello di istantanee del pad virtuale
  da `0xC0` byte; `0x9A3520` decide se il tick normale della partita gira.
- **Rete della porta [F]**: `0x9A7240` simula 239 nodi (`0x9A84B0` smorza, `0x9A8670` molle a coppie, `0x9A7910`
  integra, `0x9AB6D0` ripristina la mesh).
- **HUD [F]**: i componenti si registrano a `0xCCD08C + id×32` (`0xC88EC0`), il task `0xC8ADB0` li chiama; le
  dissolvenze condivise sono `0x2D5870`/`0x2D58A0`/`0x2D5850`.
- **Audio e CRI [F]**: `0x250740` aggiorna gli inviluppi di 8 canali; quattro posti di flusso a `0x5850E0`;
  `adxt_ExecHndl` (`0x169CF8`) smista gli stati di riproduzione.
- **Altro**: allocazione della VRAM (`0x149E40`, `0x14A380`, `0x14A410`), effetti dello stadio (`0x2D70D0`,
  `0x18C090`), l'input dei menu per 8 controller (`0x1BC8D0`), l'inseguimento difensivo delle azioni 22/23
  (`0xA2D930`, `0xA31D20`, `0xA327E0`).

## 7. Cosa resta

- **I nomi [I]** (218 su 718) vanno confermati dal vivo o leggendo i chiamanti.
- **Le radici spezzate dell'albero** si possono ricomporre solo con un campionamento che segua i cambi di thread
  dell'EE, oppure con un contatore nel dispatch (`PES6_RANGE_TRACE`).

## 8. Come rifarla

```
sample <pid di pes6_headless> 560 -f cov.sample.txt          # durante una run LOGIC (tools/rewrite_run.sh)
python3 tools/coverage_from_sample.py cov.sample.txt --top 60 # tabella e copertura per nome
python3 tools/coverage_from_sample.py cov.sample.txt --tree 0.5 --names
```
