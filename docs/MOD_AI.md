# Un'AI alternativa ("mod AI"): dove siamo, dove agganciarla, cosa manca

Risposta alla domanda "quanto manca per mettere le mani sull'AI e avere un'AI alternativa" (4/12). Base:
`docs/GAME_AI.md`, `docs/GAME_PLAYERS.md` §1-§9, `docs/GAME_BALL.md`, `docs/REWRITE.md` §24-§27,
`docs/ELEVEN_HUMANS.md`, `docs/NATIVE_ROADMAP.md` §4, `ext/pes6decomp`. Prototipo: `recomp/game/mod_ai.h`,
`recomp/game/mod_ai.cpp` (**non** nella build normale, §5). [F] = misurato/verificato, [I] = dedotto dal codice,
[?] = aperto. (Doc in italiano su richiesta esplicita del brief.)

**Seguito (5/12): `docs/AI_API.md`** — il confine fra decidere ed eseguire misurato su una partita intera, un'API vera
(`Observation`/`Intent`/`Policy`, `PES6_AIAPI`) con l'AI del gioco come policy di riferimento (`[statehash]` identico) e
una policy alternativa che muove tutti gli 11. Il pad virtuale qui sotto resta un prototipo.

**In breve.** Un'AI alternativa che gioca *attraverso un pad virtuale* è fattibile **subito**: il prototipo di questa
sessione guida un giocatore con una policy C++ banale in una partita headless deterministica (§5). Sostituire
*l'intelligenza* del gioco dentro l'AI originale (decisioni, posizionamento, tattica) invece **non** è vicino: abbiamo
riscritto lo *smistatore* e la *macchina a stati*, bit per bit, ma come trascrizione registro per registro; i ~45
comportamenti, la scelta della decisione e il posizionamento (~70 KB di codice MIPS) non sono ancora capiti (§1, §3).

## 1. Come decide oggi la CPU (strati)

```
0x271BA0 tick di partita
 └ 0xAD0A20 Pes6Players_ControlTick                         [riscritta, players]
    ├ 0x989920, 0xBBB260, 0x973CA0, 0x973EC0, 0x96B4A0       preparazione per squadra/giocatore  [?: non lette]
    └ per giocatore attivo: 0xACFAB0 Pes6Player_ActionTick    [riscritta, actions]
        ├ 0xAD0720 chi lo guida → +0x47 (pad 0-7 / 8 CPU), modo 0..15     [riscritta, players]
        │   modi 1..8: 0x99E470 i comandi del pad → INTENTO              [riscritta, players]
        │   modi 9/10: 0x96F290 l'AI → INTENTO                           [riscritta (smistatore), ai]
        │   modo 0:    0x983130 sceglie pad/AI/palla ferma per il battitore di una ripresa
        ├ gestore della classe d'azione +0x16 (66 funzioni, 0x97DF20 = palla al piede)   [non riscritti]
        │   └ primitive del movimento 0x9B3480/0x9B32D0/0x9B3220/0xB00970/0xA70990     [riscritte, motion]
        └ 10 conti alla rovescia
```

| Strato | Dove | Stato | Legge | Scrive |
|---|---|---|---|---|
| Tattica di squadra / formazione | non localizzata; candidati: `0x989920`, `0xBBB260`, `0x973CA0` (chiamate per tick da `0xAD0A20`), flag di squadra `0x591E67+team`, dati di formazione dal menu | [?] | — | — |
| Posizionamento (dove stare) | `0x912D50` / `0x912530` (2 KB ciascuna), uno su n giocatori per tick (`0x5926F2`, `0x591DC4`) | non letto | posizioni, palla, squadra [I] | punto `0xCB531C`/`0xCB5320` → +0x74/+0x78 del giocatore [I] |
| Scelta della decisione | `0xC6A440` (1,3 KB), solo con palla al piede (classe 7) e decisione 0; `0xC23AA0` può prendere il controllo | non letto | [?] | +0x1DD (0..55) |
| Comportamenti | tabella `0xCA9DF0`, 56 voci → ~45 funzioni `0xC5FEF0..0xC69BB0`, `0x98B050..0x98E4F0` (~60 KB) | non letti (pes6decomp: 6 su 45 al 100%, tutte < 160 byte) | stato del giocatore, palla, compagni [I] | +0x1DD/+0x1DE, comandi +0xB0/+0xB4, +0x74/+0x78, canali `0x9143D0` |
| Palle ferme CPU | `0x953400` (preparazione), `0x944A50` (esecuzione), ~3,6 KB ciascuna | non lette | | |
| Smistatore AI | `0x96F290` `Pes6Ai_PlayerTick` | **riscritto** [F, `REWRITE.md` §26] | | |
| Intento (contratto comune umano/CPU) | campi del `MatchPlayer` `0x58E5B0 + id·0x240` | mappa parziale [F/I] | | +0xB0/+0xB4/+0xB8 tasti, +0xFC/+0xFE angoli levette (u16), +0x100/+0x101 forza, +0x74/+0x78 punto, +0x1DD/+0x1DE decisione |
| Azioni → movimento | `0xACFAB0` + 66 gestori di classe | macchina riscritta, gestori no | intento | velocità +0x1C, direzione +0x26/+0x28, posizione +0xE0..+0xE8, palla |

