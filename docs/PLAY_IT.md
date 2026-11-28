# Giocare a PES 6 sul Mac

Questo progetto è una ricompilazione statica di **Pro Evolution Soccer 6 per PlayStation 2 (versione europea PAL,
SLES-54203)**: il codice MIPS del gioco è tradotto in C++ e compilato per i chip Apple; l'hardware PS2 attorno
(sintetizzatore grafico, unità vettoriali, chip audio, processore di I/O) è fornito dal runtime
[PS2Recomp](https://github.com/ran-j/PS2Recomp) con le nostre patch. Non è un emulatore della CPU principale.

Stato: **giocabile** sui Mac con Apple silicon: menu, amichevoli e allenamento a piena velocità PAL, con audio e pad o
tastiera. Solo offline.

**Il repository non contiene dati del gioco né codice generato.** Tutto ciò che deriva dal disco viene creato sul tuo
Mac a partire dalla tua immagine del disco, e resta lì.

## Cosa serve

- un Mac con Apple silicon (M1 o successivi); provato su macOS 27;
- **la tua copia del disco europeo PAL di Pro Evolution Soccer 6 (SLES-54203)**, come immagine `.iso` fatta dal tuo
  disco. Le altre edizioni (americana *Winning Eleven: Pro Evolution Soccer 2007*, giapponese *Winning Eleven 10*,
  altre PAL) non funzionano: la ricompilazione è fatta per il codice esatto di questo disco. Non scaricare il gioco;
- gli Xcode Command Line Tools (`xcode-select --install`) e CMake e Ninja (con [Homebrew](https://brew.sh):
  `brew install cmake ninja`);
- una connessione a internet per la prima build (scarica PS2Recomp e le sue librerie da GitHub, mai dati del gioco),
  circa 2,5 GB liberi sul disco e circa 40-60 minuti.

## Come costruire l'app

1. Scarica questo repository (`git clone https://github.com/kilnan/pes6-recomp`, oppure "Code > Download ZIP").
2. Doppio clic su **`Build PES6.command`** (se macOS non lo apre: clic destro > Apri). Lo strumento controlla i
   programmi necessari e spiega come installare quelli mancanti (non installa niente da solo), chiede la tua immagine
   del disco, verifica che sia il disco giusto (seriale e SHA-1 del codice del gioco), compila e crea **`PES 6.app`**
   nella stessa cartella. Se si interrompe a metà, rilancialo: riprende dal passo in cui era.
   Da terminale: `"./Build PES6.command" --iso <tua.iso>` (`--help` per le opzioni).
3. Doppio clic su `PES 6.app` (puoi spostarla in Applicazioni). Per uscire chiudi la finestra.

L'app contiene il gioco ricompilato dal tuo disco e una copia della tua immagine (un clone APFS: sullo stesso disco
non occupa spazio in più). È per uso personale: non condividerla.

Alla fine lo strumento propone di cancellare i file intermedi (circa 1,5-2 GB): l'app non ne ha bisogno, ma tenerli
rende molto più veloce una nuova build dopo un aggiornamento.

## Dove sono le cose

- salvataggi (la memory card): `~/Library/Application Support/PES6 Recomp/mc0/`
- impostazioni (volume, pad, renderer): `~/Library/Application Support/PES6 Recomp/settings.txt` (creato al primo
  avvio, con le spiegazioni; il pannello qui sotto lo aggiorna)
- log: `~/Library/Logs/PES6 Recomp/play.log` (quello dell'avvio precedente: `play.previous.log`)

## Il pannello delle impostazioni

All'avvio, `PES 6.app` mostra prima del gioco una piccola finestra con le impostazioni principali, ognuna con una
breve spiegazione: risoluzione interna (1×, 2×, 3×; 2× è il massimo che un M3 tiene in partita), filtro dell'immagine
(Automatico, Pixel, Netto, Bilineare, Bicubico, MetalFX, Rete neurale; in gioco F1 lo cambia, F4 alterna la rete
neurale e il filtro di prima), modello della rete (piccola, media, grande: la grande su un MacBook Air può rallentare
la partita; senza i modelli in `work/neural/coreml_r3b/` il filtro resta bilineare), antialiasing (No o FXAA; in gioco F2),
deinterlacciamento, immagini al secondo in partita (25/30 come la console, o 50/60 sperimentale), VU1 su un secondo
thread, suono acceso o spento e volume, tastiera (insieme al controller 1, controller 2 a sé, spenta) e multitap.
La lingua segue quella del sistema (italiano o inglese; `PES6_LANG=it` in settings.txt la fissa).

- **Gioca** salva le scelte in `settings.txt` e avvia il gioco; **Esci** chiude senza giocare; **Valori predefiniti**
  rimette tutto com'era all'inizio.
- **Ricorda e non chiedere più**: dagli avvii successivi il gioco parte subito con le scelte salvate. Per riaprire
  il pannello tieni premuto **Option (⌥)** mentre l'app si avvia, oppure da terminale
  `open "PES 6.app" --args --config`.
- Il pannello riscrive solo le sue righe (in fondo a `settings.txt`, sotto `# -- settings panel (pes6-config) --`);
  le altre righe del file restano come sono. Una variabile impostata nel terminale vince sul file, e il pannello lo
  segnala.
- Da terminale, con il repository: `recomp/play.sh --config` apre lo stesso pannello e salva in `work/settings.txt`;
  `recomp/play.sh` usa `work/settings.txt` senza chiedere; `recomp/play.sh --no-config` lo ignora.

Lo schermo intero non è un'impostazione: usa il pulsante verde della finestra (o Ctrl-Cmd-F).

## Comandi

| Pad PS2 | Tastiera | Gamepad |
|---|---|---|
| Croce direzionale | frecce | croce direzionale |
| Levetta sinistra | - | levetta sinistra |
| Croce / Cerchio / Quadrato / Triangolo | Z / X / A / S | tasto in basso / a destra / a sinistra / in alto |
| L1 / R1 | Q / W | dorsale sinistro / destro |
| L2 / R2 | 1 / 3 | grilletto sinistro / destro |
| Start | Invio | tasto menu |
| Select | Maiuscole destro | tasto vista/indietro |

**Più giocatori (fino a 8):** ogni gamepad collegato (anche a gioco avviato) diventa il controller libero successivo
nell'ordine di PES6: 1 = porta 1, 2 = porta 2, 3-5 e 6-8 = i multitap (emulati) sulle porte 1 e 2. Un pad che si
scollega e si ricollega riprende il suo numero. Il log (`play.log`) scrive quale pad è quale (`[pad] controller N ...`).
La tastiera comanda insieme al controller 1; con `PS2X_PAD_KEYBOARD=2` (in settings.txt) è un controller a sé, il 2.
Nel gioco ognuno sposta l'icona del suo pad a sinistra o a destra nella schermata "Player Settings"; in Master League
tutti a sinistra = tutti nella tua squadra (provato con 8 controller). Provato con pad simulati, non ancora con più
pad veri.

Il gamepad singolo è quello che macOS vede (il supporto è stato sviluppato con un pad MFi, uno SteelSeries Nimbus).
Se i tasti sono sbagliati, `recomp/pad_calibrate.sh` scrive una mappatura per il tuo pad; copia il file che crea in
`~/Library/Application Support/PES6 Recomp/gamepad_mappings.txt`.

## Cosa funziona e cosa no

Funziona (provato): avvio, menu, un'amichevole dalla scelta delle squadre all'ingresso in campo e alla partita,
l'allenamento dopo la partita, a piena velocità PAL (50 Hz, 25 fotogrammi di gioco al secondo in partita, come sulla
console); salvataggio e caricamento dell'option file sulla memory card; audio (musica, effetti, pubblico; le clip del
commento vengono decodificate e mixate, ma non sono state ascoltate una per una).

