# Fase 2e: spegnere il GS imitato

Legenda come negli altri documenti: **[F]** verificato, **[I]** dedotto, **[?]** aperto.

Obiettivo: una modalità (opt-in) in cui il GS emulato (il renderer `fast` che rasterizza i pacchetti GIF del gioco in
una VRAM emulata, `gs_fast_metal.mm` e gli `.inl` accanto) non rasterizza più nulla in uso normale; resta solo la
gestione di stato e VRAM che serve (caricamenti di texture, CLUT, trasferimenti, letture del gioco). Configurazione di
riferimento: quella dell'utente (`PES6_RENDERER=own:…`, `PES6_OWN_TARGET=1`, `PES6_WIDE=1`, `PES6_FINAL=1`,
`PES6_PRESENT_FRAME=1`, `PES6_INTERP=1`, `PES6_NATIVE=all`, `PES6_HUD=own`, `PES6_MENUS=own`).

## 1. Cosa il GS emulato fa ancora oggi

Già tolto [F]: la copia GS delle corse della scena quando l'immagine precedente è entrata tutta nel nostro target
(`gs_fast_own_class.inl`, `ownSceneRun`: "skipped otherwise"; `PES6_OT_KEEPGS=1` la rimette), la copia GS delle
immagini intermedie (`m_otRepSkipGs`), l'HUD (`PES6_FINAL`: `hudFinal`, disegnato sull'immagine d'uscita, non nel
target GS). Trasferimenti (upload, local→local, local→host) e CLUT non sono rasterizzazione: li fa il backend CPU sui
piani della VRAM [F].

Rasterizza ancora [F codice, quantità al §3]:

| motivo (`[gs:raster]`) | cosa | perché serve | cosa servirebbe | difficoltà |
|---|---|---|---|---|
| `seed` | draw nel target del frame prima della prima corsa nostra (clear, sfondi) | il nostro target parte da una copia del target GS (`own_tseed_fs`) | clear e draw iniziali presi tutti nella prima corsa (estendere `eligible`), un draw non idoneo conta come ricaduta | media |
| `after` | draw nel target del frame dopo le corse, non presi né come HUD né come scena | l'immagine ricade sul GS (contata in `[own:target]`) | presi nel nostro target (come `sceneLean`/trail) | caso per caso |
| `alpha-only` | draw con FBMSK 0xFFFFFF (solo alfa): il visore del replay | nessuno visibile; l'alfa del target potrebbe essere letto (DATE, PMODE) | non rasterizzarli quando l'immagine viene dal nostro target | bassa |
| `ours-in-place` | draw nostri disegnati sul posto nel target GS (FBMSK, Z32) | non vanno nel passaggio MSAA | portarli nel nostro target | media |
| `menu` | ogni draw dei frame 2D va due volte, GS e nostro (`PES6_MENUS=own`) | il target GS resta esatto per seme e ricadute | come la partita: copia GS solo dopo un frame che non è entrato (`m_otLastBad`), seme sostituito | bassa/media |
| `other-target` | draw verso altri target: la copia al display (16 sprite), render-to-texture (sfondo sfocato dei primi piani, copie) | la copia al display serve solo se si mostra l'immagine GS; le texture disegnate le legge il gioco | copia al display saltata quando si mostra il nostro target; per le texture disegnate "pagine non valide" (§2 passo 5) | bassa / media-alta |
| `scene-copy`, `inbetween-copy` | copia GS della scena dopo un frame che non è entrato (rete di sicurezza) | è la ricaduta | resta, contata | — |

Casi del gioco:

1. **Intro della partita e scheda giocatore** [F GAME_MENUS §9.4, NATIVE_PORT §3.10b]: i primi ~5 s dell'intro li
   disegna solo il GS (prima che parta lo strato nativo); il 2D della scheda sopra il 3D passa dal presentatore;
   scheda e volo sullo stadio con la via nuova non visti dal vivo. Serve: verificarli, il seme sostituito.
2. **Primi piani / marcatore con sfondo sfocato** [F NATIVE_PORT §3.9]: copia 256×256 CT16 dell'immagine disegnata a
   tutto schermo. La sorgente è nella VRAM GS [I: render-to-texture]: se la copia GS della scena è saltata, la sorgente
   è vecchia. Serve: riconoscere la copia frame→texture e farla dal nostro target (blit con conversione) o tenere la
   copia GS solo in quelle immagini.
