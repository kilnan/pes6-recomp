// PES 6 settings panel: a small native window shown before the game starts (recomp/app/launcher.sh in PES 6.app,
// recomp/play.sh --config). It reads and rewrites a settings file of NAME=value lines (the same format the launcher
// already reads). A preset replaces the game options, including ones without controls in the panel.
//
//   pes6-config --settings <file> [--profile <file>] [--force] [--snapshot <png>] [--save]
//     exit 0 = play, exit 1 = the user closed the panel / chose Quit (do not start the game)
//     Without --force the panel is skipped (exit 0, no window) when the file says PES6_CONFIG_PANEL=0, unless the
//     Option key is held. --snapshot writes a PNG of the window and exits 0 (for documentation; needs Screen Recording
//     permission). --save rewrites the file with its current values without a window (tests).
//
// Build: swiftc -O -parse-as-library recomp/app/config_panel.swift -o pes6-config   (Command Line Tools are enough)
//
// The list of settings is the `catalogue` below: the one place to change names, values and texts.
import AppKit
import SwiftUI

// MARK: - Catalogue

// Language: PES6_LANG=it|en (environment or settings file), else the first of Italian/English in the system's
// preferred languages, else Italian. Set in main() before the catalogue (a lazy global) is first used.
var italian = true
func L(_ it: String, _ en: String) -> String { italian ? it : en }

struct Choice: Hashable {
    let value: String   // "" = leave the variable unset (the runtime's default)
    let label: String
}

struct Setting: Identifiable {
    let key: String
    let title: String
    let note: String
    let choices: [Choice]
    let fallback: String   // shown when the file does not set the key
    var id: String { key }
}

struct Section: Identifiable {
    let title: String
    let symbol: String
    let settings: [Setting]
    var id: String { title }
}

// An omitted key follows the bundle. Explicit zero must also work in the Turbo app.
func turboSetting(_ key: String, _ title: String, _ note: String,
                  on: String = "1", other: [Choice] = []) -> Setting {
    Setting(key: key, title: title, note: note, choices: [
        Choice(value: "", label: L("Profilo", "Profile")),
        Choice(value: on, label: L("Sì", "On")),
        Choice(value: "0", label: L("No", "Off"))
    ] + other, fallback: "")
}

let turboSettings = [
    turboSetting("PES6_REWRITE", L("Funzioni native del gioco", "Native game functions"),
                 L("Usa tutte le funzioni del gioco riscritte in C++.", "Use all game functions rewritten in C++."), on: "all"),
    turboSetting("PES6_TEX_MIRROR_REUSE", L("Riutilizzo delle texture", "Texture reuse"),
                 L("Evita di ricopiare le texture già presenti sulla GPU.", "Skip copying textures already on the GPU.")),
    turboSetting("PES6_TEX_LRU", L("Gestione nativa delle texture", "Native texture cache"),
                 L("Cerca texture e palette nella cache del gioco in C++.", "Look up textures and palettes in the game cache in C++.")),
    turboSetting("PES6_FRAME_WAIT", L("Attesa tra fotogrammi", "Frame wait"),
                 L("Raggruppa i controlli in attesa del prossimo fotogramma.", "Batch checks while waiting for the next frame.")),
    turboSetting("PS2X_DMA_BUFFER", L("Riutilizzo dei buffer DMA", "DMA buffer reuse"),
                 L("Riduce le allocazioni durante i trasferimenti grafici.", "Reduce allocations during graphics transfers.")),
    turboSetting("PS2X_VIF1_DIRECT", L("Trasferimenti VIF1 diretti", "Direct VIF1 transfers"),
                 L("Invia insieme i dati grafici contigui.", "Send adjacent graphics data together.")),
    turboSetting("PES6_AUDIO_RPC", L("Comandi audio nativi", "Native audio commands"),
                 L("Elabora i comandi audio del gioco in C++.", "Process game audio commands in C++.")),
    turboSetting("PES6_AUDIO_WORKER", L("Elaborazione audio nativa", "Native audio processing"),
                 L("Sì include la gestione dei banchi sonori. Parziale gestisce solo alcune fasi.",
                   "On includes sound bank management. Partial handles only some stages."),
                 on: "service", other: [Choice(value: "1", label: L("Parziale", "Partial"))])
]