Limiti noti:
- **Solo offline**: le modalità di rete sono escluse.
- I filmati iniziali sono saltati (`PES6_PLAY_MOVIES=1` in settings.txt per provarli).
- Risoluzione nativa PS2, 4:3, uscita interlacciata mostrata a righe raddoppiate; niente upscaling per ora.
- Sottili linee di un pixel sul campo in alcune inquadrature.
- Spigoli ("spike") su volti e braccia dei giocatori: corretti il 24 novembre (sessione 38); un'app costruita da una
  versione precedente li mostra ancora, quindi aggiorna e ricostruisci.
- Audio: nei momenti molto forti (i gol) può saturare; l'emulazione del chip audio usa un'interpolazione più semplice
  di quella della console. Se il Mac è troppo occupato per tenere il gioco a piena velocità, l'audio ha brevi buchi.
- Master League e le altre modalità lunghe non sono state giocate fino in fondo nei test: usano lo stesso codice del
  resto, ma possono esserci sorprese.
- Solo Mac con Apple silicon. Niente app per Windows o Linux per ora.

Problemi: guarda prima il log; le segnalazioni sono benvenute come issue su GitHub (mai allegare file del gioco o la
tua app).

## Come è stato fatto e come è verificato

Il progetto è stato scritto con Claude (il modello di IA di Anthropic, tramite Claude Code) sotto la direzione
dell'autore, che ha scelto gli obiettivi, eseguito e giocato le build e deciso cosa tenere. L'IA ha scritto la maggior
parte del codice, delle analisi e delle note. Per questo contano le verifiche qui sotto: non si basano sulla parola
di nessuno.

- **Controlli bit a bit.** Le parti veloci sono confrontate, nella stessa esecuzione, con implementazioni di
  riferimento più lente:
  - il renderer su GPU (Metal) con quello su CPU: `PS2X_GS_VERIFY` confronta ogni istantanea della memoria video
    della PS2; 902 istantanee da avvio, menu, ingresso in campo, partita e allenamento con 0 pixel e 0 byte diversi;
  - l'esecutore VU1 veloce (e il codice VU1 compilato in anticipo) con l'interprete di riferimento:
    `PS2X_VU1_VERIFY=1` esegue ogni programma delle unità vettoriali su entrambi e confronta registri, flag, pipeline,
    conteggio dei cicli, memoria VU e ogni pacchetto inviato al GS; 0 differenze su milioni di programmi (anche VU0,
    dalla sessione 38);
  - l'audio: il flusso musicale che il gioco manda al chip audio emulato coincide con una decodifica indipendente
    della stessa traccia (correlazione 0,99999).
- **Fatti e ipotesi sono separati.** Le note segnano ogni affermazione come verificata [F] (vista nel codice, nei log o
  nelle misure), dedotta [I] o sconosciuta [?].
- **Il diario delle sessioni**, con ogni modifica, misura, vicolo cieco e domanda aperta, è in
  `docs/PHASE2_STATUS.md` (in inglese, il più recente in cima).
- Il limite: i controlli dimostrano che le parti veloci sono uguali a quelle di riferimento, non che l'emulazione di
  riferimento sia uguale a una PS2 vera. Dove potrebbero differire, le note lo dicono.
