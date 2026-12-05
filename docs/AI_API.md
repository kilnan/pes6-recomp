# L'API dell'AI: il confine misurato fra "decidere" ed "eseguire" (5/12)

Obiettivo (brief del capo progetto): un'AI alternativa che controlla **tutti gli 11 giocatori** di una squadra (o entrambe)
attraverso un'API vera, **senza pad virtuale e senza scorciatoie**. Il prototipo col pad (`docs/MOD_AI.md`) resta com'è.
Codice: `recomp/game/ai_api.h` (tipi pubblici), `ai_api.cpp` (aggancio, misura, instradamento), `ai_api_fields.h` (il
confine, una riga per campo), `ai_api_policy.h` (le policy), `ai_api_trace.h` (solo build privata di traccia).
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

Prossimi passi, in ordine:
1. **portiere e battitore** attraverso l'API: dividere `0x9E02F0` (decisione `0xC567F0` contro esecuzione) con la
   stessa misura (`PES6_AIAPI_FNS=c567f0`), poi la prova del §4 per il modo 0; le riprese della squadra della policy
   (oggi all'AI del gioco) e la coppia delle palle ferme (`0x953400`/`0x944A50`, dentro `0x96F290`);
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
