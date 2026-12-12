# Il pad nativo: il primo confine chiuso (12/12)

`PES6_PAD_NATIVE=1` (spento per difetto). Il livello pad del gioco legge direttamente i controller dell'host:
niente libpad emulato, niente negoziazione dei modi. È il primo confine del censimento (`BOUNDARY_CENSUS.md`
§11.1, §14) chiuso sulla pista A di `PORT_PLAN.md`. Codice: `recomp/runtime/pes6_pad.cpp`.

## 1. Come legge i pad il gioco [F]

Quattro funzioni sue intorno a libpad di Sony:

| Funzione | Nome | Cosa fa |
|---|---|---|
| `0x155510` | `Pes6Pad_Init` | init di libmtap e libpad, apre 2 porte × 4 slot (i buffer DMA = gli 8 record), livello di avviso, azzera i record, la maschera `0x3E9838` e le fasi |
| `0x155140` | `Pes6Pad_Enumerate` | per porta: multitap → slot `0xF << 4·porta` nella maschera `0x3E9838`, altrimenti solo lo slot A |
| `0x155680` | `Pes6Pad_Setup` | negoziazione per controller, fase in `+0x100`: 0 `InfoMode` → modo principale analogico bloccato (1) → stato della richiesta → attuatori (`+0x104..0x109` allineamento, `+0x10A..0x10F` valori) (5) → modo pressione (3/4) → 6 pronto |
| `0x1551D0` | `Pes6Pad_Read(logico, out)` | controller logico → fisico (`0x3C73A0`), `scePadGetState`, `Setup` finché la fase non è 6, `scePadRead` nel buffer di 32 byte `+0x110`, poi il record logico di 20 byte `out` che usa il resto del gioco |

- **Record [F]**: `0x50D8C0 + fisico·0x140` (fisico = porta·4 + slot). `+0x000` area DMA di libpad, `+0x100` fase,
  `+0x110` il buffer DualShock 2: 0 stato, 1 modo, 2–3 tasti attivi bassi, 4–7 levette rx ry lx ly, 8–19
  pressioni.
- **Chiamanti [F]**: solo `0x154550` (il ciclo sugli 8 controller logici, record `0x50D4B0 + i·0x58`) chiama
  `0x1551D0` e ne ignora il valore di ritorno. `0x154640` elabora poi solo il record logico.
- **Record logico [F]**: `out[0..1]` tasti, `[2..5]` levette, `[6..17]` pressioni, `[18]` stato (0 = letto,
  0xFF = niente).

## 2. La versione nativa

- `0x1551D0`: un controller che l'host dà per collegato è pronto subito. Fase 6, e gli stessi byte degli attuatori
  che lascerebbe la negoziazione: `0,1,FF,FF,FF,FF` e 6 zeri.
- Il buffer è riempito nel formato che libpad del runtime dà a un pad analogico con le pressioni attive: stato 0,
  modo `0x73`, tasti e levette dall'host, pressione `0xFF` per ogni tasto premuto.
- La fonte è `ps2_stubs::readPadNow`: l'override dello script (`PS2X_PAD_SCRIPT`) quando è attivo, altrimenti
  `PSPadBackend` (GLFW/GameController e tastiera). È la stessa fonte del percorso emulato.
- Il resto di `0x1551D0` è il codice del gioco portato 1:1: slot vuoti, pressioni sintetiche quando il modo non è
  `0x79`, copia nel record logico.
