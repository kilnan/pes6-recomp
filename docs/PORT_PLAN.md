# Il piano del porting (12/12)

**L'obiettivo**, nelle parole del proprietario del progetto: un porting pulito, senza "PS2 finta", con librerie
moderne, avendo capito tutte le parti rilevanti del gioco; un PES di cui si vede tutta l'implementazione. La precisione
al 100% non è un fine se costa molto: la si insegue finché regge, poi ci si stacca.

Questo documento tiene insieme i pezzi che esistono già e dice come si misura l'avanzamento. Non ripete i dettagli:
- che cosa della PS2 gira ancora e i cinque lavori per toglierlo: `PORT_STATUS.md` §3–§4;
- dove il codice del gioco tocca l'hardware, con l'ordine di rimozione: `BOUNDARY_CENSUS.md` §14;
- come si riscrive una funzione in C++ verificato: `REWRITE.md`;
- le run veloci per i controlli: `SPEED.md`.

Legenda: **[F]** verificato, **[I]** dedotto, **[?]** aperto.

## 1. Due piste, sempre in parallelo

**A. Togliere la PS2 finta dal basso.** Si sostituiscono i confini, non il gioco: pad, file, memory card, audio,
texture, geometria, presentazione, tempo e thread. Il gioco continua a girare ricompilato sopra confini nativi. Quando
l'ultimo confine è nativo, l'emulazione di GS, VU, VIF/DMA, IOP e SPU2 resta solo come riferimento.

**B. Rendere leggibile il gioco dall'alto.** Per domini (le regole, i giocatori, l'AI, la palla, la telecamera, i
menu, le modalità): prima capire e documentare (`GAME_*.md`), poi riscrivere in C++ con nomi veri, verificato contro
l'originale ricompilato. Il codice generato resta come riferimento finché ce n'è bisogno.

Le due piste si incontrano nei confini del gioco: le funzioni che costruiscono i pacchetti per il VU1 e il GS
(`0x1435B0`, `0x1EC140`, `0x1F5040`, `BOUNDARY_CENSUS.md` §3) vanno capite (B) per poter essere sostituite (A).

## 2. Esatto finché regge, poi libero

Una sola base di codice, non due rami: ogni sostituzione sta dietro un interruttore (come già `PES6_REWRITE`,
`PES6_NATIVE_*`) ed è marcata come:

| Marca | Cosa promette | Come si controlla |
|---|---|---|
| **esatta** | lo stesso stato del gioco, bit per bit | `PES6_REWRITE_VERIFY` per funzione; impronte di stato su run `LOGIC` (logica) e con il VU1 (accettazione finale), `SPEED.md` |
| **libera** | lo stesso comportamento, non gli stessi bit | controlli di comportamento sulle run veloci: la partita arriva in fondo, fischi e riprese per tempo nella media (`GAME_RULES.md` §8), nessun giocatore fuori dal campo, nessun blocco; immagini confrontate a occhio o con tolleranza |

- Una modalità **esatta** accende solo le sostituzioni esatte: è quella dei controlli, e l'originale ricompilato resta
  sempre l'oracolo.
- Una modalità **libera** accende anche le altre: è quella del gioco quando le sostituzioni libere esisteranno.
- Una sostituzione libera che si riesce a rendere esatta passa da un elenco all'altro; le piste non divergono.
- Ci si stacca da "esatto" solo con una ragione scritta: il costo (ad es. riprodurre l'ordine di arrotondamento della
  FPU della PS2 in un renderer moderno) o il fine (ad es. 11 umani per squadra).

## 3. L'ordine dei lavori

**Pista A** (da `PORT_STATUS.md` §4 e `BOUNDARY_CENSUS.md` §14.1, che concordano):
1. confini già quasi nativi da chiudere: filmati, pad, memory card, CD/archivi (il censimento conta i siti, §14);
2. texture native, poi il GS spento in uso normale (`PORT_STATUS.md` lavori 1–2);
3. geometria senza pacchetti VIF: coprire i fallback del VU1, poi far saltare al gioco la costruzione dei pacchetti
   (lavoro 3; il morph del VU0 è nello stesso passo, census §14 riga "VU0 deformation");
4. audio senza IOP (lavoro 4);
5. tempo e thread dal Mac: cambio di thread senza eccezioni, vblank dall'orologio (lavoro 5); per ultimo perché lo
   usano tutti.

**Pista B**, per resa:
1. **la partita**: regole (`GAME_RULES.md`), giocatori e classi d'azione (`GAME_PLAYERS.md` §11), palla, AI,
   telecamera; in gran parte capiti, in parte riscritti. Continuare a tradurre, esatto;