Punti chiave:
- **L'AI e il pad convergono sull'intento** (`GAME_PLAYERS.md` §7) [F per il pad, I per l'AI]: tutto quello che viene
  dopo (animazioni, fisica, regole, palla) non sa chi c'è dietro. La CPU però scrive anche campi che il pad non tocca
  (+0x74/+0x78 punto d'arrivo, +0x1DD decisione, i "canali" `0x9143D0`) e i gestori di classe li leggono [I]: la CPU
  ha un "vocabolario" un po' più ricco di un umano (es. "vai a quel punto" invece di "levetta a 37°").
- **"Riscritto" non vuol dire "capito/modificabile".** Le riscritture di fase 4 sono trascrizioni registro per
  registro (ogni riga lascia un registro come l'originale, `game_ai.cpp` intestazione): servono a garantire bit-exact,
  ma per cambiare il comportamento bisogna prima *capire* le funzioni (ruolo dei campi, unità, condizioni). Per lo
  smistatore lo abbiamo fatto (GAME_AI.md §3); per comportamenti, posizionamento e tattica no.
- Modi: un compagno di un umano è modo **9**, una squadra tutta CPU modo **10** (`GAME_PLAYERS.md` §3) [F].

## 2. La giuntura giusta: pad virtuale contro decisioni dentro l'AI

| | A. Pad virtuale per giocatore | B. Intento scritto dopo l'AI | C. Sostituire decisioni/comportamenti in `0x96F290` |
|---|---|---|---|
| Cosa scrive il plug-in | levetta + tasti (come un umano) | +0xB0/+0xFC/+0x100 (e magari +0x74/+0x78) del giocatore | +0x1DD, comportamento proprio al posto della voce di `0xCA9DF0` |
| Cosa resta al gioco | tutto: intento, azioni, animazioni, fisica, regole, cambio giocatore | azioni in poi | quasi tutto, ma il plug-in parla il linguaggio interno della CPU |
| Rischio di rompere il gioco | **nullo** (solo input legittimo) | basso (stessi campi del pad) [I] | medio-alto: stati interni (+0x1DE, canali, contatori) da tenere coerenti |
| Cosa serve sapere | mappatura mondo→levetta (camera), i tasti | la mappa di +0xB0..+0x101 [parziale] | i ~45 comportamenti, `0xC6A440`, i canali: mesi |
| Limiti | solo ciò che un umano può fare; ≤ 8 pad (`ELEVEN_HUMANS.md`); latenza 1 tick; set piece aspettano il pad | ≤ 22 giocatori senza limite di 8; ma i "sempre CPU" (modo 10) rifanno l'intento a ogni tick: va scritto *dopo* `0x96F290` | massima potenza (es. posizionamento senza palla) |
| Stato | **prototipo funzionante** (§5) | progettato (`ELEVEN_HUMANS.md` B2), non provato | non iniziato |

**Raccomandazione [I]:** A come primo passo (subito utile, zero rischio, stessa interfaccia di un umano: un'AI
"giusta" per costruzione), poi B per superare gli 8 pad e guidare tutti e 11 senza cursori (aggancio dopo `0x96F290`
nel modo 9/10, stessa API: il plug-in produce un `PadIntent` e l'host lo traduce in +0xB0/+0xFC/+0x100 come fa
`0x99E470`). C solo per singoli pezzi mirati (es. solo il posizionamento senza palla `0x912D50`, che con A/B non si
esprime bene: un umano non può dire "tieni la linea") dopo averli capiti.

Nota su A con 11 giocatori: la squadra intera via pad virtuali richiede 11 cursori, ne esistono 8
(`ELEVEN_HUMANS.md`); quindi "AI intera di squadra" = A per ≤ 8 giocatori o B per tutti.

## 3. Lacune per un'API pulita

Lettura (snapshot) — prototipo `mod_ai.h::Snapshot`:
- [F] giocatori: id, squadra, attivo, controllore +0x47, classe +0x16, verso d'attacco +0x14, posizione
  +0xE0/+0xE4/+0xE8, velocità +0x1C, direzioni +0x26/+0x28; palla (`*0x3E7574`): posizione, velocità, direzione,
  stato; proprietario `0x591E4C`, ultimo tocco `0x591E57`; ripresa `0x591F24`; gol e orologio (copie HUD
  `0xCCBD04..0xCCBD14`, già scambiate per lato).
- Mancano: [?] **tipo di ripresa** e battitore designato (oltre al byte 0x591F24: la tabella `0xCAB420`, la coppia
  `0x591E4F`); [?] **chi attacca a sinistra** in modo pulito (oggi da +0x14 per giocatore); [?] dati del giocatore
  (ruolo, abilità, stamina, cartellini; info record `0x58DA30 + id·0x80` poco mappato); [?] fuorigioco, falli,
  vantaggio; [?] velocità della palla in 3D (vy +0x30 sì, ma la direzione orizzontale +0x58 è u16); [?] dimensioni del
  campo (porta x = ±13465 [F da `Pes6Ball_Update`], linee laterali [?]); [?] il **tempo di gioco** in tick (oggi copie
  HUD in minuti/secondi).

Scrittura (comando) — prototipo `PadIntent`/`WorldIntent`:
- [F] pad virtuale via `ps2_stubs::setPadOverrideStateFor` (la stessa porta degli script di pad); [F] cursore
  bloccato con `PES6_LOCK`.
- Mancano: [I] mappatura mondo→levetta **analitica** (oggi calibrata in partita, §5: il gioco ruota la levetta del
  quarto di camera `0x59274A`, `GAME_PLAYERS.md` §4); [?] i **tasti per azione** (passaggio, tiro, filtrante, cross,
  scatto, contrasto, pressing) dipendono dalla configurazione tasti (`0x2B9280`, tabella `0xCAA3E0`): il prototipo usa i
  default PES6 (CROSS passaggio, SQUARE tiro, R1 scatto) [I: `shoot_right.txt` tira con SQUARE]; [?] forza del tiro
  (barra = durata della pressione); [?] intento "B" (scrivere +0xB0.. dopo l'AI) per i giocatori senza cursore; [?]
  set piece: oggi il gioco attende il tasto del pad sul battitore (`ELEVEN_HUMANS.md`).

Ponte esterno (Python/socket):
- Il tick di gioco è sincrono; un ponte deve **bloccare** l'EE finché la policy risponde (lockstep, una richiesta per
  tick: snapshot ~1 KB, risposta ~8 byte) per restare deterministico. Con `PS2X_DETERMINISTIC=1` la partita a
  50 tick/s regge ~1 ms di andata/ritorno su socket locale (Unix socket) [I]. Alternativa per l'esperimento veloce:
  modalità asincrona (ultimo comando ricevuto) = non deterministica, solo per giocare.
- Nessuna dipendenza del gioco da cambiare; solo un modulo host nuovo.

Determinismo e `rewrite_check`:
- [F] Con l'interruttore spento il codice del prototipo non è nemmeno registrato (nessun hook): la run è quella di
  sempre. [I] Una policy deterministica (solo funzione dello snapshot e del proprio stato) dà una partita
  riproducibile: il pad è scritto all'ingresso del tick dell'EE, letto da `scePadRead` al poll successivo, come uno
  script di pad con `PS2X_DETERMINISTIC=1`; misurato: due run uguali → `[statehash]` identico su 278 campioni [F, §5].
- `rewrite_check`/`port_check` non toccano il percorso: con l'AI alternativa accesa la partita è **diversa per
  costruzione** (altro input), quindi il confronto non è contro il riferimento ma **run contro run** (stessa policy,
  stesso seed → stesso hash). Le riscritture esistenti restano verificabili con la policy accesa
  (`PES6_REWRITE_VERIFY=players,ai` + `PES6_MODAI`): la verifica confronta originale e riscrittura sullo stesso stato,
  qualunque sia l'input.
- Con B (intento scritto dopo `0x96F290`) e la verifica di `0x96F290`/`0xACFAB0` accesa, l'hook va messo fuori dalla
  funzione verificata (dopo il ritorno), altrimenti finisce nel confronto [I].

## 4. Interruttore del prototipo

`PES6_MODAI=<pad>:<policy>` (pad 0..7 nell'ordine dei controller di PES6, 0 = porta 1 slot A; policy `chase`, unica)
**insieme a** `PES6_REWRITE=modai`; `PES6_MODAI_LOG=<tick>` (traccia ogni n tick, default 25). Con `PES6_LOCK=<pad>:<squadra>:<posto>`
il pad tiene sempre lo stesso giocatore. **Non** in `tools/switches.tsv` né in `docs/SWITCHES.md` (vincolo del brief:
il prototipo non è nella build normale). Perché `PES6_REWRITE=modai`: l'hook si registra nel registro della fase 4
(`rewrite::add`, gruppo `modai`, indirizzo `0xAD0A20`, sempre `Declined` → l'originale gira subito dopo, intatto),
così nessun file esistente cambia; nella versione vera va un `installModAi` nel posto di `installLock`
(`pes6_images.cpp`).

Policy `chase`: in gioco corre verso la palla (con un piccolo anticipo se rotola; R1 oltre ~6 m), con la palla al
piede corre verso la porta avversaria (x = 13465·+0x14, z = 0) e tira (SQUARE per 10 tick) entro ~20 m; nelle riprese
preme CROSS 4 tick ogni 40 (il battitore umano altrimenti aspetta). `PES6_MODAI_SHOOT=<unità>` cambia la distanza di tiro (default 9.000 ≈ 35 m; nel primo binario era fissa a 5.200). Mappatura mondo→levetta: calibrata in partita
(levetta a destra 30 tick, poi in basso 30 tick, spostamento misurato del giocatore → matrice 2×2 invertita), rifatta
se cambia il quarto della camera.

## 5. Prova

Build privata `work/harness-build-modai` [F]: copia APFS dei `.o` di `work/harness-build` (nessun ricompilato), più
`recomp/game/mod_ai.cpp` compilato con gli stessi flag di `game_ai.cpp`, link a `pes6_headless` (e `pes6_headless_v2`
con `PES6_MODAI_SHOOT`); comandi in `work/harness-build-modai/cc_mod.sh`, `link_mod.sh`, `link_v2.sh`. Nessun file
esistente toccato, `work/harness-build/pes6_headless` intatto. Run con `tools/rewrite_run.sh` (script di pad della run
base `mc_to_match_noentrance.txt`: il pad 1 è sulla squadra di casa e in partita resta fermo, le altre 21 sono CPU;
`PES6_LOCK=0:0:10` → il pad tiene il giocatore 10), fino a vb14.000 (~24 minuti di gioco del primo tempo), una run
alla volta.

| Run | Interruttori | Risultato [F] |
|---|---|---|
| `modai1` | `PES6_REWRITE=modai PES6_MODAI=0:chase PES6_LOCK=0:0:10` | 283 s; calibrazione: *levetta a destra → mondo (1,00, 0,00), in basso → (0,05, 1,00)* (camera `0x4000`); 8.897 tick, 8.814 guidati dalla policy; il giocatore 10 è sul pad (`+0x47` = 0) in gioco, 8 (CPU) nelle riprese; **24 tocchi**, 1.149 tick con la palla, distanza media dalla palla 1.927 unità (~7,5 m); 20 cambi giocatore annullati da `PES6_LOCK`; 0 tiri (con la palla non arriva mai entro 20 m: porta sempre a +x, poi lo contrastano) |
| `modai1b` | uguale a `modai1` | **`[statehash]` identico su tutti i 278 campioni** e righe `[modai]` identiche: riproducibile |
| `modai2` | `pes6_headless_v2`, tiro entro 35 m | identica a `modai1` (mai entro 35 m con la palla: nessun ramo diverso) |
| `modai3` | `pes6_headless_v2`, `PES6_MODAI_SHOOT=14000` (tiro da metà campo) | **12 tiri** comandati; es. tick 319: tiro da (−190, −895), la palla parte in aria (stato 1, y −419 → −1.143) verso +x a ~100 unità/tick, classe d'azione del giocatore 10 (tiro) [I]; 16 tocchi; gol 0-1 al tick 7.010 (non nostro); `[statehash]` finale diverso da `modai1` (altro input, atteso) |

Traccia tipica (`modai1`, ogni 50 tick: posizione del giocatore 10, palla, distanza):
```
t=800  02:17 sp=0 self=10 ctl=0 cls=5  pos=(-1407,-3418) ball=(-1261,-28,-3507 st2) d=172 own=10
t=5500 14:30 sp=0 self=10 ctl=0 cls=19 pos=(-7747,-3124) ball=(-7663,-28,-3090 st2) d=90  own=10
t=5650 14:57 sp=0 self=10 ctl=0 cls=19 pos=(-3144,-3091) ball=(-2992,-28,-3093 st2) d=151 own=10   (porta la palla verso +x)
```
Conclusioni [F]: la giuntura "pad virtuale" funziona con il gioco intatto (animazioni, contrasti, regole, riprese e
cambio di camera gestiti dal gioco), è deterministica, costa ~0 (stessi 281-286 s della run). Limiti visti: le 8
direzioni di PES6 (con dz piccolo la levetta "scatta" su destra pura: va dato un angolo voluto, non solo un vettore),
la policy banale perde la palla subito (è la policy, non l'API). [?] Non provato: partita intera, secondo tempo
(cambio di lato: la calibrazione si rifà solo se cambia `0x59274A`), portiere, due pad.

## 6. Stime (giorni-agente)

| Lavoro | Stima | Note |
|---|---|---|
| (a) snapshot + API pad virtuale in C++, ben fatta | **2-3** | il prototipo c'è; mancano: aggancio vero (`installModAi` accanto a `installLock`, interruttore in `switches.tsv`), mappatura analitica mondo→levetta (`0x59274A`, `0x99EDE0`), tabella dei tasti dalla configurazione, tipo di ripresa/battitore, prova di riproducibilità e partita intera; +1-2 per la variante B (intento dopo `0x96F290`, oltre 8 giocatori), che richiede la mappa completa di +0xB0..+0x101 |
| (b) ponte Python/socket | **1-2** | Unix socket, snapshot binario/JSON per tick, modo lockstep (deterministico) e asincrono; esempio Python "chase"; dipende da (a) |
| (c) AI di squadra intera sostituita | **2-3 settimane** per una squadra intera via B con policy proprie per tutti (posizionamento, pressing, passaggi: lavoro di *gameplay AI* più che di reverse); **2-3 mesi** se "sostituire" vuol dire riscrivere/capire l'AI originale (`0xC6A440`, ~45 comportamenti, posizionamento, palle ferme, tattica di squadra non ancora localizzata: ~70 KB di MIPS, solo 6 comportamenti piccoli al 100% in pes6decomp) | la via B non richiede di capire l'originale; la via C sì |

## 7. Aperti

- [?] Dove vive la tattica di squadra (formazione, linea, pressing): da cercare in `0x989920`, `0xBBB260`, `0x973CA0`.
- [?] Cosa scrive la CPU oltre all'intento (confronto di RAM per giocatore, `ELEVEN_HUMANS.md` domande aperte).
- [?] Il portiere sotto pad virtuale (ramo suo in `0xAD0720`), sostituzioni, espulsioni.
- [?] Determinismo con ponte esterno: misurare la latenza del lockstep su una partita intera.