3. **Replay** [F]: dal nostro target, 0 ricadute; resta il visore a solo alfa (`alpha-only`) e il logo (HUD).
4. **Edit con il giocatore 3D** [?]: mai verificato con la via nuova; ha draw nostri, quindi dovrebbe seguire la
   partita [I].
5. **Effetti** [F]: pioggia, dissolvenze, aloni, ombre, grana nel nostro target. Restano al GS gli sprite che leggono
   il proprio pixel (l'effetto dopo il gol) e le texture a palette su pagine disegnate (trucchi sulle pagine): fanno
   ricadere l'immagine. Serve: framebuffer fetch nel nostro passaggio; la VRAM del frame ricostruita dal nostro target.
6. **Letture del gioco dalla VRAM** [F GS_METAL.md]: in partita nessuna lettura CPU; l'unica nota è il fermo immagine
   dopo l'ingresso (VIF1 DIR=0, 253 righe CT16S del display, poi ricaricate). Con il GS che non rasterizza quel buffer
   sarebbe vecchio. Serve: su local→host riempire la regione dal nostro target (scala + CT16S), oppure forzare la copia
   GS nell'immagine prima.
7. **Copie dell'immagine** [F/I]: copia frame→display (inutile se si mostra il nostro target), le copie local→local le
   fa il backend CPU; il blur del caso 2.
8. **Menu, caricamenti, carta** [F]: doppio disegno (`menu`), 0 ricadute misurate (GAME_MENUS §9).
9. **Filmati** [F]: con `PES6_MOVIES=mac` niente GS (GAME_MOVIES.md).

## 2. Piano (opt-in, `PES6_GS_NORASTER=1`)

1. **Contatori** (fatto, §3): `PES6_GS_RASTER_LOG=1`, una riga `[gs:raster]` ogni 500 immagini con draw/vertici
   rasterizzati dal GS per motivo e le immagini senza nessuna rasterizzazione GS.
2. **Copia al display e draw a solo alfa** non rasterizzati quando l'immagine viene dal nostro target (fatto,
   `PES6_GS_NORASTER=1`, §3).
3. **Menu senza copia GS** dopo un frame entrato (la regola `m_otLastBad` della partita) (fatto, stesso interruttore).
4. **Seme sostituito**: clear e draw iniziali nella prima corsa.
5. **Pagine non valide**: mappa delle pagine dove la rasterizzazione è stata saltata; una texture, una copia o una
   lettura che le tocca ricade sul GS per quell'immagine (contata) o, poi, si riempie dal nostro target. Decide se il
   GS si spegne davvero (blur, fermo immagine, trucchi a palette).
6. **Sprite che leggono il proprio pixel** nel nostro passaggio.