2. **i confini grafici del gioco**: chi costruisce i pacchetti e le draw list, per servire la pista A;
3. **i menu e le modalità** (~6 milioni di righe generate): qui la leva è *sostituire* le schermate semplici (opzioni,
   selezione, impostazioni della partita) con un'interfaccia nuova, e *tradurre* solo la logica che conta (Master
   League, campionati, dati delle squadre). Libero per natura;
4. **la rete originale**: non si traduce. Il gioco in rete, se servirà, passa dal netplay a input deterministico
   (`NATIVE_ROADMAP.md` §5.2), che si appoggia sulle stesse run deterministiche dei controlli.

## 4. Come si misura l'avanzamento

Tre contatori, da aggiornare a ogni tappa:

| Contatore | Oggi | Fonte |
|---|---|---|
| confini con l'hardware ancora attivi in uso normale | da contare, per sottosistema | `BOUNDARY_CENSUS.md` §14, più una run con i contatori dei fallback (`PES6_NATIVE_CENSUS`, `[gs:raster]`) |
| tempo CPU nell'emulazione della PS2 in partita | ~30% (1/12) | `PORT_STATUS.md` §3, profilo con `sample` |
| codice del gioco leggibile | ~34.000 righe a mano contro ~2,8 milioni di istruzioni originali (27 moduli, senza nop, `work/code_census.json`); nessuna modalità di menu | `recomp/game/`, `REWRITE.md` |

Per il terzo serve un modo migliore che contare righe: **la copertura per esecuzione**, cioè quante delle funzioni del
gioco *eseguite* in una partita sono riscritte o capite, pesate per tempo. Strumento: `tools/coverage_from_sample.py`
su un campionamento (`sample`) del thread di gioco durante una run `LOGIC`: per ogni funzione ricompilata il tempo
inclusivo e proprio, e se il suo indirizzo compare in `recomp/game/` o in `docs/` (approssimazione: "citata" non vuol
dire "capita").

Dati [F], partita intera CPU contro CPU in `LOGIC` (menu compresi, 560 s campionati, 282.096 campioni): 3.891
funzioni del gioco viste sullo stack, 438 citate in `recomp/game/`, 725 nei documenti. Del tempo proprio del codice
ricompilato, il 30% è in funzioni citate in `recomp/game/` e il 56% in funzioni citate da qualche parte. Per modulo:
**`main` 66%, `game.ovl` 32%**, il resto sotto il 2%. In 20 s di sola partita il rapporto era 94/6: in partita il
grosso è la preparazione della grafica (`0x144CA0`, `0x142ED0`, `0x1435B0`, la coda DMA `0x145200`), cioè proprio il
lavoro che il renderer nativo toglie (pista A). Le funzioni pesanti mai citate (ad es. `0x271080`, `0x271E40`,
`0x271DB0`, 11–12% inclusivo) sono i primi candidati da leggere.

### 4.1 La misura che conta per la pista B (13/12)

Tempo proprio del codice del gioco sul thread di gioco, partita CPU contro CPU in `LOGIC` (`sample` di 45 s a partita
in corso, `tools/coverage_from_sample.py`), diviso a mano in tre parti (nome in `function_names.tsv` o intervallo di
indirizzi; stima grezza):

| parte | quota del tempo | riscritta (funzioni registrate in `recomp/game`) |
|---|---|---|
| **logica del gioco** (AI, azioni, regole, animazione, palla, partita) | ~57% | **~21%** |
| grafica PS2 (pacchetti VIF/GS, texture: `0x13D000`–`0x14C000` e simili) | ~33% | ~1% |
| SDK, CRI, librerie | ~9% | 0% |

**Aggiornamento 14/12 mattina** (stessi campioni, solo le riscritture esatte e registrate, 251 con `PES6_REWRITE=all`): logica riscritta per tempo **~92%** nella partita CPU contro CPU e **~60%** in una partita con un giocatore umano (`match_cross_long.txt`, campione di 60 s del 14/12): la coda della partita giocata è lunga e piatta (le funzioni che restano valgono ciascuna meno dello 0,1%).

La grafica e le librerie non si riscrivono: spariscono con la pista A. L'obiettivo della pista B è la riga della
logica. In istruzioni statiche le riscritture sono l'1,6% di tutto il codice (3,9% dell'overlay della partita), perché
il totale comprende menu, modalità, rete e librerie che in partita non girano.

