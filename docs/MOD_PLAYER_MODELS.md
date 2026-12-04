# Modelli alternativi per i giocatori: dove siamo e la strada (4/12)

Domanda dell'utente: «poter caricare modelli alternativi per i giocatori». Studio + primo pezzo (esportatore offline).
Nessun file esistente toccato, nessuna run dell'emulatore: tutto su un'immagine RAM già presente
(`work/mmap/runs/m5ram/ram_vb004600_f004235.bin.gz`, partita, vb 4600) e sul disco (`disc/*.iso`, sola lettura).
Legenda: **[F]** verificato qui, **[I]** dedotto, **[?]** aperto. Le uscite stanno in `work/modelpack/` (dati di gioco:
mai nel repo).

## 0. In breve

- **Il formato è decodificato [F].** Un modello del gioco (`0xFFFF0003`) = ossa di bind + tabella dei padri + tabella delle
  coppie di ossa + parti; ogni parte = blocco VIF (record di 4 qword: posizione, normale, pesi, UV) + strip con ADC +
  liste di ossa. È lo stesso dato che il layer nativo già legge a ogni parte (`objectPrepare` → `buildSkin`).
- **Esportatore fatto** (`tools/model_export.py`, nuovo, offline): da immagine RAM o da `0_TEXT.AFS` → OBJ (bind e in posa)
  e glTF 2.0 con skin a 19 giunti. Il corpo LOD0 esce pulito in T-pose (3.820 vertici, 3.863 triangoli, 87 parti), e
  il mesh in posa proiettato con la camera del gioco cade sul giocatore nell'immagine catturata (§3).
- **Strada consigliata: seam (c) nel nostro renderer**, convertendo il modello sostitutivo *nel formato immagine-VU del
  gioco*. Così passa senza modifiche da `native_skin` (GPU), dalle ombre, dall'interpolazione e dal renderer `own`.
  Scheletro e animazioni restano quelli del gioco.
- Stima: rimpiazzo rigido per parte ~3 giorni-agente; mesh skinnate libere ~6–8; facce/capelli per giocatore ~5–7 (§5).

## 1. Come è fatto e disegnato oggi un giocatore

### 1.1 Catena in RAM [F, `MEMORY_MAP.md` §5 + qui]

`giocatore 0x58E5B0+id·0x240` +0x04 → info +0x00 → record modello (stride 0x380) +0x10 → **istanza** (heap).
- Istanza: +0x50 radice (unità di render), +0x140 strati di animazione (strato 0 = posa disegnata),
  **+0x160: 5 × {modello, istanza parte} = i 5 LOD del corpo** [F: stessi 5 modelli per tutti i 22 giocatori nella run m5,
  0x1B06100/0x1B25CE0/0x1B34120/0x1B3C1E0/0x1B43B60].
