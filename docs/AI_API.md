# L'API dell'AI: il confine misurato fra "decidere" ed "eseguire" (5/12; portiere e riprese §9-§10; azioni del portiere §13, `basic` §14, nell'app §15, «Come provarla» in fondo)

Obiettivo (brief del capo progetto): un'AI alternativa che controlla **tutti gli 11 giocatori** di una squadra (o entrambe)
attraverso un'API vera, **senza pad virtuale e senza scorciatoie**. Il prototipo col pad (`docs/MOD_AI.md`) resta com'è.
Codice: `recomp/game/ai_api.h` (tipi pubblici), `ai_api.cpp` (aggancio, misura, instradamento), `ai_api_fields.h` (il
confine di `0x96F290`, una riga per campo), `ai_api_keeper_fields.h` / `ai_api_restart_fields.h` (i confini del portiere
e dei battitori, §9-§10), `ai_api_verbs.h` / `ai_api_keeper_verbs.h` / `ai_api_restart_verbs.h` (i verbi),
`ai_api_policy.h` (le policy), `ai_api_trace.h` (solo build privata di traccia).
Strumenti: `tools/ai_fields.py`, `tools/ai_globals.py`. Interruttori: `PES6_AIAPI*` (`docs/SWITCHES.md`).
[F] = misurato, [I] = dedotto (codice statico), [?] = aperto.

## 1. Il metodo

**La giuntura.** Lo strato che decide è la chiamata `0x96F290` (lo smistatore dell'AI con tutto il suo albero di
chiamate: palle ferme della coppia, `0x96B070`, i canali `0x9143D0`, il posizionamento `0x912D50/0x912530`,
`0xC23AA0`, la scelta `0xC6A440`, i ~45 comportamenti) per i giocatori CPU (modi 9/10 e il battitore di una ripresa
con tipo 1/2); per gli umani `0x99E470`. Tutto quello che segue (`0xACFAB0` dopo la chiamata, i gestori di classe, il
movimento, la palla, il cambio giocatore) è esecuzione.

**Misura delle scritture (`PES6_AIAPI=map`).** Ogni chiamata delle funzioni osservate (`PES6_AIAPI_FNS`) è racchiusa
fra due istantanee di **tutta** la RAM dell'EE (32 MB) e dello scratchpad: i byte cambiati sono della chiamata, tranne
la pila sotto lo sp d'ingresso (frame morti, 64 KB di finestra; misurato: al massimo 912 byte). Il gioco non viene
toccato (solo memoria dell'host): la run è quella di riferimento.
- **Fermate a metà.** Una chiamata può fermarsi a un checkpoint (lo scheduler fa girare eventi, IOP, altri thread) e
  riprendere più tardi: a ogni ritorno allo scheduler durante una chiamata osservata la RAM viene fotografata e
  l'entrata della tabella delle funzioni all'etichetta di ripresa viene agganciata (una volta, controllando pc e sp);
  i byte cambiati fra la fermata e la ripresa sono "estranei" e tenuti fuori. La chiamata finisce quando lo scheduler
  smista il suo indirizzo di ritorno con lo sp d'ingresso (anche quella entrata è agganciata). [F: run base, 3.771
  chiamate di `0x96F290`, 254 finite dopo almeno una fermata, 1.228 fermate, 18 byte estranei, 0 conflitti]
- **Chi legge cosa** (`PES6_AIAPI=reads`, build privata di traccia): `ai_api_trace.h` viene incluso a forza
  (`-include`) nel codice generato di `main` e `game.ovl` e ridefinisce le macro `READ*/WRITE*`: ogni accesso nella RAM
  osservata viene contato per istruzione del gioco (`ctx->pc`, che il codice generato imposta prima di ognuna; la
  funzione si ricava dalle tabelle d'ingresso) e per contesto (dentro `0x96F290`, dentro `0x99E470`,
  fuori, durante una fermata). Così il confine si misura anche dal lato delle letture: un campo scritto dall'AI e letto
  fuori dall'AI è **Intent**; letto solo dall'AI è **memoria** dell'AI.

Le run (stessa partita CPU contro CPU intera, `recomp/harness/pad/cpu_vs_cpu_full.txt` fino a vb63.000, ambiente
`base`, build privata `work/harness-build-aiapi`; runner `work/harness-build-aiapi/run.sh`, copia di
`tools/rewrite_run.sh` che rispetta il lock senza prenderlo):

| Run | Cosa | Risultato [F] |
|---|---|---|
| `aiapi_ref_full` | nessun interruttore (riferimento) | 1.257 campioni `[statehash]` |
| `aiapi_map_full2` | `PES6_AIAPI=map`, 10 funzioni osservate (`96f290,99e470,989920,bbb260,973ca0,983130,953400,944a50,9e02f0,983260`) | **`[statehash]` identico al riferimento su tutti i 1.257 campioni** (la misura non tocca il gioco); 62 min |
| `aiapi_reads_full` | build di traccia, `PES6_AIAPI=reads`, contesti `96f290,99e470,983130,9e02f0` | **identico su tutti i 1.257 campioni**; 22 min, 139.897 righe (istruzione, contesto, R/W, dimensione, indirizzo, conteggio) |

## 2. Il confine misurato di `0x96F290`

**167.415 chiamate** nella partita (160.506 intere, 6.909 finite dopo almeno una fermata, 34.535 fermate; 3.896 byte
estranei tenuti fuori; 0 conflitti; pila: al massimo 1.104 byte sotto lo sp d'ingresso). Fasi coperte (byte
`0x591F24` all'ingresso): 0 in gioco 136.849, 1 10.116, 2 859, 5 472, 6 11.147, 7 (calcio d'inizio, gol, fine tempo)
7.972; classi d'azione 37 diverse (7 = 108.385), decisioni 31 diverse (0..55), sempre controllore 8 (CPU). Lo
scratchpad non viene mai scritto.

### 2.1 Il record del giocatore che decide (l'**Intent**)

Classe da chi legge il byte fuori dallo strato che decide (`tools/ai_boundary.py`): "Intent" = letto da codice
d'esecuzione; "memoria" = letto solo da codice di decisione; "solo scritto" = nessun lettore visto nella RAM tracciata.
Tipi dalle istruzioni che leggono (`lbu`/`lh`/`lw`/`lwc1`) [I]. Una riga per campo in `ai_api_fields.h`.

| Offset | Campo (`Intent`) | Chiamate che lo cambiano | Letto fuori da | Note |
|---|---|---|---|---|
| +0x16 | `actionClass` u8 | 372 | 249 funzioni | l'AI avvia da sé alcune azioni [F] |
| +0x18 / +0x1A | `action` s16, `unk_01A` | 241 / 31 | 105 / 42 | |
| +0x48 | `target` u8 | 39 | 32 | id del destinatario [I] |
| +0x4C, +0x4E, +0x4F | u8 | 16, 285, 2.903 | 32, 42, 15 | [?] |
| +0x62 | u8 | 69 | 34 | conto alla rovescia di `0xACFAB0` |
| **+0x6C / +0x70** | **`aimX`, `aimZ`** float | 42.590 / 30.089 | **78** (gestori di classe, con `0x9B3480`) | **il punto dove andare**: il comando di movimento della CPU [F: con la policy alternativa i giocatori ci vanno, §5] |
| +0x74 / +0x78 | `homeX`, `homeZ` float | 30.014 / 17.436 | solo `0xBE86B0` | il punto del posizionamento (`0xCB531C`) |
| +0x90, +0x9C, +0xA0, +0xAC | u32 | 10.627, 245, 248, 1 | 28, 25, 35, 5 | [?] |
| **+0xB0 / +0xB4 / +0xB8** | **`buttons`, `pressed`, `held`** u32 | 3.406 / 462 / 24 | 59 / 16 / 1 | **gli stessi campi che `0x99E470` scrive per un umano**: bit da pad (+0xB4: 0x4000 passaggio, 0x8000 tiro, dal codice di `0x970BE0` [I]) |
| +0x1CC..+0x1D3 | 4 × s16 | 1.653 | 10 | [?] |
| +0x1D4, +0x1D5, +0x1DB | u8 | –, 381, 388 | 14 (+0x1D5), `0x96B4A0` (+0x1DB) | |
| +0x1DD / +0x1DE | `decision`, `substep` u8 | 3.982 / 6.771 | 9 / 1 (`0x98C060`) | la decisione (`GAME_AI.md` §2) |
| +0x1E8 | u32 | 955 | `0x96BA80`, `0x98A8B0` | |
| +0x201, +0x203, +0x21D | u8 | 5.395, 293, 812 | 3, 2, `0xBBB260` | |

Memoria dello strato che decide nei record (anche di **altri** giocatori: +0x202 cambiato in 25.878 chiamate per un
compagno o un avversario, +0x20C in 1.588): +0x1D6, +0x1E0..+0x1E7, +0x1EC..+0x1F7, +0x202, +0x208..+0x20B (solo
scritto), +0x20C, +0x20E..+0x210, +0x21E. +0x202/+0x20C li legge fuori da `0x96F290` solo il codice delle palle ferme
(`0x944A50`, `0x949160`, `0x9498C0`), che è anch'esso decisione.

