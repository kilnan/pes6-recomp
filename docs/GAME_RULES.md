# PES 6: l'arbitro e le regole (12/12)

Come il gioco decide che il gioco si ferma (tempo scaduto, fallo, fuorigioco, palla fuori, gol) e come prepara la
ripresa. Completa `GAME_INTERNALS.md` §9b (macchina a stati della partita, tipo di palla ferma, cronometro, punteggio),
che dava il *cosa* ma non il *chi lo decide*.

Legenda come in `GAME_INTERNALS.md`: **[F]** verificato (statico + visto dal vivo), **[I]** dedotto dal codice,
**[?]** aperto. Indirizzi della build PAL SLES-542.03, `game.ovl` (0x930000-0xCCD980).

## 1. Il giro dell'arbitro

Ogni frame di gioco (stato della partita `0xCBBDE0` livello 0 = 4, livello 1 = 1 "gioco") il tick di partita
`0x9E1DC0` chiama, dopo cursori (`0x999150`), giocatori (`0xAD0A20`) e il resto, **`0x9B6B90` = l'arbitro** [F statico]:

```
arbitro():                          // 0x9B6B90, ritorna 1 se ha fischiato
    if tempo_scaduto()   return 1   // 0xBC54E0
    if fallo()           return 1   // 0xB985A0
    if fuorigioco()      return 1   // 0xBC2630
    if fuori_o_gol() > 0 return 1   // 0x9B2870
    return 0
```

L'ordine conta: un fallo commesso nello stesso frame in cui la palla esce vince sulla rimessa.

Ogni controllo che decide di fermare il gioco chiama la stessa funzione, **`0xC00440(causa, codice)` = il fischio**,
con `codice = 0xC00390(causa)` [F statico, 12 chiamate in 8 funzioni].

## 2. Il fischio: `0xC00440(causa, codice)` [F]

Scrive il record del fischio e fa avanzare la macchina a stati:

| Indirizzo | Cosa |
|---|---|
| `0x5926FD` | 1 = c'è un fischio |
| `0x5926FE` | la **causa** (sotto) |
| `0x592700` | il **codice** (squadra/lato o tipo di uscita) |
| `0x5926FF` | indice della ripresa, da `0xC00070(causa, codice, palla x, palla z)`; con la tabella `0xC9A708` = `{7, 2, 6, 3, 1, 4}` dà il tipo (`0xB78E00`) |
| `0x591F24` | **tipo di palla ferma**, da `0xBFFEF0(causa, codice, ...)` |
| `0x592376` | solo per la causa 4 (fallo): da una tabella per zona (`0xC9EE80`) o 1 se il codice è 5 [I] |

Poi azzera alcuni stati (`0xCCBE44`, `0x592702`, `0xCCCC6A`, `0xCCD880...`) e chiama il setter della macchina a
stati `0x9E1D30` (livello 1 → 10, l'inizio della sequenza di interruzione 10 → 12 → 13 → 14 → 1 di
`GAME_INTERNALS.md` §9b).

### Le cause [F: viste tutte dal vivo]