**Le più pesanti ancora da riscrivere** (tempo proprio, inclusivo): `0x973EC0` (1,4%, 2,8%), `0x99DCB0` (1,4%, 1,9%),
`0x930240` Pes6Player_ApplyMotionMovement (0,8%, 1,9%), `0xBDB8B0` e `0xBDB730` (rosa attiva), `0x944A50`,
`0x208210` Pes6Match_FindResourceIndex, `0x9B4D70` Pes6Replay_RecordFrame, `0x99D5E0` ruoli della formazione,
`0x9C1230` contatto palla-giocatore; poi le classi d'azione ancora aperte (passaggio 5/6, tiro 4, controllo 14 e 0,
cross 9, pressing 12/13/15/22/23, portieri). Ordine: tempo e quanto c'è da imparare (AI, mosse, animazione prima).

## 5. I prossimi passi concreti

1. **Copertura per esecuzione** (§4): fatto il 12/12, `FRAME_MAP.md` e `function_names.tsv`. Tutte le 551
   funzioni sopra lo 0,1% hanno un nome; il tempo proprio in funzioni con nome passa dal 56% all'83,5%, e al 95,1%
   col secondo giro (718 funzioni, `FRAME_MAP.md` §6b). Prossimo gruppo di riscritture suggerito: l'animazione (`FRAME_MAP.md` §6).
