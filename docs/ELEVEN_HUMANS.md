# 11 (o 22) giocatori umani: piano

Stato: **solo piano** (29/11). Nessuna patch al gameplay fatta. Base: `GAME_INTERNALS.md` §9 (input, multitap) e §9b
(chi controlla chi, tabella dei cursori, byte `+0x47`, stato della partita). [F] = verificato dal vivo, [I] = solo
analisi statica, [?] = da verificare.

## Cosa c'è oggi

- **Input**: il gioco legge 8 controller logici (2 porte × multitap 4 slot), record raw a `0x50D4B0 + i*0x58`, stato a
  `0x50D8C0 + i*0x140`; in partita `0x99DCB0` costruisce 8 "pad virtuali" a `0xCB62B0 + pad*0x18` (tasti dopo la
  configurazione) e `0x99EDE0` gli stick (`0xCB6390`/`0xCB6370`, 8 voci) [F/I]. Il runtime emula libpad + libmtap e
  già gestisce fino a 8 controller host (`PS2X_MULTITAP`, `P<n>:` negli script) [F].
- **Assegnazione**: tabella dei cursori `0x592800`, **8 voci** × 0x28, una per pad (pad, squadra, modi, `+0x10` id del
  giocatore controllato) [F]; costruita a inizio partita da `0x24D1B0` dai record dei pad `0x3AA200` (8 × 0x34) [I].
- **Decisione per giocatore**: ogni tick `0xAD0720(player)` → modo; 1..8 = umano sul pad (modo−1) → `0x99E470` legge il
  pad da `player+0x47`; 9..11 = AI [F per `+0x47`, I per il resto]. **`+0x47` 0..7 = pad, 8 = CPU** [F].
- **Il cambio giocatore** (L1 `0x999150`, eventi `0x9983C0` con ~52 chiamanti) riscrive `+0x10` del cursore [I/F].
- **Limite di 8** cablato: cicli `< 8` (`0x154550`, `0x99DCB0`, `0x99EDE0`, `0xAD0720`, `0x24D1B0`), controlli
  `+0x47 < 8` (`0x99E470`, `0xA06F90`, `0xA6FCB0`, `0x9F2940`, `0xB2A080`), tabelle da 8 (`0xCB62B0`, `0xCB6390`,
  `0xCB6370`, `0x591970`, `0x3AA200`, `0x592800`) e "8 = CPU" come valore sentinella di `+0x47` [I].

## Strade

### A. Restare a 8 pad del gioco, "lock" di un giocatore per pad dall'host (consigliata come primo passo)

Idea: il gioco continua a credere di avere ≤ 8 controller; l'host decide quale giocatore comanda ognuno e lo **blocca**
(niente cambio giocatore), scrivendo il cursore e `+0x47`.