Il pad (`0x99E470`, 35.471 chiamate): +0xB0..+0xBB, +0xFD (angolo della levetta), `0x591E7C`. **Contratto comune
umano/CPU [F]: +0xB0/+0xB4/+0xB8.** Solo CPU: il punto +0x6C/+0x70 e tutto il resto della tabella; solo umano: le
levette +0xFC..+0x101 e `0x591E7C`.

### 2.2 Il resto della RAM

| Indirizzo | Tipo | Chiamate | Lettori fuori | Classe |
|---|---|---|---|---|
| `0x376A9C` (`Pes6Random_State`) | u32 | 86.424 | `0x151D80`, `0x151FA0` | **servizio condiviso**: il generatore casuale del gioco |
| `0x3EA778` | u32 | 86.680 | `0xBBB780/7F0/8C0` | secondo generatore |
| `0x390680`, `0x390EFC`, `0x396DBC` | | 13, 329, 326 | non visti | scratch di un aiuto usato anche da `0x989920`, `0xBBB260`, `0x973CA0`, `0x983130` |
| `0x396540..0x39657D` | | 67 | `0x178308/0x178F98/0x179038` (main) | **mondo**: una coda di richieste [?] |
| `0x591E53..56`, `0x591E70..73` | stato della partita | 110, 127 | 67, 6 | **mondo** |
| rose (`0x592980`, 64 × 0x348) +0xD8..+0xDF | 8 byte | fino a 311 per giocatore | `0x270EE0`, `0x287650`, `0x9B0980`, `0xA99360`, `0xC31B90`, `0xC76ED0` | **mondo**: statistiche? [?] |
| palla +0x68, +0x1440..+0x145F | | 7.450, 7.550 | 26; 68 (anche la fisica della palla `0x284380..0x285100`) | **mondo**: l'AI scrive nell'oggetto palla [F] |
| `0xCB52A0..0xCB5F40` (bss di `game.ovl`) | | fino a 68.190 (`0xCB531C`) | solo altri ingressi della decisione: `0x989920` → `0xC047D0`/`0xC22E20`, le palle ferme `0x9492E0`/`0x9513C0`/..., il passo della ripresa `0x9E1EC0`/`0x9E20D0` | **memoria** dello strato che decide |

### 2.3 Le altre funzioni (dove decide chi non passa da `0x96F290`)

