# The options save that stopped the boot (25 November, session 44)

## Symptom

After a session the game re-saved `BESLES-54203PES6OPT` with byte 0x1712 changed from 0xb3 to 0xb2 (checksum at
0x1410 one lower in bit 16). The next boot searched `\F_SOUND.AFS` (French commentary, not on the European disc) and
stayed black after the memory card: `title.ovl` never loaded.

## What the byte is [F]

The options file stores its blocks obfuscated: each 32-bit word = (value XOR 0x7AB3684C) + key[i mod 446], with the
446 signed key bytes at 0x658290 (`memorycard.ovl`, encoder at 0x6374D0). The small block at file offset 0x140C
(u32 size 0x4F4, u32 checksum = sum of the encoded words, u32, then the data from 0x1418) decodes to the option block
the game keeps at `*0x530C40` (`Pes6OptionData_GetBase`, 0x223BE0). File byte 0x1712 = block offset 0x2FA.

Block offsets 0x2F5.. (`0x2211F0` returns base + 0x2F5): +2, +3, +4 are three volumes (clamped to 15), **+5 = the
commentary language** (0 = English on this disc). At load the memory-card code copies it into the game's language
table `0x529AA0[0]` (`0x1CDA70(0, value)`); when the options are compared/saved (0x2E8688) the table value is written
back to +0x2FA; at boot `0x180BB0` turns it into the letter of the sound archive (0 → `E_SOUND.AFS`, 1 → `F_SOUND.AFS`).

## Cause: a dropped branch delay slot in the recompiled code [F]

`memorycard.ovl` 0x648690..0x6486AC (applies the loaded options):

```
648690  jal   0x26E190        ; set volume 3 (tail-jumps to 0x251630, which leaves a1 = 1)
648694  li    a0,15
648698  b     0x6486AC
64869C  lbu   a1,5(s1)        ; delay slot: a1 = commentary language from the option block
...
6486AC  jal   0x1CDA70        ; language table[0] = a1
6486B0  move  a0,zero
```

The function map had a function start at 0x64869C, i.e. **in the delay slot of the `b`**, so the function before
it ended at 0x648698 with the branch as its last instruction. PS2Recomp's `FunctionEmitter` then used a synthetic NOP
for the missing delay slot (`makeSyntheticDelaySlot` in `ps2xRecomp/src/lib/function_emitter.cpp`) and the branch
went to 0x6486AC without executing `lbu a1,5(s1)`. `a1` still held 1 from the volume call, so the language table got
1 after every load, and the next options save wrote it to the card. Checked with a probe on 0x1CDA70: before the fix
`a1=1` with the block byte 0, after the fix `a1=0` (runs `work/optsave/watch1`, `fix1`).

Why the start was there: `tools/funcmaps.py` accepts the target of a `jal` found in another image as a function start
("xjal", unique candidate). The word 0x0C1921A7 at offset 0x4B38 of `https.ovl` (data, not code) decodes as
`jal 0x64869C`. The function map is still built that way; the recompiler fix makes such splits harmless.

So it is a recompiler bug (silent NOP instead of the real delay slot), exposed by a wrong function boundary in our
map. Not original game behaviour.

## Fix

- `ps2xRecomp/src/lib/function_emitter.cpp` (in `recomp/patches/ps2recomp-local.patch`): when a branch's delay slot
  lies past the end of the function, decode the real instruction from the code section (`readCodeWord`) instead of a
  NOP, with a warning in the recompiler report (`delay slot 0x... lies past the function end`).
- Regenerated: `memorycard`, `main`, `game` (`recomp/tools/recompile_images.py . memorycard main game`, then
  `postprocess.py`). The scan `work/optsave/check_split.py work/funcmaps` lists every function whose last instruction
  is a branch with a non-NOP delay slot outside it; in the offline images there were four, all fixed now:

  | image | function | branch | delay slot that was dropped |
  |---|---|---|---|
  | memorycard | 0x6483C0 | `b 0x6486AC` | `lbu a1,5(s1)` (the commentary language) |
  | main | 0x1CC700 | `beqz v1,0x1CCC18` | `movz s4,v0,s4` |
  | game | 0xAA1110 | `b ...` | `li s4,1` |
  | main | 0x10891C | `jr ra` | `addiu sp,sp,-64` (the next function's first instruction; 0x10891C is probably never called) |

  The other three effects were not looked at (no symptom known); they now run as on the console.
- Kept as a safety net: `recomp/fix_options_save.py` (called by `recomp/play.sh`) repairs a card saved before the fix.
  A card with byte 0x1712 = 0xb2 still hangs without it (that is now the game reading a saved "commentary language 1").

## Upstream issue (draft, not posted)

**Title:** Recompiler emits a NOP instead of the real delay slot when a branch is the last instruction of a function

**Description.** `FunctionEmitter::emit` (`ps2xRecomp/src/lib/function_emitter.cpp`) handles a branch/jump whose delay
slot is not among the function's decoded instructions by substituting `makeSyntheticDelaySlot()` (`sll $0,$0,0`).
This happens whenever the function list (Ghidra export / `ghidra_output` CSV / heuristics) places the next function's
start on a delay slot, which real code does not do but heuristic maps and some exports do (e.g. a data word that
decodes as a `jal` to that address). The instruction in the delay slot is then silently never executed, on both the
taken and the not-taken path.

**Minimal reproduction.** Any ELF with

```
0x1000:  addiu a1, zero, 1
0x1004:  b     0x1010
0x1008:  addiu a1, zero, 2      # delay slot
0x100c:  nop
0x1010:  jr    ra
0x1014:  nop
```

and a function CSV that lists `func_00001000,0x1000,0x1008` and `func_00001008,0x1008,0x1018`. The generated
`func_00001000` ends with

```
if (branch_taken_0x1004) { ctx->pc = 0x1010u; return; }
ctx->pc = 0x100Cu;
```

so after it `a1` is 1 instead of 2. On PES6 (SLES-54203) this lost the commentary language when the options were
loaded, and the next options save made the game look for a sound archive that is not on the disc.

**Suggested fix.** Decode the real word at `branch + 4` from the ELF (it is code by definition) when it is outside the
function, and report it; or extend the function range by one instruction when its last instruction has a delay slot.
Our patch does the first (`readCodeWord` + `R5900Decoder().decodeInstruction`, warning `delay slot ... lies past the
function end`).