- **Cosa serve**
  1. Un override per tick (prima di `0xAD0A20`, o all'ingresso di `0xAD0720`) che per ogni pad host attivo scrive
     `cursore[pad].+0x10 = id scelto` e lascia a `0xAD0720` il resto (lui scrive `+0x47 = pad` e sceglie il modo).
  2. Disattivare il cambio giocatore per i pad bloccati: override di `0x9983C0` (ritorna senza scrivere se il cursore è
     bloccato) e del ramo L1 di `0x999150`.
  3. Un file/config host "pad → squadra, numero di maglia" (la UI del gioco non sa assegnare un giocatore a un pad).
- **Fino a 8 umani** (es. 4 contro 4, o 8 in una squadra) senza toccare le tabelle: le 8 voci esistono.
- **Rischi**: il portiere ha un ramo suo in `0xAD0720` (id 1/12) [I]; set piece (rimesse, punizioni, calci d'inizio)
  scelgono il battitore e spostano il cursore: col lock, se il battitore non è un umano, il gioco aspetterà il pad giusto
  o lo farà battere all'AI [?]; da provare. Rischio basso sulla stabilità (solo scritture che il gioco fa già).
- **Lavoro stimato**: 1–2 giorni (override + config + prove con script multi-pad, `mp_exh_8pads.txt` esiste già).

### B. 11 umani in una squadra o 22 in totale: oltre gli 8

Il gioco non ha posto per più di 8 cursori. Due modi:

- **B1, estendere le tabelle del gioco** (patch delle strutture): spostare `0x592800` (8×0x28) in una zona libera con
  22 voci, allargare `0xCB62B0`/`0xCB6390`/`0xCB6370`, cambiare tutti i cicli `< 8` e i controlli `+0x47 < 8`, e
  sostituire la sentinella "8 = CPU" (es. 0xFF). **Rischio alto**: sono decine di siti nel codice ricompilato e
  nell'overlay; qualsiasi accesso indicizzato dimenticato scrive fuori tabella; la UI dei menu (`0x24D1B0`, record
  `0x3AA200`) resta a 8. **Lavoro**: 1–2 settimane più prove lunghe; da evitare finché A non è provato.
- **B2, "multiplexing" sull'host** (consigliata se servono più di 8): il gioco resta a 8 pad virtuali, ma nessun pad
  virtuale è fisso: per ogni tick l'host decide quali (fino a 8) giocatori umani hanno bisogno del comando "pieno"
  (vicino alla palla, coinvolti nell'azione) e li mette nei cursori 0..7 con il loro pad host; gli altri umani (fino a
  22) guidano un giocatore che resta "AI con intento sovrascritto": l'host scrive l'**intento** del giocatore
  (`+0xB0…+0x101`, che umano e AI scrivono allo stesso modo [I]) dallo stick/tasti del suo pad, dopo che l'AI ha girato.
  - Serve: mappa dell'intento (`+0xB0…+0x101`: direzione, velocità, azione) [da completare, `GAME_INTERNALS` §5];
    override dopo `0x96F290` per i giocatori "umani fuori cursore"; scelta per tick dei candidati ai cursori.
  - Rischi: medio. L'AI non scrive nulla di "fisico" fuori dall'intento [I, da verificare]; il passaggio di un giocatore
    tra "cursore pieno" e "intento sovrascritto" deve essere senza scatti. Il gioco resta coerente (save state,
    determinismo invariati per l'EE).
  - Lavoro: 1–2 settimane, quasi tutto lato host e prove; nessuna modifica alle tabelle del gioco.

### Input da host oltre il multitap

Indipendente dalla strada: il runtime oggi espone 8 seats (`kPs2PadPositions`, `ps2_pad.cpp`) collegati ai 2 multitap
emulati. Per A bastano 8; per B2 servono **22 sorgenti host** che non passano dal libpad del gioco: un array lato host
(SDL/GameController, rete) letto dall'override; il gioco vede solo i suoi 8 pad virtuali, riempiti dall'host per i
giocatori nei cursori. Lavoro: 1–2 giorni (enumerazione dispositivi, mappatura stabile, hot-plug); rischio basso.

### UI di selezione e HUD

- **Selezione**: la schermata dei controller del gioco ha 8 icone e tre colonne (casa / nessuna / ospiti); per A e B la
  scelta "pad → giocatore" va fatta fuori dal gioco: pannello dell'app (Swift, come il pannello delle opzioni) o un menu
  nostro sopra il gioco prima del calcio d'inizio. Lavoro: 1–2 giorni per un pannello semplice.
- **HUD dei cursori**: il gioco disegna i cursori (numero del pad sopra il giocatore, colore per squadra) solo per i suoi
  ≤ 8 cursori. Con A va bene così. Con B2 gli umani "fuori cursore" non avrebbero l'indicatore: va disegnato da noi
  nell'HUD finale (`PES6_FINAL`, abbiamo già la proiezione dei giocatori nel renderer nostro) con il nome/numero del
  pad. Lavoro: 1–2 giorni; rischio basso (solo grafica nostra).

## Ordine consigliato

1. **A con 2–4 pad** (lock di un giocatore per pad) + config host + prove con script: conferma che set piece, portiere,
   sostituzioni e fine tempo non si bloccano.
2. Strumenti: mappa completa dell'intento `+0xB0…+0x101` (dump dal vivo con `PS2X_WATCH_CHANGES` mentre un umano e
   l'AI muovono lo stesso giocatore).
3. **B2** se l'obiettivo è davvero oltre 8: intento sovrascritto per gli umani fuori cursore, input host a 22, HUD nostro.
4. B1 solo se B2 mostra limiti che non si aggirano.

## Domande aperte

- Come i set piece scelgono il battitore e se aspettano un umano [?].
- L'AI scrive altro oltre all'intento (posizioni, animazioni dirette)? Da verificare con un confronto di RAM per
  giocatore tra tick con intento AI e intento sovrascritto [?].
- Determinismo e rete: con più umani su macchine diverse servirebbe il lockstep (`GAME_INTERNALS` §10, punti 4–5).