| Funzione | Chiamate | Scrive | Ruolo |
|---|---|---|---|
| `0x989920` | 41.238 (una per tick e squadra [I]) | record di altri: +0x58..+0x5E, +0x1CE..+0x1DC, +0x204/+0x205 (3.764), +0x208, +0x20D; i due generatori; i record +0x? di molti; `0x3EA700..708` | **decisione di squadra** (chiama la famiglia `0xC047D0`/`0xC22E20` che usa l'area `0xCB5xxx`) [I] |
| `0xBBB260` | 41.238 | +0x21D/+0x21E di altri | squadra [?] |
| `0x973CA0` | 41.252 | `0xCB56BC..0xCB56D1` | squadra [?] |
| `0x983130` | 82.476 | quasi niente | sceglie il tipo per il modo 0 (C identico in pes6decomp) |
| `0x9E02F0` | 82.476 | +0x16..+0xAC, +0x1CE..+0x1D6, +0x239, la palla, `0x591E4C..0x592274`, `0x59280D` | **misto**: il passo della ripresa e **il portiere** (classe 130: 58.617 chiamate; il portiere è sempre modo 0, la sua "AI" è `0xC567F0` chiamata da qui) |
| `0x953400` / `0x944A50` | 65 / 73 dirette (45.287 / 41.361 dentro `0x96F290`) | +0x202/+0x20C, `0xCB5374..7B` | palle ferme CPU |
| `0x983260` | 106.733 | +0x1DD, +0x1DE, +0x208 | imposta la decisione (anche per gli umani: 37) |

### 2.4 L'osservazione: cosa legge `0x96F290` (nella RAM tracciata)

Record del giocatore (tutti e 23): +0x00, +0x04..+0x07, +0x10..+0x16, +0x18..+0x1F, +0x24..+0x31, +0x41, +0x46,
+0x48, +0x4C, +0x4E..+0x4F, +0x5C, +0x62, +0x6C..+0x7B, +0xB0..+0xBB, +0xE0..+0xE3, +0xE8..+0xEB (posizione x, z),
+0xF0, +0xF8, +0x10C..+0x155, +0x15C..+0x1CA, +0x1CE..+0x1D1, +0x1D4..+0x1D6, +0x1D8..+0x1D9, +0x1DB, +0x1DD..+0x1DE,
+0x1E0..+0x1F7, +0x201..+0x202, +0x20C..+0x210, +0x218..+0x21C, +0x21E. Inoltre: lo stato della partita
`0x591A30..0x5927FF` (567 byte, tra cui `0x591E4F` le coppie, `0x591E67` i flag di squadra, `0x591F24` la ripresa,
`0x5926E2..F2`), i cursori dei pad, le rose (480 byte: abilità), **2.551 byte dell'oggetto palla**, 682 byte dell'area
`0xCB5xxx`, i due generatori. RAM tracciata: `PES6_AIAPI_RANGES` (default: record, stato della partita, rose, palla,
area dell'AI, HUD, `0x390E00..0x397000`, i generatori); il resto (es. i record info `0x58DA30`) non è misurato.

## 3. L'API

`recomp/game/ai_api.h`:
- `Observation`: `tick`, `MatchObs` (ripresa `0x591F24`, proprietario `0x591E18`, palla ai piedi `0x591E4C`, ultimo
  tocco `0x591E57`, periodo `0x591DCD`, gol e orologio dell'HUD), `BallObs` (posizione, vy, velocità, direzione,
  stato), `PlayerObs` × 22 (id, squadra, posto in rosa +0x11, attivo, controllore +0x47, classe +0x16, azione +0x18,
  direzione d'attacco +0x14, posizione, velocità +0x1C, direzioni +0x26/+0x28, decisione +0x1DD). Mancano (lette
  dall'AI, §2.4, non ancora tipizzate): abilità e stamina della rosa, l'area `0xCB5xxx`, gran parte del record
  (+0x10C..+0x1CA), lo stato della partita oltre i campi sopra.
- `Intent`: generato da `ai_api_fields.h` (`AIAPI_INTENT`): **esattamente i 32 campi del record del §2.1**, tipizzati;
  `applyIntent` (in `ai_api.cpp`) è l'unica via con cui una decisione entra nel gioco, per qualunque policy.
- `Policy::decide(obs, team, due, Intent out[11])`: per squadra; `out` arriva riempito con il record attuale
  (tenere = non cambiare niente). Il gioco chiede un giocatore CPU alla volta, nel suo ordine (`0xAD0A20` →
  `0xACFAB0` → `0x96F290`): la policy di riferimento risponde per quel giocatore (`due` = un bit), una policy di
  squadra decide tutti e 11 alla prima richiesta del tick e l'host applica a ognuno il suo `Intent` quando il gioco
  lo chiede.
- `PES6_AIAPI=ref` + `PES6_AIAPI_TEAMS=<casa>:<ospiti>` (`ref`, `game`, `simple`).

**La policy di riferimento** (`ReferencePolicy`, `ai_api_policy.h`), a ogni chiamata di `0x96F290`:
1. il codice originale gira sullo stato vero (istantanee come in `map`, fermate comprese);
2. al ritorno: l'`Intent` viene letto dal record (`captureIntent`), e le altre uscite dichiarate (memoria nei record,
   area `0xCB5xxx`, generatori, uscite "mondo") copiate;
3. **ogni byte cambiato dalla chiamata viene rimesso com'era** (tranne i frame morti sotto lo sp); un byte fuori dal
   confine dichiarato viene contato e nominato (`[aiapi:ref] outside the boundary`);
4. `ReferencePolicy::decide` restituisce l'`Intent` catturato, l'host lo applica con `applyIntent`, poi rimette le
   altre uscite dichiarate.

Se il confine è completo, lo stato dopo il passo 4 è bit per bit quello che avrebbe lasciato l'originale: ogni byte che
l'AI scrive e che non passa dall'API diventa una differenza di `[statehash]`. È la prova del §4.

## 4. La prova senza scorciatoie [F]

`aiapi_proof1`: `PES6_AIAPI=ref` (entrambe le squadre con la policy di riferimento attraverso l'API), la stessa
partita intera (`cpu_vs_cpu_full.txt` fino a vb63.000, 26 min):

```
[aiapi:ref] calls 167415 routed 167415, bytes undone 3143044, intents that changed the record 58747, conflicts 0,
            calls with bytes outside the boundary 0 (bytes 0)
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni.** Ogni chiamata dell'AI: tutte le sue scritture
annullate (3,1 milioni di byte in tutto), l'`Intent` (58.747 volte diverso dal record di prima) e le altre uscite
dichiarate riapplicate dall'API. Il confine del §2 è quindi **completo** per questa partita: nessun byte che l'AI
scrive e che conta resta fuori.

Controllo negativo (la prova non è vuota): con il primo confine, scritto dalla sola run `base` (mancavano le rose, la
palla, `0x390xxx/0x396xxx`), `aiapi_refmode_base` ha contato 215 chiamate con 1.938 byte fuori dal confine e lo
`[statehash]` si è separato dal riferimento a vb4.450.

Comandi che dà l'AI del gioco (+0xB0 `buttons`, i più frequenti): 0x800 (7.537 chiamate), 0x40060, 0x40090, 0x40020,
0x400C0, 0x20/0x10/0x80/0x30 (direzioni, i 4 bit 0xF0 come per il pad); +0xB4 `pressed`: 0x8000 (481), 0x800 (98),
0x200 (36), 0x4000 (32), 0x2000 (10), 0x1000 (5).

**Fasi coperte dalla run** (byte `0x591F24` all'ingresso di `0x96F290`): gioco (0), le riprese 1, 2, 5, 6 e 7 (calcio
d'inizio, dopo i 6 gol, fine dei tempi), intervallo e secondo tempo, fischio finale. **Non coperte dall'API**:
- il **portiere** (id 1/12) e il **battitore** di una ripresa: sono sempre nel modo 0, non passano da `0x96F290`; la
  loro decisione è dentro `0x9E02F0` (il passo della ripresa, misto: decide e muove), `0x983130` (C identico) e le palle
  ferme `0x953400`/`0x944A50` chiamate direttamente da `0xACFAB0`; mappati (§2.3) ma non instradati;
- la decisione di squadra `0x989920` (+ `0xBBB260`, `0x973CA0`), una volta per tick: mappata, non instradata;
- gli umani (`0x99E470`): mappati (+0xB0..+0xBB, le levette), non instradati;
- non viste nella partita: rigori, supplementari (ci sono run con i supplementari in `REWRITE.md` §12.1), espulsioni,
  sostituzioni, fuorigioco non verificato.

## 5. Una policy alternativa per tutti gli 11 (`simple`)

`PES6_AIAPI=ref PES6_AIAPI_TEAMS=simple:game`: per la squadra di casa `0x96F290` **non gira** (l'host risponde
subito, pc = ra) e `SimplePolicy` (`ai_api_policy.cpp`) decide i 10 di movimento attraverso l'`Intent`: 4-4-2 in
coordinate d'attacco spostato con la palla, il più vicino alla palla (se non è nostra) la pressa, chi ha la palla
punta la porta, tira entro ~29 m, passa in avanti se un avversario è entro ~3,5 m. Il **portiere** (modo 0) è guidato
dopo `0x9E02F0`: in gioco (`0x591F24` = 0) il suo `aimX/aimZ/buttons/pressed` vengono sostituiti da quelli della
policy prima che il gestore di classe li legga (il suo codice originale `0xC567F0` gira ancora: non è una sostituzione
completa).

Run `aiapi_alt4` (fino a vb20.000, ~35 minuti di gioco):
```
[aiapi:alt] keeper overrides after 0x9E02F0: 6894
[aiapi:alt] decides 9068, intents applied 34633; per player 1:6894 2:3382 3:3515 4:3470 5:3782 6:3106 7:3506 8:3734 9:3084 10:3647 11:3407
[aiapi:alt] new last-touch players seen at the policy's decisions: home 34, away 33; of which after a team-mate's touch: home 17, away 16
[aiapi:alt] team 0 policy simple: shots 0, passes 257 (kick ticks 754)
```
- **tutti gli 11 sono guidati** (ogni id 1..11 riceve migliaia di `Intent`); traccia ogni 100 vblank (`PES6_AIAPI_LOG`):
  posizione → punto voluto di ognuno, es. vb9605 `3:(-9750,-1671)->(-9572,-1600) 4:(-9416,1602)->(-9572,1600)`: i
  giocatori stanno sul loro posto entro ~100-200 unità e lo seguono quando si sposta; il pressatore va sulla palla;
- **deterministico**: `aiapi_alt4b` (stessa run) = `aiapi_alt4` su tutti i 397 campioni `[statehash]`, righe
  `[aiapi:alt]` identiche (lo stesso per `aiapi_alt1`/`alt1b`);
- risultato 0-2 / 0-3 (la policy è banale).

**Limite di allora, spiegato (§6) [F].** Il portatore restava fermo per due ragioni: la policy gli dava +0xB0 = 0
(nessuna direzione della levetta: il gestore della classe 0 non parte senza) e, nella squadra di casa, chi ha la palla
è spesso sotto il **cursore del pad 0** (+0x47 = 0, modo pad: `0x99E470`, non l'AI; nella partita di prova anche con
l'AI del gioco, 19 campioni su 24): `0x96F290` non viene mai chiamata per lui (0 su 633 tick con la policy in casa).
La squadra ospite è tutta CPU (+0x47 = 8): la policy va messa lì (`PES6_AIAPI_TEAMS=game:simple`, §7).

## 6. Le azioni con la palla: catalogo e verbi (5/12)

### 6.1 Come le esprime l'AI del gioco [F]

Misura: `PES6_AIAPI_CAT` (run `aiapi_cat1`/`aiapi_cat2`, la partita intera, `[statehash]` identico al riferimento: il
catalogo legge e basta); analisi con gli script in `work/aiapi-verbs/` (non versionati). "Con la palla" = `0x591E4C` =
il giocatore all'ingresso di `0x96F290`.
- **Con la palla l'AI non scrive mai classe/azione** (+0x16/+0x18: 0 chiamate su 8.769), né la velocità +0x90 né i
  campi delle azioni senza palla (+0x9C/+0xA0, la palla +0x1454..): agisce **solo con i comandi**, come un umano. Le
  scritture dirette di classe (7→22/23/27/15/67, con +0x9C/+0xA0 = posizione + 32·velocità, +0xB0 = 0x40000 | levetta,
  i byte della palla +0x68/+0x1449../+0x1454..) sono **tutte senza palla** (contrasti, scivolate, andare sulla palla:
  `0x970BE0` e simili) [F: 0 con la palla].
- **+0xB0 `buttons`** = la levetta: 4 bit di direzione **assoluti sul campo** [F: spostamento medio del portatore per
  valore]: 0x20 = +x, 0x80 = −x, 0x10 = −z, 0x40 = +z (0x30, 0x60, 0x90, 0xC0 le diagonali); | 0x800 R1 (scatto);
  | 0x200 R2 [?]. Il gestore della classe 0 non fa partire il portatore senza una direzione (§5).
- **+0xB4 `pressed`** per **un solo tick**: 0x4000 X passaggio, 0x1000 TRIANGOLO filtrante, 0x2000 CERCHIO lancio /
  cross, 0x8000 QUADRATO tiro; 0x800 R1 a colpetti (ogni 2 tick nella classe 25, la corsa lunga col pallone: 97 volte),
  0x200 R2 a colpetti (dopo un passaggio, nella classe 5: 24 volte) [?].
- **+0x48 `target`** = il destinatario, scritto nello stesso tick del comando di passaggio/filtrante/lancio (il tiro lo
  lascia com'è); **+0x4C** la variante del calcio (1, 2, 3 visti con passaggi, filtranti, lanci) [?].
- Contorno [F]: la decisione **+0x1DD = 12** (`0xC661A0`, "con la palla", sottopasso 1) per quasi tutte le chiamate con
  la palla (cambiata 17 volte, all'arrivo della palla); +0x21D un contatore (azzerato al passaggio), +0x74/+0x78 il
  posizionamento: contabilità dell'AI, non l'azione. Il punto +0x6C/+0x70 si muove con la palla solo 24 volte.
- **Potenza e altezza non sono nell'Intent** [F: nel tick del comando cambiano solo `pressed`, `target`, +0x4C,
  `buttons`]: le decide l'esecuzione (gestori delle classi 5/6/9/4).

Catalogo (`aiapi_cat2`, comandi con la palla nella partita; esito = il primo tocco dopo il calcio):

| Azione | Comando (1 tick) | Altri campi | Classi dopo | Calci / ordini | Ritardo medio | Esito [F] |
|---|---|---|---|---|---|---|
| passaggio | 0x4000 | `target`, levetta, +0x4C 0/2 | 2/19/14 → 5 | 17/17 | 15 tick | **17/17 al destinatario** (5 alzati) |
| filtrante | 0x1000 | `target`, +0x4C 3 (o 1) | 2 → 6 o 5 | 3/4 | 16 | 2 al destinatario, 1 a un altro compagno |
| lancio / cross | 0x2000 | `target` spesso 0, +0x4C 1/0 | 19/25/14 → 9 | 9/10 | 20 | 7 in aria; 5 a un compagno, 4 agli avversari |
| tiro | 0x8000 | levetta (la mira) | 19/2 → 4 | 11/11 | 15 | 2 gol, 5 fuori (rimessa dal fondo), 4 al portiere |
| dribbling | – | levetta, R1 | 0 → 2 / 19, 25 con R1 | – | – | il portatore va dove dice la levetta |

**Calci al volo** (comando di calcio da chi non ha la palla attaccata: classi 27, 12, 11, 39 = colpo di testa, 34, 69):
36 chiamate nella partita (`aiapi_cat2`), stessi campi (comando, `target`, levetta, a volte decisione/+0x4C). Dei 7 gol
(ripresa 7 dopo un tiro) 6 vengono da tiri di classe 4 (2 da `shoot` col pallone al piede, 4 partiti dalle classi
27/25/19: al volo o subito dopo il controllo), 1 di testa (classe 39). I calci al volo scrivono anche nella palla (+0x68, +0x1449.., +0x1454..: le previsioni della traiettoria,
uscite "mondo" del §2.2) [F].

### 6.2 I verbi (`recomp/game/ai_api_verbs.h`)

`verbs::OnBall` = un tick del giocatore con la palla: `dir` (levetta a 8 posizioni sul campo), `sprint` (R1), `r2`,
`tap` (R1/R2 a colpetti), `kick` (`Pass`, `Through`, `Lofted`, `Shot`), `receiver` (+0x48, −1 = tieni), `variant`
(+0x4C), `runTo` (punto), `decision`/`substep` (default 12/1, quello dell'AI del gioco), `hold` (nessun comando nuovo).
Verbi: `dribble(dir, sprint)`, `pass(receiver, dir, kind, variant)`, `shoot(dir)`, `clear(dir)` (lancio a nessuno),
`hold()`, `dirToward(dx, dz)`. `encode(verb, Intent&)` scrive **solo** `buttons`, `pressed`, `target`, +0x4C, il punto,
la decisione; `decode(pre, post, verb&)` fa il contrario (falso se un bit o un campo non è esprimibile).

### 6.3 La prova dei verbi [F]

`PES6_AIAPI=ref PES6_AIAPI_VERBS=1`: per ogni chiamata con la palla (o con un comando di calcio: i calci al volo)
l'`Intent` deciso dall'AI del gioco viene **decodificato in un verbo e ricodificato** da `encode`; prima i campi
dell'azione (classe, azione, +0x1A, `target`, +0x4C/+0x4E/+0x4F, +0x62, il punto, +0x90, +0x9C/+0xA0/+0xAC, `buttons`,
`pressed`, decisione, sottopasso) vengono rimessi com'erano prima della chiamata: quello che i verbi non esprimono
diventa una differenza. Si applica l'`Intent` ricodificato. Run `aiapi_verbs3` (partita intera, 40 min):
```
[aiapi:verbs] on-ball calls 9255 (of which first-time kicks 486) re-expressed through the verbs: hold 8609, dribble 547
              (sprint 135), taps 121, pass 32, through 5, lofted 10, shot 52, run-to 24; not expressible 0, re-encoded Intent different 0
[aiapi:ref] calls 167415 routed 167415, ..., calls with bytes outside the boundary 0 (bytes 0)
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni.** Le azioni con la palla dell'AI del gioco passano
tutte dai verbi senza perdere niente. (I calci "al volo" qui sono 486 chiamate con un bit di calcio in `pressed`, anche
quelle già in corso: il verbo li tiene con `hold`.) Limite: la decisione 12/1 è un parametro del verbo copiato dalla
decisione dell'AI, non dedotto.

## 7. La policy `simple` con i verbi (5/12)

Il portatore agisce **solo con i verbi**: tira entro ~29 m e |z| < 4.000 (`shoot` verso la porta), passa a un compagno
libero (nessun avversario entro 700) fra 1.200 e 7.000 unità, il più avanti, se un avversario è entro 900 o ogni 50
tick se il compagno è avanti; altrimenti `dribble` verso la porta piegato via dall'avversario più vicino (R1 se nessuno
entro 1.500); dopo un calcio 40 tick di levetta ferma (l'esecuzione lo sta facendo). Gli altri 10 tengono il 4-4-2 /
pressano come prima; il portiere come prima (§5).

Tre cose trovate per farlo funzionare [F]:
- la squadra **di casa** nella partita di prova ha il cursore del pad 0 sul portatore (§5): la policy va sugli ospiti;
- **le squadre si scambiano i record fra i tempi** (dal secondo tempo gli id 1-11 hanno +0x12 = 1): l'host e la policy
  ora contano per squadra (+0x12) e posto in rosa (+0x11) (`Observation::member`), non per id (prima la policy guidava
  la squadra sbagliata nel secondo tempo);
- **le riprese** (`0x591F24` ≠ 0) restano all'AI del gioco anche per la squadra della policy (prima il battitore restava
  fermo centinaia di tick: la coppia delle palle ferme è dentro `0x96F290`).

Run `aiapi_valt7`/`aiapi_valt8` (`PES6_AIAPI=ref PES6_AIAPI_TEAMS=game:simple`, partita intera, 26-29 min) contro
l'AI del gioco sulla stessa squadra (`aiapi_verbs5`, `ref:ref` con `PES6_AIAPI_VERBS=1`), stesso script; squadra 1 =
quella tutta CPU (+0x12 = 1), statistiche `[aiapi:match]` dell'host (uguali per le due run):

| Squadra 1 guidata da | Ordini con la palla | Palla a un compagno | Palla persa | Possesso (palla al piede, tick) | Gol (contro) |
|---|---|---|---|---|---|
| AI del gioco (`aiapi_verbs5`) | 32 passaggi, 5 filtranti, 10 lanci, 52 chiamate con bit di tiro | 32 | 62 | 6.844 su 32.222 in gioco | 7 (0) |
| policy `simple` (`aiapi_valt8`) | 48 passaggi, 10 tiri, 2.773 tick di dribbling | 33 | 47 | 4.118 su 38.343 in gioco | 2 (0) |

- **Reale**: il portatore della policy è chiesto in 3.957 tick su 4.118 di possesso, i suoi passaggi partono (classe 5),
  dribbla (classi 2/19/25 secondo la levetta e R1), tira (classe 4); 2 gol segnati solo con i verbi.
- **Deterministica**: `aiapi_valt8` = `aiapi_valt7` su tutti i 1.257 campioni `[statehash]` (le due build differiscono
  solo nelle statistiche dell'host) e righe `[aiapi:alt]` identiche.
- Le riprese della squadra della policy: 20.040 chiamate lasciate all'AI del gioco (§8 punto 1). La policy è banale:
  tiene la palla meno dell'AI del gioco e segna meno, come atteso.

## 8. Dove siamo e il prossimo passo (5/12)

Percorso di default: senza `PES6_AIAPI` non si installa niente; `tools/port_check.sh check base patch` con il binario
privato che contiene API e verbi (`BIN=work/harness-build-aiapi/pes6_headless_v9`, quello delle run `aiapi_verbs5` e
`aiapi_valt8`): **IDENTICO** (base: `statehash` e scene; patch: patch locale e catalogo degli interruttori, 376 = 376).

Fatto [F]: il confine di `0x96F290` (§2), l'API (§3), la prova con l'AI del gioco (§4); il catalogo delle azioni con la
palla e i verbi, provati con l'AI del gioco sulla partita intera (§6); una policy alternativa che gioca con la palla
solo attraverso i verbi (§7).

Prossimi passi, in ordine (il punto 1 di allora, portiere e battitori, è fatto: §9-§10, stato in §11):
2. **i verbi senza palla**: contrasto/scivolata/andare sulla palla (le scritture dirette di classe 22/23/27/15/67 con
   +0x9C/+0xA0 e i byte della palla, §6.1) e i calci al volo con le loro uscite "mondo" (previsioni della palla);
3. **squadra** (`0x989920`, `0xBBB260`, `0x973CA0`): instradarle come `0x96F290` e ripetere la prova;
4. **gli umani**: il cursore del pad (modo 1..8, `0x99E470`) sulla squadra della policy (oggi la squadra di casa della
   partita di prova non è guidabile dalla policy quando ha la palla);
5. il significato di +0x4C, R2 (0x200), dei colpetti di R1; tipizzare le uscite "mondo"; il ponte esterno (Python).

Strumenti per ripetere: build privata = `work/harness-build` clonata (`REWRITE.md` §6) + `cc.sh`/`link.sh`
(`work/harness-build-aiapi`); build di traccia = la stessa con i 371 sorgenti generati di `main` e `game` ricompilati con
`-include recomp/game/ai_api_trace.h` (`work/harness-build-aiapi-rt/rt/build.py`, ~12 min), poi
`PES6_AIAPI=reads PES6_AIAPI_OUT=<file>`; analisi `tools/ai_boundary.py <log della map> <file delle letture> [--obs]`.

## 9. Il portiere attraverso l'API (5/12)

### 9.1 Chi decide per il portiere [F]

Misure: `kp_map1` (`PES6_AIAPI=map`, `PES6_AIAPI_FNS=~96f290,c567f0,9bfeb0,9dfc70,9df1f0,9ddcf0,9dff20,953400,944a50,983260,983130`;
`~` = solo guardia di annidamento, senza istantanee) e `kp_reads1` (build di traccia, contesti
`96f290,c567f0,9bfeb0,9dfc70,9df1f0,9ddcf0,9dff20,953400,944a50,983260`, RAM osservata anche `0x58DA30..`): la partita
intera, `[statehash]` identico al riferimento su tutti i 1.257 campioni in entrambe.
- **Il modo 0 è solo il portiere**: `0x9E02F0` 82.476 chiamate = 2 per tick (i due posti 0); `0x983130` (il "tipo" del
  modo 0) torna 0 in 76.780 chiamate, 4 (pad) in 5.631, 3 (palle ferme) in 65 (il portiere con la palla in mano, classi
  135/136/140). I battitori di campo **non** sono nel modo 0: passano da `0x96F290` (modi 9/10, la coppia delle palle
  ferme `0x953400`/`0x944A50` dentro di lei) e dalle funzioni del §10.
- `0x9E02F0` **è la macchina a stati del portiere**: per le classi 128..173 (che `0xACFAB0` non smista: niente gestore
  nella tabella delle 66 classi) fa da gestore, e in mezzo pone **quattro domande** a funzioni sue:

| Domanda (`KeeperAsk`) | Funzioni | Chiamate (dal solo `0x9E02F0`) | Cosa rispondono [F] |
|---|---|---|---|
| `Stance` | `0x9BFEB0` | 28.332 | se il portiere "agisce" (+0xB0 bit 0x10000, ritorno 0/1: 1 in 6.515); poi `0x9E02F0` sceglie il caso del punto (4 o 20) |
| `React` | `0x9DDCF0` / `0x9DF1F0` / `0x9DFC70` | 7.105 / 7.346 / 13.881 | il caso della domanda del punto (+0x4A, 662 cambi), un punto, un byte casuale +0x46, conti alla rovescia |
| `Point` | `0xC567F0` | 60.813 | **il punto dove stare**: lo scrive nello slot dell'oggetto palla +0x1454/+0x1458/+0x145C e (quasi sempre) lo copia in +0x6C/+0x70; i 26 casi di +0x4A (tabella `0xCB4750`: 8 = in gioco 32.312 volte, 0 = 25.638, 7, 16, ...; 20 = il pad via `0x99E470`) |
| `Action` | `0x9DFF20` (i "selettori" `0xC51660`, `0xC3C0D0`, `0xC443E0`, `0xC4E110`) | 60.060 | se far partire un'azione del portiere: 147 volte sì (ritorno 1), classi dopo 135/136/137/140/143/145/150/157 (presa)/173, con azione, velocità, direzioni, il moto +0xA4 (che `0x9E02F0` passa a `0x209A00`) |

Il resto di `0x9E02F0` (le transizioni di classe 128→130, 157→24, l'avvio del moto, le copie del punto in
+0x88/+0x1CE) è **esecuzione**: legge le risposte. Le chiamate di `0x9BFEB0`/`0x9DFF20` da altri chiamanti (`0x9BD760`,
`0xC1C07C`, `0x9B9DC8`, 46 in tutto) non sono del portiere e restano fuori (l'instradamento controlla che ra sia in
`0x9E02F0`).

### 9.2 Il confine (`ai_api_keeper_fields.h`) [F]

Classe dei byte come al §2 (`tools/ai_boundary.py --fn C567F0,9BFEB0,9DFC70,9DF1F0,9DDCF0,9DFF20`, che ora accetta uno
strato fatto di più funzioni): **KeeperIntent** = 36 campi del record del portiere letti fuori dallo strato (classe,
azione, velocità, direzioni, +0x24, +0x46, `target`, il caso +0x4A, +0x4E/+0x4F/+0x50, +0x62, +0x66, il punto +0x6C/+0x70,
+0x88/+0x8C, +0x90..+0xAC, `motion` +0xA4, `buttons`, +0x1CE/+0x1D0, +0x1D5/+0x1D6, +0x239) + **lo slot del punto
nell'oggetto palla** (+0x1454/+0x1458/+0x145C: lo legge anche la fisica della palla) + il valore di ritorno (v0).
Uscite negli altri record (2 chiamate di `0x9DDCF0`: classe/azione/+0x46/+0x62 di chi gli tira addosso); servizi
condivisi (i due generatori, scratch `0x390xxx`); mondo: `0x591E53..56`, `0x591E6C..77` (punto di contatto), le voci da
0x24 byte `0x591F44..0x59227F` (lette da `0xA14EC0`, `0xA0F130`, `0xA46AB0`, ...), la palla +0x68, +0x70, +0x78..+0x7F,
+0x1440..+0x1453. Lo scratchpad non viene mai scritto; pila al massimo 1.456 byte.

### 9.3 La prova [F]

`kp_proof1`: `PES6_AIAPI=ref` con `0x96F290` e le quattro domande del portiere instradate (policy di riferimento:
l'originale gira, le uscite catturate, **tutte** le scritture annullate, il `KeeperIntent` e il ritorno riapplicati
dall'API), la partita intera:
```
[aiapi:keeper] calls stance 28332 react 28332 point 60813 action 60060, routed 177537, bytes undone 822636,
               intents that changed the record 72323, conflicts 0, calls with bytes outside the boundary 0 (bytes 0)
[aiapi:ref] calls 167415 routed 167415, bytes undone 3143044, ..., calls with bytes outside the boundary 0 (bytes 0)
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni.** `kp_proof2` (lo stesso con anche i battitori del
§10 e il catalogo `PES6_AIAPI_CAT`, righe K e R): identico su tutti i 1.257 campioni, gli stessi numeri del portiere.

Catalogo (`kp_proof2`, righe K = una per domanda, chiamate che cambiano il campo): `Stance` (28.332) non cambia mai un
campo (decide solo col ritorno); `React` (28.332): il punto 10.320, `buttons` 1.349, +0xA0 707, il caso +0x4A 662, +0x62
548; `Point` (60.813): il punto 60.064, il punto di corsa +0x6C/+0x70 solo 13.428 (non tutti i casi lo copiano), +0x1D5
797, +0x4F 261; `Action` (60.060): +0x239 (un contatore) 513, la classe 148, +0x88/+0x8C 99, +0x2C 97, il moto 50.

### 9.4 I verbi del portiere (`ai_api_keeper_verbs.h`)

`stance(act, engaged)` (il bit 0x10000 e la risposta che `0x9BFEB0` ritorna: non coincidono [F]), `react(case)` (+
punto, + parola dei comandi), `position(x, z[, y])` (il punto; il punto di corsa lo segue, resta o è esplicito),
`noAction()` / `startAction(ActionStart, started)` (classe, azione, moto, velocità, direzioni, `target`, +0x50/+0x66,
+0x88/+0x8C, +0x94/+0x98, +0x20: il pacchetto con cui i selettori fanno partire un'azione; `started` = il ritorno, 0 sul
ramo della presa che scrive i campi senza dirlo). `encode` scrive solo i campi del verbo; i campi che nessun verbo
possiede (+0x46 il byte casuale, +0x62, +0xA0, +0xAC, +0x1D5, +0x239, +0x3A/+0x3E, +0x4E/+0x4F, +0x90, +0x1CE/+0x1D0,
+0x1D6) sono la contabilità dello strato, portata così come la decide la policy.

**La prova dei verbi** (`kp_verbs3`, `PES6_AIAPI=ref PES6_AIAPI_VERBS=1`, partita intera): ogni risposta del portiere
del gioco decodificata in un verbo, i campi del verbo rimessi come prima della chiamata, il verbo ricodificato:
```
[aiapi:keeper-verbs] calls re-expressed through the verbs 177537: stance 28332 react 28332 point 60813 no-action 59829
                     start-action 231; re-encoded different 0
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni** (con anche i verbi con la palla: 9.255, 0 diversi, e
quelli delle riprese, §10.3). Il primo tentativo (`kp_verbs1`) si era separato a vb8.350: `stance` scriveva il
ritorno uguale al bit, `startAction` solo con ritorno 1; corretti come sopra.

## 10. I battitori delle riprese attraverso l'API (5/12)

### 10.1 Dove decide il battitore [F]

- **Dentro `0x96F290`** (già instradato e provato al §4): la coppia delle palle ferme (`0x953400` preparazione,
  `0x944A50` esecuzione, `0x949160`) e i comandi di calcio del battitore (+0xB0/+0xB4/+0x48: il passaggio del calcio
  d'inizio, i calci delle punizioni): sono i verbi con la palla del §6 (`aiapi_verbs3`: anche le riprese ci passano).
- **Fuori da `0x96F290`, dai gestori delle classi delle riprese** (`kp_map2`: `PES6_AIAPI=map`,
  `PES6_AIAPI_FNS=~96f290,~9e02f0,bef810,bf14f0,bf1590,bf32e0,949160,944a50,953400,9f4330,961ab0`, la partita intera,
  identico al riferimento):

| Funzione (`RestartAsk`) | Chiamata da | Chiamate | Scrive [F] |
|---|---|---|---|
| `0xBEF810` `ThrowIn` | classe 44 (`0x9F2940`), la rimessa laterale | 31 | il destinatario +0x48, poi nel tick del lancio +0x2C = la direzione e **+0xB0 = +0xB4 = 0x4040** (passaggio + levetta) per 6 tick; +0x202/+0x20C degli altri, `0xCB56AC` |
| `0xBF14F0` `GoalKick` | classe 45 (`0x9F0150` via `0x9EFCA0`), il rinvio del portiere | 8 | +0x2E la direzione del calcio, +0x48, +0x9C/+0xA0/+0xA8, +0x228/+0x22E, `0x591E54` |
| `0xBF1590` `PlacedAim` | classe 48 (`0x9E8460`): punizioni (e dentro `0xBF14F0`) | 139 | +0x2E che gira verso il bersaglio tick per tick, +0x48, +0x228/+0x22E [?: due valori della mira], +0x62 |
| `0x961AB0` `FirstTime` | classe 22 (`0xA2E740`) | 36 | un calcio al volo: +0xB4 (34), +0x48 (11) |
| `0x944A50`/`0x953400`/`0x949160` `SetPiece` | `ctlRestart` tipo 3 (il portiere con la palla), classi 22/15 | 65/65/192 | solo la memoria delle palle ferme (+0x202/+0x20C, `0xCB5xxx`) |

`0xBF32E0` (che chiama `0x953400`) non è mai stato chiamato; `0x9F4330` (12.025 chiamate da `0xA02250`, aiuto comune di 18
gestori di classe, anche fuori dalle riprese) è esecuzione (contatori +0x238/+0x23A, la palla).

### 10.2 Il confine (`ai_api_restart_fields.h`) e la prova [F]

**RestartIntent** = i 16 campi del record del battitore scritti da quelle funzioni (+0x2C, +0x2E, +0x48, +0x4E, +0x50,
+0x62, +0x94, +0x9C, +0xA0, +0xA8, +0xB0, +0xB4, +0x21D/+0x21E, +0x228, +0x22E) + il ritorno; memoria +0x202/+0x20C (di
tutti), `0xCB52A0..`; mondo `0x591E53..56`, `0x591F44..0x59227F`; i generatori.

`kp_proof2`: `PES6_AIAPI=ref` con tutto instradato (`0x96F290`, le quattro domande del portiere, i battitori), la
partita intera:
```
[aiapi:restart] calls throw-in 31 goal kick 8 placed aim 139 first-time 36 set-piece code 322, routed 536,
                bytes undone 2068, intents that changed the record 188, conflicts 0, calls with bytes outside the boundary 0 (bytes 0)
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni** (e `0x96F290` e portiere come al §9.3).

**Riprese coperte dalla partita** (`0x591F24` all'ingresso di `0x96F290`): calcio d'inizio (7, anche dopo i gol e
all'inizio del secondo tempo), punizione (1), rimessa laterale (2: una sola rimessa, 31 domande), rimessa dal fondo (6:
il rinvio del portiere), 5 (non attribuito: probabile fuorigioco). **Non coperte**: calcio d'angolo (3), rigori,
supplementari (nessuno nella partita di prova).

### 10.3 I verbi delle riprese (`ai_api_restart_verbs.h`)

`throwIn(receiver, dir, now, facing)` (il comando 0x4000 | levetta tenuto fino al lancio, +0x2C nel tick del lancio),
`goalKick(receiver, dir)`, `placedAim(receiver, dir[, a, b])` (+0x2E e i due valori +0x228/+0x22E); il calcio vero
e proprio, quando passa da `0x96F290`, è un verbo con la palla (`pass`/`shoot`, §6). Campi posseduti: +0x48, +0x2E,
+0x2C, +0xB0/+0xB4, +0x228/+0x22E; il resto (+0x62, +0x9C.., la memoria) è contabilità, portata. Prova
(`kp_verbs3`): `[aiapi:restart-verbs] calls re-expressed through the verbs 536: throw-in 31 goal-kick 8 placed-aim 139
first-time 36 set-piece 322; re-encoded different 0`, statehash identico su tutti i 1.257 campioni.

### 10.4 La policy `simple` con il suo portiere e le sue riprese [F]

`PES6_AIAPI=ref PES6_AIAPI_TEAMS=game:simple` (la squadra ospite, tutta CPU): **niente più ripiego sull'AI del gioco**:
- il portiere: le sue quattro domande le risponde la policy (`decideKeeper`, solo verbi; l'originale non gira): `Stance`
  no, `React` il caso 8, `Point` il punto sulla retta palla-centro della porta, ~1,6 m dalla linea e al massimo ~2,4 m
  di lato, `Action` nessuna (non si tuffa, non esce, non prende la palla di sua iniziativa: limite voluto e aperto);
- le riprese: in `0x96F290` durante una ripresa la policy decide come in gioco (prima restavano all'AI del gioco: 20.040
  chiamate in `aiapi_valt8`); chi ha la palla aspetta 60 tick, poi passa al compagno libero migliore (o tira una
  punizione in zona di tiro) con i verbi; le domande dei gestori delle riprese (`decideRestart`) con i verbi del §10.3
  (rimessa: destinatario, levetta e comando tenuti fino al lancio; rinvio e punizioni: direzione verso il destinatario).

Run `kp_alt2` (partita intera, binario `k6`):
```
[aiapi:keeper] ... alternative-policy answers 91491
[aiapi:restart] ... alternative-policy answers 467
[aiapi:alt] policy calls during restarts: 33035; ticks with the ball at a policy player's feet 6649, the holder asked 6640
[aiapi:alt] team 1 policy simple: verbs: shots 15, passes 54, dribble ticks 3110, keeper points 37247, restart kicks/throws 28, restart answers 467
```

| Squadra 1 guidata da | Possesso (tick) | Palla a un compagno | Persa | Gol (contro) | Tick fuori gioco (riprese) |
|---|---|---|---|---|---|
| AI del gioco (`aiapi_verbs5`) | 6.844 su 32.222 in gioco | 32 | 62 | 7 (0) | 6.064 |
| `simple`, riprese all'AI del gioco, portiere sovrascritto (`aiapi_valt8`) | 4.118 su 38.343 | 33 | 47 | 2 (0) | 7.212 |
| `simple` con portiere e riprese propri (`kp_alt2`) | 4.693 su 37.245 | 37 | 54 | 2 (0) | 7.125 |

Le riprese della policy partono tutte (nessun blocco: il tempo fuori gioco è quello di prima); la squadra dell'AI del
gioco non segna in nessuna delle tre run (0 gol anche contro il portiere che non si tuffa: in questa partita la squadra
0 tira poco; il portiere della policy non è stato messo alla prova) [F/I].

## 11. Dove siamo (5/12)

Fatto [F]: il portiere (§9) e i battitori fuori da `0x96F290` (§10) passano dall'API con la stessa prova senza
scorciatoie del §4 (`kp_proof2`: 167.415 + 177.537 + 536 chiamate instradate, 0 byte fuori dal confine, `[statehash]`
identico su 1.257 campioni) e con i loro verbi (`kp_verbs3`: 0 risposte diverse, identico); la policy `simple` guida il
suo portiere e batte le sue riprese solo attraverso l'API (§10.4), deterministica (`kp_alt3` = `kp_alt2` su tutti i
1.256 campioni, righe `[aiapi:alt]`/`[aiapi:match]` identiche, binari `k7` e `k6`).
Percorso di default: `tools/port_check.sh check base patch` con `work/harness-build-aiapi/pes6_headless_k7` (interruttore
spento): **IDENTICO** (base: statehash e scene; patch: 376 = 376).

Aperti:
- ~~il portiere della policy non fa azioni~~: fatto al §13 (`0x9DFF20` diviso: i quattro selettori sono la decisione,
  l'aggancio e il 130→157 esecuzione; prova `ks_proof1` identica); aperto: il tuffo 137 scelto dalla policy (i moti);
- il significato dei casi +0x4A, di `engaged`, di +0x228/+0x22E; calcio d'angolo e rigori non visti (§10.2);
- §8 punti 2, 3, 5; punto 4 (il cursore del pad): primo passo in §12.

## 12. La squadra con un pad assegnato: la policy al posto del pad (5/12)

**Il problema [F, §5].** Il giocatore sotto il cursore di un pad è nel modo 1..8: `0xACFAB0` chiama il pad
`0x99E470` (comandi dal pad virtuale), non `0x96F290`; la policy non veniva mai chiesta per lui (0 tick su 633 col
portatore della squadra di casa in `aiapi_alt*`).

**Il disegno.** Due strade: (a) segnare la squadra come CPU alla fonte (i record dei pad `0x3AA200` da cui `0x24D1B0`
costruisce i cursori `0x592800` a inizio partita, o il modo restituito da `0xAD0720`): cambia lo stato del gioco (cursori,
`+0x47`, il cambio giocatore `0x999150`/`0x9983C0`, la camera che segue il cursore) e va misurata a parte; (b) **lasciare
il cursore com'è e rispondere al posto del pad**: per un giocatore di una squadra della policy, `0x99E470` non gira e
l'host applica l'`Intent` della policy. Funziona perché il contratto fra decisione ed esecuzione è comune [F, §2.1]:
+0xB0/+0xB4/+0xB8 li scrivono sia il pad sia la CPU; le levette analogiche +0xFC..+0x101 (scritte solo dal pad) le
leggono solo `0xA42990`, `0xA427F0`, `0x99E300` [F: `kp_reads1`]. Implementata la (b): senza la palla il punto di corsa
della policy diventa la levetta (8 direzioni, nessuna entro ~0,6 m: i gestori del modo pad muovono con i bit, non con il
punto della CPU); con la palla i verbi come sempre; +0xB8 = +0xB0, levette a 0. Non c'è pad virtuale: il gioco non vede
nessun tasto.

**Misura** (`kp_pad1`, `PES6_AIAPI=ref PES6_AIAPI_TEAMS=simple:game`: la policy sulla squadra di casa, quella del pad 0):
```
[aiapi:alt] pad path answered by the policy 26452 (with the ball 5601)
[aiapi:alt] ... ticks with the ball at a policy player's feet 8161, the holder asked 8161
[aiapi:alt] team 0 policy simple: verbs: passes 93, dribble ticks 2294, keeper points 22974, restart kicks/throws 96, restart answers 71
[aiapi:match] possession 3532 / 9596; ball to a team-mate 87 / 70; lost 34 / 32; goals 0 / 17
```
- **il portatore è sempre chiesto alla policy** (8.161 tick su 8.161, prima 0): 5.601 risposte dal ramo del pad, il
  resto da `0x96F290` (compagni CPU); 93 passaggi, 96 riprese battute;
- la squadra della policy perde 0-17 (con l'AI del gioco la stessa squadra perde 0-7, `aiapi_verbs5`): il portiere senza
  azioni (§11) e la policy banale contro la squadra forte della partita di prova.

Aperti [?]: `0xA06F90` scrive +0xB0 dei giocatori col pad (52.064 scritture in `kp_reads1`, fuori dall'AI): forse un
aiuto automatico dell'esecuzione che modifica i comandi dopo di noi, da misurare; il cambio del cursore resta del gioco
(sceglie lui chi è nel modo pad); la strada (a) non è stata provata; determinismo della run col pad non ripetuto (quello
della policy lo è, §10.4).

## 13. Le azioni del portiere attraverso l'API: `0x9DFF20` diviso (5/12)

**Cosa c'è dentro `0x9DFF20` [F: codice, `work/dis/game.dis`].** È uno smistatore di 0x2E0 byte: (a) se la classe è 130,
un portiere CPU (`0x997EB0` = nessun cursore su di lui, `0xA07B40` = stato della partita) con `buttons` = 0x10000
esatto (la risposta `act` di `Stance`) passa alla classe 157 ("pronto"); (b) se `+0x114` < 3072, la catena dei
**quattro selettori**, in un ordine che dipende da chi ha la palla (`0x591E4C`) e dall'angolo fra il portiere e la
palla (`0x9B30B0`); (c) se il portiere è il proprietario della palla (`0x591E18`, deciso dal contatto =
esecuzione) **la palla gli viene attaccata** (`0x284E60`, `0x591E4C` = lui, `0x994560`, `0x284EA0`). (a) e (c) leggono
risposte già date o lo stato del mondo: sono **esecuzione**. La decisione sono i selettori:

| Domanda (`KeeperAsk`) | Funzione | Chiamate da `0x9DFF20` [F `ks_proof1`] | Classi che fa partire [F] |
|---|---|---|---|
| `Hands` | `0xC51660` (sempre il primo; ritorno 255 = ferma la catena senza azione) | 9.451 | 145 (il rilascio della palla dalle mani), 137, 173 |
| `Dive` | `0xC3C0D0` (solo con l'angolo palla ≥ 104) | 1.067 | 137 (tuffo, il moto +0xA4 scelto qui; 147 nel codice) |
| `Claim` | `0xC443E0` | 1.145 | 135/136 (passo, corsa sulla palla) |
| `Save` | `0xC4E110` | 925 | **150** (tiri e palle alte: solo classe e azione 0, il resto lo fa il gestore della classe in `0x9E02F0`), 143, 140 |

Prima la policy alternativa rispondeva a `Action` intera senza far girare `0x9DFF20`: anche l'aggancio (c) e il
passaggio 130→157 (a) non giravano, quindi il suo portiere non poteva né prepararsi né tenere una palla presa.

**Il nuovo confine.** Con `PES6_AIAPI=ref` la lista di default instrada i quattro selettori (solo se chiamati da
`0x9DFF20`: ra in `0x9DFF20..0x9E0200`) al posto di `0x9DFF20`, che gira come esecuzione. Stesso `KeeperIntent`
(il pacchetto `ActionStart` + il ritorno), stesso `routeLayer`; `9dff20` in `PES6_AIAPI_FNS` = il confine vecchio. I
verbi delle azioni valgono per tutti e quattro (`kverbs::isActionAsk`) più `stopChain()` (il ritorno 255 di `Hands`).

**La prova [F]** (`ks_proof1`, `PES6_AIAPI=ref PES6_AIAPI_VERBS=1 PES6_AIAPI_CAT`, la partita intera, 48 min):
```
[aiapi:keeper] action choosers (0x9DFF20 executed): hands 9451 dive 1067 claim 1145 save 925
[aiapi:keeper] calls stance 28332 react 28332 point 60813 action 0, routed 130065, bytes undone 822793,
               intents that changed the record 72309, conflicts 0, calls with bytes outside the boundary 0 (bytes 0)
[aiapi:keeper-verbs] calls re-expressed through the verbs 130065: stance 28332 react 28332 point 60813 no-action 12236
               start-action 108 stop-chain 244; re-encoded different 0
[aiapi:ref] calls 167415 routed 167415, ..., calls with bytes outside the boundary 0 (bytes 0)
```
**`[statehash]` identico al riferimento su tutti i 1.257 campioni** (e i verbi con la palla 9.255 / delle riprese 536,
0 diversi). Quindi l'aggancio della palla e il 130→157 sono esecuzione (girano fuori dall'API e lo stato resta
identico) e i selettori sono tutta la decisione delle azioni.

**I verbi del portiere ora** (`ai_api_keeper_verbs.h`): `stance(act)` (= "pronto": col bit 0x10000 esatto
l'esecuzione porta il portiere CPU nella classe 157), `position(x, z)` (anche uscire: il punto sulla palla),
`save()` (classe 150, azione 0, il resto del pacchetto com'è: il gestore della classe sceglie tuffo/presa/respinta),
`startAction(ActionStart)` per qualunque altra classe catalogata (137 tuffo con il suo moto, 135/136, 145 rilascio),
`noAction()`, `stopChain()`.

**Il portiere della policy con le azioni** (`simple` e `basic` hanno lo stesso portiere, `decideKeeper`): la
traiettoria della palla verso la propria linea (per vblank: velocità/216 lungo la direzione +0x58, y con +0x30/216 e
gravità 225/216 [F: confrontata con le posizioni della palla tick per tick nel catalogo]); se attraversa la porta
(|z| < 1.150, sotto la traversa) entro 45 tick è un **tiro**: `Point` sul punto di attraversamento, `stance(act)`
entro 30 tick (pronto, 157), `save()` a uno dei selettori entro 18 tick (una volta per tiro); palla libera nella sua
area più vicina a lui che a ogni avversario: `position` sulla palla (esce e la prende: l'aggancio è di `0x9DFF20`);
un avversario solo con la palla nell'area (nessun compagno entro ~2,3 m dalla palla): esce sulla linea della palla
fino a ~5 m (chiude lo specchio). Il tuffo 137 con il suo moto non è usato (i moti andrebbero scelti dalla policy: aperto).

Stesso script, la squadra di casa (quella che la squadra 1 attacca: 52 tiri dell'AI del gioco), statistiche dell'host
`[aiapi:match]` (tiro in porta = la palla diretta fra i pali entro ~1,4 s; parata = il portiere la tocca) [F]:

| Portiere della squadra 0 | Tiri in porta subiti | Toccati dal portiere | Gol subiti |
|---|---|---|---|
| AI del gioco (`ks_proof1`, `ref:ref`) | 20 | 11 | 7 |
| `simple` senza azioni (`kp_pad1`, §12) | – | – | 17 |
| `basic` con le azioni (`bs_home1`: 14 `save()`, 466 tick di tiro, 948 di uscita) | 17 | 5 | 9 |

Il portiere ora si prepara, para e trattiene (l'aggancio gira), esce sulle palle libere; para meno di quello del
gioco (5 su 17 contro 11 su 20) [F]. Perché [I]: il gioco sceglie il tuffo 137 col suo moto (`Dive`) e reagisce prima
(`Save` è chiesto solo in certe posizioni della catena), la policy affida tutto alla classe 150.

## 14. Una policy da giocarci contro: `basic` (5/12)

`recomp/game/ai_api_policy_basic.h` (portiere e riprese come `simple`, §10.4/§13). Tutto attraverso l'API: il punto
di corsa dell'`Intent` senza la palla, i verbi con la palla, i verbi del portiere e delle riprese. Deterministica.
- **Forma**: 4-4-2 in coordinate d'attacco; il blocco segue la palla in profondità (0,42 senza palla, 0,55 con) e
  verso il suo lato; senza palla stretto (larghezza 0,68) e basso, con la palla largo e alto (+0,12); **una linea
  difensiva** (i quattro alla stessa profondità, mai oltre la palla); le punte in linea col penultimo avversario.
- **Pressing**: il più vicino va sulla palla (un po' dal lato della porta se è tenuta); il secondo copre ~7 m davanti
  alla porta; vicino al portatore (< 2,5 m) **contrasto** = classe 67, azione 0 nell'`Intent` [F: è come l'AI del
  gioco la fa partire senza palla, catalogo `ks_proof1`: 7→67 con solo classe e azione; scritture dirette di
  classe = campi dell'`Intent`, ma la prova dei verbi senza palla non c'è ancora, §8 punto 2].
- **Marcature**: senza palla gli altri si mettono fra l'avversario libero più vicino nella loro zona e la palla, dal
  lato della porta (la linea di passaggio), un marcatore per avversario.
- **Appoggio**: con la palla i due più vicini al portatore si offrono ~12 m avanti e di lato, lontano dagli avversari.
- **Con la palla**: tiro se vede la porta (entro ~17 m e |z| < 12 m, o entro ~31 m con l'angolo e nessun difensore a
  meno di ~0,8 m dalla linea di tiro; mira il lato lontano dal portiere); **rinvio** sotto pressione nella propria
  area (lancio a nessuno, largo); **passaggio** al compagno migliore: linea libera (nessun avversario a meno di
  260 + 7% della lunghezza dalla linea), spazio al ricevitore, progresso, bonus nell'ultimo terzo; filtrante nello
  spazio davanti a una punta, lancio oltre ~16 m; passa se pressato, se bloccato, dopo ~45 tick di possesso o se il
  passaggio è molto buono; altrimenti **dribbling** nella direzione (delle 8 della levetta) con più spazio e progresso,
  scatto se c'è spazio.

**Misura [F]** (stesso script `cpu_vs_cpu_full.txt`, partita intera, binario privato `s6`; squadra 1 = quella tutta CPU,
ospite nel primo tempo; statistiche dell'host, uguali in tutte le run della riga):

| Squadra 1 guidata da | Possesso (tick) | Ordini con la palla | Palla a un compagno | Persa | Tiri | Gol (contro) |
|---|---|---|---|---|---|---|
| AI del gioco (`ks_proof1`) | 6.844 su 32.222 in gioco | 32 passaggi, 5 filtranti, 10 lanci | 32 | 62 | 52 chiamate con bit di tiro | 7 (0) |
| `simple` (`kp_alt2`, §10.4) | 4.693 su 37.245 | 54 passaggi | 37 | 54 | 15 | 2 (0) |
| **`basic`** (`bs_away3`) | 5.891 su 40.909 | 101 passaggi (33 filtranti, 20 lanci), 19 rinvii, 53 contrasti | 56 | 70 | 11 | **2 (0)** |

`basic` tira 12 volte in porta (11 toccate dal portiere del gioco); la squadra 0 non tira mai in porta contro
`basic` (il suo portiere non viene messo alla prova). Sulla squadra 0 (quella col cursore del pad 0, la policy risponde al ramo del
pad, §12) contro la squadra forte: `bs_home1`/`bs_home2` (binari `s5`/`s6`, stesse righe) 0-9, 17 tiri in porta subiti, 5 toccati dal portiere;
l'AI del gioco sulla stessa squadra perde 0-7, `simple` 0-17.
- **Deterministica**: `bs_away3b` = `bs_away3` su tutti i 1.257 campioni `[statehash]`, righe `[aiapi:alt]`/`[aiapi:match]` identiche.
- Battibile ma non banale [I]: possesso vicino a quello dell'AI del gioco, più passaggi riusciti (56 contro 32), segna
  2 gol ma tira molto meno (11 contro 52); in difesa regge contro la squadra 0 di questa partita (0 gol subiti) ma
  non contro la squadra forte (0-9).

## 15. Giocarci contro nell'app: `PES6_AIAPI_VS` (5/12)

**L'interruttore.** `PES6_AIAPI_VS=basic` (o `simple`), senza `PES6_AIAPI`: modo `ref` senza squadre di
riferimento (niente istantanee, niente misura) e la policy su **ogni squadra senza un pad umano**, deciso a ogni tick:
una squadra è umana se un cursore dei pad `0x592800` in uso (+0 ≠ 0xFF) ha la sua squadra in +1 (lo stesso valore di
+0x12 che `0xAD0720` confronta, `GAME_PLAYERS.md`) o se il ramo del pad `0x99E470` è stato chiesto per uno dei suoi
giocatori negli ultimi 50 tick; la squadra umana resta del gioco, intatta (il pad non viene mai risposto dalla policy
in questo modo). Righe `[aiapi:vs]` nel log: i cambi di squadra e una riga ogni 3.000 vblank.

**Verifica headless [F]:**
- `vs_mc1` (`mc_to_match_noentrance.txt`, il profilo base: il pad 0 gioca la squadra 0 contro la CPU): dal calcio
  d'inizio (vb4221) la squadra 1 è della policy, la 0 resta del gioco; 861 tick su 861.
- `vs_full1` (`cpu_vs_cpu_full.txt`, il pad 0 ha il cursore sulla squadra 0): la squadra 1 guidata dalla policy per
  **46.999 tick su 46.999** (tutta la partita, i due tempi, un solo cambio a vb6434), la 0 dal gioco per 46.999;
  `[statehash]` **identico a `bs_away3`** (`PES6_AIAPI_TEAMS=game:basic`) su tutti i 1.257 campioni: l'interruttore
  sceglie da solo la squadra giusta e fa esattamente quello che fa la policy messa a mano.
- Percorso di default: senza la variabile non si installa niente: `port_check patch base user wide hud` col binario
  dell'app (635f2a1) **IDENTICO**; dal vivo con le impostazioni dell'utente (`new_vs`, PORT_STATUS.md §7.11) la
  policy guida la squadra della CPU dal calcio d'inizio alla fine, nessuno stallo, 50 vblank/s.

**Nel pannello** (`recomp/app/config_panel.swift`, sezione Controlli): «AI avversaria / Opponent AI»: «Originale»
(niente) / «Nostra (basic)» (`PES6_AIAPI_VS=basic` in `settings.txt`).

## Come provarla (per il capo progetto)

1. Avviare `PES 6.app`; nel pannello (se nascosto: tenere Option all'avvio, o `open "PES 6.app" --args --config`)
   sezione **Controlli → «AI avversaria» → «Nostra (basic)»** → Gioca. (Da terminale: `PES6_AIAPI_VS=basic`.)
2. Una partita normale (amichevole) col proprio pad contro la CPU: la squadra della CPU è guidata dalla nostra AI,
   tutti e 11, portiere e calci piazzati compresi; la propria squadra è quella di sempre. Vale in tutti e due i tempi.
3. Cosa aspettarsi: la squadra tiene la forma 4-4-2 e la linea, pressa col più vicino e copre col secondo, marca le
   linee di passaggio, gioca palla a terra sulle linee libere, filtranti alle punte, tira quando vede la porta, rinvia
   sotto pressione in area. Il portiere si piazza, si prepara e para sui tiri, esce sulle palle libere e sull'uomo solo.
4. Punti deboli noti: tira poco e da lontano; i contrasti sono pochi e semplici (si ruba palla soprattutto
   sulle linee di passaggio); il portiere para meno di quello del gioco (non sceglie lui il tuffo); niente
   pressing alto organizzato, niente cross mirati, niente tattiche dal menu (la formazione del menu non conta); con
   «Originale» tutto torna come prima. Per tornare indietro basta rimettere «Originale».