| Causa | Chi la chiama | Significato | Tipo di palla ferma (`0x591F24`) |
|---|---|---|---|
| 1 | `0xBC54E0` (tempo) | **fine del tempo** (cronometro `0x591E0C` + recupero `0x591E10`, controllo `0xBC44F0`) | 7 (calcio d'inizio) |
| 2 | `0x9B1DC0` (da `0x9B2870`) | **gol** | 7 |
| 3 | `0x9B15F0`, `0x9B17F0`, `0x9B2300` (da `0x9B2870`); in rete `0xB29110` | **palla fuori** | dal codice, sotto |
| 4 | `0xB966A0` (da `0xB985A0`) | **fallo** (§4) | 1 punizione (visto 3 volte, codice 9, indice 4), oppure 4 [I: rigore] secondo il lato |
| 5 | `0xBC2630` | **fuorigioco** | 5, che diventa 1 (punizione indiretta) quando la palla è piazzata |

Tabelle in `0xBFFEF0` [F]: per le cause 0..5 `0xC9EE90` = `{7, 7, 7, -, -, 5}`; per la causa 3 il tipo viene dal
codice con `0xC9EEB0`:

| Codice (causa 3) | Tipo | Visto dal vivo |
|---|---|---|
| 1, 2 | 2 **rimessa laterale** | codice 2: palla a z ≈ −8.750 (oltre la linea laterale), ripresa sullo stesso x |
| 3, 4 | 6 **rimessa dal fondo** | codice 3: palla oltre la linea di porta (x ≈ −13.500) fuori dai pali, ripresa a (−12.217, ±2.088) |
| 5, 6 | 3 **calcio d'angolo** | codice 6: palla oltre la linea di porta, ripresa a (−13.433, ±8.457) |

La coppia di codici per ogni tipo è con ogni probabilità la squadra che batte (casa o ospiti) [I]. Il codice viene da
`0x9B2B30`, che guarda l'ultimo tocco (`0x591E57`, indice del giocatore) e dove è uscita la palla.

### Il codice per le altre cause: `0xC00390(causa)` [I]
Ritorna 5 se uno dei quattro controlli di rete (`0xB29D20`, `0xB29CE0`, `0xB29D60`, `0xB29DA0`) è vero, per le cause
2 e 3 il codice d'uscita di `0x9B2B30`, altrimenti 9 (visto: 9 per tempo scaduto, fuorigioco e calcio d'inizio).

## 3. Palla fuori e gol: `0x9B2870` → `0x9B2B30` [F]

`0x9B2B30` classifica dove la palla ha lasciato il campo, con le misure vere del campo nelle unità del gioco
(~255 per metro, `GAME_INTERNALS.md`):
- `|x| ≤ 13.490` (float `0x4652C800`): dentro le linee di porta;
- `|x| < 13.465` (`0x46526400`): ancora in campo;
- `|z| ≤ 939` (`0x446AC000`): tra i pali, cioè metà della porta, 3,68 m;
- `|y| < 625`: sotto la traversa, 2,45 m.

Con la palla oltre la linea di porta, tra i pali e sotto la traversa è gol (causa 2); fuori dai pali, rimessa dal fondo
o angolo secondo l'ultimo tocco; oltre la linea laterale, rimessa laterale. Gol visto dal vivo: vb14533, palla a
(−13.500, z −171), causa 2, codice 8, tipo 7.

## 4. Falli: `0xB985A0` [F il flusso e il vantaggio, I i dettagli]

```
fallo():                // 0xB985A0
    vantaggio()         // 0xB98470
    0xB97E60()          // [?] valuta il contatto (chiama 0x9B2B30, 0x98F0C0, 0xBBB8C0, 0xA07F50)
    0xB970C0()          // [?] (molti accessi a 0x59xxxx: probabilmente provvedimenti e cartellini)
    return 0xB966A0()   // il fischio (causa 4) se è dovuto
```

**Il blocco del fallo `0xCBCDD0`** [I, dalla lettura di `0xB98470`]:

| Offset | Indirizzo | Cosa |
|---|---|---|
| +0x00 | `0xCBCDD0` | u8: vantaggio in corso |
| +0x04 | `0xCBCDD4` | u32: frame passati dal fallo |
| +0x08 | `0xCBCDD8` | u8: fischio dovuto |
| +0x0C | `0xCBCDDC` | u32: azzerato quando il fischio diventa dovuto |
| +0x10 | `0xCBCDE0` | u8: passato a `0xBFFEF0` per scegliere tra punizione e rigore |
| +0x12 | `0xCBCDE2` | u8: indice del giocatore (0..22, 0xFF nessuno) |
| +0x16 | `0xCBCDE6` | u8: un valore che accorcia il vantaggio (limite = 8 − valore/10 frame) |
| +0x18 | `0xCBCDE8` | u16: ritardo; finché è > 0 il vantaggio non conta |

