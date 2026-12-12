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

## 5. I prossimi passi concreti

1. **Copertura per esecuzione** (§4): fatto il 12/12, `FRAME_MAP.md` e `function_names.tsv`. Tutte le 551
   funzioni sopra lo 0,1% hanno un nome; il tempo proprio in funzioni con nome passa dal 56% all'83,5% (circa 98%
   col secondo giro). Prossimo gruppo di riscritture suggerito: l'animazione (`FRAME_MAP.md` §6).
2. **Il primo confine del censimento**: il pad, chiuso il 12/12 (`PAD.md`, `PES6_PAD_NATIVE`). È pista libera:
   lo stesso codice di gioco con tempi diversi. Prossimi: memory card (44 siti; il comando 21 ora è capito, si può
   ignorare) e CD/archivi (45 + 14 siti).
   **Lezione per tutta la pista A [F]**: una sostituzione che non paga esattamente i cicli dell'EE dell'originale
   sposta l'intreccio con l'IOP, quindi i tempi del CD. Un caricamento finisce un frame dopo e la partita CPU contro
   CPU prende un'altra strada (`PAD.md` §3). Per confrontare bit per bit il lavoro della pista A servirebbe un
   **muro dei tempi**: nel modo deterministico, completamenti di IOP e CD legati al conteggio dei vblank (o a una
   tabella registrata) e non ai cicli dell'EE. Senza, la verifica della pista A resta comportamentale: scene, stato
   della partita, RAM del gioco fuori dall'audio.
3. **Classi d'azione**: verificare dal vivo, con le run veloci, i nomi proposti in `GAME_PLAYERS.md` §11 (un
   campionamento per tick insieme agli eventi della palla); poi riscrivere le classi più frequenti (7, 24, 253, 43).
4. **Regole**: i falli in area e i cartellini, con una partita che li produca (`GAME_RULES.md` §9).
