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

## 8. Passi 4–6 e il GS spento per default (1/12, lavoro 2 di PORT_STATUS.md §4) [F]

- **Passo 5, pagine non disegnate** (`gs_fast_metal.mm`, `staleMark`/`staleCheck`): una mappa delle pagine della VRAM
  dove il GS non ha disegnato quello che avrebbe dovuto. Si segnano al momento della codifica: i draw lasciati fuori da
  `PES6_GS_NORASTER` (menu, solo alfa; la copia al display no, riceve la nostra immagine) e la copia GS della scena
  saltata (`ownMsaaRun`, già senza l'interruttore). Si puliscono con una scrittura delle pagine (upload, copia,
  clear) o con un frame che il GS disegna tutto. Si controllano: le decodifiche di texture (tranne quella della copia al
  display, che le legge per costruzione), le copie local→local, le letture del gioco (local→host), i caricamenti di
  CLUT. Una lettura conta in `[gs:stale]` (una riga ogni 500 immagini, e le prime 12 letture con l'indirizzo); con
  l'interruttore le immagini dopo tornano al GS (`m_otLastBad`: la rete di sicurezza che già c'era). Solo con
  `PES6_GS_NORASTER` o `PES6_GS_RASTER_LOG`.
- **Passo 4, seme sostituito**: non serve in uso normale. Misurato di nuovo (contatore `seed` di `[gs:raster]`): i draw
  del seme si rasterizzano solo nei frame dopo uno che non è entrato nel nostro target (`lastBad=1`), dove il GS
  disegna tutto apposta: 0 in menu, partita, ingresso ed Edit; nella sequenza del gol 2.041 draw (111.282 vertici),
  uguali con e senza l'interruttore (i frame della rete di sicurezza). Non toccato.
- **Passo 6, sprite che leggono il proprio pixel**: contati (`sprites reading their own pixel` nella riga
  `[gs:stale]`). 0 in menu, partita, ingresso, Edit; 33 nella sequenza del gol (cpu_vs_cpu, vb 20.700–23.200), senza
  ricadute e con le nostre immagini uguali a interruttori spenti (§10): restano al GS come prima. Portarli nel nostro
  passaggio (framebuffer fetch) non è fatto.
