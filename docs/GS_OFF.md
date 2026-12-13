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
