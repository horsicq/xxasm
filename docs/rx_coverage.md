<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# RX backend coverage

`src/xxasm_rx.c` assembles the Renesas RX family (RXv1, RXv2, RXv3 and the
RXv3 double-precision FPU) from the forms of cdisasm's RX table
(`cdisasm/tools/data/rx/rx_forms.txt`, 1,124 forms after expansion,
231 mnemonics). It has no table of its own: each operand is parsed by the
kind the form gives it and written into the form's fields, and an encoding
is accepted only when cdisasm decodes the bytes again as the same mnemonic
with the same operands (`cdisasm_rx_decode`, operand by operand).

The table was written from the Renesas RX Family software manuals (RXv1,
RXv2, RXv3 instruction set architecture) and checked against GNU binutils
2.47 (objdump `-m rx`, `rx:v2`, `rx:v3` and `rx-elf-as`, run as black boxes
only: `cdisasm/tools/rx/probe.py`, `cdisasm/tools/validation/rx_objdump_diff.py`,
`cdisasm/tools/rx/as_xcheck.py`). No binutils source or table was used.

## Processors

| Name | CPU id | Instructions |
|---|---|---|
| `rx`, `rxv1` | 0x001C0000 | RXv1 with the FPU (rx-elf-as default) |
| `rxv2` | 0x001C0001 | + RXv2 |
| `rxv3` | 0x001C0002 | + RXv3 |
| `rxv3-dfpu` | 0x001C0003 | + double-precision FPU |
| `rx100`, `rx200` | 0x001C0004/5 | RXv1 without the FPU |
| `rx600` | 0x001C0006 | RXv1 with the FPU |
| `rx610` | 0x001C0007 | RXv1 with the FPU, no MVTIPL |

Each has a `-be` twin (`rx-be`, `rxv2-be`, ..., `rx610-be`): mode 1,
big-endian data. Instructions are a little-endian byte stream on every RX
(rx-elf-as `--mbig-endian-data` does not change code); the mode only makes
data (`dw`, `dd`, ...) big-endian. Numeric form: `processor 0x001C000N, MODE`
(MODE 0 little-endian data, 1 big-endian data).

An instruction the CPU does not have is an error ("not available on ...").
The FPU instructions (fadd, fsub, fmul, fdiv, fcmp, ftoi, round, fsqrt,
ftou and their immediate/three-register forms) need the FPU, as rx-elf-as
`-mcpu=rx100/rx200` says. Following the manuals rather than rx-elf-as:
fsqrt, ftou and utof are RXv2 (rx-elf-as 2.47 takes them for RXv1 too), and
`mvtipl` is rejected on `rx610` (rx-elf-as takes it). `itof` and `utof` do
not need the FPU (as rx-elf-as).

## Syntax

What objdump prints, which is also rx-elf-as's syntax:

- `mov.l #0x12345678, r1`, `add 16[r2].l, r3`, `mov.b [r1, r2], r3`,
  `mov.l r2, [r1+]`, `mov.l [-r1], r2`, `pushm r1-r5`, `mvtc #0x80000, intb`,
  `setpsw i`, `mvfachi #1, a1, r0`, `dadd dr3, dr2, dr0`, `dpopm.l dpsw-decnt`.
- Immediates take `#`; displacements and branch targets are expressions
  (numbers, labels, `$`). Targets are absolute.
- Registers `r0`-`r15` (`sp` = `r0`), control registers `psw`, `pc`, `usp`,
  `fpsw`, `bpsw`, `bpc`, `isp`, `fintv`, `intb`, `extb`, PSW flags
  `c z s o i u`, accumulators `a0 a1`, `dr0`-`dr15`, `drh0`-`drh15`,
  `drl0`-`drl15`, `dpsw dcmr decnt depc`. Case is ignored.
- Memory suffixes `.b .w .l .ub .uw` (after `]`) select the memex size as
  printed; `[r1]` without a suffix is the `.l` memex form or a mov-class
  operand.
- A mnemonic without its size takes `.l` (`mov`, `push`); a branch without
  its size (`bra`, `bsr`, `beq`, `bgt`, ...) takes the shortest of `.s`
  `.b` `.w` `.a` that reaches (`.l` for a register).