- `0x155510` apre le due porte del multitap (libmtap è già un servizio dell'host, `pes6_mtap.cpp`) e azzera record,
  maschera e fasi.
- `0x155680` non è più raggiungibile: è una funzione vuota, così una chiamata spuria non può eseguire libpad.
- **Non più usati** con l'interruttore: `scePadInit`, `PortOpen`, `GetState`, `Read`, `InfoMode`, `SetMainMode`,
  `GetReqState`, `InfoAct`, `SetActAlign`, `SetActDirect`, `InfoPressMode`, `EnterPressMode`, `SetWarningLevel`.
  Sono 20 siti del gioco, e la macchina a stati di libpad in `Kernel/Stubs/Pad.cpp` non serve più a questo gioco.
- **Il primo tentativo** ha saltato l'apertura del multitap: `sceMtapGetConnection` rispondeva 0 e il gioco
  restava alla scena 1/0/0. Il secondo leggeva solo `PSPadBackend`, mentre lo script del pad passa dall'override
  di `Pad.cpp`, e il gioco non vedeva le pressioni. Da qui `readPadNow`.

## 3. Verifica [F]

Run `LOGIC` di 12.000 vblank con lo script `mc_to_match_noentrance` (menu col pad, poi la partita), confrontata con
la stessa run senza interruttore:

- **Scene identiche** (`scenes.txt`) per tutta la run. Lo scratchpad (`spr`) è identico a ogni riga
  `[statehash]`, cioè ogni 50 vblank.
- **RAM a confronto** con `PS2X_STATE_DUMP_AT` (ora scrive anche `iop_ram_<vb>.bin`). A vblank 2.000 differiscono
  8 byte. A 6.000 e 11.000 tutte le differenze sono nell'audio:
  - lo stato di streaming CRI e i suoi handle (`0x377000`–`0x396FFF`, i numeri di sequenza degli oggetti DTX a
    `0x385940`);
  - i buffer PCM (`0x560140`–`0x582AE3`);
  - i contatori audio a `0x3E9BE8` (scritti da `0x255700`–`0x255834`) e due puntatori agli handle ADX
    (`0x50E448`, `0x51B828`);
  - la RAM dell'IOP.

  Giocatori (`0x58E5B0`), stato della partita (`0x591Dxx`), palla, record dei pad: identici.
- **Perché l'audio si sposta**: il percorso emulato faceva più lavoro sull'EE (negoziazione e chiamate HLE di
  libpad). Cambia il conto dei cicli dell'EE, quindi l'intreccio con l'IOP, quindi la fase dello streaming audio.
  Bit per bit, quindi, il pad nativo appartiene alla **pista libera**: stesso codice di gioco, tempi diversi.
  Per restare esatti bisognerebbe far pagare alla versione nativa i cicli del percorso emulato (come fanno le
  riscritture, `REWRITE.md` §2), negoziazione compresa, cioè riprodurre i tempi di libpad. Non ne vale la pena.
- **Partita intera CPU contro CPU** (`cpu_vs_cpu.txt`, 62.000 vblank, `PES6_REPLAY_SKIP`): qui **diverge**. Il
  caricamento della partita (scena 5 → 9) finisce un vblank dopo (vb6133 invece di 6132), e da lì la partita si gioca
  in un altro modo (la schermata dopo la partita arriva a vb53029 invece di 52530). La catena è quella dell'audio: meno cicli sull'EE, un intreccio
  diverso con l'IOP, tempi del CD diversi, un caricamento che chiude un frame più tardi. Nella run da 12.000 vblank
  nessun caricamento era caduto a cavallo di un frame.
- **Col muro dei tempi** (`PS2X_IOP_FRAME_CLOCK`, `PORT_PLAN.md` §5, 12/12): la stessa partita intera, con e senza
  pad nativo, resta **la stessa partita**. IOP e scratchpad identici in tutte le 1.237 impronte, scene identiche al
  vblank; nella RAM dell'EE restano solo l'istante di partenza di un allarme dell'SDK (`0x3F0BD0`, letto dal timer 2, e la sua copia nello stack), due numeri
  di bind RPC (`0x3FB6A4`, `0x58C694`) e stack morto. Il pad nativo è quindi verificato bit per bit su una partita
  intera, nel modo col muro.
- **Senza interruttore**: il binario nuovo dà gli stessi 239 hash del binario di prima delle modifiche, su 12.000
  vblank. Sulla partita intera dà lo stesso hash finale della partita di riferimento del mattino
  (`45f4b3a4a4379e93` a vb61950).
- **Ripetibilità**: due run con l'interruttore danno gli stessi hash.

## 4. Cosa manca

- Provarlo nell'app, con pad veri e collegamento a caldo: a una disconnessione la fase torna a 0, a una
  riconnessione il pad è pronto subito.
- La vibrazione: i due soli siti di `scePadSetActDirect` sono nella negoziazione e scrivono zeri. Se il gioco vibra
  da un'altra strada, oggi non lo vediamo [?].
- `0x1554D0` (fine dei pad, chiama `0x1118E0` con una RPC) resta com'è: si usa all'uscita.