**Il vantaggio** (`0xB98470`): finché il flag è acceso conta i frame; oltre il limite segna il fischio dovuto. Se
intanto la squadra in possesso (`0x591E19`) è quella del giocatore del blocco, il vantaggio si chiude senza fischio.

**Dal vivo** (`rules_foul`, `match_cross_long.txt`, `PS2X_WATCH_RARE=CBCDD0:20`): tre falli, tutti fischiati come
causa 4, codice 9, tipo 1 (punizione), ripresa sul punto del fallo.
- vb6854: contatto; `+0x12` 0x15 → 0x16 (indice del giocatore) e il ritardo `+0x18` parte da 25 e scende di 1 per
  frame; il fischio arriva a vb6895 (41 vblank dopo, cioè 25 frame di gioco a frame alterni).
- vb11366: **vantaggio**. `+0x00` = 1 e `+0x04` conta 1, 2, ... 7 in 6 frame; con `+0x16` = 0x14 (20) il limite è
  8 − 20/10 = 6, superato a 7: vantaggio chiuso (vb11372), fischio dovuto, fischio a vb11405.
- vb11986: contatto (`+0x13` 4 → 6), fischio a vb12036.
- `+0x12` e `+0x13` sono due indici di giocatore (0..22) scritti a ogni contatto: con ogni probabilità chi commette e
  chi subisce [I]. `+0x1E` (`0xCBCDEE`) è un altro conto alla rovescia da 0x41, partito al calcio d'inizio [?].

## 5. Fuorigioco: `0xBC2630` [F la causa, I il resto]

Chiama `0xBC2C10`, `0x9B33A0` (posizione dei giocatori), `0xBDBB60` (lato d'attacco) e `0xAFBA70`. Visto dal vivo a
vb23744: causa 5, tipo 5; 124 vblank dopo il tipo diventa 1 (punizione) e la palla viene portata sul punto
dell'infrazione.

## 6. Tempo scaduto: `0xBC54E0` [F]

In una partita in rete (`0x591C09` = 5) il controllo passa a `0xB29110`, che usa le cause della rete (anche 3).
Altrimenti `0xBC44F0` controlla il cronometro (`0x591E0C`, recupero `0x591E10`, `0xCCCDE8`, `0xCCD2A0`, periodo
`0x591DCD`): se il tempo è finito chiama il fischio (causa 1) e manda l'evento `0x853220(−9, ...)` (con ogni
probabilità il triplice fischio). Visto a vb27209 (fine del 1° tempo).

## 7. Prove

Run headless deterministiche, build `work/harness-build-aistudy`, `tools/rewrite_run.sh`:
- `rules_cpu3`: `work/native/pads/cpu_vs_cpu.txt`, `PES6_REPLAY_SKIP=1`, `PS2X_WATCH_CHANGES=591F24` con
  `PS2X_WATCH_ALSO` sul record del fischio e la palla. Primo tempo intero: 1 calcio d'inizio, 2 angoli, 9 rimesse dal
  fondo, 2 rimesse laterali, 1 gol, 1 fuorigioco, fine del tempo. Nessun fallo. Il secondo tempo non partiva: la
  schermata di fine periodo aspetta START (§8).
- `rules_foul`: `work/native/pads/match_cross_long.txt` fino a vb32000 (primo tempo): 3 gol, 3 falli, 1 angolo,
  1 rimessa dal fondo, 2 rimesse laterali, fine del tempo a vb25367.
- `PES6_REPLAY_SKIP=1` (nuovo, `pes6_state.cpp`): preme START quando la macchina a stati è a (4, 12, 2). Lo stato 12
  del livello 1 non è solo il visore del replay: compare in ogni interruzione (sequenza 10 → 12 → 13 → 14), e il START
  lì non ha disturbato la partita.

## 8. Intervallo, secondo tempo e fischio finale [F]

Partita intera CPU contro CPU (`full_cpu`: `cpu_vs_cpu.txt`, `LOGIC=1` di `tools/rewrite_run.sh`, `PES6_REPLAY_SKIP=1`,
62.000 vblank in 5 minuti; docs/SPEED.md), macchina a stati `0xCBBDE0` (livelli 0..3) e periodo `0x591DCD`:

