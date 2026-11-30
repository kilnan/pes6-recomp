# Filmati: il lettore del gioco e il piano per decodificarli sul Mac (fase 2d, 30/11)

Legenda come negli altri documenti: **[F]** verificato, **[I]** dedotto, **[?]** aperto.

## 1. Cosa c'è sul disco [F]

- `PES6PAL.PSS` (LBA 740.666, 74.596.356 byte) e `PES6NTSC.PSS` (LBA 704.241, stessa dimensione): MPEG-2 program
  stream. Il PAL: video MPEG-2 Main 640×384, 25 img/s, 5 Mbit/s, 2.275 immagini, 90,96 s.
- Audio in `private_stream_1` (0xBD) con l'intestazione Sony `SShd`: tipo 1 = PCM 16 bit, 48.000 Hz, 2 canali,
  interleave 512 byte (512 byte di sinistro, poi 512 di destro), corpo `SSbd` di 17.280.000 byte = 90 s esatti.
  `ffprobe` vede solo il video; l'audio va estratto a mano (pacchetti 0xBD, poi `SSbd`).
- I file non vanno nel repository né fuori dalla macchina: la copia di lavoro sta in `work/movies/` (ignorata da git).

## 2. Il lettore del gioco [F codice, PHASE2_STATUS.md sessione "MAIN MENU REACHED"]

- `title.ovl` `0x901560` → `0x135C40(file)`: setup `0x1354E0` (thread di decodifica a priorità 41 e thread inattivo),
  ciclo `0x135840`, pulizia `0x135370`, poi `0x134F80`.
- Ciclo `0x135840`: legge il disco a blocchi (`0x136DC0` → libcdvd stream), passa i dati al decoder (`0x1343D0`,
  `0x134370`, `0x134440`: anello di buffer), controlla i pad (`0x154550`, `0x1543E0`: un tasto salta solo dopo almeno
  11 immagini decodificate), termina con `0x138600`/`0x1385F0`.
- Decodifica: libipu/libmpeg di Sony sull'IPU (nel runtime l'IPU è solo uno stub: `ps2xRuntime/.../Stubs/IPU.cpp`),
  conversione colore MMI; ogni immagine va al GS da `0x1381A0` → `0x1349C0` (BITBLTBUF/TRXPOS/TRXREG/TRXDIR, poi
  uno SPRITE texturizzato a tutto schermo; GAME_MENUS.md §5).
- Oggi `pes6_hle.cpp` sostituisce `0x135840` con "finito subito" (senza IPU il decoder resta senza dati e il
  filmato non avanza né si salta); `PES6_PLAY_MOVIES=1` lascia il ciclo originale (che si blocca).

## 3. Decodifica sul Mac [F, prova del 30/11]