Verifica: `port_check` a modalità spenta IDENTICO; un profilo nuovo (`wide` + HUD + menus + l'interruttore) con
`[own:target]`, `[own:menus]`, `[gs:raster]` e lo statehash (il gioco in partita non legge il GS); poi corse con
ingresso, scheda, gol con primo piano, replay, pioggia, Edit, fermo immagine. Obiettivo: 0 ricadute e 0 pagine non
valide lette, o ogni lettura spiegata.

## 3. Misure e primo passo (30/11 sera) [F]

Run deterministica come `port_check` (boot → menu → partita senza ingresso, vb5200, config dell'utente + HUD e menu
nostri), `PES6_GS_RASTER_LOG=1`:

- **Senza l'interruttore** il GS rasterizza ancora in **ogni** immagine (0 immagini su 4.500 senza): in partita solo la
  copia al display (1 draw, 96 vertici: 16 sprite), nei menu anche il secondo disegno di ogni draw 2D (63.306 draw,
  2,7 M vertici); `seed`, `after`, `alpha-only`, `ours-in-place` a 0 in questo percorso; 2 copie GS della scena (il
  primo frame dopo i menu, `m_otLastBad`).
- **`PES6_GS_NORASTER=1`** (opt-in): mentre l'immagine più recente viene dal nostro target non si rasterizzano la copia
  al display (riconosciuta da DISPFB1, che il frontend passa al renderer: `gsHwSetDisplayFbp`), il secondo disegno dei
  frame 2D e i draw a solo alfa; un frame 2D che non entra tiene la nostra immagine precedente invece di quella GS
  (incompleta). Risultato: **4.496 immagini su 4.500 senza nessuna rasterizzazione GS**; restano 8 draw verso altri
  target (234 vertici, all'avvio), 1 draw di menu, 2 prima del primo frame, 2 copie della scena. **0 ricadute**
  (`[own:target]` e `[own:menus]`), scene uguali, e le 14 immagini (10 dei frame 2D, 4 del nostro target) **identiche**
  bit per bit alla stessa run senza l'interruttore.
- Tempo reale headless con la config dell'utente (copia della carta, ingresso non saltato, fino all'allenamento con
  pioggia, 10.000 immagini): **9.916 senza rasterizzazione GS, 0 ricadute**; restano 23 copie GS della scena (frame
  dopo uno senza la nostra scena), 777 draw `after` (32.904 vertici: da capire), 6 verso altri target. Le immagini non
  sono state guardate.
- `port_check`: nuovo profilo `noraster` (non nella lista di default) con immagini e contatori; i profili di default
  restano IDENTICO a interruttori spenti.

Non verificato / rischi aperti: il fermo immagine dopo l'ingresso (lettura del display buffer da parte del gioco: con
l'interruttore quel buffer non è aggiornato), i primi piani con sfondo sfocato (render-to-texture: oggi non saltati,
ma la sorgente è la copia GS della scena, già saltata da prima), Edit, l'effetto dopo il gol; un frame che non entra
dopo uno che è entrato mostra la nostra immagine precedente (non quella GS, che non ha i frame prima). Prossimi passi:
4 (seme), 5 (pagine non valide: decide blur e fermo immagine), 6.

## 4. Fermo immagine, copia al display riempita dalla nostra immagine (30/11 notte) [F]

- **La lettura**: dopo l'ingresso in campo il gioco rilegge il display buffer (FBP 0x080 = sbp 0x1000, CT16S, 256 righe
  da 512 alternate, `[gs:raster] local->host read`). Contenuto salvato con `PES6_GS_READBACK_DUMP` e decodificato, run
  deterministica con l'ingresso (`work/native/pads/full_match_entrance.txt`):
  - con `PES6_OT_KEEPGS=1` (il GS disegna tutto: il riferimento): il tunnel con i giocatori;
  - **con le impostazioni dell'utente di oggi (senza l'interruttore): nero**. La copia GS della scena è saltata dal
    30/11 quando l'immagine entra nel nostro target, quindi il frame GS e la sua copia al display sono vuoti: il gioco
    rilegge un'immagine nera (bug già presente, non della 2e);
  - **con `PES6_GS_NORASTER=1`: la stessa immagine del riferimento.** La copia al display non è rasterizzata, ma il
    display buffer riceve una volta per frame la nostra immagine pubblicata scalata nel rettangolo del frame (un quad,
    `nr_fill_fs`, pixel impacchettato nel formato del target: 5551 per CT16S, RGBA per CT32).
- Primo tentativo sbagliato (colori a bande): i target GS sono texture R32Uint col pixel già impacchettato, non RGBA.

## 5. Gli altri casi (30/11 notte)

- **Seme del nostro target (passo 4)** [F contatori]: con l'interruttore i draw `seed` rasterizzati compaiono solo nei
  frame dopo uno che non è entrato (`lastBad=1`: lì il GS disegna tutto apposta, è la rete di sicurezza); con
  `lastBad=0` nessuno. Sostituire il seme non toglie quindi rasterizzazione in uso normale: rimandato. Dove il seme
  conta è Edit (sotto).
- **Edit con il giocatore 3D** [F, run deterministica `edit.txt` + CROSS fino al giocatore, scena 6]: 0 ricadute; le
  immagini dei menu identiche; nelle immagini col giocatore 3D il centro 4:3 è identico, ma la banda sinistra del
  16:9 è nera con l'interruttore e riempita senza l'interruttore (il seme dal target GS, dove i draw 2D del fondo
  sono disegnati; la banda destra è nera in entrambi). Difetto della banda già presente (metà sì, metà no), da
  risolvere col seme sostituito o con le bande del 2D come nei menu; un tentativo (rasterizzare i draw 2D dopo un
  frame misto) non ha cambiato nulla ed è stato tolto.