let catalogue: [Section] = [
    Section(title: L("Grafica", "Graphics"), symbol: "sparkles.tv", settings: [
        Setting(key: "PES6_GS_RENDERER", title: L("Renderer grafico", "Graphics renderer"),
                note: L("«Veloce (stile PCSX2)» (predefinito) tiene i buffer in texture della GPU: stesse immagini del renderer esatto bit per bit su tutte le registrazioni provate (anche a 2× e 3× e in partita), molto meno lavoro. «Precisa» = il renderer di riferimento, più lento.",
                        "\"Fast (PCSX2 style)\" (default) keeps the buffers in GPU textures: the same pictures as the exact renderer bit for bit on every recording tried (also at 2× and 3× and in a match), much less work. \"Accurate\" = the reference renderer, slower."),
                choices: [Choice(value: "fast", label: L("Veloce (stile PCSX2)", "Fast (PCSX2 style)")), Choice(value: "exact", label: L("Precisa", "Accurate"))],
                fallback: "fast"),
        Setting(key: "PS2X_GS_SCALE", title: L("Risoluzione interna", "Internal resolution"),
                note: L("Disegna il gioco a più punti della PS2 (512×448). 2× è il massimo che un M3 tiene in partita; 3× va bene nei menu ma rallenta la partita.",
                        "Draws the game with more pixels than the PS2 (512×448). 2× is the most an M3 keeps up with in a match; 3× is fine in menus but slows the match down."),
                choices: [Choice(value: "", label: L("1× nativa", "1× native")), Choice(value: "2", label: "2× (1024×896)"),
                          Choice(value: "3", label: "3× (1536×1344)")],
                fallback: ""),
        Setting(key: "PS2X_PRESENT_FILTER", title: L("Filtro dell'immagine", "Picture filter"),
                note: L("Come l'immagine viene adattata alla finestra. Automatico: pixel netti a 1×, morbido da 2×. «Netto» = pixel netti con bordi sfumati. «Rete neurale» = ingrandita da una piccola rete addestrata sul gioco (solo a 1×). In gioco F1 cambia filtro.",
                        "How the picture is fitted to the window. Automatic: sharp pixels at 1×, smooth from 2×. \"Sharp\" = crisp pixels with soft edges. \"Neural network\" = upscaled by a small network trained on the game (1× only). In game, F1 cycles the filter."),
                choices: [Choice(value: "", label: L("Automatico", "Automatic")), Choice(value: "nearest", label: L("Pixel", "Nearest")),
                          Choice(value: "sharp", label: L("Netto", "Sharp")), Choice(value: "bilinear", label: L("Bilineare", "Bilinear")),
                          Choice(value: "bicubic", label: L("Bicubico", "Bicubic")), Choice(value: "metalfx", label: L("MetalFX", "MetalFX")),
                          Choice(value: "neural", label: L("Rete neurale", "Neural network"))],
                fallback: ""),
        Setting(key: "PES6_NEURAL_SIZE", title: L("Modello rete", "Network model"),
                note: L("Per il filtro «Rete neurale» (ingrandimento ×2 sul Neural Engine; in gioco F4 lo alterna al filtro di prima). Piccola ~2 ms, media ~3 ms, grande ~13 ms per immagine: su un MacBook Air la grande può rallentare la partita. Senza modelli: bilineare.",
                        "For the \"Neural network\" filter (×2 upscaling on the Neural Engine; in game F4 switches it with the filter before). Small ~2 ms, medium ~3 ms, large ~13 ms per picture: on a MacBook Air the large one can slow the match down. Without models: bilinear."),
                choices: [Choice(value: "small", label: L("Piccola", "Small")), Choice(value: "medium", label: L("Media", "Medium")),
                          Choice(value: "large", label: L("Grande", "Large"))],
                fallback: "medium"),
        Setting(key: "PS2X_AA", title: L("Antialiasing", "Anti-aliasing"),
                note: L("FXAA ammorbidisce le scalette sui bordi, a costo di un po' di nitidezza. In gioco F2 lo attiva e disattiva.",
                        "FXAA smooths jagged edges at the cost of some sharpness. In game, F2 toggles it."),
                choices: [Choice(value: "off", label: L("No", "Off")), Choice(value: "fxaa", label: "FXAA")],
                fallback: "off"),
        Setting(key: "PS2X_DEINTERLACE", title: L("Deinterlacciamento", "Deinterlacing"),
                note: L("No = l'intero fotogramma progressivo che il gioco disegna (consigliato). Bob, Adattivo e Fusione sono i vecchi modi a semiquadri.",
                        "Off = the whole progressive frame the game draws (recommended). Bob, Adaptive and Blend are the old field-based ways."),
                choices: [Choice(value: "off", label: L("No", "Off")), Choice(value: "bob", label: "Bob"),
                          Choice(value: "adaptive", label: L("Adattivo", "Adaptive")), Choice(value: "blend", label: L("Fusione", "Blend"))],
                fallback: "off"),
        Setting(key: "PS2X_FRAMESKIP", title: L("Salta fotogrammi se in ritardo", "Skip frames when late"),
                note: L("Quando la grafica non tiene il passo (per esempio a 2× o 3× in partita), ogni tanto un fotogramma non viene disegnato: la partita rallenta molto meno, a costo di qualche scatto. Il gioco calcola comunque ogni fotogramma. A 1× serve a poco (lì il limite non è la grafica).",
                        "When the graphics cannot keep up (for example at 2× or 3× in a match), a frame is left undrawn now and then: the match slows down much less, at the cost of some judder. The game still computes every frame. At 1× it does little (there the limit is not the graphics)."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Al massimo 1 di fila", "At most 1 in a row")),
                          Choice(value: "2", label: L("Al massimo 2 di fila", "At most 2 in a row"))],
                fallback: ""),
        Setting(key: "PES6_HZ", title: L("Frequenza del gioco", "Game refresh rate"),
                note: L("Auto sceglie 60 Hz se lo schermo è a 60 Hz, altrimenti 50 Hz. Puoi cambiare modalità nel menu iniziale del gioco. Se salti l’introduzione, il gioco parte con la frequenza scelta qui.",
                        "Auto selects 60 Hz on a 60 Hz display and 50 Hz otherwise. You can change modes in the game's startup menu. Skipping the intro accepts this choice."),
                choices: [Choice(value: "", label: L("Profilo", "Profile")),
                          Choice(value: "50", label: "50 Hz"), Choice(value: "60", label: "60 Hz"), Choice(value: "auto", label: "Auto")],
                fallback: ""),
        Setting(key: "PES6_FRAME_INTERVAL_MAX", title: L("Immagini al secondo in partita", "Match frame rate"),
                note: L("Auto mantiene il ritmo originale a 50 Hz e disegna ogni fotogramma a 60 Hz. Scegli «Console» se il Mac fatica a mantenere la velocità.",
                        "Auto keeps the original interval at 50 Hz and draws every frame at 60 Hz. Choose Console if your Mac struggles to keep up."),
                choices: [Choice(value: "", label: "Auto"), Choice(value: "2", label: "25/30 (Console)"),
                          Choice(value: "1", label: "50/60")],
                fallback: ""),
        Setting(key: "PES6_CAM", title: L("Telecamera della partita", "Match camera"),
                note: L("«Dal menu del gioco» = la telecamera che scegli in partita (Pausa → Camera Type), dove ci sono anche le nostre «Super wide», «Close behind» e «First person». Le altre voci qui la impongono in ogni partita e il menu non la cambia più. «Super larga» = la telecamera del gioco un po' più alta e lontana, con un campo visivo più ampio: circa il doppio del campo, in stile televisivo. «Dietro il giocatore» = alle spalle del giocatore che controlli, come nei giochi in terza persona: la levetta destra la gira attorno a lui (destra/sinistra) e la avvicina o allontana (su = più vicina e bassa, giù = più lontana e alta, fino a 15 m); lasciata ferma per un secondo e mezzo, la camera torna da sola dietro la tua corsa, verso la palla quando stai fermo, e si gira verso la palla se resta fuori schermo. «Prima persona» = dagli occhi del giocatore che controlli: la vista segue la direzione in cui corre, con calma; la levetta destra guarda attorno. Con tutte e due la levetta sinistra in su = avanti sullo schermo (vedi Controlli). Replay, primi piani e scene restano del gioco. Regolazioni in settings.txt (PES6_CAM_DIST, PES6_CAM_P3_ZOOM_MIN/_MAX, PES6_CAM_P3_FOLLOW_DELAY, PES6_CAM_P3_*, PES6_CAM_P1_*).",
                        "\"From the game's menu\" = the camera you pick in the match (Pause → Camera Type), where our \"Super wide\", \"Close behind\" and \"First person\" are listed too. The other choices here force it in every match and the menu no longer changes it. \"Super wide\" = the game's camera a bit higher and farther, with a wider field of view: about twice as much of the pitch, broadcast style. \"Behind the player\" = behind the player you control, as in third-person games: the right stick turns it around him (left/right) and brings it closer or farther (up = closer and lower, down = farther and higher, up to 15 m); left alone for a second and a half, it comes back behind your run by itself, towards the ball when you stand still, and turns to the ball if it stays off screen. \"First person\" = from the eyes of the player you control: the view follows the direction he runs, calmly; the right stick looks around. With both, left stick up = forward on the screen (see Controls). Replays, close-ups and cutscenes stay the game's. Tuning in settings.txt (PES6_CAM_DIST, PES6_CAM_P3_ZOOM_MIN/_MAX, PES6_CAM_P3_FOLLOW_DELAY, PES6_CAM_P3_*, PES6_CAM_P1_*)."),
                choices: [Choice(value: "", label: L("Dal menu del gioco", "From the game's menu")), Choice(value: "superwide", label: L("Super larga", "Super wide")),
                          Choice(value: "player3rd", label: L("Dietro il giocatore", "Behind the player")), Choice(value: "player1st", label: L("Prima persona", "First person")),
                          Choice(value: "off", label: L("Solo del gioco", "The game's only"))],
                fallback: ""),
        Setting(key: "PES6_STEREO", title: L("3D stereoscopico", "Stereoscopic 3D"),
                note: L("Sperimentale. «Affiancato» = due immagini a metà larghezza, sinistra per l'occhio sinistro: per visori e occhiali che accettano il formato side-by-side (SBS), per un televisore 3D in modalità SBS, o da guardare a occhi paralleli. «Anaglifo rosso-ciano» = un'immagine sola per occhialini rosso (sinistra) / ciano (destra), colori un po' falsati. Le due viste sono ricavate dall'immagine e dalla profondità della scena; HUD e menu restano sul piano dello schermo. Meglio con «Prima persona» o «Dietro il giocatore». Richiede «Partita alla risoluzione dello schermo». Regolazioni in settings.txt: PES6_STEREO_DEPTH (profondità, % della larghezza), PES6_STEREO_CONV (distanza dello schermo, metri).",
                        "Experimental. \"Side by side\" = two half-width pictures, the left one for the left eye: for headsets and glasses that take side-by-side (SBS), a 3D TV in SBS mode, or parallel free viewing. \"Red-cyan anaglyph\" = one picture for red (left) / cyan (right) glasses, colours somewhat off. The two views are made from the scene's picture and depth; HUD and menus stay at screen depth. Best with \"First person\" or \"Behind the player\". Needs \"Match at screen resolution\". Tuning in settings.txt: PES6_STEREO_DEPTH (depth, % of the width), PES6_STEREO_CONV (screen distance, metres)."),
                choices: [Choice(value: "", label: L("Spento", "Off")), Choice(value: "sbs", label: L("Affiancato", "Side by side")),
                          Choice(value: "anaglyph", label: L("Anaglifo rosso-ciano", "Red-cyan anaglyph"))],
                fallback: ""),
        Setting(key: "PES6_STEREOVIEW", title: L("Visore iPhone (StereoView)", "iPhone viewer (StereoView)"),
                note: L("Sperimentale. Manda l'immagine all'app StereoView su un iPhone in un visore per telefono (tipo Cardboard), collegato con il cavo USB; in «Prima persona» la testa gira lo sguardo. Usare con 3D «Affiancato» e «Partita alla risoluzione dello schermo»; accende da sola la «Bassa latenza» se «Immagini intermedie» è spento. Menu e filmati arrivano piatti, come uno schermo davanti a te. Istruzioni: stereoview/README.md.",
                        "Experimental. Sends the picture to the StereoView app on an iPhone in a phone VR viewer (Cardboard style), connected by the USB cable; in \"First person\" your head turns the view. Use with 3D \"Side by side\" and \"Match at screen resolution\"; turns \"Low latency\" on by itself when \"In-between frames\" is off. Menus and movies arrive flat, as a screen in front of you. Instructions: stereoview/README.md."),
                choices: [Choice(value: "", label: L("Spento", "Off")), Choice(value: "1", label: L("Acceso", "On"))],
                fallback: ""),
        Setting(key: "PES6_HEADLOOK", title: L("Sguardo con la testa (visore)", "Head-look (viewer)"),
                note: L("Con il visore iPhone in «Prima persona». «Comodo» = lo sguardo segue il corpo del giocatore e la testa lo sposta solo un po' (metà del movimento, al massimo 45°, i piccoli movimenti ignorati): più facile capire dove vai. «Libero» = la testa gira lo sguardo quanto lei. «Spento» = la testa non conta. Doppio tocco sul telefono = ricentra. Regolazioni in settings.txt: PES6_HEADLOOK_GAIN, _DEADZONE, _MAX, _PITCH, _RECENTER.",
                        "With the iPhone viewer in \"First person\". \"Comfortable\" = the view follows the player's body and your head moves it only a little (half the movement, at most 45°, small movements ignored): easier to tell where you are going. \"Free\" = your head turns the view as much as it turns. \"Off\" = the head is ignored. Double tap on the phone = recentre. Tuning in settings.txt: PES6_HEADLOOK_GAIN, _DEADZONE, _MAX, _PITCH, _RECENTER."),
                choices: [Choice(value: "", label: L("Comodo", "Comfortable")), Choice(value: "free", label: L("Libero", "Free")), Choice(value: "off", label: L("Spento", "Off"))],
                fallback: ""),
        Setting(key: "PES6_CAM_MENU", title: L("Nostre telecamere nel menu del gioco", "Our cameras in the game's menu"),
                note: L("Aggiunge «Super wide», «Close behind» e «First person» alla voce Camera Type del menu di pausa, fra Wide e Bird's-eye. La scelta resta in pes6_camera.txt accanto alla memory card; il salvataggio del gioco vede «Normal Long».",
                        "Adds \"Super wide\", \"Close behind\" and \"First person\" to the pause menu's Camera Type, between Wide and Bird's-eye. The choice is kept in pes6_camera.txt next to the memory card; the game's save sees \"Normal Long\"."),
                choices: [Choice(value: "", label: L("Sì", "On")), Choice(value: "0", label: L("No", "Off"))],
                fallback: ""),
    ]),
    Section(title: L("Prestazioni", "Performance"), symbol: "speedometer", settings: [
        Setting(key: "PS2X_VU1_THREAD", title: L("VU1 su un secondo thread", "VU1 on a second thread"),
                note: L("Unità vettoriale VU1 e grafica su un thread a parte (risultato identico; predefinito). In partita raddoppia circa le immagini al secondo; disattiva se noti problemi.",
                        "Runs the VU1 vector unit and graphics on a thread of their own (identical result; default). In a match it roughly doubles the frame rate; turn off if you see problems."),
                choices: [Choice(value: "1", label: L("Sì", "On")), Choice(value: "0", label: L("No", "Off"))],
                fallback: "1"),
        Setting(key: "PES6_NATIVE", title: L("Rendering nativo (giocatori, palla, ombre)", "Native rendering (players, ball, shadows)"),
                note: L("Giocatori, palla, ombre, campo e stadio calcolati direttamente dal Mac invece che dall'unità vettoriale VU1 emulata: stesse immagini bit per bit (verificato vertice per vertice e immagine per immagine), molto meno lavoro in partita. «No» = tutto emulato come prima.",
                        "Players, ball, shadows, pitch and stadium computed directly by the Mac instead of the emulated VU1 vector unit: the same pictures bit for bit (checked vertex by vertex and picture by picture), much less work in a match. \"Off\" = everything emulated as before."),
                choices: [Choice(value: "all", label: L("Sì", "On")), Choice(value: "off", label: L("No", "Off"))],
                fallback: "all"),
        Setting(key: "PES6_NATIVE_GPU", title: L("Disegno diretto su GPU (più veloce ad alta risoluzione, non identico al bit)", "Direct GPU drawing (faster at high resolution, not bit-identical)"),
                note: L("Con il rendering nativo acceso, giocatori, palla e ombre vengono disegnati dalla GPU del Mac con le sue texture e la sua interpolazione invece che dal renderer esatto: a 2×–4× circa un terzo di lavoro GPU in meno. «Tutti i triangoli» vale anche per i triangoli texturizzati emulati (rete, cartelloni, stadio vicino alla telecamera): nel replay ~15% di lavoro GPU in meno in più. L'immagine è visivamente uguale ma non identica al pixel (≈3–5% dei pixel differisce di poco). Solo con la grafica veloce; «No» = percorso esatto.",
                        "With native rendering on, players, ball and shadows are drawn by the Mac's GPU with its own texturing and interpolation instead of the exact renderer: at 2×–4× about a third less GPU work. \"All triangles\" also covers the emulated textured triangles (net, boards, stadium close to the camera): ~15% less GPU work on top in a replay. The picture looks the same but is not pixel-identical (≈3–5% of pixels differ slightly). Fast graphics only; \"Off\" = the exact path."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Oggetti nativi", "Native objects")),
                          Choice(value: "all", label: L("Tutti i triangoli", "All triangles"))],
                fallback: ""),
        Setting(key: "PES6_RENDERER", title: L("Giocatori ridisegnati (sperimentale)", "Redrawn players (experimental)"),
                note: L("I giocatori e la palla disegnati dal nostro renderer invece che come sulla console: luce calcolata per pixel (stessa luce del gioco), texture filtrate con mipmap anche su prato e stadio (niente sfarfallio in lontananza), e con «+ antialiasing» i contorni di giocatori e ombre senza scalette (4× MSAA). «Tutta la scena» mette anche prato, stadio e pubblico nel passaggio con antialiasing e conserva la grana dell'erba da vicino. Il resto dell'immagine non cambia. Accende da solo il disegno diretto su GPU. Costo piccolo (pochi % in più).",
                        "Players and ball drawn by our renderer instead of as on the console: light computed per pixel (the game's own light), mipmapped filtered textures also on the pitch and stadium (no shimmering in the distance), and with \"+ anti-aliasing\" player and shadow edges without jaggies (4× MSAA). \"Whole scene\" also puts the pitch, stadium and crowd in the anti-aliased pass and keeps the grass grain up close. The rest of the picture is unchanged. Turns direct GPU drawing on by itself. Small cost (a few % more)."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "own:players:stadium", label: L("Sì", "On")),
                          Choice(value: "own:players:msaa:shadows:stadium", label: L("Sì + antialiasing", "On + anti-aliasing")),
                          Choice(value: "own:players:msaa:scene:grain", label: L("Tutta la scena + antialiasing", "Whole scene + anti-aliasing"))],
                fallback: ""),
        Setting(key: "PES6_PRESENT_FRAME", title: L("Immagine a 32 bit, senza filtro antisfarfallio (sperimentale)", "32-bit picture, no flicker filter (experimental)"),
                note: L("In partita il gioco copia ogni immagine in un buffer a 16 bit e la PS2 la mostra mescolata con sé stessa una riga più in basso (filtro antisfarfallio): colori a scalini e immagine un po' sfocata in verticale. Con questa opzione si mostra direttamente l'immagine a 32 bit, nitida. Vale con «Immagini intermedie» o «Bassa latenza» accese.",
                        "In the match the game copies each picture into a 16-bit buffer and the PS2 shows it blended with itself one line lower (flicker filter): banded colours and a slightly blurred picture vertically. With this option the 32-bit picture is shown directly, sharp. Works with \"In-between frames\" or \"Low latency\" on."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_FINAL", title: L("HUD alla risoluzione dello schermo (sperimentale)", "HUD at screen resolution (experimental)"),
                note: L("In partita orologio, punteggio, radar e nomi sono disegnati da noi alla risoluzione della finestra, sopra l'immagine del gioco, che è ingrandita con un filtro bicubico più nitido. Con un texture pack HUD (PES6_TEX_REPLACE) il testo è nitido anche a 4K. Vale con «Immagini intermedie» o «Bassa latenza» accese.",
                        "In the match the clock, score, radar and names are drawn by us at the window's resolution, over the game picture, which is enlarged with a sharper bicubic filter. With a HUD texture pack (PES6_TEX_REPLACE) the text is sharp even at 4K. Works with \"In-between frames\" or \"Low latency\" on."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_OWN_TARGET", title: L("Partita alla risoluzione dello schermo (sperimentale)", "Match at screen resolution (experimental)"),
                note: L("In partita la scena è disegnata direttamente alla risoluzione della finestra (fino a 1440 righe) con antialiasing, non più nei buffer della PS2. Le immagini con effetti che non sappiamo ancora rifare (riflessi delle luci) restano come prima. Richiede «Giocatori ridisegnati: tutta la scena», «HUD alla risoluzione dello schermo» e «Immagini intermedie» o «Bassa latenza». Costa qualche ms di GPU per immagine.",
                        "In the match the scene is drawn directly at the window's resolution (up to 1440 lines) with anti-aliasing, no longer in the PS2's buffers. Pictures with effects we cannot redo yet (light glares) stay as before. Needs \"Redrawn players: whole scene\", \"HUD at screen resolution\" and \"In-between frames\" or \"Low latency\". Costs a few ms of GPU per picture."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_WIDE", title: L("Partita larga (sperimentale)", "Widescreen match (experimental)"),
                note: L("Allarga la visuale ai lati del campo. Richiede «Partita alla risoluzione dello schermo». I menu originali restano in 4:3. Premi ⌘F o F11 per entrare e uscire dallo schermo intero.",
                        "See more of the pitch on both sides. Requires \"Match at screen resolution\". Original menus stay in 4:3. Press ⌘F or F11 to enter or exit full screen."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_WIDE_ASPECT", title: L("Formato della partita larga", "Wide match format"),
                note: L("La finestra si apre nel formato scelto. «Schermo» usa le proporzioni dello schermo principale all'avvio. Se ridimensioni la finestra, le bande nere mantengono le proporzioni della partita.",
                        "The window opens in the selected format. \"Screen\" uses the main display’s aspect ratio at startup. Black bars preserve the match proportions when you resize the window."),
                choices: [Choice(value: "", label: L("16:9", "16:9")), Choice(value: "16:10", label: L("16:10", "16:10")), Choice(value: "auto", label: L("Schermo", "Screen"))],
                fallback: ""),
        Setting(key: "PES6_OT_MAXH", title: L("Risoluzione della partita", "Match resolution"),
                note: L("Con «Partita alla risoluzione dello schermo»: il numero massimo di righe della scena (poi scalata alla finestra). 1080 costa circa la metà della GPU di 1440: più immagini intermedie su un Mac meno potente o su uno schermo grande.",
                        "With \"Match at screen resolution\": the scene's maximum number of lines (then scaled to the window). 1080 costs about half the GPU time of 1440: more in-between frames on a slower Mac or a large screen."),
                choices: [Choice(value: "", label: L("1440 righe", "1440 lines")), Choice(value: "1080", label: L("1080 righe", "1080 lines"))],
                fallback: ""),
        Setting(key: "PES6_OT_MSAA", title: L("Antialiasing della partita", "Match anti-aliasing"),
                note: L("Con «Giocatori ridisegnati: tutta la scena»: campioni per pixel della scena. 2× costa meno GPU di 4×, con bordi un po' meno lisci.",
                        "With \"Redrawn players: whole scene\": samples per pixel of the scene. 2x costs less GPU than 4x, with slightly less smooth edges."),
                choices: [Choice(value: "", label: L("4×", "4x")), Choice(value: "2", label: L("2×", "2x"))],
                fallback: ""),
        Setting(key: "PES6_INTERP_NOBACK", title: L("Immagini intermedie: mai indietro", "In-between frames: never back"),
                note: L("Sperimentale. Quando la GPU non fa in tempo a disegnare un'immagine intermedia, invece di mostrare l'immagine più nuova del gioco (un tick avanti) e poi tornare indietro con la successiva intermedia, tiene l'immagine sullo schermo: niente avanti-e-indietro (sfarfallio sui bordi ad alto contrasto come cartelloni e spalti), ma meno immagini nuove al secondo quando la GPU è al limite.",
                        "Experimental. When the GPU has no time for an in-between frame, instead of showing the game's newest picture (a tick ahead) and then going back with the next in-between frame, the picture stays on screen: no back-and-forth (flicker on high-contrast edges such as boards and stands), but fewer new pictures per second when the GPU is at its limit."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_FLIGHTREC", title: L("Registratore dei difetti (F9)", "Glitch recorder (F9)"),
                note: L("Tiene in memoria le ultime ~3 s di immagini mostrate; F9 le salva (60 PNG a mezza risoluzione, con un estratto del log) in work/native/flightrec del progetto, o in ~/Library/Logs/PES6 Recomp/flightrec. Costa circa 200 MB di memoria della GPU.",
                        "Keeps the last ~3 s of pictures shown in memory; F9 saves them (60 PNG at half size, with an excerpt of the log) to the project's work/native/flightrec, or to ~/Library/Logs/PES6 Recomp/flightrec. Uses about 200 MB of GPU memory."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_LOWLAT", title: L("Bassa latenza", "Low latency"),
                note: L("Ogni immagine del gioco va sullo schermo appena è disegnata, alla frequenza dello schermo, invece di aspettare il ciclo a 60 Hz della finestra: circa 12 ms dall'immagine disegnata allo schermo invece di circa 35. Con «Immagini intermedie» acceso vale quella (più fluida, circa 9 ms di ritardo in più).",
                        "Each game picture goes to the screen as soon as it is drawn, at the screen's refresh rate, instead of waiting for the window's 60 Hz loop: about 12 ms from the drawn picture to the screen instead of about 35. With \"In-between frames\" on, that one applies (smoother, about 9 ms more delay)."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_INTERP", title: L("Immagini intermedie", "In-between frames"),
                note: L("Interpola giocatori, palla e telecamera alla frequenza dello schermo. Utile per giocare a 50 Hz su uno schermo a 60 Hz. A 60 Hz nativi sullo stesso schermo consigliamo di lasciarla spenta. Ha precedenza su «Bassa latenza» e può sospendersi se la GPU è sovraccarica.",
                        "Interpolates players, ball and camera at the display refresh rate. Useful for 50 Hz play on a 60 Hz screen. Leave it off for native 60 Hz on that screen. Takes priority over Low latency and can pause under GPU load."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PS2X_VU1_MODE", title: L("VU1 veloce", "Fast VU1"),
                note: L("Stesso risultato bit per bit dell'emulazione accurata (cicli compresi, verificato programma per programma), ~30% di tempo VU1 in meno. «Accurata» = il vecchio percorso.",
                        "The same result bit for bit as the accurate emulation (cycles included, checked program by program), ~30% less VU1 time. \"Accurate\" = the old path."),
                choices: [Choice(value: "fast", label: L("Veloce", "Fast")), Choice(value: "accurate", label: L("Accurata", "Accurate"))],
                fallback: "fast"),
    ]),
    Section(title: L("Profilo Turbo", "Turbo profile"), symbol: "bolt.fill", settings: turboSettings),
    Section(title: "Audio", symbol: "speaker.wave.2", settings: [
        Setting(key: "PS2X_AUDIO", title: L("Suono", "Sound"),
                note: L("Spento = nessuna emulazione del chip audio (un po' meno lavoro per il Mac).",
                        "Off = no sound chip emulation at all (a little less work for the Mac)."),
                choices: [Choice(value: "", label: L("Acceso", "On")), Choice(value: "0", label: L("Spento", "Off"))],
                fallback: ""),
        Setting(key: "PS2X_AUDIO_VOLUME", title: L("Volume", "Volume"),
                note: L("Volume del gioco, indipendente da quello del Mac.", "The game's volume, separate from the Mac's."),
                choices: [Choice(value: "0.25", label: "25%"), Choice(value: "0.5", label: "50%"),
                          Choice(value: "0.75", label: "75%"), Choice(value: "", label: "100%")],
                fallback: ""),
    ]),
    Section(title: L("Avvio", "Start-up"), symbol: "forward.end", settings: [
        Setting(key: "PES6_LOAD_TURBO", title: L("Caricamenti veloci", "Fast loading"),
                note: L("Durante l'avvio (memory card, loghi) e il caricamento prima della partita il gioco gira molte volte più veloce, con l'audio muto: dall'avvio al titolo circa 4 s invece di 18, il caricamento della partita circa 1,3 s invece di 5. Menu e partita restano normali.",
                        "During start-up (memory card, logos) and the loading before the match the game runs many times faster, with the sound muted: start-up to the title in about 4 s instead of 18, the match loading in about 1.3 s instead of 5. Menus and the match stay normal."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_SKIP_INTRO", title: L("Salta l'introduzione", "Skip the intro"),
                note: L("Risponde da solo alla finestra PAL 50/60 Hz con «Start Game» alla frequenza selezionata e accorcia i loghi KONAMI e JFA. «Fino al menu» preme anche il tasto nella schermata del titolo. Il caricamento della memory card resta.",
                        "Answers the PAL 50/60 Hz dialog with \"Start Game\" at the selected rate by itself and cuts the KONAMI and JFA logos short. \"To the menu\" also presses the button on the title screen. The memory card loading stays."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Fino al titolo", "To the title")),
                          Choice(value: "title", label: L("Fino al menu", "To the menu"))],
                fallback: ""),
    ]),
    Section(title: L("Controlli", "Controls"), symbol: "gamecontroller", settings: [
        Setting(key: "PES6_LOCK", title: L("Controlla un solo giocatore", "Control one player only"),
                note: L("Il controller 1 guida sempre lo stesso giocatore della tua squadra: quello che batte il calcio d'inizio (di solito un attaccante), per tutta la partita. Niente cambio automatico né con L1. Su rimesse, angoli e punizioni batti tu se il gioco ti dà il battitore, poi torni al tuo giocatore. Consigliato con la «Prima persona»: la telecamera resta sul tuo giocatore (senza, la vista salta a ogni cambio di giocatore).",
                        "Controller 1 always drives the same player of your team: the one who takes the kick-off (usually a striker), for the whole match. No automatic switching, no L1 switching. On throw-ins, corners and free kicks you take the kick when the game gives you the taker, then you go back to your player. Recommended with \"First person\": the camera stays on your player (without it, the view jumps at every player switch)."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "0:auto", label: L("Sì", "On"))],
                fallback: ""),
        Setting(key: "PES6_CAM_STICK", title: L("Levetta con le telecamere vicine", "Stick with the close cameras"),
                note: L("«Rispetto a ciò che vedi» = levetta sinistra (e croce o frecce) in su = avanti sullo schermo, a destra = a destra. Il riferimento resta fermo finché tieni la levetta: lasciala e rispingila per riprenderlo dalla vista nuova. Il gioco fa correre in 8 direzioni: «avanti» è la più vicina a dove guardi. In prima persona la levetta destra guarda attorno (fino a 100° ai lati) senza cambiare la corsa e torna al centro lasciandola; dietro il giocatore gira e avvicina la telecamera. Rimesse, angoli e punizioni restano verso la porta avversaria. «Verso la porta avversaria» = su va sempre verso la porta che attacchi.",
                        "\"Relative to what you see\" = left stick (and d-pad or arrow keys) up = forward on the screen, right = right. The frame stays put while you hold the stick: let go and push again to take it from the new view. The game runs players in 8 directions: \"forward\" is the one nearest to where you look. In first person the right stick looks around (up to 100° to the sides) without changing the run, and springs back when released; behind the player it turns and zooms the camera. Throw-ins, corners and free kicks stay towards the opponents' goal. \"Towards the opponents' goal\" = up always goes towards the goal you attack."),
                choices: [Choice(value: "", label: L("Rispetto a ciò che vedi", "Relative to what you see")), Choice(value: "goal", label: L("Verso la porta avversaria", "Towards the opponents' goal"))],
                fallback: ""),
        Setting(key: "PES6_AIAPI_VS", title: L("AI avversaria", "Opponent AI"),
                note: L("«Nostra (basic)» = la squadra senza un giocatore umano (la CPU) è guidata dalla nostra AI invece che da quella del gioco: tutti e 11, portiere e calci piazzati compresi. Tiene la forma, pressa, marca, passa sulle linee libere, tira quando vede la porta. Sperimentale: è più facile da battere dell'AI originale; il portiere si tuffa ma in modo semplice. La tua squadra resta come prima.",
                        "\"Ours (basic)\" = the team without a human player (the CPU) is driven by our AI instead of the game's: all 11, keeper and set pieces included. It keeps its shape, presses, marks, passes into free lanes, shoots when it sees the goal. Experimental: easier to beat than the original AI; the keeper dives, but in a simple way. Your team stays as before."),
                choices: [Choice(value: "", label: L("Originale", "Original")), Choice(value: "basic", label: L("Nostra (basic)", "Ours (basic)"))],
                fallback: ""),
        Setting(key: "PS2X_PAD_KEYBOARD", title: L("Tastiera", "Keyboard"),
                note: L("Insieme al controller 1, oppure un controller a sé (il 2: per giocare in due con un solo pad), oppure spenta.",
                        "Together with controller 1, or a controller of its own (number 2: two players with one gamepad), or off."),
                choices: [Choice(value: "shared", label: L("Con il pad 1", "With pad 1")), Choice(value: "2", label: L("Controller 2", "Controller 2")),
                          Choice(value: "off", label: L("Spenta", "Off"))],
                fallback: "shared"),
        Setting(key: "PS2X_MULTITAP", title: "Multitap",
                note: L("Multitap emulati per i giocatori dal 3 all'8. «Nessuno» = solo due controller, come una PS2 senza accessori.",
                        "Emulated multitaps for players 3 to 8. \"None\" = only two controllers, like a PS2 without accessories."),
                choices: [Choice(value: "both", label: L("Porte 1 e 2", "Ports 1 and 2")), Choice(value: "1", label: L("Porta 1", "Port 1")),
                          Choice(value: "2", label: L("Porta 2", "Port 2")), Choice(value: "none", label: L("Nessuno", "None"))],
                fallback: "both"),
        Setting(key: "PS2X_SAVESTATE", title: L("Salvataggio rapido (sperimentale)", "Quick save (experimental)"),
                note: L("F5 salva il punto esatto della partita, F8 ci torna (sul controller 1: Select+L3 salva, Select+R3 carica). Un solo salvataggio, in memoria: si perde chiudendo il gioco. La memory card non torna indietro.",
                        "F5 saves the exact point of the game, F8 goes back to it (on controller 1: Select+L3 saves, Select+R3 loads). One save, in memory: it is lost when the game closes. The memory card does not go back."),
                choices: [Choice(value: "", label: L("No", "Off")), Choice(value: "1", label: L("Sì", "On"))],
                fallback: ""),
    ]),
]

let askKey = "PES6_CONFIG_PANEL"   // PES6_CONFIG_PANEL=0: do not show the panel (Option at start shows it again)
let managedMarker = "# -- settings panel (pes6-config) --"
let presetMarker = "# pes6-config preset = "
let managedKeys = Set(catalogue.flatMap { $0.settings.map(\.key) } + [askKey])

// MARK: - Settings file

struct SettingsFile {
    let url: URL
    var lines: [String]

    init(url: URL, text: String) {
        self.url = url
        lines = text.replacingOccurrences(of: "\r\n", with: "\n").components(separatedBy: "\n")
        if lines.last == "" { lines.removeLast() }
    }

    init(url: URL) {
        self.init(url: url, text: (try? String(contentsOf: url, encoding: .utf8)) ?? "")
    }

    // Same grammar and first-assignment precedence as launcher.sh. Values may contain '='.
    static func key(_ line: String) -> String? {
        guard let eq = line.firstIndex(of: "=") else { return nil }
        let key = String(line[..<eq])
        guard key.range(of: #"^(PS2X|PES6)_[A-Z0-9_]+\z"#, options: .regularExpression) != nil,
              !line.contains("\0") else { return nil }
        return key
    }

    func value(_ key: String) -> String? {
        lines.first { $0.hasPrefix(key + "=") }.map { String($0.dropFirst(key.count + 1)) }
    }

    // Preserve the user's comments, but replace *all* options, even those without a picker.
    func applying(_ preset: SettingsFile) -> SettingsFile {
        var result = self
        result.lines.removeAll { Self.key($0) != nil }
        result.lines += preset.lines.filter { Self.key($0) != nil }
        return result
    }

    func rendered(values: [String: String], ask: Bool, selected: String, asPreset: Bool) -> String {
        var kept = lines.filter { line in
            if let key = Self.key(line) { return !managedKeys.contains(key) }
            return !asPreset && line != managedMarker && !line.hasPrefix(presetMarker)
        }
        if !asPreset {
            while kept.last?.trimmingCharacters(in: .whitespaces).isEmpty == true { kept.removeLast() }
            if !kept.isEmpty { kept.append("") }
            kept.append(managedMarker)
            if !selected.isEmpty { kept.append(presetMarker + selected) }
        }
        for s in catalogue.flatMap(\.settings) {
            if let v = values[s.key], !v.isEmpty { kept.append("\(s.key)=\(v)") }
        }
        if !ask { kept.append("\(askKey)=0") }
        return kept.joined(separator: "\n") + "\n"
    }
}

// MARK: - Presets next to the active settings file (also works with private test directories)

struct PresetStore {
    let directory: URL
    private let fm = FileManager.default

    init(settings: URL) {
        directory = settings.deletingLastPathComponent().appendingPathComponent("presets", isDirectory: true)
    }

    static func valid(_ name: String) -> Bool {
        !name.isEmpty && name == name.trimmingCharacters(in: .whitespacesAndNewlines) &&
        !name.hasPrefix(".") && !name.contains("/") && name.rangeOfCharacter(from: .controlCharacters) == nil &&
        name.utf8.count <= 251
    }

    private func check(_ url: URL, type: FileAttributeType) throws {
        guard try fm.attributesOfItem(atPath: url.path)[.type] as? FileAttributeType == type else {
            throw CocoaError(.fileReadUnsupportedScheme)
        }
    }

    private func url(_ name: String) throws -> URL {
        guard Self.valid(name) else { throw CocoaError(.fileWriteInvalidFileName) }
        try check(directory, type: .typeDirectory)
        return directory.appendingPathComponent(name + ".txt")
    }

    func names() throws -> [String] {
        if !fm.fileExists(atPath: directory.path) { return [] }
        try check(directory, type: .typeDirectory)
        return try fm.contentsOfDirectory(atPath: directory.path).compactMap { file -> String? in
            guard file.hasSuffix(".txt") else { return nil }
            let name = String(file.dropLast(4))
            guard let path = try? url(name), (try? check(path, type: .typeRegular)) != nil else { return nil }
            return name
        }.sorted { $0.localizedStandardCompare($1) == .orderedAscending }
    }

    func read(_ name: String) throws -> SettingsFile {
        let path = try url(name)
        try check(path, type: .typeRegular)
        return SettingsFile(url: path, text: try String(contentsOf: path, encoding: .utf8))
    }

    func write(_ text: String, named name: String, replace: Bool) throws {
        try fm.createDirectory(at: directory, withIntermediateDirectories: true)
        let path = try url(name)
        if replace { try check(path, type: .typeRegular) }
        try Data(text.utf8).write(to: path, options: replace ? .atomic : .withoutOverwriting)
    }

    func delete(_ name: String) throws {
        let path = try url(name)
        try check(path, type: .typeRegular)
        try fm.removeItem(at: path)
    }
}

// MARK: - Model and view

final class Model: ObservableObject {
    @Published var values: [String: String] = [:]
    @Published var dontAsk = false
    @Published var error: String?
    @Published private(set) var names: [String] = []
    @Published private(set) var selected = ""
    var extra: [String: Choice] = [:]   // a value outside the catalogue, shown as is
    let original: SettingsFile
    private var file: SettingsFile
    private let presets: PresetStore
    let profile: SettingsFile?
    let environment = ProcessInfo.processInfo.environment

    init(file: SettingsFile, profile: SettingsFile? = nil) {
        original = file
        self.file = file
        self.profile = profile
        presets = PresetStore(settings: file.url)
        do { names = try presets.names() } catch { self.error = error.localizedDescription }
        // Restore the selection, but keep the edits from the last game until an explicit reload.
        let last = file.lines.first { $0.hasPrefix(presetMarker) }.map { String($0.dropFirst(presetMarker.count)) }
        load(file, name: last.flatMap { names.contains($0) ? $0 : nil } ?? "")
    }

    private func load(_ source: SettingsFile, name: String) {
        file = source
        selected = name
        dontAsk = source.value(askKey) == "0"
        extra.removeAll()
        var loaded: [String: String] = [:]
        for s in catalogue.flatMap(\.settings) {
            let v = source.value(s.key) ?? s.fallback
            if !s.choices.contains(where: { $0.value == v }) { extra[s.key] = Choice(value: v, label: v) }
            loaded[s.key] = v
        }
        values = loaded
    }

    func select(_ name: String) throws {
        let source = name.isEmpty ? original : original.applying(try presets.read(name))
        load(source, name: name)
        error = nil
    }

    func savePreset(_ name: String, replace: Bool = false) throws {
        let text = file.rendered(values: values, ask: !dontAsk, selected: "", asPreset: true)
        try presets.write(text, named: name, replace: replace)
        names = try presets.names()
        selected = name
        error = nil
    }

    func deletePreset() throws {
        try presets.delete(selected)
        selected = ""
        names = try presets.names()
        error = nil
    }

    func resetDefaults() {
        selected = ""
        for s in catalogue.flatMap(\.settings) { values[s.key] = s.fallback }
    }

    func choiceLabel(_ choice: Choice, for setting: Setting) -> String {
        guard choice.value.isEmpty else { return choice.label }
        if setting.key == "PES6_HZ" {
            let hz = environment["PES6_HZ_DEFAULT"] ?? file.value("PES6_HZ_DEFAULT") ?? profile?.value("PES6_HZ_DEFAULT") ?? "50"
            return "\(choice.label) (\(hz) Hz)"
        }
        if turboSettings.contains(where: { $0.key == setting.key }) {
            let v = profile?.value(setting.key) ?? "0"
            let label = setting.choices.first { $0.value == v }?.label ?? v
            return "\(choice.label) (\(label))"
        }
        return choice.label
    }

    func binding(_ key: String) -> Binding<String> {
        Binding(get: { self.values[key] ?? "" }, set: { self.values[key] = $0 })
    }

    func saveSettings() throws {
        let text = file.rendered(values: values, ask: !dontAsk, selected: selected, asPreset: false)
        try FileManager.default.createDirectory(at: file.url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try text.write(to: file.url, atomically: true, encoding: .utf8)
    }

    func play() {
        do {
            try saveSettings()
            exit(0)
        } catch {
            self.error = L("Non riesco a salvare \(file.url.path): \(error.localizedDescription)",
                           "Cannot save \(file.url.path): \(error.localizedDescription)")
        }
    }
}

struct SettingRow: View {
    static let defaultTag = "<default>"
    let setting: Setting
    @ObservedObject var model: Model

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline) {
                Text(setting.title).font(.system(size: 13, weight: .semibold))
                Spacer(minLength: 12)
                picker
            }
            Text(setting.note)
                .font(.system(size: 11))
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if let env = model.environment[setting.key] {
                Label(L("Impostata nel terminale (\(setting.key)=\(env)): quel valore ha la precedenza.",
                        "Set in the terminal (\(setting.key)=\(env)): that value wins."),
                      systemImage: "exclamationmark.triangle.fill")
                    .font(.system(size: 11))
                    .foregroundStyle(.orange)
            }
        }
        .padding(.vertical, 8)
    }

    // many or long choices would make a segmented control wider than the window: use a pop-up menu
    @ViewBuilder var picker: some View {
        // an empty tag ("" = the game's default) confuses the pop-up menu style (it showed and saved another choice):
        // the picker works on a non-empty stand-in for it
        let b = model.binding(setting.key)
        let sel = Binding<String>(get: { b.wrappedValue.isEmpty ? Self.defaultTag : b.wrappedValue },
                                  set: { b.wrappedValue = $0 == Self.defaultTag ? "" : $0 })
        let p = Picker("", selection: sel) {
            ForEach(setting.choices + (model.extra[setting.key].map { [$0] } ?? []), id: \.self) { c in
                Text(model.choiceLabel(c, for: setting)).tag(c.value.isEmpty ? Self.defaultTag : c.value)
            }
        }
        .labelsHidden()
        let total = setting.choices.reduce(0) { $0 + model.choiceLabel($1, for: setting).count }
        if model.extra[setting.key] != nil || setting.choices.count > 3 || total > 26 {
            p.pickerStyle(.menu).frame(width: 200)
        } else {
            p.pickerStyle(.segmented).fixedSize()
        }
    }
}

struct SavePresetView: View {
    @ObservedObject var model: Model
    @Environment(\.dismiss) private var dismiss
    @FocusState private var focused: Bool
    @State private var input = ""
    @State private var confirmReplace = false
    @State private var error: String?
    private var name: String { input.trimmingCharacters(in: .whitespacesAndNewlines) }

    private func save(replace: Bool) {
        do {
            try model.savePreset(name, replace: replace)
            dismiss()
        } catch CocoaError.fileWriteFileExists where !replace {
            confirmReplace = true
        } catch {
            self.error = error.localizedDescription
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(L("Salva come preset", "Save as preset")).font(.headline)
            TextField(L("Nome del preset", "Preset name"), text: $input)
                .focused($focused)
                .onAppear { focused = true }
            if !input.isEmpty && !PresetStore.valid(name) {
                Text(L("Scegli un nome breve, senza / e senza punto iniziale.",
                       "Choose a short name without / or a leading dot.")).foregroundStyle(.secondary)
            }
            if let error { Text(error).foregroundStyle(.red) }
            HStack {
                Spacer()
                Button(L("Annulla", "Cancel")) { dismiss() }.keyboardShortcut(.cancelAction)
                Button(L("Salva", "Save")) { save(replace: false) }
                    .disabled(!PresetStore.valid(name))
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(22).frame(width: 380)
        .alert(L("Sostituire «\(name)»?", "Replace “\(name)”?"), isPresented: $confirmReplace) {
            Button(L("Annulla", "Cancel"), role: .cancel) {}
            Button(L("Sostituisci", "Replace"), role: .destructive) { save(replace: true) }
        }
    }
}

struct PresetBar: View {
    @ObservedObject var model: Model
    @State private var saving = false
    @State private var deleting = false

    private func select(_ name: String) {
        do { try model.select(name) } catch { model.error = error.localizedDescription }
    }

    var body: some View {
        HStack(spacing: 10) {
            // "/" is not a valid filename. An empty tag is unreliable with a macOS pop-up.
            Picker("Preset", selection: Binding(
                get: { model.selected.isEmpty ? "/" : model.selected },
                set: { select($0 == "/" ? "" : $0) }
            )) {
                Text(L("Impostazioni iniziali", "Settings at launch")).tag("/")
                if !model.names.isEmpty { Divider() }
                ForEach(model.names, id: \.self) { name in Text(verbatim: name).tag(name) }
            }
            .pickerStyle(.menu).lineLimit(1).truncationMode(.middle)
            Button { select(model.selected) } label: {
                Label(L("Ricarica", "Reload"), systemImage: "arrow.clockwise").labelStyle(.iconOnly)
            }
            .help(L("Ricarica i valori salvati", "Reload saved values"))
            Button(L("Salva come preset…", "Save as preset…")) { saving = true }
                .sheet(isPresented: $saving) { SavePresetView(model: model) }
            Button { deleting = true } label: {
                Label(L("Elimina preset…", "Delete preset…"), systemImage: "trash").labelStyle(.iconOnly)
            }
            .help(L("Elimina preset…", "Delete preset…"))
            .disabled(model.selected.isEmpty)
            .alert(L("Eliminare «\(model.selected)»?", "Delete “\(model.selected)”?"), isPresented: $deleting) {
                Button(L("Annulla", "Cancel"), role: .cancel) {}
                Button(L("Elimina", "Delete"), role: .destructive) {
                    do { try model.deletePreset() } catch { model.error = error.localizedDescription }
                }
            }
        }
        .padding(.horizontal, 22).padding(.bottom, 14)
    }
}

struct PanelView: View {
    @ObservedObject var model: Model

    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 14) {
                ZStack {
                    RoundedRectangle(cornerRadius: 12)
                        .fill(LinearGradient(colors: [Color(red: 0.13, green: 0.55, blue: 0.27), Color(red: 0.05, green: 0.35, blue: 0.17)],
                                             startPoint: .top, endPoint: .bottom))
                    Image(systemName: "soccerball").font(.system(size: 28, weight: .medium)).foregroundStyle(.white)
                }
                .frame(width: 52, height: 52)
                VStack(alignment: .leading, spacing: 2) {
                    Text("PES 6").font(.system(size: 22, weight: .bold))
                    Text(L("Impostazioni prima di giocare", "Settings before you play"))
                        .font(.system(size: 13)).foregroundStyle(.secondary)
                }
                Spacer()
            }
            .padding(.horizontal, 22).padding(.top, 18).padding(.bottom, 12)

            PresetBar(model: model)
            Divider()

            ScrollView {
                VStack(alignment: .leading, spacing: 14) {
                    ForEach(catalogue) { section in
                        VStack(alignment: .leading, spacing: 0) {
                            Label(section.title.uppercased(), systemImage: section.symbol)
                                .font(.system(size: 11, weight: .bold))
                                .foregroundStyle(.secondary)
                                .padding(.bottom, 4)
                            VStack(alignment: .leading, spacing: 0) {
                                ForEach(Array(section.settings.enumerated()), id: \.element.id) { i, s in
                                    if i > 0 { Divider() }
                                    SettingRow(setting: s, model: model)
                                }
                            }
                            .padding(.horizontal, 14).padding(.vertical, 4)
                            .background(RoundedRectangle(cornerRadius: 10).fill(Color(nsColor: .controlBackgroundColor)))
                            .overlay(RoundedRectangle(cornerRadius: 10).strokeBorder(Color(nsColor: .separatorColor)))
                        }
                    }
                }
                .padding(.horizontal, 22).padding(.vertical, 16)
            }

            Divider()

            VStack(alignment: .leading, spacing: 10) {
                if let err = model.error {
                    Text(err).font(.system(size: 11)).foregroundStyle(.red)
                }
                Toggle(isOn: $model.dontAsk) {
                    Text(L("Ricorda e non chiedere più (tieni premuto ⌥ Option all'avvio per riaprire il pannello)",
                           "Remember and don't ask again (hold ⌥ Option at start to open this panel again)"))
                        .font(.system(size: 12))
                }
                .toggleStyle(.checkbox)
                HStack {
                    Button(L("Valori predefiniti", "Defaults")) { model.resetDefaults() }
                    Spacer()
                    Button(L("Esci", "Quit")) { exit(1) }
                        .keyboardShortcut(.cancelAction)
                    Button {
                        model.play()
                    } label: {
                        Label(L("Gioca", "Play"), systemImage: "play.fill").padding(.horizontal, 10)
                    }
                    .keyboardShortcut(.defaultAction)
                    .buttonStyle(.borderedProminent)
                    .controlSize(.large)
                }
            }
            .padding(.horizontal, 22).padding(.vertical, 14)
        }
        .frame(width: 720, height: min(820, (NSScreen.main?.visibleFrame.height ?? 860) - 40))
    }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    let model: Model
    let snapshot: String?
    var window: NSWindow!

    init(model: Model, snapshot: String?) {
        self.model = model
        self.snapshot = snapshot
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        let host = NSHostingView(rootView: PanelView(model: model))
        window = NSWindow(contentRect: NSRect(origin: .zero, size: host.fittingSize),
                          styleMask: [.titled, .closable], backing: .buffered, defer: false)
        window.title = L("PES 6 — Impostazioni", "PES 6 — Settings")
        window.contentView = host
        window.delegate = self
        window.center()
        window.makeKeyAndOrderFront(nil)
        window.orderFrontRegardless()   // visible even when macOS does not let a terminal-started program take focus
        NSApp.activate()

        if let path = snapshot {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) {
                // screencapture of this window (needs Screen Recording permission for the terminal)
                let p = Process()
                p.executableURL = URL(fileURLWithPath: "/usr/sbin/screencapture")
                p.arguments = ["-x", "-o", "-l\(self.window.windowNumber)", path]
                try? p.run()
                p.waitUntilExit()
                exit(p.terminationStatus == 0 ? 0 : 2)
            }
        }
    }

    func windowWillClose(_ notification: Notification) { exit(1) }
}

#if !PANEL_TESTS
@main
struct Main {
    static func main() {
        var settingsPath: String?
        var profile: SettingsFile?
        var force = false
        var snapshot: String?
        var saveOnly = false
        var args = CommandLine.arguments.dropFirst().makeIterator()
        while let a = args.next() {
            switch a {
            case "--settings": settingsPath = args.next()
            case "--profile":
                guard let path = args.next() else { exit(2) }
                profile = SettingsFile(url: URL(fileURLWithPath: path))
            case "--force": force = true
            case "--save": saveOnly = true
            case "--snapshot": snapshot = args.next(); force = true
            default:
                FileHandle.standardError.write("usage: pes6-config --settings <file> [--profile <file>] [--force] [--snapshot <png>] [--save]\n".data(using: .utf8)!)
                exit(2)
            }
        }
        guard let settingsPath else { exit(2) }
        let file = SettingsFile(url: URL(fileURLWithPath: settingsPath))
        if let lang = ProcessInfo.processInfo.environment["PES6_LANG"] ?? file.value("PES6_LANG"), !lang.isEmpty {
            italian = !lang.hasPrefix("en")
        } else {
            let first = Locale.preferredLanguages.first { $0.hasPrefix("it") || $0.hasPrefix("en") }
            italian = first.map { $0.hasPrefix("it") } ?? true
        }

        if saveOnly {   // no window: rewrite the file with its own values (tests, scripts)
            let m = Model(file: file, profile: profile)
            do { try m.saveSettings(); exit(0) } catch { exit(2) }
        }
        let optionHeld = CGEventSource.flagsState(.combinedSessionState).contains(.maskAlternate)
        let skip = file.value(askKey) == "0" || ProcessInfo.processInfo.environment[askKey] == "0"
        if !force && skip && !optionHeld { exit(0) }

        let app = NSApplication.shared
        app.setActivationPolicy(.regular)
        let delegate = AppDelegate(model: Model(file: file, profile: profile), snapshot: snapshot)
        app.delegate = delegate
        app.run()
    }
}
#endif
