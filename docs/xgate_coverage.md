<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# XGATE backend coverage

`src/xxasm_xgate.c` assembles the NXP/Freescale XGATE (the RISC
co-processor of the S12X families, MC9S12XD/XE/XF/XS) from the forms of
cdisasm's XGATE table (`cdisasm/tools/data/xgate/xgate_opcodes.txt`:
88 forms, 64 mnemonics, 62,428 of the 65,536 words are instructions). It has
no table of its own: the operands are written into the fields of the first
form whose operand kinds fit, and the word must decode again as that form
with those operands.

XGATE is a target of its own (CPU group `0x002F0000`), not a profile of the
M680X group: its instructions are fixed 16-bit words with their own
registers and have nothing in common with the HCS12 encodings.

The table follows the XGATE block guide (S12XGATEV2/V3 in the MC9S12XEP100
reference manual: instruction coding and glossary) and was checked against
GNU binutils 2.47.20260726 (`all-objdump -m xgate` / `-m m9s12xg` and
`xgate-elf-as`, run as black boxes only; `cdisasm/tools/xgate/probe.py`).
No binutils source or table was used.

## Processor

| Name | CPU id | Byte order | Notes |
|---|---|---|---|
| `xgate`, `m9s12xg` | `0x002F0000` (`CDISASM_XGATE_CPU_XGATE`) | big-endian | 16-bit addresses; every instruction is one 16-bit word |

Data (`dw`, `dd`) is big-endian. cdisasm also knows the CPU as `s12xgate`
and `generic`.

## Syntax

What cdisasm prints, which is GNU objdump's text, in any case:

- registers `R0`-`R7`, `CCR`, `PC`;
- immediates `#n`: 8 bits (-128..255) for `andl` `andh` `bitl` `bith`
  `orl` `orh` `xnorl` `xnorh` `subl` `subh` `cmpl` `cpch` `addl` `addh`
  `ldl` `ldh`; a shift count 0..15 (0 shifts by 16); a semaphore number
  0..7 for `csem` / `ssem`;
- memory: `(R2, #5)` (offset 0..31), `(R2, R3)`, `(R2, R3+)`, `(R2, -R3)`;
- branch operands: `*N` / `*+N` / `*-N` (from the instruction's address),
  or a target address or label; targets are word aligned, -510..+512 bytes
  for the conditional branches and -1022..+1024 for `bra`; addresses wrap
  at 64 KB.

Also accepted (the block guide's aliases; cdisasm prints them with
`CDISASM_XGATE_FORMAT_ALIASES`, objdump never does):

| Statement | Assembled as |
|---|---|
| `mov RD, RS` | `or RD, R0, RS` |
| `com RD, RS`, `com RD` | `xnor RD, R0, RS` (`RS` = `RD`) |
| `neg RD, RS`, `neg RD` | `sub RD, R0, RS` (`RS` = `RD`) |
| `tst RS` | `sub R0, RS, R0` |
| `cmp RS1, RS2` | `sub R0, RS1, RS2` |
| `cpc RS1, RS2` | `sbc R0, RS1, RS2` |
| `bhs`, `blo` | `bcc`, `bcs` |
| `ldw RD, #n` | `ldl RD, #low` then `ldh RD, #high` (two words) |
| `add` / `and` / `bit` / `or` / `sub` / `xnor RD, #n` | the `...l` then the `...h` instruction |
| `cmp RS, #n` | `cmpl RS, #low` then `cpch RS, #high` |

The 16-bit immediate n is -32768..65535, or a symbol.

## Differences from objdump

`cdisasm/tools/validation/xgate_objdump_diff.py` compares every word with
both objdump machines. cdisasm's default text is `-m xgate`'s;
`CDISASM_XGATE_FORMAT_M9S12XG` gives `-m m9s12xg`'s (shift counts as `#0xf`
instead of `#0x0f`, branch operands as the target address instead of `*N`).
The two machines decode the same 62,428 words.