- **I ~800 draw `after`** [F]: ci sono anche senza l'interruttore (822 nella stessa run senza, 767 con), tutti con
  `lastBad=0` e 0 ricadute: strisce texturizzate T8, ATST NEVER + FB_ONLY, 42–66 vertici, dopo le corse, in partita
  (quando l'attacco arriva verso la porta). Le immagini salvate con `PES6_GS_RASTER_LOG=after` + `PES6_OT_DUMP_HD`
  nella run dopo ne avevano solo 3 (all'inizio): stadio coi riflettori, gli aloni ci sono nel nostro target. Natura
  esatta [?]: probabilmente aloni/riflessi; restano rasterizzati dal GS anche con l'interruttore.
- **Sfondo sfocato dei primi piani, effetto dopo il gol** [?, non riprodotti]: nessuna delle run (`goals2`,
  `goal_then_start` deterministiche, `toward_goal_usercard` in tempo reale, con e senza l'interruttore) ha mostrato
  un primo piano col fondo sfocato (nessun draw CT16 a schermo intero in `PES6_FULLTEX_LOG`) né l'effetto. Il fondo
  sfocato, se legge il display buffer (l'unico render-to-texture misurato), con l'interruttore riceve la nostra
  immagine (§4), senza l'interruttore il frame GS vuoto [I]. Serve uno script che segni un gol con la config
  dell'utente.
- **Stato**: interruttore verificato su menu, partita (pioggia inclusa), replay del profilo, ingresso con fermo
  immagine, Edit (con la differenza della banda); **non** su primi piani sfocati ed effetto del gol. L'app non è
  ricostruita con la 2e.

## 6. La nostra immagine nel display buffer per default (1/12) [F]

- La copia al display sostituita dalla nostra immagine (§4) non dipende più da `PES6_GS_NORASTER`: è accesa con
  `PES6_OWN_TARGET` + `PES6_WIDE` (le impostazioni dell'utente), `PES6_DISPLAY_FILL=0` la spegne. Con l'interruttore
  spento resta solo questo; la rasterizzazione dei menu e dei draw a solo alfa resta legata a `PES6_GS_NORASTER`.
- Verifica: run deterministica con l'ingresso, lettura salvata con `PES6_GS_READBACK_DUMP`: il tunnel (prima: nero).
  `port_check`: tutti i profili identici salvo `user`, dove le immagini e le scene sono identiche e l'hash della RAM
  EE e della memoria GS cambia da vb4100 (la lettura del fermo immagine finisce nella RAM del gioco: non è più nera);
  con `PES6_DISPLAY_FILL=0` anche `user` è IDENTICO al riferimento vecchio. Riferimento di `user` registrato di nuovo.

## 7. Il gol: primi piani, sfondo sfocato, replay (1/12) [F]

- Script: `work/native/pads/cpu_vs_cpu.txt` (CPU contro CPU, CROSS ogni 250 vblank), run deterministica con le
  opzioni dell'utente, gol a vb≈20.900. Sequenza: primo piano del marcatore col pubblico sfocato dietro, pannello del
  punteggio, compagni che esultano, replay dalla rete.
- Con `PES6_GS_NORASTER=1`: le 9 immagini del nostro target da vb≈20.900 a 23.000 **identiche bit per bit** alla run
  senza l'interruttore; 0 ricadute in entrambe. Lo sfondo sfocato del primo piano esce dal nostro target a tutto il
  16:9. Durante la sequenza il GS rasterizza di nuovo (copie della scena, semi, draw verso altri target: i frame dopo
  quelli senza la nostra scena, `lastBad`), come senza l'interruttore: è la rete di sicurezza, non un difetto.
- Differiscono solo le immagini del display buffer di 3 vblank del primo piano (non mostrate: si mostra il nostro
  target più l'HUD).
- L'effetto dopo il gol: nessuna ricaduta nella sequenza; non isolato come tale.
- Edit, banda sinistra: la banda piena senza l'interruttore è il seme che estende ai lati il contenuto del target GS
  (la destra è nera in entrambi i casi): un artefatto, non il fondo giusto. Con l'interruttore le due bande sono nere
  e simmetriche. Il fondo di Edit allargato al 16:9 è un lavoro dei menu (2c), non del GS: fatto il 1/12
  (`PES6_MENUS_MIXED`, GAME_MENUS.md §10.6), lo sfondo riempie le bande con o senza l'interruttore.