| vblank | Cosa | Macchina a stati |
|---|---|---|
| 27209 | fine del 1° tempo: fischio causa 1, tipo 7 | (4, 10, …) → (4, 12, 1, …) |
| 27929 | **schermata di fine periodo** | **(4, 12, 1, 8)**: aspetta START (X e CERCHIO non fanno niente) |
| 28115 | START accettato | (4, 12, 1, 10) → (4, 12, 2, 0) |
| 28467 | scena dell'intervallo | livello 0 = **3** |
| 28475 | sequenza del calcio d'inizio del 2° tempo | (4, 10, …) come al primo |
| 30151 | prima ripresa del 2° tempo | periodo `0x591DCD` = 1, cronometro di nuovo da 15.000 |
| 51373 | fine del 2° tempo: causa 1 | come a 27209 |
| 52093 | di nuovo (4, 12, 1, 8): START | |
| 52483 | fine della partita | livello 0 = **1**, poi scena 5 (menu) a vb52530 |

Dopo il fischio finale il gioco torna ai menu; lo script CPU contro CPU, che preme X a intervalli, avvia da lì una
seconda partita (scena 8 a vb53136, periodo 0, cronometro 15.000): non sono supplementari.

Fischi della partita (`0x591F24` ≠ 0, causa e codice dal record del fischio):
- **1° tempo:** 1 calcio d'inizio, 2 angoli, 9 rimesse dal fondo, 2 rimesse laterali, 1 gol (vb14533), 1 fuorigioco
  (tipo 5 a vb23744, punizione a vb23868), fine a vb27209: identico alla run in tempo reale di stanotte.
- **2° tempo:** 3 rimesse laterali, 6 rimesse dal fondo, 2 angoli, **3 gol** (vb46025, 47948, 49984, gli ultimi due
  con il cronometro a 0, cioè nel recupero), fine a vb51373. Nessun fallo, nessun rigore.
- **I codici della palla fuori si scambiano tra i tempi:** rimessa dal fondo 3 → 4, angolo 6 → 5, rimessa laterale
  2 → 1. Le squadre cambiano campo, quindi il codice dice la squadra o il lato del campo [I: quale dei due resta da
  separare con una partita in cui la stessa squadra batte in entrambi i tempi].

`PES6_REPLAY_SKIP` ora preme START anche in (4, 12, 1, 8) (`pes6_state.cpp`): le run di studio arrivano a fine partita.

## 9. Aperto

- [?] Chi registra il contatto (`0xB97E60`), i cartellini (`0xB970C0`), il rigore (tipo 4, mai visto: nessun fallo
  in area nelle run).
- [?] La sequenza di ripresa 10 → 12 → 13 → 14 → 1: chi piazza la palla (`0x5A0BA0`) e chi aspetta il battitore.
- [?] I supplementari e i rigori di fine partita (il secondo tempo è al §8).

## 10. Falli, cartellini e rigori: analisi statica e prima verifica (13/12)

Analisi statica di Codex (sola lettura, `work/dis/game.dis`); la verifica dal vivo è la run `rc_foul`
(`match_cross_long.txt`, `LOGIC`, fino a vb32.000, `PS2X_WATCH_CHANGES` sul blocco del fallo e sul record del fischio).
Corregge il §4: `0xB97E60` non valuta il contatto, programma il fischio; il fallo lo registra e lo gradua `0xB98610`.

**Il flusso** [F]:
```
0xB9CC30(A, B, ...)            contatto fra A (chi commette) e B (chi subisce)
    0xB9A770(out, A, B, ...)   valutazione fisica: tipo (+0), gravità (+4), vantaggio (+8)
    0xB98610(A, B, tipo, gravità, ritardo, vantaggio)   registra il fallo e calcola il provvedimento
0xB985A0()                     giro dell'arbitro (§4)
    0xB98470()                 finestra del vantaggio (confronta 0x591E19 con l'ID di chi commette, non la squadra)
    0xB97E60()                 programma o annulla il fischio (ritardi dal parametro T = 0x591BE4)
    0xB970C0()                 decide cosa fare del fallo in sospeso (fischio, vantaggio, provvedimento rimandato)
    0xB966A0(esito, 0xCBCD90)  fischio, oppure salva l'episodio per dopo (0xB94E80 / 0xB94D70)
```

