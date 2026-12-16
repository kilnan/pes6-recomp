# Interruttori (variabili d'ambiente `PS2X_*` e `PES6_*`)

Generato da `tools/env_switches.py --write-doc` a partire da `tools/switches.tsv` (scopo, default, stato) e dal
codice (dove la variabile viene letta). Non modificare a mano: si cambia `switches.tsv` e si rigenera.
`tools/env_switches.py --check` (anche in `tools/port_check.sh`) segnala uno switch nuovo senza riga o una riga
di uno switch che il codice non legge più.

Stato:
- **utente**: impostazione per chi gioca (pannello `pes6-config`, `settings.txt`, `launcher.sh`, `play.sh`);
- **prova**: funzione sperimentale o percorso alternativo, solo su richiesta;
- **diagnostica**: log, dump, contatori, misure, strumenti di test; sempre opt-in;
- **interno**: impostata dal programma o dagli script, non a mano;
- **da rimuovere**: superata o morta, da togliere alla prossima occasione con una verifica.

Totale 475: utente 104, prova 107, diagnostica 240, interno 13, da rimuovere 11.

## utente (104)

| Switch | Default | Scopo | Letto in |
|---|---|---|---|
| `PES6_AIAPI_VS` | spento (AI del gioco) | L'avversario CPU è la nostra AI (pannello «AI avversaria»): `=basic` (o `simple`) ogni squadra senza un pad umano (nessun cursore 0x592800 in uso per lei, controllato a ogni tick, anche dopo il cambio di campo) è guidata dalla policy attraverso l'API, tutti e 11 compreso portiere e riprese; la squadra dell'umano resta del gioco, intatta. Non misura niente (niente istantanee). Ignora PES6_AIAPI_TEAMS; con PES6_AIAPI impostato non conta (docs/AI_API.md §15). | `recomp/game/ai_api.cpp` (+1) |
| `PES6_CAM` | spento (decide il menu del gioco) | Telecamera della partita imposta in ogni partita: `=superwide` la camera del menu del gioco più lontana/alta e con un campo visivo più ampio (§7); `=player3rd` bassa e vicina alle spalle del giocatore controllato, verso la porta che attacca; `=player1st` dagli occhi del giocatore controllato (§8); solo mentre la camera del menu guida la vista, replay/primi piani/scene restano del gioco. `=off` (o `=game`): solo la camera del gioco e niente voci nostre nel menu. Non impostato: decide il menu Camera Type (PES6_CAM_MENU) (docs/GAME_CAMERA.md §7-§8). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_DIST` | 1,1 | Con PES6_CAM=superwide: fattore sulla distanza orizzontale occhio-bersaglio (0,5–3). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_FOV` | 1,4 | Con PES6_CAM=superwide: fattore sul campo visivo (la focale del gioco divisa per questo; 0,5–3). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_HEIGHT` | 1,25 | Con PES6_CAM=superwide: fattore sull'altezza dell'occhio sopra il bersaglio (0,5–4). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_MENU` | acceso | Le voci "Super wide", "Close behind", "First person" nel menu "Camera Type" del gioco (pausa), fra Wide e Bird's-eye, col font del gioco; la scelta (CROSS) accende la nostra camera dal calcio d'inizio (e subito, come anteprima, nella pausa). Nel salvataggio del gioco resta "Normal Long"; la scelta sta in PES6_CAM_MENU_FILE. `=0`: niente voci (docs/GAME_MENUS.md §11.5). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_P1_DEADBAND` | 20 | Con player1st: la direzione della vista ignora i cambi di direzione del corpo sotto questi gradi (dribbling, animazioni); oltre, gira fino alla nuova direzione di corsa (§11.5). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_FOV` | 75 | Con player1st: campo visivo orizzontale in gradi (in 4:3). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_HEAD` | 0 | Con player1st: di quanto al massimo lo sguardo si gira da solo verso la palla (e la segue in alto/basso) rispetto alla direzione della vista, gradi; 0 = mai (predefinito dal 6/12: una camera che si muove da sola non si gioca, GAME_CAMERA.md §11.5). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_HEIGHT` | 440 | Con player1st: altezza degli occhi, unità del gioco. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_LAG` | 0,15 | Con player1st: costante di tempo dello smorzamento dello sguardo, secondi. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_LOOK` | 100 | Con player1st: la levetta destra guarda attorno fino a questi gradi a destra/sinistra (torna al centro lasciandola; la corsa non cambia); la levetta destra non arriva al gioco. `=0`: la levetta destra resta al gioco (§11.5). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_LOOK_LAG` | 0,12 | Con player1st: costante di tempo (s) dello sguardo con la levetta destra (anche del ritorno al centro). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_LOOK_PITCH` | 35 | Con player1st: la levetta destra guarda in alto/basso fino a questi gradi. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_TURN` | 0,4 | Con player1st: costante di tempo (s) con cui la vista gira verso la nuova direzione di corsa. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_AHEAD` | 1400 | Con player3rd: quanto avanti (verso la porta attaccata) guarda la camera, unità del gioco. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_BALL` | 0,35 | Con player3rd: quanto il punto guardato è tirato verso la palla (0–1). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_BALL_TIME` | 1 | Con l'orbita di player3rd: secondi con la palla fuori schermo (levetta destra ferma) prima che la camera giri verso di lei; 0 = mai. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_DIST` | 900 | Con player3rd: occhio dietro il giocatore, unità del gioco (~255 per metro). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_FOLLOW_DELAY` | 1,5 | Con l'orbita di player3rd: secondi dopo l'ultimo uso della levetta destra prima che la camera torni a seguire da sola. | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_P3_FOLLOW_TURN` | 0,8 | Con l'orbita di player3rd: costante di tempo (s) con cui la camera gira da sola (dietro la corsa, verso la palla). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_FOV` | 60 | Con player3rd: campo visivo orizzontale in gradi (in 4:3; il 16:9 lo allarga). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_HEIGHT` | 430 | Con player3rd: altezza dell'occhio, unità del gioco. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_LAG` | 0,3 | Con player3rd e PES6_CAM_P3_ORBIT=0: costante di tempo dello smorzamento, secondi (0 = nessuno). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_ORBIT` | acceso | Con player3rd: camera che orbita attorno al giocatore controllato: levetta destra X = gira di 360° attorno a lui, Y = zoom (su = più vicina e bassa); ferma la levetta destra per PES6_CAM_P3_FOLLOW_DELAY, si mette dietro la corsa (direzione calma, zona morta come in prima persona), verso giocatore e palla quando sta fermo, verso la palla se resta fuori schermo per PES6_CAM_P3_BALL_TIME; la levetta destra non arriva al gioco e la sinistra è rispetto alla camera (docs/GAME_CAMERA.md §11.6). `=0`: la camera fissa verso la porta attaccata (§8.2, PES6_CAM_P3_DIST/HEIGHT/AHEAD/BALL/LAG). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_ORBIT_SPEED` | 180 | Con l'orbita di player3rd: gradi al secondo con la levetta destra tutta a destra/sinistra. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_ZOOM` | 0,25 | Con l'orbita di player3rd: zoom di partenza (0 = il più vicino, 1 = il più lontano); poi resta quello scelto con la levetta destra per la partita. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_ZOOM_MAX` | 15:8 | Con l'orbita di player3rd: `<metri dietro>:<metri d'altezza>` con lo zoom più lontano (in mezzo: lineare, l'inclinazione segue). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P3_ZOOM_MIN` | 2.5:1.6 | Con l'orbita di player3rd: `<metri dietro>:<metri d'altezza>` dell'occhio con lo zoom più vicino. | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_P3_ZOOM_TIME` | 1,5 | Con l'orbita di player3rd: secondi di levetta destra tutta in su/giù per percorrere tutto lo zoom. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_STICK` | acceso (prima persona e orbita: rispetto a ciò che vedi) | Con player3rd/player1st: la levetta segue la camera (quarto 0x59274A dato ai comandi del pad 0x99E470: su = verso la porta attaccata); in prima persona e con l'orbita di player3rd, a gioco in corso, la levetta sinistra, la croce e le frecce della tastiera del pad del giocatore seguito sono girate in più verso la direzione della vista (su = avanti sullo schermo, destra = destra; la vista senza testa né levetta destra, arrotondata alle 8 direzioni in cui il gioco fa correre; riferimento fissato mentre la levetta è tenuta; 0x99EDE0, docs/GAME_CAMERA.md §11.1, §11.5, §11.6); `=goal` resta verso la porta attaccata; `=0` resta quella della camera del gioco. | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_CAM_STICK_STEER` | 0 (spento) | Con PES6_CAM=player1st e la levetta rispetto alla vista: costante di tempo (s) con cui il riferimento segue la vista mentre la levetta è tenuta entro 30° da "su" (sterzare); 0 = il riferimento resta quello del momento in cui la levetta è stata spinta (GAME_CAMERA.md §11.5). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CONFIG_PANEL` | acceso | In settings.txt: `=0` non mostra il pannello delle impostazioni all'avvio (Option lo riapre). | `recomp/app/launcher.sh` (+1) |
| `PES6_FINAL` | spento | HUD della partita disegnato da noi alla risoluzione della finestra, immagine ingrandita con bicubico. | `rt/gs/hw/gs_fast_interp.inl` (+1) |
| `PES6_FLIGHTREC` | spento | Registratore dei difetti: tiene le ultime ~3 s di immagini, F9 le salva come PNG con un estratto del log. | `rt/ps2_pad.cpp` (+2) |
| `PES6_FRAME_INTERVAL_MAX` | game (1 at native 60 Hz) | `1` draws every tick. `2` keeps console intervals (25/30 fps). With PES6_HZ the default caps only native NTSC at one vblank per frame. | `recomp/runtime/pes6_pacing.cpp` (+2) |
| `PES6_FULLSCREEN_HZ` | 50 | Windows: frequenza del monitor in schermo intero con F11 (0 = quella predefinita del driver) | `rt/ps2_runtime.cpp` |
| `PES6_FULLSCREEN_RES` | 1920x1080 | Windows: risoluzione dello schermo intero con F11 (WxH, native = quella del desktop) | `rt/ps2_runtime.cpp` |
| `PES6_GS_RENDERER` | exact (app: fast) | Renderer GS: `fast` (stile PCSX2, buffer in texture GPU) o `exact` (riferimento, più lento). | `rt/gs/hw/gs_fast_metal.mm` (+3) |
| `PES6_HEADLOOK` | comfort | Con PES6_STEREOVIEW in prima persona, quanto la testa gira lo sguardo: `=comfort` lo sguardo segue il corpo e la testa aggiunge uno scostamento ridotto (PES6_HEADLOOK_GAIN, _DEADZONE, _MAX, _PITCH, _RECENTER); `=free` la testa gira lo sguardo 1:1 rispetto al corpo (com'era); `=off` la testa è ignorata (docs/GAME_CAMERA.md §11.2). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_HEADLOOK_DEADZONE` | 5 | Con PES6_HEADLOOK=comfort: gradi di imbardata della testa che non girano lo sguardo. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_HEADLOOK_GAIN` | 0,5 | Con PES6_HEADLOOK=comfort: frazione dell'imbardata della testa (oltre la zona morta) che gira lo sguardo (0–2). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_HEADLOOK_MAX` | 45 | Con PES6_HEADLOOK=comfort: di quanto al massimo lo sguardo si scosta dal corpo, gradi (limite morbido). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_HEADLOOK_PITCH` | 1 | Con PES6_HEADLOOK=comfort: fattore sul beccheggio della testa (guardare in basso verso la palla). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_HEADLOOK_RECENTER` | 0 (spento) | Con PES6_HEADLOOK=comfort: secondi con cui il "diritto davanti" della testa segue lentamente dove la testa punta (ricentratura automatica); 0 = solo il doppio tocco sul telefono. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_HUD` | spento (consigliato: own) | `=own` (settings.txt): HUD della partita fatto da noi dai dati del gioco (cronometro, punteggio, radar) con le texture del gioco, ogni quad ancorato al formato largo; il menu di pausa torna nel 4:3 centrale (docs/GAME_HUD.md §9). | `recomp/runtime/pes6_hud.cpp` |
| `PES6_HZ` | 50 (Turbo 60) | Initial game mode. `50` leaves PAL selected, `60` selects NTSC in bootset, `auto` chooses 60 on a 59–61 Hz display and 50 otherwise. The boot dialog can change it. With intro skip the game accepts the selected mode. | `rt/gs/hw/gs_fast_interp.inl` (+6) |
| `PES6_INTERP` | spento | Interpolate players, ball and camera at display refresh. With PES6_HZ, PAL on 60 Hz uses the callback time. Native 60 on 60 Hz presents the game frames directly. | `rt/gs/hw/gs_fast_interp.inl` (+5) |
| `PES6_INTERP_NOBACK` | spento | Immagini intermedie: mai mostrare un'immagine più vecchia dell'ultima (niente avanti e indietro). | `rt/gs/hw/gs_fast_interp.inl` (+1) |
| `PES6_ISO` | primo .iso in disc/ | Immagine del disco da usare (setup.sh, play.sh, build_app.py). | `recomp/play.sh` (+3) |
| `PES6_JOBS` | 3 | Thread per ogni passo di build di setup.sh (build_app.py lo passa). | `recomp/setup.sh` (+1) |
| `PES6_LANG` | lingua del sistema | Lingua del pannello delle impostazioni: `it` o `en`. | `recomp/app/config_panel.swift` |
| `PES6_LOAD_TURBO` | spento | Caricamenti veloci: avvio e caricamento della partita accelerati, audio muto. | `recomp/runtime/pes6_pacing.cpp` (+1) |
| `PES6_LOCK` | spento | `=<pad>:<squadra>:<posto>[,...]`: blocca il cursore di un pad umano su un giocatore (niente cambi automatici né con L1) a gioco in corso; `=<pad>:<posto>` la squadra del cursore; `=<pad>:auto` il giocatore sotto il cursore quando inizia il gioco (chi batte il calcio d'inizio), per tutta la partita. Sulle palle ferme il gioco sposta il cursore sul battitore e il blocco torna alla ripresa del gioco; le camere vicine seguono il giocatore bloccato (il battitore se è il cursore del pad alla palla). Pannello «Controlla un solo giocatore» = `0:auto` (docs/ELEVEN_HUMANS.md, GAME_CAMERA.md §11.3). | `recomp/runtime/pes6_input.cpp` (+1) |
| `PES6_LOWLAT` | spento (acceso da PES6_STEREOVIEW) | Bassa latenza: ogni immagine va sullo schermo appena disegnata, alla frequenza dello schermo. Con PES6_STEREOVIEW e senza PES6_INTERP si accende da sola (le viste per occhio e l'invio al telefono sono in quel presentatore); `=0` lo impedisce. | `rt/gs/hw/gs_fast_interp.inl` (+2) |
| `PES6_MENUS` | spento (prova: own) | `=own` (settings.txt): menu e schermate 2D (title, memory card, selezione squadre, formazione, opzioni) disegnati nel nostro target in formato largo, ogni oggetto 2D ancorato dal gioco (sfondi allargati, pannelli ai lati o al centro); richiede PES6_OWN_TARGET (docs/GAME_MENUS.md §9). | `rt/gs/hw/gs_fast_own_class.inl` (+2) |
| `PES6_MENUS_FILTER` | smooth (con PES6_MENUS=own) | `=smooth`: le texture degli sprite dei menu filtrate (bicubico su colori premoltiplicati) dentro i texel del proprio quad, niente bordi presi dai vicini dell'atlante; `=game`: il campionatore del gioco (docs/GAME_MENUS.md §10). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_MENUS_MIXED` | wide (con PES6_MENUS=own) | `=wide`: nelle immagini con il 3D (Edit col giocatore) il 2D dei menu disegnato nel nostro target segue le ancore come nelle immagini 2D (sfondo su tutto il 16:9); `=off`: come prima, 4:3 al centro (docs/GAME_MENUS.md §10). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_MENUS_TEXT` | crisp (con PES6_MENUS=own) | `=crisp`: i glifi dei testi (pagine dei font a 16 colori) ingranditi nitidi alla risoluzione d'uscita dalla bitmap del gioco (corpo e contorno tagliati a metà della loro altezza locale), stesse posizioni; `=game`: l'atlante del gioco ingrandito (docs/GAME_MENUS.md §10). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_NATIVE` | spento (app: all) | Rendering nativo di palla, ombre, giocatori, stadio (lista o `all`); `off` = tutto emulato. | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+4) |
| `PES6_NATIVE_GPU` | spento | Disegno diretto su GPU degli oggetti nativi: `1` oggetti nativi, `all` anche i triangoli emulati. | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+5) |
| `PES6_NEURAL_SIZE` | medium | Modello del filtro neurale x2: `small`, `medium`, `large` (launcher e play.sh scelgono il file). | `recomp/app/launcher.sh` (+2) |
| `PES6_OT_MAXH` | 1440 | Righe massime della scena col nostro target (es. `1080`). | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_OT_MSAA` | 4 | Campioni MSAA della scena nostra: `2` costa circa metà. | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_OWN_TARGET` | spento | Partita disegnata direttamente alla risoluzione della finestra (max 1440 righe) con antialiasing. | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+3) |
| `PES6_PERF` | acceso | play.sh: `=0` spegne il tracciamento prestazioni (stats nel log e perf_monitor.py). | `recomp/play.sh` |
| `PES6_PLAY_MOVIES` | spento | `=1` prova a riprodurre i filmati (di default sono saltati). | `recomp/runtime/pes6_hle.cpp` (+2) |
| `PES6_PRESENT_FRAME` | spento | Mostra direttamente l'immagine a 32 bit della partita, senza buffer a 16 bit e filtro antisfarfallio. | `rt/gs/gs_frontend.cpp` (+1) |
| `PES6_RENDERER` | spento | `own:players[:msaa][:shadows][:stadium][:scene][:grain]`: giocatori e scena dal nostro renderer. | `rt/gs/hw/gs_fast_metal.mm` (+3) |
| `PES6_SKIP_INTRO` | spento | `1` risponde al dialogo PAL e accorcia i loghi fino al titolo; `title` arriva al menu. Con tutti e due il filmato introduttivo (PES6_MOVIES=mac) si salta e, con PES6_LOAD_TURBO, il turbo vale anche nel dialogo PAL e aspetta 8 s (non 2) nella scena 2 prima di decidere che aspetta il giocatore. | `recomp/runtime/pes6_pacing.cpp` (+4) |
| `PES6_STEREO` | spento | `=sbs` (affiancato, metà larghezza) / `=anaglyph` (rosso-ciano): 3D stereoscopico, le due viste ricavate dal colore e dalla profondità del nostro target (deformazione con la profondità, nel presentatore); HUD e menu sul piano dello schermo. Serve il target nostro (PES6_OWN_TARGET con PES6_INTERP o PES6_LOWLAT) (docs/GAME_CAMERA.md §9). | `rt/gs/hw/gs_fast_metal.mm` (+2) |
| `PES6_STEREOVIEW` | spento | `=1`: l'immagine presentata va all'app iPhone StereoView in un visore per telefono, via cavo USB (usbmuxd): affiancata con PES6_STEREO=sbs, piatta (schermo virtuale) per menu, filmati e immagini senza viste per occhio; accende PES6_LOWLAT se PES6_INTERP è spento. La posa della testa torna indietro e in prima persona (PES6_CAM=player1st) gira lo sguardo rispetto al corpo (PES6_HEADLOOK) (stereoview/README.md, docs/GAME_CAMERA.md §10-§11). | `rt/gs/hw/gs_fast_interp.inl` (+2) |
| `PES6_STEREOVIEW_SIZE` | 1920x1080 | Con PES6_STEREOVIEW: dimensione dell'immagine inviata al telefono (`<w>x<h>`). | `recomp/runtime/pes6_stereoview.cpp` |
| `PES6_STEREO_CONV` | 4,5 m / 4 m (camere vicine), il bersaglio (altre) | Con PES6_STEREO: distanza della parallasse zero (il piano dello schermo), metri: più vicino esce dallo schermo, più lontano sta dietro. | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_STEREO_DEPTH` | 2 | Con PES6_STEREO: distanza fra le due viste all'infinito, in % della larghezza dell'immagine (la profondità percepita, uguale con ogni camera). | `recomp/runtime/pes6_camera.cpp` (+1) |
| `PES6_TEX_REPLACE` | spento | `=<dir>`: texture pack, <hash>.png in quella cartella sostituisce la texture del gioco. | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_VSYNC` | 1 | Windows: la finestra si sincronizza col monitor (V-Sync); 0 = timer a 60 Hz come prima | `rt/ps2_runtime.cpp` |
| `PES6_WIDE` | spento | Partita larga (16:9 o PES6_WIDE_ASPECT; richiede PES6_OWN_TARGET): dal 30/11 la vista larga la fa la proiezione del gioco (PES6_WIDE_SOURCE). | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+4) |
| `PES6_WIDE_ASPECT` | 16:9 | Formato della partita larga e della finestra iniziale su Mac. `16:9` (default), `16:10`, `auto` (schermo principale all’avvio), `<w>:<h>` o un rapporto. F11 o ⌘F alternano finestra e schermo intero mantenendo le proporzioni. | `rt/gs/hw/gs_fast_metal.mm` (+2) |
| `PS2X_AA` | off | Antialiasing della presentazione: `off` o `fxaa` (F2 in gioco). | `rt/ps2_present_post.inl` (+1) |
| `PS2X_ASPECT_43` | spento (app: 1) | Mostra le immagini originali in 4:3 (aspetto TV della PS2). Su Mac la partita con proiezione larga conserva il formato scelto anche senza immagini intermedie o bassa latenza. | `rt/ps2_runtime.cpp` (+3) |
| `PS2X_AUDIO` | acceso | `=0` niente emulazione SPU2, nessun suono. | `ps2xIOP/src/emulator/spu2/spu2.cpp` (+3) |
| `PS2X_AUDIO_LATENCY_MS` | 100 ms PAL, 180 ms NTSC | Speaker queue target in ms (20..1000). The movie player uses the same audio lead. | `recomp/runtime/pes6_audio.cpp` (+1) |
| `PS2X_AUDIO_VOLUME` | 1 | Volume del gioco da 0 a 1. | `recomp/runtime/pes6_audio.cpp` (+3) |
| `PS2X_DEINTERLACE` | off | `off` (frame progressivo intero), `bob`, `adaptive`, `blend`, `double` (vecchi modi a semiquadri). | `rt/gs/gs_cpu_backend.cpp` (+2) |
| `PS2X_EE_CONTINUATIONS` | acceso | In app e headless, riprende le syscall EE riconosciute al JR successivo e rinvia i callback al dispatcher senza eccezioni C++. I casi non coperti mantengono le eccezioni. `=0` ripristina il percorso precedente (PORT_STATUS §7.31). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_FRAMESKIP` | spento | `1` o `2`: salta al massimo tanti fotogrammi di fila quando la grafica è in ritardo. | `rt/gs/gs_frontend.cpp` (+1) |
| `PS2X_GS_BACKEND` | software (app: metal) | Renderer GS: `metal`/`hw` su GPU, altro = renderer software. | `rt/gs/gs_frontend.cpp` (+3) |
| `PS2X_GS_BANDS` | 1 (app: 3) | Thread di rasterizzazione del renderer software con PS2X_GS_THREAD. | `rt/gs/gs_frontend.cpp` (+2) |
| `PS2X_GS_SCALE` | 1 | Risoluzione interna N volte quella del GS (2..8; 2 il massimo per la partita su M3). | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+4) |
| `PS2X_GS_THREAD` | spento (app: 1) | Renderer software su un thread a parte (vale solo per il renderer software). | `rt/gs/gs_frontend.cpp` (+3) |
| `PS2X_KEYMAP` | standard (app: pes) | `pes`: Z/X/A/S = Croce/Cerchio/Quadrato/Triangolo, Q/W = L1/R1. | `rt/ps2_pad.cpp` (+3) |
| `PS2X_MC_ROOT` | <cartella ELF>/mc0 (app: Application Support) | Cartella della memory card 1 (la 2 è la sorella mc1). | `rt/Kernel/Stubs/MemoryCard.cpp` (+6) |
| `PS2X_MULTITAP` | both | Multitap emulati: `both`, `1`, `2`, `none`. | `rt/ps2_pad.cpp` (+2) |
| `PS2X_PAD_DEADZONE` | 0.12 | Zona morta delle levette. | `rt/ps2_pad.cpp` (+2) |
| `PS2X_PAD_KEYBOARD` | shared | Tastiera: `shared` (col controller 1), `<1-8>` controller a sé, `off`. | `rt/ps2_pad.cpp` (+2) |
| `PS2X_PAD_SOURCE` | glfw | `gc`: legge i pad con GameController.framework di Apple invece di GLFW. | `rt/ps2_pad.cpp` (+2) |
| `PS2X_PRESENT_FILTER` | nearest a 1x, bilinear da 2x | `nearest`, `bilinear`, `sharp`, `bicubic`, `metalfx`, `neural`, `neural4` (F1 in gioco). | `rt/ps2_present_post.inl` (+4) |
| `PS2X_REALTIME` | spento (app: 1) | Gioco al ritmo dell'orologio reale; spento = più veloce possibile. | `rt/Kernel/EeScheduler.cpp` (+4) |
| `PS2X_SAVESTATE` | spento | Salvataggio rapido in memoria: F5 salva, F8 carica (Select+L3/R3 sul controller 1). | `rt/ps2_pad.cpp` (+2) |
| `PS2X_VBLANK_HZ` | 60 (launchers auto) | `auto` follows SetGsCrt. PAL starts at 50 Hz, NTSC runs at 60 Hz with PES6_HZ, 59.94 otherwise. A number from 10 to 120 forces the scheduler only. Leave it on auto for play. | `rt/Kernel/EeScheduler.cpp` (+4) |
| `PS2X_VU1_MODE` | accurate (app: fast) | `fast` stesso risultato con meno lavoro, `accurate`, `ab` alterna i due e misura. | `rt/vu/ps2_vu1_fast.cpp` (+3) |
| `PS2X_VU1_THREAD` | spento (app: 1) | VIF1/VU1/GS su un secondo thread (risultato identico). | `rt/ps2_vif1_async.cpp` (+3) |
| `PS2X_WAV_OUT` | spento | `=<file>`: registra anche in WAV quello che il gioco suona. | `recomp/runtime/pes6_audio.cpp` (+1) |

## prova (107)

| Switch | Default | Scopo | Letto in |
|---|---|---|---|
| `PES6_AIAPI` | spento | L'API dell'AI (docs/AI_API.md): `=map` misura cosa scrivono le funzioni osservate (istantanee di tutta la RAM, il gioco non cambia); `=ref` la decisione dei giocatori CPU, del portiere (le quattro domande di 0x9E02F0) e dei battitori delle riprese fuori da 0x96F290 passa dall'API (l'AI del gioco come policy di riferimento: uscite catturate, scritture annullate, Intent riapplicato; con PES6_AIAPI_TEAMS anche policy alternative); `=reads` solo nella build privata di traccia (ai_api_trace.h). | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_TEAMS` | ref:ref | Con PES6_AIAPI=ref: `=<casa>:<ospiti>`, ognuna `ref` (AI del gioco attraverso l'API), `game` (AI del gioco senza API) `basic` (la policy da giocarci contro: forma, pressing, marcature, passaggi sulle linee libere, tiro con la porta in vista; docs/AI_API.md §14) o `simple` (policy alternativa: tutti gli 11 tengono la formazione, pressano, portano palla, il portiere si piazza e le riprese le batte la policy; il codice di decisione originale non gira, neanche quello del portiere e dei battitori). | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_VERBS` | spento | Con PES6_AIAPI=ref: `=1` ogni decisione con la palla (o calcio al volo) dell'AI del gioco viene decodificata in un verbo (ai_api_verbs.h) e ricodificata dall'API dei verbi prima di essere applicata (la prova dei verbi, docs/AI_API.md §6); lo stesso per le risposte del portiere (ai_api_keeper_verbs.h) e dei battitori (ai_api_restart_verbs.h, §9-§10). | `recomp/game/ai_api.cpp` |
| `PES6_AI_TUNE` | spento | Con PES6_REWRITE=aipos (o all): i punti di taratura del posizionamento senza palla e della formazione dell'AI del gioco (recomp/game/ai_positioning.h, docs/GAME_AI.md §7.6): `push=` quanto avanti rispetto alla formazione (2304), `pull=` % per livello di squadra (8), `margin=` aggiunto alla distanza dalla linea avversaria in tutte le fasi, `maxdepth=` (11769), `near=` il raggio attorno al punto di riferimento della squadra (4096), `slide=` quante caselle della griglia la formazione sale con la palla (40), `width=` quanto ogni giocatore scivola verso il lato della palla (2048); `log=N` stampa i primi N punti calcolati ([aipos]). Senza = l'originale bit per bit. | `recomp/game/ai_positioning.cpp` |
| `PES6_AUDIO_CRI` | emulato | Fase 3b: `=native` il renderer CRI lo facciamo noi sull'EE (funzioni ADXRNA_*): CRI_ADXI.IRX non si carica, il mixaggio PSM e il raddoppio 24→48 kHz sono nostri e consumano in tempo guest dentro l'uscita SPU2 (docs/IOP_AUDIO.md §9). | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_CRI_LEAD` | 512 | Con PES6_AUDIO_CRI=native: quanti campioni a 48 kHz mescolare in anticipo sull'uscita (come la coda AutoDMA della SPU2). | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_CRI_SYNC` | 3:0 | Con PES6_AUDIO_CRI=native: `<ritardo>:<lag>`, dopo quanti scambi (ADXRNA_ExecServer) le impostazioni dell'EE arrivano al mixer e se l'EE vede il consumo all'ultimo scambio (1) o subito (0); imita lo scambio DTX della via emulata. `guest` mantiene 3:0, restituisce lo spazio della musica allo scambio successivo e applica scadenze guest allo stato delle letture ADXF. | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_CRI_VOL` | 0x7fff:0x7ffe | Con PES6_AUDIO_CRI=native: `<bvol>:<mvol>`, i due volumi Q15 con cui il flusso CRI si somma all'uscita SPU2 (ingresso AutoDMA e master del core 1, misurati sulla via emulata). | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_RPC` | spento | `=1` servizio nativo dei comandi AUDIO.IRX (RPC 0x770). Condivide risposta e coda con il worker IOP. Conta i ritorni al modulo. | `ps2xIOP/src/emulator/iop_emulator.cpp` (+1) |
| `PES6_AUDIO_WORKER` | spento | `1` usa le fasi native per upload, scelta voci e KDT1. `service` aggiunge le transazioni delle banche, le letture ENVX, la scansione a budget ridotto e gli eventi di nota. Rigenerare PES6_IOP_AUDIO_AOT. Restano gli import, LIBSD e le riprese AOT. | `recomp/runtime/pes6_audio_worker.inl` (+1) |
| `PES6_CAM_EYE_OFFSET` | 0 | Con player3rd/player1st: sposta l'occhio lungo l'asse x della camera, unità del gioco (lo spostamento per occhio della stereo futura, GAME_CAMERA.md §8.6). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_FULLCLIP` | acceso | Con player3rd/player1st: tutti gli oggetti dello stadio e del prato col kernel di clipping completo 0x140 (byte 0x4FDFBD all'ingresso di 0x182620): niente spicchi neri di prato sotto l'occhio; `=0` come il gioco (0xD0 per gli oggetti senza il flag, docs/GAME_CAMERA.md §8.4). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_MENU_FILE` | <cartella della memory card>/../pes6_camera.txt | File in cui resta la scelta del menu camera (`mode=game|superwide|player3rd|player1st`, più `superwide=0|1` per i binari vecchi); senza PS2X_MC_ROOT né questo nessun file (la scelta vale fino all'uscita). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_P1_NEAR` | 12 | Con player1st: piano vicino del modulo camera, unità di render (12 ≈ 24 cm; il gioco usa 50 ≈ 1 m). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_RAMP` | 12 | Con PES6_CAM: immagini per passare dalla camera del gioco alla nostra dopo un taglio (1 = subito). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_STADIUM` | 1 | Con PES6_CAM: mentre la nostra camera è accesa le parti dello stadio che il gioco nasconde secondo dove guarda la sua camera (0x20E3A0) restano visibili; `=0` come il gioco (docs/GAME_CAMERA.md §7). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_DISPLAY_FILL` | acceso (con PES6_OWN_TARGET e PES6_WIDE) | `=0`: la copia al display torna a essere disegnata dal GS (un frame vuoto) invece di ricevere la nostra immagine; con 0 il fermo immagine dopo l'ingresso è nero (docs/GS_OFF.md §4). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_FILE_SERVICE` | spento | `shadow`: ogni lettura ADXF completata viene riletta dal backend nativo (immagine del disco, tabelle AFS) e confrontata byte per byte con la RAM dell'EE, senza cambiare lo stato del gioco; `native`: le letture ADXF dei file noti le serve l'host, con la stessa coda del disco della CRI (uno slot per passaggio del server, ceduto agli stream audio), senza ADXSTM (docs/FILE_SERVICE_PLAN.md). | `recomp/runtime/pes6_fileservice.cpp` |
| `PES6_FILE_SERVICE_STREAMS` | spento | Con PES6_FILE_SERVICE=native: anche le letture del disco degli stream ADXT (musica, folla, telecronaca) le fa l'host, allo stesso passaggio del server file (slot del disco virtuale, copia alla fase 8, completamento al passaggio dopo); ADXSTM e l'anello SJ restano quelli del gioco (docs/FILE_SERVICE_PLAN.md). | `recomp/runtime/pes6_fileservice.cpp` |
| `PES6_FRAME_WAIT` | spento | `=1` raggruppa i giri di attesa del vblank (0x13E608/628/658) fino al prossimo checkpoint lento, anche in tempo reale. Conserva i controlli dell’orologio host. PES6_SPIN_SKIP ha precedenza. Contatori [pes6:wait]. | `recomp/runtime/pes6_pacing.cpp` (+1) |
| `PES6_GS_NORASTER` | acceso (con PES6_OWN_TARGET e PES6_WIDE) | Fase 2e: mentre l'immagine più recente viene dal nostro target, il GS emulato non rasterizza la copia al display, il secondo disegno dei frame 2D (menu) né i draw a solo alfa; caricamenti, CLUT e trasferimenti restano; una lettura di pagine non disegnate (righe [gs:stale]) fa disegnare al GS le immagini dopo. `=0`: il GS li disegna come prima (docs/GS_OFF.md). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_HARNESS_BUILD` | work/harness-build | play.sh: cartella di build dell'harness da usare (es. una build di prova). | `recomp/play.sh` |
| `PES6_HUD_ZALL` | spento | Anche i draw della fase HUD testati contro la Z della scena vanno nell'HUD finale. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_INTERP_GOVERNOR` | acceso | `=0` spegne il regolatore che riduce le immagini intermedie quando il gioco arriva in ritardo. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_HZ` | frequenza dello schermo | Forza la frequenza delle immagini intermedie (e quella simulata da PES6_INTERP_DUMP, 144). | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_LAG` | acceso | `=0` (confronto): sempre il tick più nuovo così com'è, senza un tick di ritardo per interpolare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_MATCH` | per ancora | `=order` (confronto): abbina le parti tra tick per ordine di disegno, come la prima versione. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_IOP_AUDIO_AOT` | spento | Fase 3, passo 4: `=1` (o il percorso della dylib) esegue AUDIO.IRX e LIBSD.IRX ricompilati staticamente (tools/iop_aot.sh, work/iopaot/iop_aot.dylib) invece di interpretarli; stessi tempi e stessi risultati dell'interprete (docs/IOP_AUDIO.md §11). | `recomp/runtime/pes6_iopmods.cpp` (+1) |
| `PES6_IOP_MODULES` | tutti | Fase 3a. `=min` evita il caricamento di 13 moduli IOP (SIO2MAN, MTAPMAN, PADMAN, MCMAN, MCSERV, USBD, USBKEYBD, CDVDSTM, DEV9, AVE*) e risponde «nessuna tastiera USB» lato EE (docs/IOP_AUDIO.md §9). `=min+usb` conserva USBD, USBKEYBD e le RPC della tastiera per mantenere i tempi della telecronaca (§14.4). | `recomp/runtime/pes6_iopmods.cpp` |
| `PES6_LEAN_EARLYZ` | acceso | `=0` spegne il test Z anticipato nello shader lean. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LEAN_LINES` | acceso | `=0`: linee e punti non texturizzati (pioggia) non diventano triangoli lean nel nostro target. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LEAN_SPRITE_SHIFT` | -0.5 | Spostamento delle coordinate texture degli sprite lean (in texel). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LOCK_ALWAYS` | spento | Con PES6_LOCK: blocca anche durante i calci piazzati. | `recomp/runtime/pes6_input.cpp` |
| `PES6_LOCK_CLAIM` | spento | Con PES6_LOCK: crea il cursore per un pad che il menu del gioco non ha messo in partita. | `recomp/runtime/pes6_input.cpp` |
| `PES6_MENUS_TEX` | spento | `=<dir>`: `<dir>/<nome>.png` sostituisce la texture dei menu con quel nome nella banca di layout ("mo_main00"), qualsiasi dimensione, alfa come il gioco (128 = opaco); solo il meccanismo, nessun asset (docs/GAME_MENUS.md §10). | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_MODAI` | spento | `=<pad>:chase` con `PES6_REWRITE=modai`: un pad virtuale guidato da una policy nostra (prototipo AI alternativa, docs/MOD_AI.md). Modulo fuori dalla build normale. | `recomp/game/mod_ai.cpp` |
| `PES6_MODAI_SHOOT` | 9000 | Con PES6_MODAI: distanza di tiro in unità del gioco (9.000 ≈ 35 m). | `recomp/game/mod_ai.cpp` |
| `PES6_MOVIES` | spento | `=mac` (prototipo, fase 2d): il filmato introduttivo decodificato dal Mac (AVFoundation) e mostrato dal presentatore in 16:9, con il suo audio sullo stesso orologio; il gioco aspetta, un tasto lo salta, poi il ritmo riparte senza rincorsa (docs/GAME_MOVIES.md). | `recomp/runtime/pes6_movies.cpp` |
| `PES6_MOVIE_CACHE` | ~/Library/Caches/PES6 Recomp | Con PES6_MOVIES=mac: cartella dove si copia una volta il filmato dall'immagine del disco. | `recomp/runtime/pes6_movies.cpp` |
| `PES6_NATIVE_DRAW` | `exact` con GPU completa ×2 (§7.32) | Con NOPACKET e senza verifica, `exact` legge il materiale dal modello conservando scritture EE e scadenze. Default solo con renderer fast, NATIVE, SKIN e GPU su `all`, target proprio wide ×2. `0` ripristina i materiali del gioco. `1` usa il pacchetto compatto, `textures` sposta anche gli upload fuori dal VIF. | `recomp/runtime/pes6_native.cpp` |
| `PES6_NATIVE_NOPACKET` | acceso (con PES6_NATIVE_SKIN e PES6_NATIVE_GPU) | Fase 3 (PORT_STATUS.md §7, lavoro 3): le parti disegnate dal layer nativo lasciano fuori dal pacchetto VU1 i dati di vertici, morph e ossa (il REF dei vertici porta 0 QWC); materiale, texture e controllo VU vengono ancora dal gioco. Immagini identiche. `=0`: pacchetti completi come prima; `=1`: acceso anche senza la trasformazione sul GPU. | `recomp/runtime/pes6_native.cpp` |
| `PES6_NATIVE_STRIP` | acceso | `=0`: col renderer fast manda tutto il pacchetto GIF invece della strip diretta al GS. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_NATIVE_UNPACK_CACHE` | acceso | `=0` spegne la cache degli unpack dei blocchi di vertici del layer nativo. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_NATIVE_ZCLIP` | acceso (con PES6_NATIVE_SKIN e PES6_NATIVE_GPU) | Fase 3 (PORT_STATUS.md §7.8–§7.9, lavoro 3 passo 1): le parti dello stadio che la via host non fa (vertici dietro l'occhio, clip nel primo blocco) vanno sul GPU con i piani z del clipper nello shader (native_skin, skin_zclip; x/y al clipping di Metal), e le parti della palla di tipo 1/2/6: il VU1 in partita va a ~0. Immagini entro la tolleranza dello stadio sul GPU (NATIVE_PORT.md §2.18). `=0`: quelle parti restano al VU1 come prima. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_OT_HIDETAIL` | spento | Studio: col nostro target, texture a palette in pagine disegnate (riflessi) decodificate dalla memoria locale. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_OT_KEEPGS` | spento | Col nostro target disegna sempre anche la copia GS della scena. | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_OT_NOFADE` | spento | Niente dissolvenza di 0,4 s quando si passa dall'immagine GS al nostro target in 16:9. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_OT_NOLEAD` | spento | I draw GS che aprono il frame (clear, sfondi) non entrano nella prima run del nostro target. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_OT_NOTRAIL` | spento | Spegne il trattamento dei draw lean in coda dopo l'HUD nel nostro target. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_OT_STRICT_DEPTH` | spento | `=1` usa depth(any) nei passaggi MSAA della scena. Evita il rigetto anticipato quando lo Z del centro supera quello del campione. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_PAD_NATIVE` | spento | Il livello pad del gioco (0x155510, 0x1551D0, 0x155680) legge direttamente i controller dell'host (e PS2X_PAD_SCRIPT): niente libpad emulato né la sua negoziazione dei modi. Pista libera: stessi input, tempi EE/IOP diversi (docs/PAD.md). | `recomp/runtime/pes6_pad.cpp` |
| `PES6_PRESENT_FORCE` | spento | `=snapshot`: in bassa latenza mostra sempre lo snapshot invece dell'immagine appena composta. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_REWRITE` | spento | Fase 4 (docs/REWRITE.md): le funzioni del gioco riscritte a mano in C++ (recomp/game) girano al posto di quelle ricompilate: `all`, un gruppo (`camera`; `aiclassic` = la variante "AI classica, decifrata": tutti i gruppi leggibili dell'AI, aipos + aiteam + aidec + aibhv, docs/GAME_AI.md) o indirizzi esadecimali separati da virgole; stato e tempo emulato identici (port_check). | `recomp/game/unit_test.cpp` (+2) |
| `PES6_RT_BUILD` | work/ps2runtime-build | play.sh: cartella di build del runtime da usare (es. una build di prova). | `recomp/play.sh` |
| `PES6_SCENE_LEAN` | acceso | `=0`: i draw lean non entrano nel passaggio scena del nostro renderer. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_SCENE_NOAFAIL` | spento | Niente pipeline per i frammenti che falliscono il test alfa nella scena nostra. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_SDRDRV_NATIVE` | spento | Audio, tappa 3 (docs/AUDIO_DRIVER.md): il dispatcher RPC di SDRDRV.IRX (sid 0x80000701: Init, SetParam, SetSwitch, SetCoreAttr, SetEffectAttr) gira nativo e chiama LIBSD dagli stub d'import di SDRDRV; stesse risposte all'EE, i tempi dell'IOP cambiano di poco. | `ps2xIOP/src/emulator/services/iop_rpc.cpp` |
| `PES6_STEREO_IPD` | spento | Con PES6_STEREO: distanza vera fra gli occhi in metri al posto di PES6_STEREO_DEPTH (ortostereo, per un visore il cui campo visivo è quello della camera). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_STEREO_MAXDISP` | 0,0125 | Con PES6_STEREO: spostamento massimo di ciascun occhio, frazione della larghezza (0,0125 = 2,5% fra gli occhi): limita quanto escono le cose vicine. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_TEX_DEDUP` | spento | `=1` evita la scrittura CPU degli upload identici con pagine intatte. Mantiene l'ordine degli upload, l'invalidazione delle texture e le copie GPU per i piani ×N. `=verify` esegue le scritture e confronta le pagine (righe [gs:dedup]). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_TEX_LRU` | spento | `=1` con PES6_NATIVE_DRAW=exact cerca e promuove immagini e palette nelle liste del gioco, combina TEX0, legge i mipmap e prepara i trasferimenti IMAGE/REF in C++. Conserva i punti di sospensione EE e gli allocatori del gioco. Contatori [native:lru]. | `recomp/runtime/pes6_native.cpp` (+1) |
| `PES6_TEX_MIRROR_REUSE` | spento | `=1` evita la copia Metal sui piani ×N per upload completi se ogni pagina di PES6_TEX_PAGES conserva la stessa immagine già copiata. `=verify` confronta ogni piano nello stesso punto della coda Metal e corregge le parole diverse. Con PS2X_EXIT_AT_VB headless riporta anche il totale a coda svuotata ([gs:mirror] drained). | `rt/ps2_runtime.cpp` (+2) |
| `PES6_TEX_NATIVE` | acceso | Fase 2e (lavoro 1 di PORT_STATUS.md): le texture del nostro renderer riconosciute dal contenuto dei loro blocchi (non dal posto nella VRAM): la copia RGBA e i mipmap restano sul GPU e si ritrovano quando il gioco ricarica la stessa texture altrove. `=0`: come prima (docs/GS_OFF.md §9). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_TEX_PAGES` | `all` con GPU completa ×2 (§7.32) | Stessa configurazione predefinita di PES6_NATIVE_DRAW, selezione indipendente. Richiede texture native, deduplica spenta e upload abilitati. A ×N serve il mirroring GPU. `0` ripristina gli upload ordinari, `1` differisce le pagine complete, `all` include quelle parziali e legge le palette dalla cache. `verify` e `check` verificano i due percorsi anche in VRAM. | `rt/gs/hw/gs_fast_pages.inl` |
| `PES6_WIDE_CULL` | acceso | `=0`: nessun allargamento del culling oltre l'immagine (via vecchia: culling 4:3; alla fonte: senza margine). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_CULL_MARGIN` | 0.15 | Margine di culling oltre i lati dell'immagine larga (frazione di mezza larghezza). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_CULL_RESUME` | spento | `=1` applica la proiezione e il margine del campo visivo al ritorno di 0x12A110 e 0x142B80 anche se la funzione riprende dopo una sospensione EE. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_FULLFLAT` | acceso | `=0`: i draw piatti a tutto schermo (dissolvenze, lampi) non vengono allargati al 16:9 (solo con PES6_WIDE_SOURCE=0). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_WIDE_FULLTEX` | spento | Allarga al 16:9 anche i draw texturizzati a tutto schermo (solo con PES6_WIDE_SOURCE=0; alla fonte coprono già tutto). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_WIDE_PLAYERS` | acceso | `=0`: il pre-test di visibilità dei giocatori resta in 4:3 (solo con PES6_WIDE_SOURCE=0). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_SOURCE` | acceso | Con PES6_WIDE: la proiezione del gioco allargata alla fonte (0x12A110, pre-partita e partita; docs/GAME_CAMERA.md §5). `=0`: la via vecchia (allargamento nel renderer e toppe del culling). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_XS` | dal formato (0.75 a 16:9) | Fattore x di allargamento della vista (test: guardare oltre i lati). | `rt/gs/hw/gs_fast_metal.mm` (+1) |
| `PS2X_DMA_BUFFER` | spento | =1 prenota le catene DMA dalla dimensione precedente, evita azzeramenti GIF e presta le continuazioni IMAGE a coda vuota. Conserva lo snapshot DMA del worker. | `rt/ps2_vif1_async.h` (+1) |
| `PS2X_EE_SLOW_CHECKPOINT` | spento | Torna al vecchio percorso lento dei checkpoint EE. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_EE_STARVATION_RELIEF` | spento | Esperimento: a fine time slice fa girare il miglior thread EE pronto di priorità più bassa. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_EE_TIMER_EAGER` | spento | Torna all'aggiornamento dei timer EE a ogni chiamata. | `rt/ps2_memory.cpp` (+1) |
| `PS2X_GS_FAST_CONVERT` | acceso | `=0` spegne la conversione diretta tra layout a 16 bit (torna a store + load). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_FBTEX` | acceso | `=0` spegne la lettura diretta dal target degli sprite che campionano il framebuffer. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_GPUPRESENT` | acceso | `=0` torna alla composizione dell'immagine presentata sulla CPU. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_HOIST_RT` | acceso | `=0` non anticipa prima della passata le decodifiche da un altro target. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_MIRROR_GPU` | acceso | `=0` torna alle copie ombra xN fatte come prima invece che sulla GPU. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_PRESENT_TARGET` | spento | `=1` presenta direttamente dal target (misurato più lento, immagini identiche). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_RT_REUSE` | acceso | `=0` spegne il riuso dei target tra immagini. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_SHADOW` | acceso | `=0` torna a prima della copia ombra per le decodifiche del renderer fast. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_UPLOAD_MIRROR` | acceso | `=0` spegne la copia sulla GPU degli upload nei piani ad alta risoluzione. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FILL_RULE` | spento | `=top-left`: regola di riempimento top-left, niente pixel doppi sui bordi condivisi. | `ps2xRuntime/include/runtime/gs/gs_fill_rule.h` |
| `PS2X_GS_HIRES_PRESENT` | gpu | `=cpu` vecchia presentazione ad alta risoluzione; `=check` entrambe, confrontate nel log. | `rt/gs/hw/gs_hw_renderer.cpp` |
| `PS2X_GS_HI_LAZY` | acceso | Pubblica una vista della composizione asincrona ×N. Copia per chi la legge o prima del riuso se ancora corrente. `sync` estende la vista alla composizione sincrona su due buffer. `0` copia a ogni presentazione. | `rt/gs/hw/gs_hw_renderer.cpp` (+1) |
| `PS2X_GS_METAL_FULLRT` | spento | Ogni passata copre tutta l'area 2048x2048 come nella sessione 35. | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_METAL_INFLIGHT` | 3 | Command buffer Metal in volo (1..64). | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_METAL_INPASS_BARRIER` | spento | Esperimento: barriere dentro la passata invece di dividerla (sbagliato su GPU Apple). | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_METAL_REF` | spento | Usa lo shader della sessione 35 come renderer principale (interruttore di ripiego). | `rt/gs/hw/gs_metal_device.mm` (+1) |
| `PS2X_GS_NODRAIN_FINISH` | spento | Renderer software: FINISH non aspetta il rasterizzatore (cambiava alcuni frame). | `rt/gs/gs_threaded_backend.cpp` |
| `PS2X_GS_RENDERER` | spento | Vecchio nome di PES6_GS_RENDERER, letto solo se quello è vuoto (`fast`). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_RTT` | spento | Renderer software: invalida la cache texture per il render-to-texture (cambiava la dissolvenza del titolo). | `rt/gs/gs_threaded_backend.cpp` (+1) |
| `PS2X_GS_TEX_FILTER` | spento | `=force-bilinear`: forza il filtro bilineare sulle texture (F3 in gioco). | `rt/gs/hw/gs_hw_renderer.cpp` |
| `PS2X_GS_UPLOAD_ROWS` | acceso | Upload nella VRAM emulata a righe intere (l'indirizzo della pagina una volta per pagina): stessi valori agli stessi indirizzi. `=0`: pixel per pixel come prima. | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GS_UPLOAD_SLOW` | spento | Torna al vecchio ciclo di upload del renderer CPU. | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GUEST_DEADLINES` | spento | `=1` ordina gli eventi per ciclo guest, recupera gli sforamenti IOP e ritarda il completamento CD di 128 cicli IOP. Attende l’host solo al vblank. Disabilita i salti di REALTIME. | `rt/Kernel/EeScheduler.cpp` (+1) |
| `PS2X_IOP_EAGER_CYCLES` | spento | Torna a passare i cicli all'IOP a ogni checkpoint (vecchio percorso). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_IOP_STARVATION_RELIEF` | spento | Un thread IOP pronto senza CPU per 300k cicli ottiene un quanto anche contro priorità più alte. | `ps2xIOP/src/emulator/core/iop_kernel.cpp` |
| `PS2X_MAC_VBLANK` | spento | `=1` avanza fino al vblank scaduto sul clock monotono del Mac rispettando prima timer e scadenze guest. Richiede `PS2X_GUEST_DEADLINES=1`, senza DETERMINISTIC o UNPACED. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_NEURAL_UNITS` | ane | Unità Core ML per il filtro neurale: `ane`, `all`, `gpu`, `cpu`. | `rt/ps2_neural.mm` |
| `PS2X_PRESENT_SYNC` | spento | `=1` torna alla presentazione sincrona (aspetta la GPU). | `rt/gs/hw/gs_hw_renderer.cpp` (+1) |
| `PS2X_SPU2` | fast | Fase 3d: `=ref` la SPU2 campione per campione come prima (il riferimento per i confronti); di default `fast`: gli stessi numeri, fatti a blocchi nei punti in cui l'IOP o l'host li possono vedere (docs/IOP_AUDIO.md §12). | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_SPU2_NOREVERB` | spento | Spegne il riverbero della SPU2. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_VIF1_DIRECT` | spento | Unisce tag e dati contigui nelle catene DMA VIF1. Invia subito i pacchetti PATH2 se l’arbitro GIF è vuoto. Mantiene la copia DMA del worker. | `rt/ps2_memory.cpp` (+1) |

## diagnostica (240)

| Switch | Default | Scopo | Letto in |
|---|---|---|---|
| `PES6_AFAIL_RED` | spento | Debug della scena nostra: i frammenti che falliscono il test alfa (passaggio AFAIL) disegnati in rosso. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_AIAPI_CAT` | spento | Con PES6_AIAPI=ref: `=<file>` il catalogo delle decisioni dell'AI del gioco: una riga B per tick (palla, proprietari, classi dei 22), una riga C per chiamata di un giocatore con la palla o con un comando di calcio (i campi dell'Intent cambiati), una riga H ogni 50 tick (l'Intent intero di chi ha la palla) ; una riga K per domanda del portiere e una R per decisione di un battitore fuori da 0x96F290 (i campi cambiati) (docs/AI_API.md §6, §9, §10). | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_CENSUS` | spento | Con PES6_AIAPI=map: `=<lo>-<hi>` (esadecimali) conta gli smistamenti di ogni voce della tabella delle funzioni dentro e fuori le chiamate osservate. | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_FNS` | 96f290 (ref: anche portiere e riprese) | Con PES6_AIAPI: le funzioni osservate (esadecimali separati da virgole, max 24); `~<fn>` = solo guardia di annidamento, senza istantanee (le chiamate dentro di lei non vengono misurate). Default con `=ref`: 96f290, le domande del portiere 9bfeb0, 9ddcf0, 9df1f0, 9dfc70, c567f0 e i quattro selettori delle azioni c51660, c3c0d0, c443e0, c4e110 (chiesti da 0x9DFF20, che è esecuzione: docs/AI_API.md §13; `9dff20` nella lista = il confine vecchio, la domanda intera), i battitori bef810, bf14f0, bf1590, 961ab0, 953400, 944a50, 949160, il pad 99e470 (per le squadre di una policy alternativa: la policy risponde al posto del pad; docs/AI_API.md §9, §10, §12). | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_LOG` | spento | Con PES6_AIAPI=ref e una policy alternativa: `=<vblank>` una riga [aiapi:alt] (posizioni e punti d'arrivo degli 11) ogni tanti vblank. | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_OUT` | stderr | Con PES6_AIAPI=reads: il file delle righe [aiapi:reads]. | `recomp/game/ai_api.cpp` |
| `PES6_AIAPI_RANGES` | record, stato partita, rose, palla, area AI | Con PES6_AIAPI=reads: `=<lo>-<hi>[,...]` la RAM osservata (blocchi di 256 byte). | `recomp/game/ai_api.cpp` |
| `PES6_ATTRIB` | spento | `=<file>`: attribuzione dei draw del layer nativo per immagine (tools/native_attrib.py). | `recomp/runtime/pes6_native.cpp` |
| `PES6_ATTRIB_DUMP` | spento | `=<file>`: con PES6_ATTRIB, dump dei dettagli delle parti disegnate vicino alla palla. | `recomp/runtime/pes6_native.cpp` |
| `PES6_ATTRIB_DUMP_ANY` | spento | Con PES6_ATTRIB_DUMP: registra le parti a qualsiasi distanza dalla palla, non solo entro 12. | `recomp/runtime/pes6_native.cpp` |
| `PES6_ATTRIB_DUMP_RA` | spento | `=<ra hex>`: con PES6_ATTRIB_DUMP, solo i draw con quell'indirizzo di ritorno. | `recomp/runtime/pes6_native.cpp` |
| `PES6_ATTRIB_SCENE` | 8+600 | `=<scena>+<ritardo>`: con PES6_ATTRIB, la scena e i vblank di attesa da cui parte l'attribuzione. | `recomp/runtime/pes6_native.cpp` |
| `PES6_ATTRIB_VBLANKS` | 250 | Con PES6_ATTRIB: quanti vblank registrare. | `recomp/runtime/pes6_native.cpp` |
| `PES6_AUDIO_CLIPS` | spento | Fase 3: righe [pes6:clip] con il vblank di ogni ADXT_StartAfs, ADXT_Stop e cambio di stato dei quattro talk ADX (musica, folla, telecronaca); con il renderer CRI emulato o nostro (docs/IOP_AUDIO.md §8). | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_CRI_DUMP` | spento | Con PES6_AUDIO_CRI=native: `=<file>` il nostro flusso CRI a 48 kHz nel formato dell'AutoDMA (256 campioni sinistri e 256 destri), da confrontare con PS2X_SPU2_ADMA_DUMP della via emulata (tools/audio_compare.py stream). | `recomp/runtime/pes6_audio_cri.cpp` |
| `PES6_AUDIO_NULL` | spento | `1` in headless mode drains the speaker ring at 48 kHz in 10 ms blocks without opening a device. Use with real-time pacing and SPU2 audio. | `recomp/runtime/pes6_audio.cpp` (+1) |
| `PES6_AUDIO_RPC_TRACE` | spento | `=1` per ogni RPC 0x770 scrive gli hash di richiesta, risposta e coda, più il numero progressivo. | `ps2xIOP/src/emulator/services/iop_rpc.cpp` |
| `PES6_CAM_GAMETYPE` | spento | `=0..12`: forza il tipo di camera del gioco (0x592743) a ogni immagine della camera del menu, anche quelli bloccati (12 = Player, la camera che insegue il giocatore, GAME_CAMERA.md §8.1). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_LOG` | spento | Con le nostre camere: una riga [pes6:matchcam] a ogni cambio di stato della camera (camera del menu sì/no, ferma, stato 0x592730, sotto-stato 0x592742, tipo 0x592743, quarto 0x59274A) e, con player3rd/player1st, una riga [pes6:closecam] ogni 250 immagini (giocatore seguito, occhio, bersaglio); `=2` anche i cursori dei pad e occhio/bersaglio del modulo a ogni immagine; `=3` [pes6:closecam] ogni 25 immagini. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_CAM_STICK_LOG` | spento | In prima persona: righe [pes6:stick] (pad virtuale, levette grezze, direzione del corpo +0x26/+0x28, corpo, vista, riferimento) a ogni cambio dei comandi; `=2` anche ogni 10 vblank. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_EDGE_WATCH` | spento | `=<dir>`: cerca picchi di sfarfallio sui bordi laterali dell'immagine, li logga e salva i primi come PNG. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_EDGE_WATCH_THR` | 6 | Con PES6_EDGE_WATCH: soglia di blocchi cambiati per dichiarare un picco. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_EDGE_WATCH_VB` | 0 | Con PES6_EDGE_WATCH: vblank da cui iniziare a guardare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_EE_BENCH` | spento | =N stampa [ee:bench] ogni N frame della scena 8 con vblank, frame, tick, tempo CPU e su macOS istruzioni e cicli del processo e dei core ad alte prestazioni (tools/ee_bench.py). | `recomp/runtime/pes6_scene.cpp` |
| `PES6_FILE_PROBE` | spento | `=1`: logga ogni lettura di file del gioco attraverso ADXF (apertura, settori, vblank di inizio e di fine, checksum dei dati caricati) e un riassunto all'uscita; `=2` anche ogni cambio di stato. Non cambia lo stato del gioco (docs/FILE_SERVICE_PLAN.md). | `recomp/runtime/pes6_fileprobe.cpp` |
| `PES6_FILE_SERVICE_LOG` | spento | Con `PES6_FILE_SERVICE`: logga per ogni lettura i passaggi del server file fino al completamento, ogni lettura dal disco (sceCdRead) col passaggio e il proprietario, e gli slot ceduti agli stream. | `recomp/runtime/pes6_fileservice.cpp` |
| `PES6_FINAL_DUMP` | spento | `=<dir>`: salva immagini di uscita final_<n>.png a mezza risoluzione (max 10 per run). | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FINAL_DUMP_EVERY` | 200 | Con PES6_FINAL_DUMP: una ogni n immagini di uscita. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FINAL_DUMP_FROM` | 0 | Con PES6_FINAL_DUMP: prima immagine di uscita da salvare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FINAL_DUMP_VB` | 0 | Con PES6_FINAL_DUMP: vblank del gioco da cui iniziare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FLIGHTREC_AT` | spento | `=<vblank>`: con PES6_FLIGHTREC, salva da solo la registrazione a quel vblank. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FLIGHTREC_DIR` | work/native/flightrec | Cartella dove PES6_FLIGHTREC salva (default: progetto, altrimenti ~/Library/Logs/PES6 Recomp). | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_FRAME_INTERVAL_LOG` | spento | Logga soltanto l'intervallo di frame del main loop (vedi PES6_FRAME_INTERVAL_MAX). | `recomp/runtime/pes6_pacing.cpp` |
| `PES6_FULLTEX_LOG` | spento | In 16:9: logga una volta ogni combinazione di draw texturizzati che coprono tutto lo schermo 4:3. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_GAME_PROBE` | spento | `=cam,2d,2d+,hud`: verifica dal vivo dei dati del gioco (camera e proiezione, liste 2D, dati dell'HUD; pes6_game_types.h, docs/GAME_*.md). | `recomp/runtime/pes6_gameprobe.cpp` |
| `PES6_GAME_PROBE_EVERY` | 250 | Con PES6_GAME_PROBE: un resoconto ogni n vblank. | `recomp/runtime/pes6_gameprobe.cpp` |
| `PES6_GRAIN_AB` | spento | `=<vblank>`: misura A/B, grana dell'erba accesa e spenta a turno. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_GS_RASTER_LOG` | spento | Fase 2e: (`=1`, o `=after` che con PES6_OT_DUMP_HD salva anche le immagini con un draw rasterizzato dopo le corse) una riga [gs:raster] ogni 500 immagini con quello che il GS emulato rasterizza ancora (draw/vertici per motivo) e le immagini senza rasterizzazione GS (docs/GS_OFF.md). | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_GS_READBACK_DUMP` | spento | Fase 2e: `=<file>` accoda ogni lettura local->host del gioco (intestazione + byte), per vedere cosa rilegge (il fermo immagine dopo l'ingresso). | `rt/gs/gs_cpu_backend.cpp` |
| `PES6_GS_RECORD_SCENE` | spento | `=<scena>[.<liv1>][+<vblank>]`: con PS2X_GS_RECORD_START=armed avvia la registrazione GS a quella scena. | `recomp/runtime/pes6_scene.cpp` |
| `PES6_HUD_CHECK` | spento | Controllore dell'HUD: quad del gioco contro quelli fatti da HudState, righe `[pes6:hud] check` (anche senza `PES6_HUD=own`). | `recomp/runtime/pes6_hud.cpp` |
| `PES6_HUD_DUMP` | spento | `=<vb>`: scrive nel log il pacchetto delle due liste dell'HUD al primo frame di partita da quel vblank. | `recomp/runtime/pes6_hud.cpp` |
| `PES6_HUD_LOG` | spento | Log dei draw della fase HUD e di quale immagine mostra il presentatore. | `rt/gs/hw/gs_fast_metal.mm` (+1) |
| `PES6_IB_PROF` | spento | `=<modo>:<vblank>`: misura nelle immagini intermedie, salta a periodi alterni skin (1), draw (2) o entrambi (3). | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_DUMP` | spento | `=<dir>`: scrive le immagini intermedie e i tick (PPM a mezza misura) per un tratto di partita. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_DUMP_FROM` | 4500 | Con PES6_INTERP_DUMP: vblank da cui iniziare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_DUMP_N` | 50 | Con PES6_INTERP_DUMP: quanti tick salvare. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_MATCHLOG` | spento | `=<vblank>`: logga l'abbinamento delle parti per 3 vblank da lì. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_INTERP_OFFSCREEN` | spento | `=<hz>`: per misure senza schermo, disegna le immagini intermedie in una texture fuori schermo. | `rt/ps2_runtime.cpp` (+1) |
| `PES6_INTERP_OFFSCREEN_SIZE` | 2560x1440 | `=<w>x<h>`: dimensione della texture di PES6_INTERP_OFFSCREEN. | `rt/gs/hw/gs_fast_interp.inl` |
| `PES6_INTERP_SCREEN` | spento | `=fastest` (test): sposta la finestra sullo schermo con la frequenza più alta. | `rt/gs/hw/gs_fast_metal.mm` (+1) |
| `PES6_IOP_PROBE` | spento | Fase 3: conta per scena cosa l'EE chiede all'IOP (bind/call RPC per sid e funzione, SIF DMA, caricamento moduli, sceSdRemote, comandi del driver audio, ADXT e decoder ADX con tempo host); tabella a fine run (docs/IOP_AUDIO.md). | `recomp/runtime/pes6_iopprobe.cpp` |
| `PES6_IOP_PROBE_DUMP` | spento | Con PES6_IOP_PROBE: `=<dir>` salva ogni trasferimento di dati sonori verso AUDIO.IRX (SIF DMA di SoundUpload), un file per trasferimento; li legge tools/konami_sound.py (docs/IOP_AUDIO.md §10). | `recomp/runtime/pes6_iopprobe.cpp` |
| `PES6_IOP_PROBE_LOG` | 3 | Con PES6_IOP_PROBE: quante chiamate loggare per ogni tipo (sid/funzione, comando, chiamante) mentre succedono. | `recomp/runtime/pes6_iopprobe.cpp` |
| `PES6_IOP_PROBE_SND` | spento | Con PES6_IOP_PROBE: logga tutti i comandi del driver audio (SoundDriver_Command), non solo i primi di ogni tipo. | `recomp/runtime/pes6_iopprobe.cpp` |
| `PES6_LEAN_DISCARD_ALL` | spento | Solo misura: scarta ogni frammento lean all'ingresso (immagini sbagliate). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LEAN_LINES_AB` | spento | `=<vblank>`: linee lean accese e spente a turno, per confrontare le due resa in una run. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LEAN_WHY` | spento | Logga perché un draw non passa sul percorso lean. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_LEAN_ZSTATS` | spento | Contatori dei frammenti lean con test Z (shader compilato con LEAN_ZSTATS). | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_MENUS_CHECK` | spento | `=<n>`: ogni n immagini 2D, nostro target contro immagine GS pixel per pixel (4:3, PES6_OT_MAXH = altezza del frame, PS2X_GS_SCALE=1): righe `[own:menus] check`. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_CHECK_DUMP` | spento | `=<dir>`: con PES6_MENUS_CHECK, le prime 3 immagini con più dell'1% di pixel diversi (nostra, GS, differenza ×4; mezza risoluzione). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_CHECK_DUMP_FROM` | 0 | Con PES6_MENUS_CHECK_DUMP: prima immagine 2D da considerare. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_DUMP` | spento | `=<dir>`: immagini 2D del nostro target menu_<n>_vb<vb>.png a mezza risoluzione (max 10; profilo `menus` di port_check). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_DUMP_CROP` | spento | `=x,y,w,h`: con PES6_MENUS_DUMP, quel rettangolo dell'immagine a piena risoluzione invece dell'immagine intera a metà (per guardare i bordi dei testi). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_DUMP_EVERY` | 500 | Con PES6_MENUS_DUMP: una ogni n immagini 2D. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_DUMP_FROM` | 0 | Con PES6_MENUS_DUMP: prima immagine 2D da salvare. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_MENUS_LOG` | spento | `=<vb>`: ogni <vb> vblank gli oggetti 2D di un'immagine con riquadro e ancora ([pes6:menus]); nel renderer anche i draw 2D rifiutati ([own:menus]). | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_MENUS_TEX_DUMP` | spento | `=<dir>`: ogni texture dei menu con un nome, una volta, come `<dir>/<nome>.png` (texel dopo CLUT/TEXA); per preparare un pacchetto per PES6_MENUS_TEX. | `rt/gs/hw/gs_fast_own_class.inl` (+1) |
| `PES6_MENU_PROBE` | spento | `=<vblank>`: verifica dal vivo dei dati dei menu (sprite di layout, testi, font, banche caricate; pes6_menu_types.h, docs/GAME_MENUS.md §6), un resoconto ogni n vblank. | `recomp/runtime/pes6_menuprobe.cpp` |
| `PES6_MODAI_LOG` | 25 | Con PES6_MODAI: una riga di traccia ogni n tick. | `recomp/game/mod_ai.cpp` |
| `PES6_NATIVE_CENSUS` | spento | `=<n>`: ogni n vblank, per tipo di oggetto e decisione del layer nativo, parti, vertici, QWC del record e del pacchetto VIF1 per contenuto, corse VU1 rimaste ([native:census], PORT_STATUS.md §7); tagga ogni parte allineata. | `recomp/runtime/pes6_native.cpp` |
| `PES6_NATIVE_OUTHASH` | spento | `=<file>`: una riga per parte preparata con l'hash FNV-1a dei vertici emessi. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_NATIVE_SWAP` | spento | `=<file>`: con PES6_NATIVE=...,verify scrive il sidecar per native_trace_swap.py. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_NATIVE_SWAP_FROM` | 0 | Con PES6_NATIVE_SWAP: vblank da cui scrivere. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_OT_BLENDLOG` | spento | Conta i triangoli per pipeline e ALPHA GS nel nostro target (ogni 20 milioni). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP` | spento | `=<dir>`: salva coppie nostro target / target GS dello stesso frame (max 4). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP_EVERY` | 250 | Con PES6_OT_DUMP: una ogni n immagini. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP_FROM` | 400 | Con PES6_OT_DUMP: prima immagine da salvare. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP_HD` | spento | Con PES6_OT_DUMP: solo i frame con riflessi di luce da pagine disegnate. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP_MAX` | 4 | Con PES6_OT_DUMP: numero massimo di coppie di immagini. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OT_DUMP_VB` | spento | Con PES6_OT_DUMP: FROM ed EVERY contano i vblank (PES6_INTERP). Salva il nostro target pubblicato alla fine del frame, ot_<vb>.png. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_OWN_OPLOG` | spento | `=<n>`: sequenza dei draw di ogni n-esimo submit, una lettera per draw. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_PROBE` | spento | `=<addr>[,...]`: sonde che loggano argomenti e registri alle chiamate di funzioni del gioco. | `recomp/runtime/pes6_probes.cpp` |
| `PES6_PROBE_ABI` | spento | Con PES6_PROBE: controlla che la funzione preservi i registri callee-saved. | `recomp/runtime/pes6_probes.cpp` |
| `PES6_PROBE_EVERY` | spento | Con PES6_PROBE: ogni n chiamate stampa anche f12/f13 e i float dietro a0..a3 e t0. | `recomp/runtime/pes6_probes.cpp` |
| `PES6_PROBE_MAX` | 6 | Con PES6_PROBE: numero massimo di chiamate loggate. | `recomp/runtime/pes6_probes.cpp` |
| `PES6_RANGE_TRACE` | spento | `=<lo>-<hi>` (hex): conta ogni dispatch in quell'intervallo di indirizzi. | `recomp/runtime/pes6_images.cpp` |
| `PES6_REPLAY_SKIP` | spento | Run di studio: preme START (pad 0) per 6 vblank ogni 60 mentre la partita è nel visore del replay (4, 12, 2) o nella schermata di fine periodo (4, 12, 1, 8), così le run CPU contro CPU arrivano a fine partita (docs/GAME_RULES.md §7, §8). | `recomp/runtime/pes6_state.cpp` |
| `PES6_REWRITE_DIFFS` | 20 | Con PES6_REWRITE_VERIFY: quante righe [rewrite:diff] scrivere al massimo. | `recomp/game/rewrite.cpp` |
| `PES6_REWRITE_EVERY` | 1000 | Con PES6_REWRITE/_VERIFY: una riga [rewrite] di contatori per funzione ogni n vblank (e sempre a fine run). | `recomp/game/unit_test.cpp` (+1) |
| `PES6_REWRITE_EXITDUMP` | spento | `=<file>`: con PES6_REWRITE/_VERIFY, la RAM dell'EE a fine run (con PS2X_EXIT_AT_VB, il vblank di [statehash]) per trovare i byte di un hash diverso. | `recomp/game/rewrite.cpp` |
| `PES6_REWRITE_EXITDUMP_IOP` | spento | `=<file>`: con PES6_REWRITE/_VERIFY, la RAM dell'IOP (2 MB) a fine run, accanto a PES6_REWRITE_EXITDUMP (colonna iop di [statehash]). | `recomp/game/rewrite.cpp` |
| `PES6_REWRITE_VERIFY` | spento | Fase 4: confronto differenziale, a ogni chiamata originale e riscrittura girano sullo stesso stato e si confrontano RAM, pila, registri, cicli e chiamate; il gioco prosegue con il risultato dell'originale (stessa lista di PES6_REWRITE). | `recomp/game/unit_test.cpp` (+1) |
| `PES6_REWRITE_VERIFY_FULL` | 32 | Con PES6_REWRITE_VERIFY: una chiamata ogni n confrontata su tutta la RAM (le altre sulle regioni dichiarate e la pila). | `recomp/game/unit_test.cpp` (+1) |
| `PES6_REWRITE_VERIFY_POKE` | spento | Con PES6_REWRITE_VERIFY: `=<addr hex>:<dimensione 1, 2, 4 o f>:<valore>[;...]` scritti nella RAM prima di ogni confronto (prima del gate), per provare rami che nessuna run raggiunge (es. i modi FOV della camera); la run non è più il gioco, ogni confronto resta valido. | `recomp/game/rewrite.cpp` |
| `PES6_REWRITE_VERIFY_WINDOW` | spento | Con PES6_REWRITE_VERIFY: confronto "a finestre" per le riscritture riprendibili più lunghe della finestra del percorso veloce (~16k cicli): le due gambe si fermano allo stesso checkpoint alla fine della finestra e si confrontano lì; la run non è più identica al riferimento. | `recomp/game/rewrite.cpp` |
| `PES6_SCENE` | spento | `=<file>`: inventario per immagine di cosa il gioco disegna in 3D (tools/scene_report.py). | `recomp/runtime/pes6_native.cpp` |
| `PES6_SCENE_FETCHALL` | spento | Debug: ogni blend della scena nostra passa dalla lettura dell'attachment. | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_SCENE_LOG` | spento | Logga i cambi dello stack delle scene del gioco. | `recomp/runtime/pes6_scene.cpp` |
| `PES6_SCENE_ONLY` | spento | Debug: solo alcune classi nel passaggio scena: `l` illuminati, `h` ombre, `s` stadio. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_SCENE_SCENE` | 8+600 | `=<scena>+<ritardo>`: con PES6_SCENE, da dove parte l'inventario. | `recomp/runtime/pes6_native.cpp` |
| `PES6_SCENE_VBLANKS` | 250 | Con PES6_SCENE: quanti vblank registrare. | `recomp/runtime/pes6_native.cpp` |
| `PES6_SDRDRV_NATIVE_LOG` | spento | Con PES6_SDRDRV_NATIVE: logga le prime 40 chiamate servite ([sdrdrv:native] numero di funzione, risultato). | `ps2xIOP/src/emulator/services/iop_rpc.cpp` |
| `PES6_SKIN_DBG` | spento | A fine run stampa le parti trasformate su GPU per tipo, kernel e formato. | `recomp/runtime/pes6_native_objects.cpp` |
| `PES6_SKIP_ENTRANCE` | spento | Salta l'ingresso in campo come se si premesse Croce (usato con gli script pad). | `recomp/runtime/pes6_images.cpp` (+1) |
| `PES6_SPIN_LOG` | spento | Con PES6_SPIN_SKIP: `=<vb>`: fino a quel vblank logga ogni cambio del contatore e ogni salto (cicli, limiti) ([pes6:spinlog]). | `recomp/runtime/pes6_pacing.cpp` |
| `PES6_SPIN_MARGIN` | 1 | Con PES6_SPIN_SKIP: giri lasciati girare normalmente prima del limite (un numero enorme = nessun salto, per le prove). | `recomp/runtime/pes6_pacing.cpp` |
| `PES6_SPIN_SKIP` | spento | Run veloci (docs/SPEED.md §4): nell'attesa del frame del main loop (0x13E5C8, legge il contatore dei vblank con 0x14AAA0) i giri da 40 cicli che resterebbero tutti sul percorso veloce dei checkpoint diventano cicli aggiunti in blocco; stesso stato ciclo per ciclo (statehash identico, "more" compreso). In LOGIC di tools/rewrite_run.sh; non con PS2X_VU1_THREAD. | `recomp/runtime/pes6_pacing.cpp` |
| `PES6_STATE_ALL` | spento | Con PES6_STATE_DUMP: anche fuori dalla scena di partita. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_DUMP` | spento | `=<file>`: una riga JSON per frame con scena, punteggio, giocatori, palla, camera. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_EVERY` | 1 | Con PES6_STATE_DUMP: solo un frame ogni n. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_LOG` | spento | `=<da>,<a>`: una riga di log per inizio frame in quella finestra. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_MATCHREL` | spento | Le finestre di PES6_STATE_* contano i frame dall'inizio della partita invece dei vblank. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_POKE` | spento | `=<da>:<a>:<addr>:<1/2/4/f>:<valore>[;...]`: scrive un valore a ogni inizio frame (esperimenti). | `recomp/runtime/pes6_state.cpp` |
| `PES6_STATE_RAMDUMP` | spento | `=<dir>,<da>,<a>,<ogni>[,<burst>]`: immagini gzip della RAM agli inizi frame. | `recomp/runtime/pes6_state.cpp` |
| `PES6_STEREOVIEW_HOST` | spento | Con PES6_STEREOVIEW: prova anche questo host via TCP dopo l'USB (test: `127.0.0.1` con `stereoview/mac` `sv_test recv`, o l'app nel simulatore). | `recomp/runtime/pes6_stereoview.cpp` |
| `PES6_TEX_DUMP` | spento | `=<dir>`: salva una volta ogni texture usata dal nostro renderer come <hash>.png (texture pack). | `rt/gs/hw/gs_fast_own_class.inl` |
| `PES6_TRACE_SDK` | spento | Logga le chiamate degli handler SDK collegati. | `recomp/runtime/pes6_hle.cpp` |
| `PES6_UNIT_CAPTURE` | spento | `=<addr hex>[,...]`: test unitari delle riscritture (docs/REWRITE.md §29): a ogni PES6_UNIT_EVERY-esima chiamata salva lo stato d'ingresso della funzione (contesto, scratchpad, overlay attivi, pagine di RAM diverse da base.ram.gz) in PES6_UNIT_DIR; poi `pes6_headless --unit` / tools/ai_unit_test.sh li riprovano offline. I campioni contengono dati del gioco: mai nel repository. | `recomp/game/unit_test.cpp` |
| `PES6_UNIT_DIR` | unit_samples | Con PES6_UNIT_CAPTURE: la cartella dei campioni. | `recomp/game/unit_test.cpp` |
| `PES6_UNIT_EVERY` | 16 | Con PES6_UNIT_CAPTURE: una chiamata su n. | `recomp/game/unit_test.cpp` |
| `PES6_UNIT_FROM_VB` | 0 | Con PES6_UNIT_CAPTURE: non prima di questo vblank. | `recomp/game/unit_test.cpp` |
| `PES6_UNIT_MAX` | 400 | Con PES6_UNIT_CAPTURE: campioni al massimo per funzione. | `recomp/game/unit_test.cpp` |
| `PES6_WATCH_MEM` | spento | `=<addr hex>`: riporta tra quali dispatch cambia quella parola (serve PES6_RANGE_TRACE). | `recomp/runtime/pes6_images.cpp` |
| `PES6_WIDE_CULL_LOG` | spento | Conta i modelli che il gioco scarta in 4:3 ma che sono nella vista 16:9. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_CULL_MARGIN_AB` | spento | `=<vblank>`: misura A/B, margine di culling e nessun margine a turno. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_FULLTEX_DUMP` | spento | Test: salva un'immagine dei primi draw allargati da PES6_WIDE_FULLTEX. | `rt/gs/hw/gs_fast_metal.mm` |
| `PES6_WIDE_NOCULL` | spento | Test di modello e parte dicono sempre "visibile": mostra se altro nasconde oggetti ai lati. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_PLAYERS_AB` | spento | `=<vblank>`: misura A/B, pre-test giocatori allargato e 4:3 a turno (solo con PES6_WIDE_SOURCE=0). | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIDE_SOURCE_AB` | spento | `=<vblank>`: misura A/B nella stessa run, partita larga dalla proiezione del gioco e via vecchia a turno. | `recomp/runtime/pes6_camera.cpp` |
| `PES6_WIN_PACE` | (spento) | Windows: ogni 5 s stampa [win:pace] con i tempi dei frame della finestra | `rt/ps2_runtime.cpp` |
| `PS2X_BENCH` | spento | `=<da>:<a>`: lavoro del processo (cicli, istruzioni, energia) per vblank in quella finestra, poi esce. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_DETERMINISTIC` | spento | Modalità deterministica per run ripetibili (test A/B, hash di stato). | `rt/Kernel/ps2_deterministic.h` |
| `PS2X_EE_FAST_CHECK` | spento | Verifica: confronta a ogni chiamata il percorso veloce dei checkpoint EE con un modello del vecchio. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_EE_TIMER_CHECK` | spento | Verifica: copia ombra dei timer EE aggiornata a ogni chiamata e confrontata. | `rt/ps2_memory.cpp` (+1) |
| `PS2X_EXIT_AT_VB` | spento | `=<vblank>`: termina la run a quel vblank (stesso tempo di gioco nelle run A/B). In headless attende il thread EE e la fine dei lavori VIF1 prima dei distruttori, anche senza presentazione. | `rt/Kernel/ps2_deterministic.h` (+1) |
| `PS2X_FRAMESKIP_LOG` | spento | Logga le decisioni del salto fotogrammi. | `rt/gs/gs_frontend.cpp` |
| `PS2X_FRAME_END_LOG` | spento | Una riga di log per ogni fine frame del gioco. | `rt/gs/gs_frontend.cpp` |
| `PS2X_GS_DISPLOG` | spento | Logga i registri di display a ogni cambio. | `rt/gs/gs_frontend.cpp` |
| `PS2X_GS_FASTSTATS` | spento | Statistiche del renderer fast nel log. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_AREALOG` | spento | Area disegnata per texture/stato, stampata con le stats (`2` anche gli sprite). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_DECLOG` | spento | Logga le decodifiche di texture del renderer fast. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_LABELS` | spento | Etichette sugli encoder Metal per Instruments (`2` anche sui compute). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_PLANLOG` | spento | Logga i piani degli snapshot del renderer fast. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_SNAP_WAIT` | spento | Test: aspetta ogni immagine, così un replay presenta tutte le immagini (confronti). | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_TGTLOG` | spento | Logga le sovrapposizioni tra target del renderer fast. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_UPLSTATS` | spento | Quanti byte caricati ripetono l'upload precedente nello stesso posto. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FBSTATS` | spento | Conta le primitive per FBP/FBW/PSM/tipo e stampa la tabella all'uscita. | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GS_HIRES_EXP` | spento | `=sameplane`: solo misura (immagine sbagliata), tutti i campioni nel piano 0. | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_HWSTATS` | spento | Primitive, submit, barriere, attese e CLUT ogni 200k primitive del renderer hw. | `rt/gs/hw/gs_hw_renderer.cpp` |
| `PS2X_GS_KICKSTATS` | spento | Conta i kick di vertici (disegno o ADC) per tipo di primitiva. | `rt/gs/gs_frontend.cpp` |
| `PS2X_GS_METAL_EXP` | spento | Solo misura (immagine sbagliata): `noop` shader vuoto, `cover` fermo dopo la copertura. | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_METAL_TIMING` | spento | Tempi per command buffer (coda, GPU, completamento, attese) ogni 2 s. | `rt/gs/hw/gs_metal_device.mm` |
| `PS2X_GS_NO_UPLOAD` | spento | I trasferimenti host→GS avanzano senza scrivere pixel nella memoria locale; con PS2X_VU1_OFF stato del gioco identico (docs/SPEED.md §3). | `rt/gs/gs_cpu_backend.cpp` (+1) |
| `PS2X_GS_OPSTATS` | spento (play.sh: fps) | Statistiche del GS (immagini/s, primitive); `fps` solo frame e primitive senza costo. | `rt/gs/gs_frontend.cpp` (+2) |
| `PS2X_GS_PASSLOG` | spento | `=<ogni>`: logga le primitive grandi verso FBP 0 in un frame ogni n (epoca schermo nero). | `rt/ps2_memory.cpp` (+2) |
| `PS2X_GS_READBACK_ZERO` | spento | Ogni rilettura di immagini dal GS (VIF1 GS→EE) dà zeri: in entrambe le run di un confronto tra profili (con e senza VU1) il gioco calcola dagli stessi dati e la RAM si confronta intera (XCMP=1 di tools/rewrite_run.sh, docs/SPEED.md §3). | `rt/ps2_memory.cpp` |
| `PS2X_GS_RECORD` | spento | `=<file>`: registra i comandi GS in una traccia per il replay (gs_replay). | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_CHECK` | 0 | `=<n>`: nella traccia anche un hash della memoria locale ogni n chiamate (lento). | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_DUMP_AT` | spento | `=<chiamata>` o `all`: scrive la memoria locale dopo quella chiamata in <trace>.call<N>.vram. | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_HZ` | 50 | Frequenza dei vblank con cui PS2X_GS_RECORD_SECONDS diventa vblank. | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_ON_ALIAS` | spento | Con START=armed: arma al primo draw in un frame a 16 bit che è anche il suo Z16S. | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_ON_FEEDBACK` | spento | Con START=armed: arma al primo sprite texturizzato che legge il frame in cui disegna. | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_SECONDS` | 10 | Durata della registrazione GS in secondi. | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RECORD_START` | 0 | Vblank d'inizio della registrazione GS, o `armed` (avviata da un evento). | `rt/gs/gs_record_backend.cpp` |
| `PS2X_GS_RTTLOG` | spento | Studio upscaler: primitive che leggono pagine disegnate, aggregate ogni 10 s. | `rt/gs/hw/gs_hw_renderer.cpp` |
| `PS2X_GS_SNAP` | spento | `=<dir>,<fbp>,<src fbp>,<fbw>,<ogni>`: salva il frame finito in RGBA prima della copia al display. | `rt/gs/gs_cpu_backend.cpp` (+1) |
| `PS2X_GS_SPIKES` | spento | `=<max>`: logga i triangoli lunghi e sottili verso FBP 0 (spike dei giocatori). | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GS_TEXDUMP` | spento | `=<dir>`: scrive ogni texture indicizzata una volta in RGBA più una riga per sprite. | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GS_TRACE_TRI` | spento | Logga i triangoli grandi (vertici, Z, TEST, ZBUF). | `rt/gs/gs_cpu_backend.cpp` |
| `PS2X_GS_VERIFY` | spento | Renderer ombra sulla CPU (o `gpu`: shader di riferimento) per confrontare gli snapshot. | `rt/gs/hw/gs_hw_renderer.cpp` |
| `PS2X_HEADLESS_DRAWBUF` | spento | `=<fbp>,<fbw>,<psm>,<w>,<h>`: in headless salva anche quel buffer come draw_<tick>.png. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_FRAME_DIR` | spento | `=<dir>`: in headless salva il frame presentato come PNG. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_FRAME_EVERY` | 50 | Con PS2X_HEADLESS_FRAME_DIR: un PNG ogni n vblank. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_FRAME_FROM` | 0 | Con PS2X_HEADLESS_FRAME_DIR: primo vblank della finestra di cattura. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_FRAME_ON_CHANGE` | spento | Con PS2X_HEADLESS_FRAME_DIR: salva anche quando l'immagine cambia di più del 2%. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_FRAME_TO` | nessun limite | Con PS2X_HEADLESS_FRAME_DIR: ultimo vblank della finestra di cattura. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_PRESENT` | spento | In headless fa la presentazione come la finestra, per misurarne il costo. Con `PS2X_EXIT_AT_VB` conclude la presentazione, attende il thread EE e svuota la coda VIF1 prima dei distruttori. `=join` resta equivalente a `=1`. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_RAMDUMP` | spento | `=<file>`: a fine run headless scrive la RAM EE. | `rt/ps2_runtime.cpp` |
| `PS2X_HEADLESS_VRAM` | spento | In headless logga se c'è qualcosa nella memoria GS e dove legge il display. | `rt/ps2_runtime.cpp` |
| `PS2X_IOP_AOT_CHECK` | spento | Con PES6_IOP_AUDIO_AOT: ricontrolla ogni 4096 chiamate che il testo del modulo nella RAM IOP sia ancora quello ricompilato; se cambia, il modulo torna interpretato (docs/IOP_AUDIO.md §11). | `ps2xIOP/src/emulator/iop_emulator.cpp` |
| `PS2X_IOP_BREAK` | spento | `=<pc>[,...]`: breakpoint IOP che loggano quando vengono raggiunti. | `ps2xIOP/src/emulator/iop_emulator.cpp` |
| `PS2X_IOP_BREAK_MAX` | 20 | Con PS2X_IOP_BREAK: colpi massimi loggati per indirizzo. | `ps2xIOP/src/emulator/iop_emulator.cpp` |
| `PS2X_IOP_CHECK` | spento | Verifica a ogni istruzione il ciclo minimo in cache dell'IOP contro la mappa. | `ps2xIOP/src/emulator/iop_emulator.cpp` |
| `PS2X_IOP_FRAME_CLOCK` | spento | Solo con PS2X_DETERMINISTIC: «muro dei tempi», l'IOP non segue i cicli dell'EE ma gira tutto a ogni inizio di vblank (un periodo di vblank di cicli): una riscrittura più veloce dell'originale arriva allo stesso stato dell'IOP allo stesso vblank (docs/PORT_PLAN.md §5). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_IOP_PROF` | spento | Conta istruzioni IOP per pc e per thread, cicli idle e lavoro host. | `ps2xIOP/src/emulator/iop_emulator.cpp` |
| `PS2X_IOP_TRACE` | spento | Tabella dei thread IOP, registrazioni RPC, interrupt e DMA SPU2. | `ps2xIOP/src/emulator/iop_emulator.cpp` (+3) |
| `PS2X_IOP_TRACE_HW` | spento | Logga le scritture ai canali DMA e ai registri di trasferimento SPU2. | `ps2xIOP/src/emulator/core/iop_memory.cpp` |
| `PS2X_IOP_TRACE_HW_CORE1` | spento | Con PS2X_IOP_TRACE_HW: anche il core 1 della SPU2. | `ps2xIOP/src/emulator/core/iop_memory.cpp` |
| `PS2X_IOP_TRACE_WAKE` | spento | Logga le chiamate di risveglio dei thread IOP. | `ps2xIOP/src/emulator/core/iop_kernel.cpp` |
| `PS2X_PACING_STATS` | spento | Ogni 2 s quanto tempo dorme lo scheduler perché il gioco è avanti sull'orologio. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_PAD_CONNECT` | spento | `=<pos>[,...]`: in headless, posizioni pad collegate oltre a quelle dello script. | `rt/ps2_runtime.cpp` |
| `PS2X_PAD_LOG` | spento | Logga ogni cambio di quello che il gioco legge dal pad. | `rt/Kernel/Stubs/Pad.cpp` (+1) |
| `PS2X_PAD_SCRIPT` | spento | `=<file>`: script pad con pressioni a vblank fissi (headless o nella finestra); una riga `t<ms> <ms> TASTO` preme sull'orologio dell'host (arriva anche col gioco fermo in un filmato; non con PS2X_DETERMINISTIC). | `rt/ps2_runtime.cpp` (+2) |
| `PS2X_PAD_SCRIPT_RELEASE` | 100 | Vblank dopo l'ultima pressione dello script in cui pad e tastiera reali riprendono il controllo. | `rt/ps2_runtime.cpp` (+1) |
| `PS2X_PRESENT_STATS` | spento (play.sh: 1) | Tempi della presentazione nel log. Con `=detail`, [gs:latch] separa i tempi di attesa e di lavoro per le presentazioni da almeno 20 ms. | `rt/ps2_runtime.cpp` (+2) |
| `PS2X_QUIESCE_TEST` | spento | `=<vblank>`: misura quanto costerebbe un salvataggio (drain, write-back, copie), 10 volte. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_SAVESTATE_SCRIPT` | spento | `=<vb>:save,<vb>:load,...`: salvataggi e caricamenti a vblank fissi (test headless). | `rt/Kernel/ps2_savestate.cpp` |
| `PS2X_SCHED_TRACE_AFTER` | spento | `=<vblank>`: logga i 300 dispatch successivi a quel vblank. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_SCHED_TRACE_LIVELOCK` | spento | Logga fino a 300 dispatch quando lo stesso dispatch si ripete 2000 volte (livelock). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_SNAP_TEST` | spento | `=<N>:<K>[:<giri>]`: salva al vblank N e ricarica a N+K (test dei save state). | `rt/gs/hw/gs_fast_metal.mm` (+1) |
| `PS2X_SPU2_ADMA_DUMP` | spento | `=<file>`: scrive l'ingresso AutoDMA grezzo della SPU2. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_SPU2_CORE0_OUT` | spento | `=<file>` PCM stereo s16 a 48 kHz del core 0 dopo riverbero e volume, prima del mix con il core 1. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_SPU2_PROF` | spento | Una riga `[spu2:prof]` per secondo di suono (tempo host della SPU2 e del sink, blocchi, voci, hash dell'uscita) e una `[spu2:reads]` ogni 100.000 letture dei registri (hash di cosa l'IOP ha letto e a quale campione): per confrontare fast e ref. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_SPU2_TRACE` | spento | Traccia della SPU2. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_SPU2_TRACE_REGS` | spento | Traccia degli accessi ai registri SPU2. | `ps2xIOP/src/emulator/spu2/spu2.cpp` |
| `PS2X_STATE_DUMP_AT` | spento | `=<vblank>[,...]`: scrive ee_ram_<vblank>.bin e iop_ram_<vblank>.bin (RAM grezze, per confrontare due run byte per byte) nella cartella di lavoro. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_STATE_HASH_EVERY` | spento | `=<n>`: una riga statehash ogni n vblank (confronto tra run). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_STATE_HASH_SKIP` | spento | `=<inizio hex>:<lunghezza hex>[,...]`: l'hash ee di [statehash] vede quelle zone della RAM come zeri; una zona non valida ferma la run (docs/SPEED.md §3). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_STATE_HASH_SYNC` | spento | Con `PS2X_STATE_HASH_EVERY` e VU1 su thread separato, `1` attende i lavori VIF1 già inviati prima di leggere lo stato e segnala i campioni trovati occupati. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_UNPACED` | spento | Solo con PS2X_DETERMINISTIC: lo scheduler non aspetta l'orologio dell'host (né gli eventi dovuti né il gioco in attesa), la run headless va veloce quanto l'host; stesso stato del gioco (docs/SPEED.md §2). | `rt/Kernel/ps2_deterministic.h` |
| `PS2X_VIF_LOG` | spento | `=<da>,<a>`: logga ogni UNPACK VIF1 nella finestra di vblank. | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VIF_TRACE_DIRECT` | spento | Traccia dei trasferimenti DIRECT del VIF1 (epoca schermo nero). | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VIF_TRACE_ITOP` | spento | Traccia di ITOP/ITOPS del VIF1 (epoca schermo nero). | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VIF_TRACE_MPG` | spento | Traccia di MPG e MSCAL del VIF1 (epoca schermo nero). | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VIF_TRACE_UNPACK` | spento | Traccia degli UNPACK del VIF1 (epoca schermo nero). | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VIF_WATCH_QW` | spento | `=<qword hex>[,<max>]`: logga gli UNPACK che coprono quella qword VU1. | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VU1_DUMP_PROG` | spento | `=<pc>,<skip>,<ogni>`: dump di 64 qword dati VU1 da TOP agli avvii di quel programma. | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_VU1_FASTSTATS` | spento | `=<n>`: statistiche dell'esecutore VU1 veloce ogni n run. | `rt/vu/ps2_vu1_fast.cpp` |
| `PS2X_VU1_KICKDUMP` | spento | Dump dei pacchetti XGKICK del VU1 (epoca schermo nero; forza l'interprete originale). | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_VU1_OFF` | spento | Nessun microprogramma VU1 gira e il VIF1 non scrive la memoria VU1: niente 3D, stato del gioco identico tranne l'immagine riletta dal GS (docs/SPEED.md §3; LOGIC di tools/rewrite_run.sh). | `rt/ps2_runtime.cpp` (+1) |
| `PS2X_VU1_PROGDUMP` | spento | `=<file>,<da>,<a>[,<pc>...]`: registra stato e memoria VU1 prima e dopo ogni programma. | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_VU1_PROGSTATS` | spento | `=<ogni>`: conta i run VU1 per pc d'ingresso e MSCAL/MSCNT, stampa ogni n. | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_VU1_THREAD_CHECKM3P` | spento | Con PS2X_VU1_THREAD: controlla le previsioni M3P del thread VU1 e conta le differenze. | `rt/ps2_vif1_async.cpp` |
| `PS2X_VU1_THREAD_STATS` | spento | Statistiche del thread VIF1/VU1/GS. | `rt/ps2_vif1_async.cpp` |
| `PS2X_VU1_TRACE` | spento | Traccia delle coppie VU1 eseguite (forza l'interprete originale). | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_VU1_TRACE_CLIP` | spento | `=<skip>,<n>`: logga ingressi e flag di CLIP (epoca schermo nero). | `rt/vu/ps2_vu1_upper.cpp` (+1) |
| `PS2X_VU1_TRACE_HAZARD` | spento | Logga quando un branch VU1 legge un VI diverso da quello corrente (epoca schermo nero). | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_VU1_TRACE_HUGE` | spento | `=<skip>`: con PS2X_VU1_TRACE, dump quando un VF raggiunge 1e30 (epoca schermo nero). | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_VU1_VERIFY` | spento | Ogni programma VU gira su entrambi gli esecutori e i risultati sono confrontati. | `rt/vu/ps2_vu1_fast.cpp` (+1) |
| `PS2X_VU1_WATCH` | spento | `=<addr hex>`: guarda una qword della memoria dati VU1 (forza l'interprete originale). | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_WATCH32` | spento | `=<addr hex>`: quella parola della RAM EE a ogni riga statehash (debug save state). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_ALSO` | spento | `=<hex>[,...]`: al cambio della prima parola di PS2X_WATCH_CHANGES logga anche queste. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_CHANGES` | spento | `=<hex>[,...]`: logga i cambi di quelle parole della RAM EE a ogni vblank. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_DMA` | spento | `=lo-hi` (hex): logga le scritture DMA del runtime in quell'intervallo di RAM. | `rt/ps2_memory.cpp` |
| `PS2X_WATCH_MAX` | 3000 | Con PS2X_WATCH_CHANGES: righe massime di log. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_RARE` | spento | Cerca i byte della RAM che cambiano raramente (1..n volte) e li elenca ogni 5000 vblank. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_RARE_FROM` | 0 | Con PS2X_WATCH_RARE: vblank da cui contare. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_RARE_MAX` | 3 | Con PS2X_WATCH_RARE: cambi massimi per considerare un byte raro. | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_WATCH_RARE_SHOW` | 400 | Con PS2X_WATCH_RARE: righe massime per elenco. | `rt/Kernel/EeScheduler.cpp` |

## interno (13)

| Switch | Default | Scopo | Letto in |
|---|---|---|---|
| `PES6_HZ_DEFAULT` | 50 | Bundle fallback when neither settings nor the environment specifies PES6_HZ. Turbo supplies 60 through its bundled profile.txt. | `recomp/app/launcher.sh` (+1) |
| `PES6_NATIVE_SKIN` | spento | Parti trasformate su GPU (ball, players, stadium, all); lo impostano launcher e play.sh con INTERP o RENDERER. | `ps2xRuntime/include/runtime/gs/gs_fast_renderer.h` (+3) |
| `PES6_WEB_AUDIO` | spento | Versione web: la pagina chiede l'audio, il gioco apre gli speaker e la pompa audio della pagina li legge (pes6WebAudioPull, docs/WEB_PORT.md). | `recomp/runtime/pes6_audio.cpp` |
| `PES6_WINDOWED` | spento (app: 1) | Impostato da launcher e play.sh: finestra raylib con pad reali invece del ciclo headless. | `recomp/harness/main.cpp` (+2) |
| `PS2X_GAMEPAD_MAPPINGS` | spento | Percorso del file di mappature SDL dei pad; lo impostano launcher e play.sh se il file esiste. | `rt/ps2_pad.cpp` (+3) |
| `PS2X_HEADLESS` | spento | Senza finestra né audio; lo imposta recomp/harness/main.cpp fuori da PES6_WINDOWED. | `rt/ps2_runtime.cpp` (+5) |
| `PS2X_HEADLESS_SECONDS` | 20 | Durata della run headless; la imposta main.cpp dal terzo argomento. | `rt/ps2_runtime.cpp` (+1) |
| `PS2X_NEURAL4_MODEL` | spento | Percorso del modello x4 del filtro `neural4`; lo impostano launcher e play.sh. | `rt/ps2_neural.mm` (+2) |
| `PS2X_NEURAL_MODEL` | spento | Percorso del modello x2 del filtro `neural`; lo impostano launcher e play.sh da PES6_NEURAL_SIZE. | `rt/ps2_neural.mm` (+2) |
| `PS2X_PACING_MAX_LAG_MS` | spento | `=<ms>`: oltre quel ritardo sull'orologio il debito di vblank viene lasciato cadere invece di recuperarlo di corsa (la pagina web imposta 100: scheda nascosta, Mac in stop). | `rt/Kernel/EeScheduler.cpp` |
| `PS2X_VU1_AOT` | spento | Percorso di vu1_aot.dylib (microcodice compilato in anticipo); lo impostano launcher e play.sh. | `rt/vu/ps2_vu1_fast.cpp` (+3) |
| `PS2X_VU1_AOT_EMIT` | spento | `=<file.cpp>`: scrive il C++ dei microprogrammi eseguiti; usato da recomp/vu1_aot.sh. | `rt/vu/ps2_vu1_fast.cpp` (+1) |
| `PS2X_VU1_AOT_FROM` | spento | Con PS2X_VU1_AOT_EMIT: rigenera da un modulo precedente senza giocare, poi esce (vu1_aot.sh). | `rt/vu/ps2_vu1_fast.cpp` (+1) |

## da rimuovere (11)

| Switch | Default | Scopo | Letto in |
|---|---|---|---|
| `PS2X_GS_FAST_HOIST` | acceso | `=0` torna al percorso della sessione 45 (decodifiche non anticipate); superato. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_RASTER` | triangoli | `=box` rasterizza il riquadro di ogni triangolo come l'esatto; superato. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_GS_FAST_RTT` | diretto | `=store`: texture su un target vivo via write-back + decodifica (sessione 45); superato. | `rt/gs/hw/gs_fast_metal.mm` |
| `PS2X_VIF_V3_FILLW` | spento | Gli UNPACK V3 scrivono anche W; ipotesi smentita (sessione 25). | `rt/ps2_vif1_interpreter.cpp` |
| `PS2X_VU1_BUDGET_CUT` | spento | Ripristina il vecchio taglio dei programmi VU1 a budget di cicli; bug chiuso. | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_VU1_FAST` | acceso | `=0` vecchio spegnimento dell'esecutore veloce; superato da PS2X_VU1_MODE. | `rt/vu/ps2_vu1_fast.cpp` |
| `PS2X_VU1_JR_HAZARD` | spento | JR/JALR rileggono il VI vecchio come i branch condizionali; bug chiuso. | `rt/vu/ps2_vu1_lower.cpp` (+1) |
| `PS2X_VU1_NO_BRANCH_HAZARD` | spento | I branch condizionali leggono il VI corrente (esperimento); bug chiuso. | `rt/vu/ps2_vu1_core.cpp` (+1) |
| `PS2X_VU1_TRACE_PREV` | spento | Dump del run prima del primo MSCAL 0xA00 in partita (indirizzo fisso, epoca schermo nero). | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_VU1_XGKICK_ABORT` | spento | Un pacchetto GIF sbagliato ferma il programma VU1 come prima; bug chiuso. | `rt/vu/ps2_vu1_core.cpp` |
| `PS2X_WINDOW_PAD_SCRIPT` | spento | Alias di PS2X_PAD_SCRIPT nella finestra. | `rt/ps2_runtime.cpp` |

`rt/` = `ext/PS2Recomp/ps2xRuntime/src/lib/` (il runtime con le nostre patch, `recomp/patches/ps2recomp-local.patch`).