- Istanza parte (`0xFFFE0003`): +0x1C → palette di 19 matrici posate (spazio modello × scala per asse del giocatore,
  norme 0,128–0,131; un'immagine indietro per chi si muove); +0x04.. puntatori a tabelle di byte per parte
  (visibilità/varianti? [?]).
- Record modello +0x3C.. : 19+ terne di scala per osso (altezza e corporatura del giocatore) [I].

| LOD | ossa | coppie | parti | dimensione |
|---|---|---|---|---|
| 0 | 19 | 27 | 87 | 0x1FBE0 |
| 1 | 19 | 21 | 52 | 0xE440 |
| 2 | 19 | 21 | 28 | 0x80C0 |
| 3 | 13 | 17 | 28 | 0x7980 |
| 4 | 5 | 0 | 9 | 0x2CE0 |

### 1.2 Formato del modello `0xFFFF0003` [F salvo dove indicato]

| Offset | Contenuto |
|---|---|
| +0x08 / +0x0C | offset delle matrici di bind (0x80) / numero di ossa |
| +0x10 | fine delle matrici = tabella dei padri, u16 × ossa, 0xFFFF = radice |
| +0x14 / +0x18 | numero e tabella delle **coppie di ossa** (u16 a, u16 b) |
| +0x20 / +0x24 | numero di parti / prima parte (le seguenti: `parte + pw[0]`) |
| +0x2C | dimensione totale |
| +0x38 / +0x3C | 10 voci u32 a 0xCA0 (0x65…0x41A): gruppi/texture? [?] |
| ~+0xCE0 | scatola di 8 spigoli (per il culling di `0x1420F0`) [I] |

- Matrici di bind: 4×4 a righe, riga 3 = posizione del giunto, unità modello (anca y = 463,2, piedi ~0). Convenzione
  a vettore riga: `p_modello = [p,1]·B`.
- Padri LOD0: `-1,0,1,1,2,3,0,6,6,7,8,6,4,5,9,10,11,14,15`. Lettura anatomica [I]: 0 bacino, 1 anche, 2/3 cosce,
  4/5 ginocchia, 12/13 piedi, 6 spina, 7/8 clavicole, 9/10 braccia, 14/15 avambracci, 17/18 mani, 11 collo, 16 testa.
- **Coppie** (27 nel LOD0, es. (6,11), (11,16), (2,4)): la seconda palette `*(0x3E97FC+4)`. Un vertice è salvato nel
  sistema di bind dell'osso *a*. La matrice della coppia è `B_a·B_b⁻¹·M_b`, cioè il moto di *b* applicato a un punto nel
  sistema di *a*. Così le giunture si fondono con una posizione sola [I, confermato in modo indiretto: con questa regola il
  mesh di bind e quello in posa sono continui, nessun vertice esploso, §3].

**Parte** (`pw[]` = parole del record, già in `GAME_INTERNALS.md` §3.3): `pw[0]` dimensione; `pw[2]`/`pw[3]` blocco
dati/qword; `pw[5]`/`pw[6]` lista morph (facce); `pw[7]`/`pw[8]` lista 1 (id di ossa → palette 0); `pw[9]`/`pw[10]`
lista 2 (id di coppie → palette 1); `pw[11]`/`pw[12]` indirizzo VU delle liste; `pw[13]` matrice UV (programma 0x90,
kit); +0x40 tipo (2/3 illuminato), +0x44 kernel back-face. Ossa per parte ≤ 22 (§2.17 NATIVE_PORT).

**Immagine VU della parte** (dopo gli UNPACK, indirizzi & 0x3FF):
- qword 0 `.z` = fine delle voci; voci `(_, fmt, first, end)` + qword con gli indirizzi VU delle 1–4 matrici;
- fmt 0/2/4/6 = 1/2/3/4 ossa, 8..14 = colore per vertice (stadio);
- record di 4 qword: posizione int/16, normale int/4096, pesi int/4096 (solo con 2+ ossa), UV int/4096;
- qword 1 `.z/.w` = lista indici; corsia = indirizzo | 0x8000 (ADC: nessun triangolo finisce lì). Strip con
  avvolgimento alternato.

Corpo LOD0 [F]: 3.820 vertici, di cui 1.971 a 1 osso, 1.510 a 2, 311 a 3, 28 a 4. Tipi 2 e 3, nessuna parte morph.

### 1.3 Teste, capelli, scarpe, kit

- **Scarpe e calzettoni**: dentro il mesh del corpo [F: nel bind del LOD0 si vedono i tacchetti]. Non sono un modello a parte.
- **Testa = due modelli rigidi a 1 osso** (disegnati da `0x142860`, 18 modelli per immagine nella misura di §2.17):
  - **faccia generica** (0x1BA58F0, 7 parti, 357 vertici, 6 parti con morph): la forma per giocatore viene dal morph su VU0
    (`0x141470`→`0x141660`), il risultato è in `*(0x4FDF04)` al momento del disegno; accanto c'è una seconda copia con la
    stessa topologia senza morph (0x1BAA830; LOD o statica [?]). In RAM ci sono 13 coppie [F]. Il mesh base della faccia
    **non si trova tale e quale** in `0_TEXT`/`E_TEXT` [?: generato o spostato al caricamento];
  - **capelli**: 10 modelli distinti in RAM (1 osso, 2–7 parti, 127–294 vertici). Sul disco [F]:
    - voci singole di `0_TEXT.AFS` 3408–4063 (contenitore tipo 6 con un solo modello, 3–8,5 KB);
    - pacchetti "speciali" (es. 4474–5277): 1 modello di capelli + 2 texture Konami (magic `0x29857294`). Probabilmente
      i giocatori con volto/capelli propri [I].
- **Kit**: texture per squadra. Il programma 0x90 sposta le UV per parte (`pw[13]`, blocco `*(a3+0x20)+pw[13]·64`), per
  atlante, numeri e nomi [F, NATIVE_PORT §2.5]. La texture la sceglie `Pes6TexCache_Bind` (`0x146040`), registri nel
  blocco materiale. Il texture pack (`PES6_TEX_DUMP/REPLACE`, hash dei texel) copre già facce, kit e pelle.
- **Su disco (corpi)** [F]: `0_TEXT.AFS` 995–1149 sono contenitori tipo 6 (wrapper Konami zlib, `tools/konami.py`) con
  i 5 LOD in fila (header `{5, 8, offset…}`). ~150 varianti da 197–266 KB: tagli di maglia/squadra? [?]. Non si sa
  ancora quale voce carica il gioco per quale squadra [?]. 427 = guardalinee (3 modelli, con la bandierina), 5316 = un
  modello a 15 ossa (pubblico/panchina [?]).

### 1.4 Cosa legge oggi il nostro percorso nativo [F, codice]

| Passo | Dove | Cosa |
|---|---|---|
| hook parte | `pes6_native.cpp` `hookPart` (0x1435B0) | modello a0, parte a1, a3 materiale; tag; NOPACKET toglie vertici/morph/ossa dal pacchetto |
| scelta | `pes6_native_objects.cpp` `objectWants` | tipo +0x40, flag +0x41, kernel (0x4FDFBD/0x4FDFB0/+0x44), ombra 0x4FDFBC |
| dati | `objectPrepare` → `unpackCached(part+pw[2], pw[3]·16)` | immagine VU, **chiave = indirizzo e byte del blocco** (generazione → slot mesh del GPU) |
| morph | `objectPrepare` | lista `pw[5]/pw[6]`, posizioni da `*(0x4FDF04)` (anche VU0) |
| ossa | `objectPrepare` | liste 1/2 → palette `*(0x3E97FC)` / `+4`, base `*(0x3E981C)` (già vista × osso) |
| GPU | `buildSkin` → `SkinConsts` + righe ossa → `GS::nativeSkin` → kernel `native_skin` | skin, luci 0x60/0x70, UV 0x90, proiezione, ADC |
| host | `runHeader`/`runLighting`/`runKernel` | stessa cosa bit-esatta (verify, fallback) |
| ombre | stessa parte con 0x150/0x130, ossa × vista della luce | 4 passate |

Strumenti già pronti: `PES6_ATTRIB_DUMP` (esadecimale di record, dati, liste: 40 parti, filtro distanza/ra),
`PES6_SCENE` (inventario per parte), `PES6_STATE_RAMDUMP` (immagini RAM).

## 2. I punti dove sostituire (in ordine)

### (c) nel nostro renderer: consigliato

**Idea chiave:** il modello sostitutivo non va disegnato con un percorso nuovo. Si converte **nell'immagine VU del gioco**
(voci, record di 4 qword, strip con ADC, liste di ossa) e la si passa a `buildSkin` al posto di quella spacchettata. Tutto
il resto resta com'è: skin GPU, ombre, interpolazione, renderer `own`/MSAA, texture pack.
- **Chiave di sostituzione**: (indirizzo modello a0 dentro un LOD noto, indice della parte), oppure l'hash del blocco
  dati della parte (stabile come per le texture: è la generazione di `unpackCached`). Per giocatore/squadra servono la
  catena istanza → giocatore → `Pes6MatchSquads` (+0x46 id del database) e la squadra (+0x12), che sono tutti noti.
- **Scheletro**: si tengono le 19 ossa e la palette del gioco, quindi le animazioni restano quelle del gioco. Un mesh nuovo
  va pesato su quelle 19 ossa (il glTF esportato le dà già con i nomi `bone00..18`, i padri e il bind). Le coppie si
  possono evitare: pesi su 2–4 ossa vere.
- **Limiti**: ≤ 1024 qword di immagine per parte (≈ 230 vertici a 4 qword più indici): un mesh grande va spezzato in più
  pseudo-parti, cioè più `SubmitSkin`. ≤ 22 matrici per parte (lista ossa propria). fmt pari ≤ 6.
- **Culling e bounding box**: il gioco scarta il modello intero con la scatola di `+0xCE0` (`0x1420F0`) e la guard band.
  Un mesh molto più grande (capelli lunghi, accessori) può sparire al bordo [I]: margine in `PES6_WIDE`/culling, o
  allargare la scatola in RAM (seam b, scrittura piccola e sicura).
- **Ombre**: le ombre dei giocatori sono la stessa parte con header 0x150/kernel 0x130. Se la sostituzione è fatta
  sull'immagine, anche l'ombra segue il mesh nuovo, senza lavoro in più [I].
- **LOD**: 5 LOD (19→5 ossa). O si sostituiscono tutti, o si forza il LOD0 per i giocatori sostituiti [?: dove il gioco
  sceglie il LOD]. Il LOD3/4 ha meno ossa: un mesh pesato su 19 ossa non si adatta.
- **Fallback GS emulato**: se una parte ricade sul VU1 (verify, `PES6_NATIVE=off`, kernel 0x140 dietro l'occhio) si
  vede il mesh originale, perché il pacchetto è quello del gioco. Per i giocatori in skin `all` il censimento dà 0
  fallback [F, NATIVE_PORT §2.18]. Si accetta: la sostituzione è una funzione del renderer nativo.
- **Primi piani**: stessa via (kernel 0xE0); nei primi piani il kernel 0x140 vale solo per lo stadio [F §2.6]. Teste in
  primo piano: vedi facce sotto.
- **Facce**: la parte morph manda già l'immagine intera a ogni immagine (§2.18). Una faccia sostitutiva rigida (testa
  scolpita per giocatore) **ignora il morph**: si sostituisce l'immagine e basta. Va bene per facce "fotografiche"
  fatte a mano.

### (b) al caricamento in RAM: utile solo come aiuto

Il modello è caricato tale e quale dall'AFS nell'heap (stessi byte). Si potrebbe scrivere un modello nostro sopra, ma:
stessa dimensione o più piccolo (il blocco nell'heap non si sposta); mesh nel formato del gioco (serve l'esportatore
inverso); vale anche sul percorso emulato. Buono solo per piccole cose: scatola di culling, scale delle ossa, nascondere
una parte.

### (a) nel disco/AFS: la più costosa

Serve uno scrittore completo glTF → `0xFFFF0003`:
- pacchetti VIF;
- strip (stripificazione con ADC);
- coppie di ossa, scatola, gruppi a 0xCA0 [?];
- 5 LOD;
- ricompressione zlib nel wrapper Konami e ricostruzione di `0_TEXT.AFS` (indici e LBA).
Più i limiti di memoria del gioco (heap dei modelli; 22 giocatori su un solo set di 5 LOD). In compenso funziona
ovunque, anche col GS emulato. Il nostro esportatore è la metà "lettura" di questo lavoro.

## 3. Prova: esportatore (`tools/model_export.py`) [F]

```
python3 tools/model_export.py ram work/mmap/runs/m5ram/ram_vb004600_f004235.bin.gz --player 18 --lod 0 \
    --out work/modelpack/m5 --frame work/mmap/runs/m5frames/frame_004601.png --overlay work/modelpack/m5/overlay_p18.png
python3 tools/model_export.py ram <ram> --model 0x1BA58F0 --out <dir>          # un modello qualsiasi (faccia, capelli…)
python3 tools/model_export.py afs "disc/Pro Evolution Soccer 6 (Europe).iso" --entry 996 --lod 0 --out <dir>
```
- Porta in Python `unpackBlock` e la lettura di `runHeader` (record, formati, ADC).
- Uscite:
  - `_bind.obj`: bind pose, unità modello;
  - `_posed.obj`: palette dell'istanza + radice, unità di render del mondo;
  - `.gltf`: un file solo, buffer incorporato, 19 nodi con i padri, `inverseBindMatrices`, JOINTS_0/WEIGHTS_0 con le
    coppie ripiegate sul loro secondo osso, UV crude.
- Tempo: < 1 s per modello.

Evidenza (`work/modelpack/m5/`):
- `bind_views.png`: corpo LOD0 in T-pose da tre lati, pulito, con tacchetti e pantaloncini, senza testa. Limiti
  (−379..379, −18..674, −82..58) in unità modello.
- `overlay_p11.png`, `overlay_p18.png`, `crops.png`: il mesh in posa proiettato con `0x3FB2B0` sull'immagine vb 4601.
  - Il giocatore 18 (fermo) coincide nella sagoma.
  - Il giocatore 11 (in corsa) è in una posa vecchia: la palette dell'istanza è indietro (già noto in MEMORY_MAP §5).
    Con le matrici dello strato 0 (`pal_vs_pose.png`) la posa a gambe larghe torna. La scala di traslazione lì è
    approssimata.
- `other_models.png`: faccia generica (2 copie), 2 capelli, guardalinee con bandierina, due corpi bassi, un modello a 15 ossa.
- Il glTF non è stato aperto in Blender (sulla macchina non ci sono trimesh, pygltflib né Blender) [?]. La struttura è
  scritta a mano secondo la specifica 2.0.

Limiti noti dell'esportatore:
- le texture non sono collegate (le UV sì; il collegamento naturale è l'hash del texture pack, §4);
- le 87 parti del LOD0 contengono varianti (maniche, ecc.?) che il gioco accende per giocatore: le esporta tutte [?];
- facce: esporta il mesh base, non il morph del giocatore (`*(0x4FDF04)` può stare in VU0, che non è nell'immagine RAM);
- la matrice UV 0x90 non è applicata.

## 4. Passi per arrivare alla sostituzione (seam c)

1. **Dump in-process** `PES6_MODEL_DUMP=<dir>` (nuovo, opt-in), dentro `objectPrepare`, una volta per blocco dati
   (hash = chiave di `unpackCached`). Scrive:
   - immagine VU, record della parte, liste ossa, righe palette;
   - hash delle texture del materiale (TEX0/CLUT → stessa chiave di `PES6_TEX_DUMP`);
   - per i morph, le posizioni morphate;
   - `(modello, indice parte, LOD, squadra, id giocatore del DB)`.
   Poi `model_export.py` legge questi file al posto della RAM, e ogni parte esce con il nome della sua texture.
2. **Pacchetto modelli** `PES6_MODEL_PACK=<dir>`: `<chiave>.gltf` per parte, oppure `team_<id>/body_lod0.gltf` e
   `player_<dbid>/head.gltf`. Il caricatore (nuovo file `pes6_model_pack.cpp`) converte all'avvio ogni glTF in immagini VU
   (≤ 1024 qword ciascuna; stripificazione semplice: un triangolo = strip di 3 con ADC sui primi due; ottimizzare dopo) +
   lista ossa.
3. **Aggancio**: in `objectPrepare`, dopo `unpackCached`, se la chiave è nel pacchetto → `t_meshImage` / immagine
   sostituita e liste ossa proprie. Una parte sostitutiva con più pezzi → più `Entry`.
   - Le parti da nascondere (rimpiazzo di un gruppo) → `Entry` vuota.
   - NOPACKET va bene: il VU1 non disegna comunque le parti native.
4. Texture: PNG del glTF come texture lean nuova. In alternativa, primo passo, si riusa la texture del gioco con le UV del
   gioco (rigido: stesse UV).
5. Verifica:
   - con pacchetto vuoto `PES6_NATIVE_OUTHASH` identico;
   - con il mesh originale ri-esportato e re-importato → immagini uguali a meno di triangoli degeneri (prova di andata
     e ritorno);
   - poi un mesh modificato a occhio, ombre comprese.

## 5. Stime (giorni-agente)

| Lavoro | Stima | Nota |
|---|---|---|
| Esportatore (dump/export) | **1–2** (prototipo offline fatto) | dump in-process §4.1, texture per hash, varianti parti, morph, test in Blender |
| Pacchetto modelli, rimpiazzo rigido per parte (stesse ossa, stesse UV/texture o PNG propria) | **2–4** | glTF→immagine VU, aggancio in `objectPrepare`, chiavi, verifica andata/ritorno |
| Sostituzione skinnata completa con mesh liberi (topologia, pesi, texture propri, spezzati in pezzi, ombre, LOD forzato o 5 LOD, culling) | **5–8** | include la regola LOD, la scatola di culling e gli strumenti per gli artisti (export Blender → pack) |
| Facce/capelli per giocatore | **4–7** | mappa id del DB → modello di capelli e texture della faccia [?], facce rigide al posto del morph, capelli fuori scatola, primi piani |
| (a) Scrittore nel formato del gioco + AFS | 6–10 | per avere i modelli anche col GS emulato; rischio memoria dell'heap |

## 6. Aperti [?]

- Quale voce 995–1149 carica il gioco per quale squadra; significato della tabella a 0xCA0 e delle tabelle dell'istanza
  parte (visibilità delle 87 parti, maniche lunghe/corte?).
- Dove viene scelto il LOD (distanza? per giocatore) e come forzarlo.
- La formula delle coppie `B_a·B_b⁻¹·M_b` va confermata contro la palette 1 vera: un dump in-process di `*(0x3E97FC+4)`
  per un giocatore, confrontato con quella calcolata.
- Da dove vengono la faccia base e il morph per giocatore (parametri nel database? `0x141470`); id del DB →
  capelli/texture della faccia.
- Licenza e distribuzione: i modelli esportati sono dati del gioco, restano in `work/`. Un pacchetto modelli da
  distribuire deve contenere solo mesh nuovi.