**Il blocco del fallo `0xCBCDD0`**, campi nuovi: `+0x10` tipo del fallo, `+0x11` provvedimento (1 fallo semplice,
2 richiamo [I], 3 giallo, 4 rosso diretto), `+0x12` chi commette, `+0x13` chi subisce, `+0x14` pad di chi subisce + 1,
`+0x18` ritardo del fischio, `+0x20` tick dal fallo. Il punto del fallo è in `0x591E58/5C/60`.
- **Dal vivo [F]**: alla parola `0xCBCDE0` i byte sono tipo 0, provvedimento 1, chi commette 0x15 o 0x16, chi subisce
  0x0B (e 0x14/0x04, 0x16/0x06 negli altri falli); il ritardo parte da 25 (0x19) e scende di uno per frame. Dei cinque
  falli registrati (vb4.781, 6.854, 10.650, 11.366, 11.986) tre sono fischiati (vb6.895, 11.405, 12.036), tutti con
  causa 4 e indice di ripresa 4 (punizione) in `0x5926FE/FF`; gli altri due si chiudono senza fischio (vantaggio).

**I cartellini** [F statico; record e punti confermati dal vivo, cartellini non visti]: nessuna estrazione a sorte per
il cartellino. Ogni giocatore ha nel record della rosa (`0x592980 + squadra·0x6900 + posto·0x348`, passi esadecimali:
letti come decimali davano dati sbagliati; squadra e posto dall'attore `+0x12`, `+0x11`) i punti fallo: `+0xE4` confermati, `+0xE6` proposti; `+0xD5`
gialli, `+0xD6` rossi, `+0xD4` in campo. `0xB98610` somma la gravità ai punti e guarda quali soglie vengono superate:
basi {35, 50, 100, 100} (richiamo, primo giallo, giallo successivo, rosso), corrette dal profilo dell'arbitro
(`0xCBD09C`–`0xCBD09F`, un punto di parametro sposta la soglia di 1/4 · (49,5 − p)/49,5), con un minimo di gravità per
ognuna ({10, 40, 40, 100}). Il richiamo vale solo nel primo tempo o dopo il 15° minuto del secondo. Il profilo
dell'arbitro è scelto da `0x591BC6` (36 byte copiati da `0x3AC7F0 + 104·profilo + 62`). Alla ripresa (`0xBF9B10`,
evento 13) i punti proposti diventano confermati, `0xB94C80` conta il giallo o il rosso e `0xB94A70` espelle
(`+0xD4` = 0) con due gialli o un rosso.

**I rigori** [F statico, non visti dal vivo]: stessa causa e codice della punizione (4, 9), indice di ripresa 5,
tipo 4. È rigore un fallo di tipo 0 o 1 il cui punto cade nell'area di chi commette (|z| < 5160 e |x| > 9241, dal
lato della sua porta); la palla va a x = ±10649, z = 0 (`0xB798F0`), `0xB942B0` piazza i giocatori, il tiratore
(`0x591E4D`) e il portiere (`0x591E4E`).

**Dal vivo** (`rc_pts`, RAM a vb12.400): tutti i 22 giocatori in campo (`+0xD4` = 1), nomi giusti a `+0x148`, punti
fallo esattamente dei tre che hanno commesso falli: 0x16 21 (due falli), 0x14 7, 0x15 10 proposti e non ancora
confermati (l'ultimo fallo). Con le soglie di questo arbitro (30 a `0xCBD09C`–`0xCBD09F`) il giallo arriva verso 54
punti: nessun cartellino nel primo tempo, come si vede.

**Da verificare dal vivo**: un cartellino (serve una partita con più falli o un arbitro severo), un rigore,
l'espulsione e quando l'attore esce dal campo.