- **Default**: `PES6_GS_NORASTER` è acceso quando sono accesi `PES6_OWN_TARGET` e `PES6_WIDE` (le impostazioni
  dell'utente); `PES6_GS_NORASTER=0` lo spegne (la via vecchia). La riga `PES6_GS_NORASTER=1` di settings.txt non
  serve più.
- `port_check`: tutti i profili di gioco girano con `PES6_GS_NORASTER=0 PES6_TEX_NATIVE=0` (le vie dei loro
  riferimenti); il profilo nuovo `gsoff` (nella lista di default) gira con i default nuovi.

## 9. Texture native: riconosciute dal contenuto, tenute sul GPU (1/12, lavoro 1 di PORT_STATUS.md §4) [F]

Prima una misura (`PS2X_GS_FAST_UPLSTATS`, tempo reale con la config dell'utente): in partita solo il ~20% dei byte
caricati ripete l'upload precedente **nello stesso posto**. Il gioco ricarica le stesse texture ogni immagine ma in
posti diversi della VRAM (4 MiB), quindi una cache per indirizzo (`gen` nuovo a ogni upload) rifaceva ogni volta copia
ombra, decodifica, espansione RGBA, una texture Metal nuova e i suoi mipmap. Tre pezzi, tutti in `gs_fast_metal.mm`,
`gs_cpu_backend.cpp` e `ps2_gs_memory.cpp`:

1. **Texture per contenuto** (`PES6_TEX_NATIVE`, default; `=0` come prima). Quando una texture nuova si legge da pagine
   che nessun lavoro GPU sta ancora scrivendo (`shadowable`), la sua chiave è l'hash dei suoi blocchi da 256 byte letti
   in ordine di texel (`texContentHash`): la stessa texture in un altro posto (altro TBP0/TBW) dà la stessa chiave. La
   copia RGBA (`m_leanTex`: chiave = contenuto, formato, TEXA, CLUT per contenuto, senza TBP0/TBW) e i mipmap
   (`m_ownTex`, per copia RGBA) restano sul GPU e si ritrovano. La decodifica nel pool si fa solo se qualcosa legge il
   pool (`ensureDecoded`, a ogni draw che la usa: anche un draw lean può finire rasterizzato dal GS). I blocchi
   condivisi con altri dati (texture più piccole di un blocco, formati a 24 bit e "H") mettono quei dati nella chiave:
   al più una ricerca mancata, mai una texture sbagliata. Restano per posto, come prima: le texture disegnate (lette da
   un target, `DecodeRT`), quelle con dettaglio ×N (`hi`), le Z.
2. **Upload ripetuti non riscritti** (`PES6_TEX_DEDUP=1`, implementazione iniziale, aggiornata in §11): un upload con la stessa
   destinazione (BITBLTBUF/TRXPOS/TRXREG) e gli stessi byte, pezzo per pezzo, dell'ultimo upload completo lì, senza
   niente scritto sulle sue pagine nel frattempo (un timbro per pagina: upload, copie, clear, store di un target
   disegnato) e senza target disegnati sopra, scriverebbe i valori che ci sono già: si fa avanzare solo la posizione
   del trasferimento (`GSCpuBackend::SkipUpload`, la stessa aritmetica del ciclo veloce). La VRAM resta esatta (CLUT,
   copie, letture del gioco, texture disegnate vedono gli stessi byte) e le texture decodificate da quelle pagine
   restano valide. Il timbro si ricontrolla prima di ogni pezzo saltato. `=verify`: scrive sempre e conta.
3. **Upload a righe** (`PS2X_GS_UPLOAD_ROWS`, default; `=0` pixel per pixel): `GSMem::WriteRow` scrive un tratto di
   riga con l'aritmetica della pagina una volta per pagina attraversata, stessi valori agli stessi indirizzi.

Palette animate, CLUT caricate a metà frame, texture disegnate dal gioco, copie di frame e letture della VRAM: la VRAM
è sempre quella di prima (nessun upload con byte nuovi viene saltato), le CLUT si leggono dalla VRAM come prima e la
loro chiave è il loro contenuto (`clutHash`), le texture lette da target disegnati restano per posto.

## 10. Verifiche e misure (1/12) [F]

**Run deterministiche** (script `scen.sh` nello scratchpad: opzioni dell'utente come il profilo `gsoff`, HUD e menu
nostri, immagini del nostro target a metà risoluzione, hash e poi cancellate), confronto a interruttori spenti
(`PES6_GS_NORASTER=0 PES6_TEX_NATIVE=0`) contro i default nuovi:

| scena | script, carta | immagini del nostro target | ricadute | letture `[gs:stale]` |
|---|---|---|---|---|
| menu, partita (profilo `gsoff`) | mc_to_match_noentrance, carta di prova | 10 + 4 identiche al riferimento `noraster` | 0 | 0 |
| prepartita, ingresso (fermo immagine) | toward_goal_usercard, copia della carta dell'utente, fino a vb6000 | 3 su 3 identiche | 0 | 0 |
| Edit con il giocatore | `work/crisp/edit.txt` | 5 su 5 identiche (in una run su tre una immagine diversa, vedi sotto) | 0 | 0 |
| gol, primo piano, replay | cpu_vs_cpu (ingresso saltato), vb 20.700–23.200 | 4 su 5 identiche; la quinta (vb≈21.700) cambia anche tra due run a interruttori spenti | 0 | NORASTER 5, copia della scena saltata 480 |

- **Immagini che cambiano da sole**: l'immagine 21.500 del gol ha dato tre hash diversi in tre run a interruttori
  spenti o accesi; una di Edit una volta su tre. Le run girano in parallelo con un altro emulatore: c'è qualcosa di non
  deterministico in quei frame (tempi del GPU o dell'interpolazione) [?], indipendente da questi interruttori.
- **Letture di pagine non disegnate nel gol**: il gioco usa come texture il target del frame (bp 0, 128 pagine: la
  copia per lo sfondo sfocato del primo piano). Quasi tutte (480) cadono sulle pagine della copia GS della scena
  saltata, che è così dal 30/11 anche senza l'interruttore: contate, nessuna reazione. Le 5 sulle pagine lasciate da
  `PES6_GS_NORASTER` fanno disegnare al GS i frame dopo; le immagini restano quelle a interruttori spenti. Rifare
  quella copia dal nostro target è un passo dopo.
- **`PES6_TEX_DEDUP` resta opt-in**: con lui la VRAM resta identica (`=verify` sul profilo `noraster`: 50.135 upload
  ripetuti, 0 che avrebbero cambiato la memoria), ma nel gol l'immagine 20.700 mostrava una barra gialla in alto (un
  elemento che senza di lui compare solo nell'immagine 21.900). Una prima causa trovata e tolta (le copie RGBA tenute
  oltre il frame non avevano CLAMP e TEXWH nella chiave) non bastava; causa vera non trovata [?].
- **port_check** a interruttori spenti, build pulita al commit: vedi la riga del commit e PORT_STATUS.md §6.
- **Build pulita al commit `fb2e603`** (worktree `work/app-wt`): `port_check` base, user, wide, hud, menus, menushd,
  native, replay, patch, noraster IDENTICO; `gsoff` registrato, immagini uguali a quelle di `noraster`. Partita di
  controllo in tempo reale con `settings.txt` dell'utente (letto, non toccato) e una copia della carta: 0 ricadute,
  0 letture `[gs:stale]`, suono 100%, partita a 44,2 Mcicli/img (prima 56,3; PORT_STATUS.md §6). `PES 6.app`
  aggiornata con lo stesso binario (il precedente in `work/app-backups/`).
- **Non verificato**: la pioggia in una run deterministica a parte (la carta dell'utente arriva alla partita dopo
  vb9600, oltre le run fatte); la finestra (solo headless); `PES6_TEX_DEDUP`.

## 11. Repeated uploads and lazy ×N snapshots (1 Dec)

The original dedup path skipped the CPU write along with the upload's page waits, cache invalidation and GPU plane
mirrors. A skip now advances the CPU transfer at the usual upload point and keeps those renderer operations in
order. A later chunk with new bytes resumes CPU writes. `PES6_TEX_DEDUP=verify` still writes and checks the pages.

`PES6_OT_DUMP_VB` samples the published own target after the game frame's GS submission and uses that frame's
vblank. The earlier capture ran at a publication inside a submit while the vblank label still came from the
previous completed frame. The ordinal capture used by `port_check` keeps its existing behavior.

The lazy ×N path publishes the completed Metal buffer with its dimensions and serial. A CPU reader copies directly
under the publication lock. If the renderer is about to recycle the current buffer, it preserves those bytes first
with the same serial. The interpolator's GPU fallback reserves a snapshot slot until its presentation command
completes. Slot reservation and completion use the same lock, so the latest slot and its serial agree.

- [measured] The original dedup path and dedup off produced the same vb20700 PNG with the yellow strip. With dedup
  off in both runs, switching the capture to the game-frame boundary changed 50 of 95 common vblank-labelled PNGs.
  At 21 of those vblanks differences spanned the full image extent.
- [inferred] The earlier yellow-strip comparison sampled different publications. The strip appears in the replay
  with dedup off, and the old trigger could sample a publication within a frame under the previous frame's label.
- [measured] With the corrected trigger, `cpu_vs_cpu.txt` reached vb23200 in both runs. Of 100 own-target PNGs
  sampled every 25 vblanks from vb20700, 90 were byte-identical. The other ten differed by one or two RGB pixels
  each, below row 630, at most five levels per channel. The top 100 rows matched in every image. Dedup stays opt-in
  under the byte-identity gate. The last dedup counter reported 353,372 skipped CPU uploads (7,627.1 MiB).
- [measured] At ×2, all 489 eager and lazy `gs_replay` frames matched synchronous hashes when waiting for each
  snapshot. In unpaced async runs, all 489 native and ×2 hash pairs matched completed synchronous frames in order
  in each mode. A separate stress test checked 590 concurrent reads across 1,000 publications and 200 immediate
  buffer reuses without any serial, size or pixel mismatch.
- [measured] Three unpaced replays per mode, 488 GPU snapshot publications per pass. Publication and buffer
  preservation took 406 µs per snapshot with eager copying and 138 µs with lazy copying, down 66%. The lazy
  path preserved 413 of 1,464 views at slot reuse. These timings cover the publication and preservation calls.

## 12. `PES6_TEX_DEDUP`: the last difference explained (13/12) [F]

Six deterministic runs of the goal region (`cpu_vs_cpu.txt`, `FAST`, our target dumped every 25 vblanks from vb20700
to vb23200 with `PES6_OT_DUMP_VB`, 102 images each; options as the `gsoff` profile), binary of the night of 13/12:

| runs | images that differ |
|---|---|
| ×2, dedup off vs off (`dd_off1`, `dd_off2`) | `ot_21025` |
| ×2, dedup on vs on (`dd_on`, `dd_on2`) | `ot_21025` |
| ×2, off vs on (each pair) | `ot_22175`, sometimes `ot_21025` |
| ×1, off vs on (`dd_s1_off`, `dd_s1_on`) | `ot_22175` |

- `ot_21025` changes between runs of the same configuration: the run-to-run variation already noted in §10.
- `ot_22175` differs in **one pixel**, (1245, 681) near the bottom-right corner, which takes one of two values:
  (107, 88, 75) or (102, 85, 73). At ×2 the runs without dedup give the first and those with dedup the second; at ×1
  it is the other way round. Both values are produced without dedup, so the switch does not make a wrong pixel: it
  changes which of two legitimate states of an animated element the capture meets (the skipped writes change the
  GS thread's timing). Not the ×N planes either (same at ×1).
- In all six runs the guest state (`ee`, `spr`, `iop`) is identical at every hash, and `=verify` (§10) found no upload
  that would have changed local memory: the emulated VRAM stays exact.
- Counter at vb23200 (×2): 377.904 uploads not written (8.490,9 MB), 818.808 written (1.924,1 MB).

So nothing open remains against `PES6_TEX_DEDUP`; turning it on by default is a decision for the user (it changes
`port_check`'s `gsoff` pictures through this timing, so that reference would be re-recorded).

## 13. Shared texture pages (15 Dec, opt-in)

`PES6_TEX_PAGES=verify` swizzles a whole transfer into a host cache and checks each
8 KiB page against the CPU GS after the upload. `=1` advances the transfer cursor
and leaves those pages in the cache. Both modes require native textures and dedup off.
The key includes layout and a hash, followed by a byte comparison. The cache holds
32 MiB of payload. Eviction retains only outstanding full pages, at most another
4 MiB. A separate 4 MiB scratch buffer is allocated on the first partial merge.
Page ownership is independent of texture IDs and RGBA cache lifetime.

| Reader or writer in the fast Metal backend | Source of bytes |
|---|---|
| Texture content key, shadow comparison and shadow copy | Host page when present, otherwise local memory |
| Full aligned replacement of a pending page | Discard old owner after ordering earlier work |
| CLUT load, local copy source, host read and pixel read | Resolve requested pages before the CPU read |
| Split or partial upload overlapping a pending page | Merge in host scratch with the same CPU upload kernel and a saved cursor |
| Local copy destination and unsupported partial writes | Preserve untouched bytes by resolving affected pages |
| Target load and masked store, raw GPU decode | Resolve the target or source page set before encoding |
| GS display | Resolve the displayed footprint |
| VRAM snapshot, save and full state hash | Resolve all pending pages before reading the backing store |
| Local memory restore or reset | Drop old owners |

`gs_fast_pages.inl` handles single-chunk, page-aligned full rows in CT32, CT16,
CT16S, T8 and T4. Other uploads keep the CPU path until they overlap a pending
page. Unsupported plane layouts stay on the original path throughout. All paths retain page hazards,
invalidation, stamps and ×N mirrors. Counters named after readers in `[gs:pages]`
count pages resolved, while `ordinary-chunks` counts transfers outside this subset.
`hash-blocks` counts 256-byte reads. No default change.

### 13.1 Verification [F]

`work/codex/g2/readers{0,verify,1}`, short pad, vb5200, ×2, direct textures,
strict depth, synchronous VU1, IOP frame clock. **IDENTICO** in both comparisons
with pages off. 103 complete hashes and 26 scene records compared with `cmp`,
22/22 PNGs with zero differing pixels. At the last periodic counter the verifier
had compared 173,156 pages with zero byte mismatches.

| Counter | Verify and deferred |
|---|---:|
| Full pages / merged page visits | 169,062 / 4,094 |
| Cache hits / pending pages replaced | 25,361 / 164,890 |
| Pending at last report | 51 |
| Hash blocks / shadow page visits | 5,416,693 / 172,196 |
| Pages resolved for full state reads | 4,128 |
| Pages resolved for all other readers | 0 |
| Ordinary upload chunks / chunks with no active transfer | 94,087 / 76,897 |

The first version resolved pending pages on chunks arriving after the transfer
had finished. The CPU uploader ignores those chunks. The current version checks
the cursor before resolving, and limits framebuffer clears to the scissor.
In the intermediate synchronous test with the old shader, complete hashes and
scenes matched, but the verifier and deferred runs each differed by two pixels.
The threaded first version also differed in one or two `more` hashes. These
tests do not cover every transfer or establish equivalence with the old shader.

## 14. Partial pages and native materials (15 Dec, opt-in)

### 14.1 Two independent comparisons

Keep both `PES6_WIDE_CULL_RESUME=1` and `PES6_OT_STRICT_DEPTH=1` fixed when
testing the native path. Use synchronous VU1 on **both** legs. The existing
threaded control `g2/camera0` and the synchronous `g3/control` agree on all
339 PNGs, 26 scenes and 464 EE, SPR and IOP hashes. Twelve `more` values
differ starting at vb2300 [F]. [I] A difference in this field alone is
insufficient evidence that the EE packet builder changed memory.

`PES6_NATIVE_DRAW=exact` keeps the EE ring and scratchpad writes, register
effects, helper call sites and resumable edges of 1435B0 and 143EA0 for the
masked geometry path. The native object takes the material from its template
and the texture and palette IDs from the model. The same template must also
remain current for the original callers. The LRU, special UV and common DMA
tails still execute. A suspended call can finish in recompiled code. This
retains a cost that `textures` avoids by moving the ring cursor less.
The latter still changes the hashes in §7.23 of PORT_STATUS.

[F] `work/codex/g3`, cpu_vs_cpu through vb23250, ×2 Metal, wide, own target,
MSAA, native GPU. The first `exactcheck` run verified 3,066,457 page results
through the report at 1,380,000 chunks with zero mismatches. Byte comparisons
against `control` passed for all 339 PNGs, 464 full state hashes and 26 scenes.
4,642,838 parts finished, zero rejected, 421 resumptions, zero outstanding.
4,180,689 native material calls and 316,706 special tails. Zero missing
materials in all five object classes. These counts do not imply that every
vertex ran on the GPU.

### 14.2 Page owners and readers

`PES6_TEX_PAGES=all` extends `1` to partial and split uploads, including a
first write into a page. `check` also performs the physical upload and compares
every byte of every touched page. The old `verify` covers the old selection.
Requires native textures, deduplication off and, at ×N, GPU plane mirroring.

| Operation | Source or boundary |
|---|---|
| Full aligned replacement | Cached swizzled image after byte comparison of the input |
| Partial write | Seed only the pages whose neighbours must survive, using the current owner. Replay the upload cursor into host memory |
| Palette | Use the merge buffer directly when it owns the whole conservative range. Resolve mixed ownership before the ordinary CLUT load |
| Texture hash and CPU shadow | Read page owners directly |
| Raw GPU fetch, output or transfer | Resolve the requested pages before access. Preserve residency and invalidation barriers |
| Full state read | Resolve outstanding pages before exposing the raw memory |
| Unsupported transfer | Preserve existing data, then use the ordinary uploader |

[I] This removes unconditional physical texture uploads for covered formats.
It retains swizzled host storage, address arithmetic, reads of previous
contents and the separate high-resolution planes. No claim that the GS
address space can be removed.

### 14.3 VIF and presentation

`PS2X_VIF1_DIRECT=1` joins TTE and contiguous inline DMA payloads in one
append. Split, wrapped and translated payloads retain the existing copy
path. An immediate PATH2 dispatch borrows its buffer inside the call only
after the GIF arbiter barrier and only if the queue is empty. Competing
paths still use the priority sort, including DIRECTHL versus PATH3 IMAGE.
The async job still snapshots memory that the EE may immediately reuse.

`PS2X_GS_HI_LAZY=sync` extends the existing asynchronous view to synchronous
GPU composition. The next frame is written into a different Metal buffer.
Publication takes the reader mutex before releasing the old one for reuse.
Destruction preserves the currently published view. Readers requesting CPU
pixels still get a copy.

[F] `g3/replay1.txt` vs `replaysync.txt`, fast renderer at ×2, heavy trace.
All 489 rows including the base and 1024×1024 hashes match byte for byte.
Both runs match only 2/489 hashes embedded in the original recording. The
paired result tests publication at ×2. The historical replay gate uses ×1.
Wall times under load were 19.52 and 21.90 s. No speedup established.

### 14.4 Integrated comparison [F]

`g3/fullall` enables exact materials, all pages with the direct CLUT reader,
direct VIF1 and lazy synchronous presentation. Against `control`, **IDENTICO**
on 464 complete hashes, 26 scenes and 339 PNGs byte for byte. All periodic
raster, stale-page and own-target reports are identical. In particular,
both retain the five texture reads of skipped pages and 480 texture reads
of the omitted scene copy at frame 22,500. No game read or CLUT read there.

At the last periodic report (1,380,000 chunks), comparing the same workload
before and after the direct CLUT reader and VIF1 changes:

| Counter | exactall | fullall |
|---|---:|---:|
| Ordinary uploads | 0 | 0 |
| Full pages / merged page updates | 1,325,967 / 1,740,490 | 1,325,967 / 1,740,490 |
| Loads from the merge buffer | 0 | 4,415,478 |
| Pages materialised for CLUT | 1,390,531 | 37,152 |
| Pages materialised for state reads | 28,412 | 35,480 |
| Pages materialised for other readers | 0 | 0 |
| Partial pages seeded from old physical contents | 1,395,094 | 48,797 |

[F] Physical CLUT copies fell by 97.33%. The last VIF1 counters include
36 million inline tags and 10.9 million immediately consumed PATH2 packets,
14,089,451,728 borrowed bytes. These are lower bounds from periodic reports.
The base DMA snapshot and split IMAGE reconstruction still exist.

[F] `fullcheck` with the same renderer and physical verification also
matched the control's 464 full hashes, 26 scenes, 339 PNGs and periodic
reports. 3,066,457 page comparisons, zero mismatches at the same report.

[F] `oldDepth` changes the depth promise on the control, keeping the
synchronous VU and resumed culling. There are 4,426 changed RGB pixels in
78/339 frames, maximum channel difference 26. The first changed PNG is
vb6550. 262 `more` values differ from vb10150. All EE, SPR, IOP and scene
records match. The compact texture path's EE and SPR differences at vb6300
are absent here. The paired strict-depth tests above have no pixel or
full-state differences. See PORT_STATUS §7.28.

[F] `g3/sameBuild` repeats the corrected control with the same executable
as `fullall`. All 464 full hashes, 26 scenes and 339 PNGs are byte-identical
to both `control` and `fullall`. No hash ranges were excluded. The exact
path retains the original upload packets on VIF. Its native material code
and the GS page cache are independent of the detachment in `textures`.

### 14.5 Rewritten entry points and headless presentation

[F] Enabling `PES6_WIDE_CULL_RESUME=1` with `PES6_REWRITE=all` exposed a
loop. The wrapper called the rewritten entry again at both return PCs of
142B80. The first live test logged 154,553,200 projection calls by vb10400
and never left the logos. `pes6_camera.cpp` now saves the actual handler for
each return PC before installing the wrapper. The continuation aliases of
12A110 must agree with one another. The entry can be rewritten separately.
The margin still applies once, after the stack unwinds.

[F] The same test exited from the EE while the headless presenter was still
inside Metal. The crash report shows the presenter taking the plan mutex
in `encodePresentHi` during static destruction. With the new diagnostic
`PS2X_HEADLESS_PRESENT=join` and `PS2X_EXIT_AT_VB`, the scheduler stops at
the limit. The main thread finishes the latch and joins the EE before running
exit handlers. The original modes are unchanged. All ten subsequent timed
headless presentation tests exited normally, including six before the
camera fix. The exit and the camera loop were independent.

[F] In `g3/fieldGuest` and `fieldService`, 28 / 41 frustum resumes and
24 / 23 camera resumes. At 240,000 upload chunks in each, the counters
reported 0 ordinary uploads, 0 CLUT pages copied, 8 pages for loads, no
state reads, 40 / 44 partial-page seeds and 1,094,837 / 1,233,818 palette
loads directly from host memory. No material misses or rejected parts.
The fixed exit cut the first run with 542,330 parts built and 542,329
completed, one template outstanding, 13 player parts built but undrawn.
The second completed and drew all 832,708 parts. The largest presentation
latches during play were 113.2 / 129.0 ms under concurrent load. [I] A
steady audio clock alone does not establish smooth presentation.

[F] `g3/longCtl` and `longOn` repeat §14.4 on b3resume with
`PES6_REWRITE=all` on both sides. **IDENTICO** to each other and to the
corrected control on 464 full hashes, 26 scenes and 339 PNGs through
vb23250. The 79 raster, 57 stale-page, 52 target, 34 culling and 11,658
rewrite reports match within the pair. 22,881 calls to 142B80 with 15
resumptions. All 4,642,838 parts completed with no rejections or outstanding
templates. No GS picture fallbacks through frame 22,500.

### 14.6 Threaded VU1 and the state hash

[F] With `PS2X_VU1_THREAD=1` the diagnostics sample VU data, GS memory and
registers which the worker may still be updating. The controls `g2/camera0`
and `g3/threadCtl` differ on 13 of 464 `more` values. The native run
`g3/threaded` differs on 14 against the former and 9 against the latter,
starting at vb2300 and vb2650 respectively. The 464 EE, SPR and IOP hashes,
26 scenes, 339 PNGs and the entire 390-frame visibility probe are identical.
This is **DIVERSO** on the unmodified full state comparison.

`PS2X_STATE_HASH_SYNC=1` waits for previously submitted VIF1 jobs just
before a requested state hash. The default does not wait. It changes no
hash range or format. The log counts observations of unfinished work before
the wait. It does not measure the duration of a wait.

[F] Same threaded workload, `g3/snapCtl` versus `snapOn`, strict depth
and resumed culling on both sides. 133 and 174 busy observations. **IDENTICO**
to one another and to the synchronous control on all 464 complete hash
records, 26 scenes and 339 PNGs. Both visibility captures match `g2/camera0`
byte for byte, including all 390 frame records, 11,140 draws and 129,354
parts. The 138 periodic page reports in `snapOn` match `fullall`. [I] The
unfenced variation is consistent with a race in the sampling of `more`.
This cannot explain the compact path's EE and SPR differences at vb6300.

## 15. Reusing the high-resolution texture planes (16 Dec, opt-in)

With the page cache active, `PES6_TEX_MIRROR_REUSE=1` skips the Metal
copy of a repeated full-page upload. An unset, zero or unknown value
keeps the existing copies. Partial uploads can still use §14.2.

- `deferPages` requires a complete aligned rectangle, a contiguous range
  of pages and an exact byte comparison after the cache lookup. Each
  destination must still own the same slice of the same immutable image.
- Each slice records whether its complete mirror was queued. Resolving a
  page, restoring state, merging a partial upload or detaching an evicted
  image clears the flag. One ineligible page forces the normal upload of
  the entire rectangle. The transfer cursor must cover the whole image.
- The skipped op retains the draw boundary and pending-page dependencies.
  It stages no bytes and dispatches no kernel. Transfer bookkeeping,
  invalidation and ordering relative to earlier commands are unchanged.

`=verify` stages the swizzled image and checks the corresponding words
on all extra planes at the original position in the Metal queue. It counts
and repairs differing words. If the check pipeline or buffer is unavailable,
the renderer logs this and retains normal copies. In `[gs:mirror]`, `bytes`
counts the original payload of the repeats. Only `=1` saves those bytes.
The diagnostic counts completed page comparisons at reporting time.
Queued work can lag the CPU counters.

[F] The first CPU verifier flushed the queue before inspecting it. This
changed menu batching in `gsoff` from 3,548 to 3,637 runs despite matching
pictures. The GPU check preserves the original batches. Synthetic checks
covered all five supported formats, forced collisions, shifted overlaps,
partial updates and state reads. At ×2 and ×3 the kernel detected and
repaired all 11 injected word errors at the end of VRAM.

[F] With `PS2X_STATE_HASH_SYNC=1`, the corrected GPU verifier matched the
disabled control on all 103 hashes, 26 scene entries, 14 PNGs, 62 renderer
reports and 12 counters in `gsoff`. Its last periodic report counted 474,099
plane pages checked with zero differing words. See PORT_STATUS §7.33 for
the candidate and the longer checks.

## 16. Native texture lookup and binding (16 Dec, opt-in)

With `PES6_NATIVE_DRAW=exact`, `PES6_TEX_LRU=1` installs eight entry
points in `pes6_native_cache.inl`. Other draw modes keep their own paths.
This covers calls from the rest of the game while exact mode is active.

- `0x1493F0` walks two pools for each of images and palettes. Compare
  the sign-extended node ID to the full 64-bit key. Zero is a valid ID.
  Promote through the links at +8 and +12 only. Keep the lists in RAM
  so a restore or an allocation is visible on the next access.
- Preserve the original loop checkpoints, including empty pools. Resume
  at `0x14940C`, `0x149430` or `0x1494A8` with the guest cursor. An
  unusual address, invalid promotion or unexpectedly long walk hands
  control back at the current node. It never replays the prefix.
- `0x147CE0` through `0x147D70` read packed mipmap and TEX0 fields.
  `0x147DA0` promotes an image even if the palette subsequently misses.
  `0x146CF0` keeps the resource resolver and both allocators. An upload
  advances the cursor and requires TEXFLUSH. A resolved pair still
  updates TEX0 when the cursor stays put.
- `0x146E90` fills the transfer header, IMAGE and REF tags. A count of
  at least 0x8000 qwords takes a 0x4000-qword chunk before the next
  checkpoint. Interrupted callers retain the original stack frames
  and can finish at their generated continuations.

The `[native:lru]` counters distinguish lookup hits and promotions from
full binds and upload headers. A bind resumed in generated code can
finish outside the native resident and flush counters. `delegated`
counts guarded handbacks. Ordinary misses still use the allocators.

[F] Two ASan and UBSan runs compared all eight entries to generated code
with synthetic lists, scheduler and allocation stubs. All 41,500 calls
matched across 293,727 execution windows, including 11,341 ID changes
while suspended. Compared register files, branch and resume PCs, RAM,
call sites and checkpoint costs. All guarded handbacks were confined to
malformed links or overlapping transfers. See PORT_STATUS §7.34.

### 16.1 Final Metal verification [F]

In `PES6_TEX_MIRROR_REUSE=verify`, a headless vblank stop requests
a final display snapshot after the EE has joined and VIF1 has drained.
`[gs:mirror] drained` reports the completed plane pages, the expected
count and the word differences. Expected pages equal the repeated
payload in 8 KiB pages times the number of extra planes.

At ×2 the last periodic sample in PORT_STATUS §7.33 left 45 pages queued.
The run added 5,205 more page checks before exit. The final readback
counted all 2,733,615 expected pages with zero differing words. The
complete run had 229,013 repeats covering 7,464,591,360 bytes. The
verifier still stages those bytes. The final readback is verification
only and leaves the normal rendering path unchanged.

## 17. Slow presentation diagnostics (16 Dec, opt-in)

`PS2X_PRESENT_STATS=detail` keeps the five-second totals and prints
`[gs:latch]` after a completed latch taking at least 20 ms. Times are
elapsed milliseconds on the presenting thread. The tick belongs to the
display request. Asynchronous presentation can show an older image.

- `state` and `debug` measure entry to the two GS state critical sections.
  `request` and `record` measure work inside them through unlock.
- `backend` measures entry to the backend lifetime lock. `flush`, `sync`
  and `present` time the three backend calls.
- `publish` includes releasing the backend and acquiring the frame lock.
  `store` covers publishing the frame through unlock.

The trace is written after all locks have been released. The separate
copy to the host window stays in the existing presentation report.
These intervals include host scheduling pauses. They cannot establish
GPU execution time or the cause of an earlier uninstrumented spike.