- `add #imm, rd` without a `.s`-sized form is `add #imm, rd, rd`, and
  `sub #imm, rd` beyond `#15` is `add #-imm, rd, rd`, as rx-elf-as does.
- objdump's `nop ; INSN` (an alias encoding) is written `INSN`: `;` starts
  a comment.

The shortest form is used; on a tie a dedicated form wins over an
alternative one (a memory-operand form used with a register, an li-sized
immediate form: `CDISASM_RX_FORM_ALTERNATIVE`), as rx-elf-as chooses
(`bclr #7, r5` -> `7a 75`, `cmp #47, r6` -> `75 56 2f`, `bmeq #2, r3` ->
`fd e2 03`); else the first form of the table.

Differences from rx-elf-as:

- An explicit zero displacement (`0[r1]`) keeps the displacement form the
  text names (as cdisasm printed it); gas drops it.
- `itod` / `ftod` / `utod rS, drN`: rx-elf-as puts `S` where objdump (and
  cdisasm) read `N`, so objdump prints gas's bytes as `itod rN, drS`.
  xxasm follows the decoder (`itod r1, dr2` -> `fd 77 81 29`).
- bfmov / bfmovz: objdump's three printed immediates are not the operands
  gas reads; xxasm takes the printed values (the first encoding that
  prints them).
- `mov.b` / `mov.w #imm` with an immediate wider than the size (which
  objdump prints from such encodings): xxasm keeps the value in a field that
  holds it; gas keeps the low bits.
- xxasm takes what objdump prints but gas rejects: reversed or `r0`
  ranges (`pushm r7-r5`, `popm r0-r1`, `rtsd #8, r0-r3`), `mov.b #imm, rN`,
  branch targets that wrap around 0, `mvfac* #3`.
- Data is not reordered or relaxed by sections; `align`/`org` are xxasm's.

## Checks

- `tests/test_rx.c`: 160 syntax, size-selection, branch, alias, CPU,
  data-byte-order and error checks; 111 of them are rx-elf-as 2.47
  encodings of the same text (`-mcpu=rxv3-dfpu`; `itod` is the one taken
  from the decoder instead, see above).
- `tests/test_rx_catalog.c` (decode, print, assemble, compare): every
  form. `--samples 40`, seeds 1, 3, 5: 42,839 / 42,838 / 42,835 texts give
  the same bytes, 2,094 / 2,098 / 2,088 equivalent (other bytes that print
  the same text: a wider field than needed, an alias encoding, an ignored
  bit), 0 gaps, 0 mismatches, all 1,124 forms sampled. The ctest runs 16
  samples per form (16,940 pass, 1,029 equivalent, seed default).
- `cdisasm/tools/rx/as_xcheck.py`: cdisasm texts of random byte strings
  valid for the CPU (strict mode), assembled by xxasm and by rx-elf-as
  2.47 (`objcopy -O binary -j P`), 20,000 texts per run:
  - seed 1, `rxv1` / `rx100` / `rx610`: 19,634 identical, 11 same text,
    8 zero-dsp, 10 gas alias, 40 imm-truncated, 297 gas rejects;
  - seed 1, `rxv2` / `rxv3` / `rxv3-dfpu` (and `rxv3-dfpu` with
    `--mbig-endian-data`): 19,639 identical, 11 same text, 8 zero-dsp,
    10 gas alias, 40 imm-truncated, 292 gas rejects;
  - `rxv3-dfpu` seeds 2 / 3: 19,668 / 19,670 identical, 12 / 7 same text,
    10 / 10 zero-dsp, 15 / 7 gas alias, 36 / 53 imm-truncated,
    259 / 253 gas rejects;
  - `--per-form 8` (8 fillings of every form, `rxv3-dfpu`): 8,968 texts,
    8,479 identical, 14 same text, 5 zero-dsp, 2 bfmov, 22 gas-swapped
    (itod/ftod/utod), 61 imm-truncated, 385 gas rejects (360 `mov.b/w #imm, rN`);
  - every run: 0 different, 0 xxasm rejects. "Same text" are the
    over-wide `mov.b`/`mov.w` immediates, for which gas takes a wider
    immediate field.