2. **Il primo confine del censimento**: il pad, chiuso il 12/12 (`PAD.md`, `PES6_PAD_NATIVE`). È pista libera:
   lo stesso codice di gioco con tempi diversi. Prossimi: memory card (44 siti, 43 già legati all'host; il comando
   21 è una notifica senza effetto, e con `PES6_IOP_MODULES=min` MCSERV non si carica nemmeno) e CD/archivi
   (45 + 14 siti): progetto in `FILE_SERVICE_PLAN.md` (12/12), taglio alle nove funzioni ADXF sotto i wrapper
   `180FE0`–`181290`, prima le letture in blocco, streaming audio e filmati sul percorso di oggi.
   Letture in blocco native fatte (12/12, `PES6_FILE_SERVICE=native`): 453 letture su 453 servite dall'host in una
   partita intera, ognuna completa allo stesso passaggio del server e allo stesso vblank (regola degli slot del disco,
   `FILE_SERVICE_PLAN.md`), scene/scratchpad/IOP identici col muro; nella RAM dell'EE cambia solo la contabilità
   della CRI.
   **Lezione per tutta la pista A [F]**: una sostituzione che non paga esattamente i cicli dell'EE dell'originale
   sposta l'intreccio con l'IOP, quindi i tempi del CD. Un caricamento finisce un frame dopo e la partita CPU contro
   CPU prende un'altra strada (`PAD.md` §3).
   **Il muro dei tempi, fatto il 12/12 [F]** (`PS2X_IOP_FRAME_CLOCK=1`, solo con `PS2X_DETERMINISTIC`;
   `tools/rewrite_run.sh … WALL=1`). I thread dell'IOP non seguono più i cicli dell'EE: girano tutti a ogni inizio di
   vblank, per un periodo di vblank di cicli (il periodo è portato dall'evento, quindi un cambio di frequenza paga a
   ogni frame la sua durata). Le RPC sincrone e la SIF DMA agiscono ancora subito, ma i thread dell'IOP le vedono al
   vblank successivo. Lo stato dell'IOP a un vblank dipende quindi dal conteggio dei vblank e dalle richieste dell'EE
   frame per frame, non da quanti cicli impiega il codice dell'EE fra una richiesta e l'altra.
   - **Pad nativo, partita intera CPU contro CPU** (62.000 vblank, entrambe col muro): **IOP e scratchpad identici
     in tutte le 1.237 impronte**, scene identiche al vblank. La RAM dell'EE differisce in 4 parole a vb3.000 e 6.500,
     11 a vb30.000: l'istante di partenza del primo allarme dell'SDK (`0x3F0BD0`, voce 0 della tabella a `0x3F0BC0`,
     scritto da `0x1108A0` con `0x110578`, che legge `T2_COUNT` a `0x10001000` più gli overflow; lo usa per esempio
     `DelayThread(1)` nell'attesa della memory card `0x21CA90`; la copia nello stack a `0x1FEBF30`), due numeri di
     bind RPC (`0x3FB6A4`,
     `0x58C694`: `rpc_id` dato in ordine ai bind, il percorso nativo ne fa uno di più) e residui di stack morto.
     Senza muro la stessa coppia divergeva al caricamento (`PAD.md` §3).
   - **Senza l'interruttore nulla cambia**: la partita intera dà l'hash finale di riferimento (`45f4b3a4a4379e93` a
     vb61950). Col muro è un'altra linea temporale (l'avvio slitta di un vblank): si confrontano run `WALL` solo con
     run `WALL`. Due run col muro danno gli stessi hash.
   - **Cosa il muro non copre [F]**: un cambio *dentro* l'IOP. Con `PES6_IOP_MODULES=min` (meno moduli, meno thread
     IOP) lo stato audio dell'EE differisce da subito (CRI `0x374770`–`0x396590`, PCM `0x56xxxx`), e verso vb5.860 un
     caricamento che aspetta l'audio finisce un frame prima: il generatore casuale (`0x376A98`) estrae a vb5.861
     invece di 5.862 e la partita parte a vb6.433 invece di 6.432. Lo stesso per `PES6_AUDIO_CRI=native` (scene
     diverse da vb136). Per questi tagli il confronto resta comportamentale, oppure va reso identico anche il tempo
     dei thread audio dell'IOP.
   - Limiti noti (revisione indipendente con Codex): un turbo dei caricamenti (`PES6_LOAD_TURBO`) cambia frequenza
     su un timeout dell'host, quindi va spento nei confronti; `PS2X_REALTIME` disattiva il muro; il controllo
     `PS2X_EE_FAST_CHECK` ignora il muro. Nell'IOP un callback può far sforare di poco il budget di un passo e lo
     sforamento non è scalato dal passo successivo (già prima del muro, `iop_emulator.cpp` `runCycles`).
   Conseguenza per la pista A: una sostituzione lato EE (pad, card, file, CD) si verifica ora bit per bit su una
   partita intera, salvo le letture del timer, i numeri di sequenza e lo stack morto.
   **Chi legge il tempo dell'EE** (censimento Codex, `BOUNDARY_CENSUS.md` §2.2, aggiornamento 12/12): 149 letture in
   94 funzioni, quasi tutte nella rete (`netlib`). Nella partita offline contano tre cose: gli allarmi dell'SDK
   (`DelayThread`, decisioni vere finché l'allarme è attivo), i filmati (attese col timer 0) e soprattutto
   **`Pes6FrameTimer_Measure` `0x1CDB60`**: misura col timer 1 il lavoro del frame, e `0x121180` (`@12125C`, se ≥ 2)
   cambia il percorso di presentazione (`0x3FAE65`, poi `0x1210E0` sceglie `0x13EA20` o `0x13E310`) [F]. È il punto
   in cui la velocità dell'EE può cambiare il gioco anche col muro: una riscrittura che rende un frame più veloce o
   più lento può spostare quella scelta. Misurato: in una partita intera CPU contro CPU (LOGIC) e in 8.000 vblank col
   VU1 il flag `0x3FAE65` non cambia mai, quindi oggi non succede. Per un orologio nativo il punto stretto è `0x1105C8` (119 chiamate), non
   `0x110578` (va tenuto insieme al comparatore e all'interrupt degli allarmi).
   **Notte del 13/12** (dettagli nei documenti citati; tutto dietro interruttori, a interruttori spenti la partita
   intera dà l'hash di riferimento `45f4b3a4a4379e93` con il binario nuovo):
   - **Stream audio letti dall'host** (`PES6_FILE_SERVICE_STREAMS`, `FILE_SERVICE_PLAN.md`): 499 letture in una
     partita intera (1.948 con l'audio CRI nativo, 10 contese col disco), scene, scratchpad e IOP identici; nella RAM
     dell'EE cambia solo la contabilità della catena CVFS/DVD/SRD.
   - **Audio**: `PES6_AUDIO_CRI=native` + moduli minimi + AOT su una partita intera col muro: stessa sequenza di 35
     scene, deterministico (due run, 1.239 impronte uguali), quindi nuovo riferimento per l'audio nativo; lo
     spostamento di un vblank viene dagli indirizzi dell'IOP che l'EE conserva (area moduli +0x37A00, heap +0xCC80).
     Progetto del driver nativo AUDIO/LIBSD/SDRDRV in 10 tappe: `AUDIO_DRIVER.md`.
   - **Texture**: `PES6_TEX_DEDUP` non ha più differenze aperte (un solo pixel che cambia per tempi, non per
     contenuto: `GS_OFF.md` §12); accenderlo di default è una scelta.
   - **Pista B, animazione**: 18 funzioni riscritte (gruppi `anim`, `anim2`, `REWRITE.md` §37–38), 0 differenze nei
     confronti, partita intera identica con tutte attive.
   - **Regole**: falli, cartellini e rigori letti nel codice (`GAME_RULES.md` §10), il blocco del fallo confermato dal
     vivo; il record della rosa proposto è smentito e va ritrovato.
3. **Classi d'azione**: verificare dal vivo, con le run veloci, i nomi proposti in `GAME_PLAYERS.md` §11 (un
   campionamento per tick insieme agli eventi della palla); poi riscrivere le classi più frequenti (7, 24, 253, 43).
4. **Regole**: i falli in area e i cartellini, con una partita che li produca (`GAME_RULES.md` §9).