- **AVFoundation apre il `.PSS` così com'è** (come MPEG-2 program stream, con estensione `.mpg`): una traccia video,
  durata 90,96 s; `AVAssetReader` in BGRA decodifica le 2.275 immagini 640×384 in 1,4 s su M3. Nessuna libreria
  esterna (FFmpeg non serve, e non va distribuito con l'app).
- L'audio `SShd` non lo legge nessuno dei due: si demultiplexa noi (pochi byte di formato, §1) e si suona come PCM.

## 4. Piano

1. **Chi decodifica**: AVFoundation (§3), nessuna dipendenza nuova, decodifica hardware/sistema; il file passa per una
   copia in cache (74 MB, una volta: AVFoundation vuole un file con estensione riconosciuta, non un intervallo
   dell'ISO).
2. **Dove si aggancia**: non nel lettore del gioco (IPU, thread di decodifica, libmpeg non simbolizzata in
   `title.ovl`: emularla vorrebbe dire HLE di libmpeg o un'IPU vera), ma **sopra**: la chiamata `0x135C40(file)` è
   risposta tutta sull'host. Il nome del file lo legge da dove lo mette `0x135DA0` (`*(base + 0x53D0F8)`,
   `base = *(gp − 23504)`: "cdrom0:\PES6PAL.PSS;1" dal vivo). Setup, thread e pulizia del gioco non girano.
3. **Immagine**: il presentatore (thread della finestra o fuori schermo) mostra l'immagine più recente del filmato al
   posto di quella del gioco, adattata alla finestra a 16:9 (il PAL è 640×384 su 512 righe: 16:9 esatto; l'NTSC
   640×320 su 448, idem), nero intorno.
4. **Attesa del gioco**: il primo tentativo faceva aspettare il gioco con la sua `DelayThread` (`0x1063D8`) chiamata
   dall'override: la chiamata non torna all'override (il codice ricompilato rientra nel dispatcher, la stessa trappola
   di GAME_2D.md §1) e il gioco andava avanti sotto il filmato. Ora il thread EE resta fermo nella chiamata (il tempo
   del gioco è fermo, come su console durante il filmato non succede altro): finito il filmato la chiamata ritorna 0.
5. **Audio**: col tempo del gioco fermo anche la SPU2 è ferma (il primo tentativo, PCM come ingresso AutoDMA del
   core 1, non ha suonato: 0 campioni presi). Il PCM `SShd` va dritto all'uscita audio (`ps2x_spu2_emit`, nuovo in
   ext: consegna campioni al sink registrato, cioè altoparlanti e WAV di `pes6_audio.cpp`), da un thread a 48 kHz.
6. **Salto**: un tasto qualsiasi dei pad dopo il primo secondo (il gioco originale vuole 11 immagini), letto come lo
   legge il gioco (`ps2_stubs::readPadButtonsNow`: l'override dello script quando c'è, altrimenti pad e tastiera
   dell'host).
7. **Un orologio solo**: la prima immagine è dovuta 0,2 s dopo la chiamata (il PCM si demultiplexa prima); immagini e
   audio si contano da lì. Con gli altoparlanti l'audio parte avanti della coda dell'uscita (`PS2X_AUDIO_LATENCY_MS`,
   100 ms di default), headless no (va solo nel WAV).
8. **Dopo**: le scadenze del pacer (`EeScheduler::shiftHostDeadlines`) si spostano del tempo in cui il gioco è stato
   fermo; prima il gioco ripartiva a tutta velocità per recuperare i 90 s (§6).

## 5. Prototipo `PES6_MOVIES=mac` (fatto, 30/11) [F]

Codice: `recomp/runtime/pes6_movies.cpp` (override di `0x135C40`, copia dall'ISO con `isoLocate` di `pes6_iso.cpp`,
demux del PCM), `gs_hw_movie.inl` + `movieDraw` in `gs_fast_interp.inl` (decodifica e presentazione), `ps2x_spu2_emit`
in `spu2.cpp` (patch audio). Opt-in; senza l'interruttore il filmato resta saltato come prima.

Prova (tempo reale headless, config dell'utente, copia della carta, presentatore fuori schermo, audio su WAV):
- il gioco chiama il filmato a vb1683 (all'ingresso della scena del title), **2.275 immagini su 2.275 mostrate**,
  **4.320.000 campioni stereo (90 s) suonati** (RMS da −21 a −9 dB nel WAV per tutta la durata), poi il gioco riprende
  (title vb1729, attract vb7406);
- immagini d'uscita a metà risoluzione durante il filmato: 16:9 pieno, nitide (logo PES 6, giocatori, Zidane).
- (questa prova era prima dei punti 6–8 del §4.)

## 6. Correzioni e misure (30/11 sera) [F]

Prove in tempo reale headless con la config dell'utente (espansa come il launcher), copia della carta, WAV.

- **Il silenzio di ~2 minuti dopo il filmato era nostro.** Il gioco fermo nella chiamata non fa avanzare il tempo
  guest, ma le scadenze del pacer (`PS2X_REALTIME`, tempo host) restavano quelle di prima: finito il filmato il gioco
  correva al massimo per recuperare 90 s (nel prototipo: 120 s di suono in 103 s di orologio, poi 175%), il title e
  l'inizio della dimostrazione passavano di corsa e con gli altoparlanti l'audio prodotto in eccesso veniva scartato
  (la coda tiene al massimo 4× la latenza). Ora le scadenze si spostano del tempo fermo: dopo il filmato il suono
  resta al 99–100% del tempo reale (`runs/a_movie`).
- **Resta un silenzio, uguale senza filmato**: il title (scena 3/3, 1.821 immagini = 36 s) non fa partire nessun clip
  (`PES6_AUDIO_CLIPS=1`: il primo `ADXT_StartAfs` è a vb4103, ~490 vblank dopo l'inizio della dimostrazione 12/0, cioè
  ~46 s dopo che il title compare); nel WAV silenzio digitale dal title fino alla musica, con e senza filmato
  (`runs/a_nomovie`, `runs/a_clips`). Non è del filmato né del pacer; se su console il title abbia musica non è
  verificato (nessun riferimento: PCSX2 non utilizzabile); il driver audio del gioco è del lavoro audio (IOP_AUDIO.md).
- **Salto [F]**: pad script con una pressione sull'orologio dell'host (`t75000 300 CROSS`, nuovo formato di
  `PS2X_PAD_SCRIPT`): "button 0x4000 on port 1 at 55.78 s: skipped", il gioco va al title (`runs/b_ntsc`).
- **Sincronia [F, headless]**: sullo stesso orologio, immagini sullo schermo (fine del lavoro GPU del primo frame che le
  mostra) in media 11,8 ms dopo il loro tempo (max 32,5, nessuna oltre 40 ms; NTSC 8,0/21,8), blocchi audio al massimo
  3,1 ms in ritardo. Con gli altoparlanti l'anticipo di 100 ms compensa la coda dell'uscita: **non verificato** (nessun
  altoparlante nelle prove; resta il buffer del dispositivo, ~21 ms).
- **NTSC [F]**: con DOWN, DOWN, CROSS nel dialogo PAL il gioco chiede `PES6NTSC.PSS`: 640×320 a 30 img/s, stesso PCM
  (48 kHz stereo), copiato e decodificato allo stesso modo; il contenuto è lo stesso del PAL scalato in verticale
  (confronto di un'immagine a 30 s), quindi 16:9 anche per lui.
- Non verificato: la finestra vera (presentatore a schermo, display link), gli altoparlanti.