| What | objdump 2.47 | cdisasm |
|---|---|---|
| branch note | `-m xgate` appends two blanks and `Abs* 0x0x<target>` to branches (targets below 0 or above 64 KB as 32-bit numbers) | no note; the target is `branch_target` (16-bit) |
| immediate note | `-m xgate` appends ` Abs* 0x0x<hhll>` to some `addl` `addh` `andl` `andh` `cmpl` `cpch` `ldl` `ldh` `subl` `subh`: it depends on the instructions before (objdump keeps the name of an earlier 8-bit immediate instruction and compares instruction groups, not registers), `ll` is the low byte of the word before | no note: it is a property of the listing, not of the instruction |
| target prefix | `-m m9s12xg` prints targets as `0x0x8002` | `0x8002` |
| branch-minus-one | a displacement field of all ones (a branch to itself: target = address + 2 - 2; gas assembles `bcc .` to `21FF`): `-m xgate` prints `*-512` (`*-1024` for `bra`) and a target that much lower; `-m m9s12xg` prints the right target | `*0` |

The diff tool models the notes exactly (it predicts every note and its
value), so no line is skipped; branch-minus-one is the one known
difference (15 of the 65,536 words: `21FF`, `23FF`, ... `3BFF`, `3FFF`).

## Differences from xgate-elf-as

- gas takes no `*N` operand; it takes `.+N`, labels and addresses.
  xxasm takes `*N`, labels and addresses.
- gas rejects negative 8-bit immediates (`andl r1,#-1`); xxasm takes
  -128..255.
- gas has the 16-bit immediate forms of `ldw`, `add`, `and`, `sub`, `cmp`
  only; `or`, `xnor`, `bit` with a 16-bit immediate are the block guide's.
- gas 2.47 assembles `neg r1` (one operand) as a `sub R1, ...` whose
  source fields are not R1's and change with the statements before it
  (`19 08` or `19 80` were seen); xxasm assembles the block guide's
  `sub R1, R0, R1` (`19 04`).

## Limits

- One instruction set; no XGATE version or device options.
- No relaxation of out-of-range branches; no `%hi` / `%lo` style operators
  (use `ldw` or expressions such as `#(sym >> 8)`).
- Semaphore numbers, shift counts and offsets must be constants in range;
  a shift count of 16 is written `#0`, as cdisasm prints it.

## Checks

All run on 2026-12-25 with GNU binutils 2.47.20260726, in builds with
`-fsanitize=address,undefined` (no report).

- `cdisasm/tools/isa_codegen/generate_xgate.py --check`: the generated
  table is current; the generator rejects overlapping forms, fields that do
  not belong to an operand, and a valid-word count other than 62,428.
- `cdisasm/tests/test_xgate.c`: 176 checks. All 65,536 words: 62,428
  decode, all 88 forms are hit, every word is rebuilt from its decoded
  operands and the form's fixed bits, branch targets and operand kinds are
  consistent; 119 text vectors (objdump's text, both styles, aliases,
  words that are no instruction); API, flags, truncation, error paths.
- `cdisasm/tools/validation/xgate_objdump_diff.py` (ctest
  `cdisasm_xgate_objdump_differential`, `--strict`): all 65,536 words in
  ascending order, all 65,536 in a shuffled order, and 65,536 random words,
  each against `-m xgate` and `-m m9s12xg`: 0 unexplained. Ascending and
  shuffled: 131,057 of 131,072 comparisons identical (with the modelled
  notes), 15 branch-minus-one. A run with 1,000,000 random words (seed 7):
  1,999,797 identical, 203 branch-minus-one, 0 unexplained.
- `tests/test_xgate.c`: 156 checks (116 encodings, 40 errors); encodings
  are xgate-elf-as's where it takes the statement.
- `tests/test_xgate_catalog.c` (decode, print, assemble, compare): all
  62,428 instruction words in the four text styles: 249,712 pass, 0 gaps,
  0 mismatches, 88 of 88 forms.
- `cdisasm/tools/xgate/gas_xcheck.py`: all 62,428 words (cdisasm's text,
  branches as `.+N` for gas) assembled by xxasm and by xgate-elf-as:
  62,428 byte-identical, none rejected. 356 alias statements and 240
  16-bit immediate statements: 588 identical, 8 `neg Rd` where gas is
  wrong (above), 0 unexplained.
