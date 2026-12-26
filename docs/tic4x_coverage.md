<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# TMS320C3x / TMS320C4x backend coverage

`src/xxasm_tic4x.c` assembles the TI TMS320C3x and TMS320C4x floating-point
DSPs from cdisasm's form tables. It has no table of its own: the mnemonic
is looked up in the table, each operand is parsed by its kind and written
into the form's fields, and the word must decode again as the same form.

| Table (`cdisasm/tools/data/tic4x/`) | CPU id | Forms | Mnemonics |
|---|---|---|---|
| `tic4x_forms.txt` | `CDISASM_TIC4X_CPU_C3X` | 706 (40 parallel pairs) | 262 |
| `tic4x_forms.txt` | `CDISASM_TIC4X_CPU_C4X` | 1,093 (42 parallel pairs) | 403 |
| `tic30_forms.txt` | `CDISASM_TIC4X_CPU_C30` | 721 (40 parallel pairs) | 280 |

The tables were written from the TI TMS320C3x User's Guide (SPRU031) and
TMS320C4x User's Guide (SPRU063) (opcode layouts, addressing modes,
condition codes, parallel instructions, the short float format) and checked
against GNU binutils 2.47 run as black boxes only (`all-objdump`,
`tic4x-coff-as`, `tic30-unknown-coff-as`; `cdisasm/tools/tic4x/probe.py`).
No binutils source or table was used.

## Processors

| Name | CPU | Words stored | Syntax |
|---|---|---|---|
| `tms320c3x`, `c3x` | C3x | little-endian | `objdump -m tms320c3x` |
| `tms320c3xbe` | C3x | big-endian (mode 1) | the same |
| `tms320c4x`, `c4x`, `tic4x` | C4x | little-endian | `objdump -m tms320c4x` |
| `tms320c4xbe` | C4x | big-endian (mode 1) | the same |
| `tms320c30`, `c30`, `tic30` | C30 | big-endian | `objdump -m tms320c30` (binutils' older tic30 disassembler) |
| `tms320c30le` | C30 | little-endian (mode 1) | the same |

The default byte order of each id is the one its objdump reads from a raw
file (`-b binary -m tms320c3x/tms320c4x`: little-endian words whatever
`-EB`/`-EL` says; `-m tms320c30`: big-endian). Data directives (`dw`, `dd`,
...) follow the byte order of the processor.

## Address units

The DSPs are word-addressed: one instruction is one 32-bit word and an
address counts words. xxasm's output, location counter and labels count
bytes (4 per instruction). Branch targets, the C3x absolute addresses of
`br`/`brd`/`call`/`rptb` and direct addresses (`@addr`: the low 16 bits are
encoded; a C3x/C4x value up to 32 bits is taken, as cdisasm prints one with
a data page) are **word** addresses and are written as they are. A label
used as a branch target must therefore be divided by 4: `bu start/4`. The
word address of the instruction itself, which PC-relative operands need, is
the location counter / 4; an instruction at a byte address that is not a
multiple of 4 is an error.

A branch, call or `rptb` target that is nothing but a label (`br start`) or
the location counter (`br $`) is a byte address where a word address is
needed. The value is encoded as written, and
`xxasm_assemble_with_diagnostics` reports a warning
(`XXASM_DIAGNOSTIC_WARNING`, "... write 'start/4'"). `start/4`, any other
expression, an `equ` constant and a number are silent; so is the tms320c30
displacement operand, which is not a target.

Float literals (`ldf 2.5,r0`: digits, an optional `.` and an optional
decimal exponent) are read by the backend itself and not by `strtod`: the
decimal point is always `.`, whatever `LC_NUMERIC` of the process is (an
application that calls `setlocale(LC_ALL, "")` under a German or Russian
locale would otherwise read `2.55` as 2). cdisasm prints them the same way.

TI's second names of seven conditions are accepted in every conditional
mnemonic (`bz`, `bnzd`, `callnc`, `ldin`, `ldfnn`, `dbnz`, `retsz`,
`trapp`, `bzat`): `c` = `lo`, `nc` = `hs`, `z` = `eq`, `nz` = `ne`,
`p` = `gt`, `n` = `lt`, `nn` = `ge`. `tic4x-coff-as` gives the same words;
cdisasm prints the names of objdump.

## Syntax: tms320c3x, tms320c4x

What cdisasm and objdump print, case-insensitive; one statement is one word.

- Two operands `addi r1,r0`, `ldi 5,r4`, `ldi @0x1234,r0`,
  `sti r0,*+ar0(5)`; three operands `addi r0,*+ar0(1),r0`; C4x only:
  `addi 5,r1,r2`, `addi *+ar1(3),*+ar2(5),r2`, `lda`, `ldhi`, `ldpk`,
  `lb0`..`mh1`, `mpyshi`, `mpyuhi`, `rcpf`, `rsqrf`, `toieee`, `frieee`,
  `laj`, `lat`, `rptbd`, `bCONDat`/`af`, `ldep`, `ldpe`, `r8`-`r11`.
- Indirect: `*+arN(d)`, `*-arN(d)`, `*++arN(d)`, `*--arN(d)`, `*arN++(d)`,
  `*arN--(d)`, `*arN++(d)%`, `*arN--(d)%` with d = 0..255, `ir0` or `ir1`;
  `*arN`; `*arN++(ir0)b`. Without `(d)` the displacement is 1, as in TI's
  assembler. Three-operand and parallel instructions have no displacement
  field: only 1 (C4x `*+arN(d)` three-operand forms: d = 0..31).
- A parallel pair is one statement: `mpyf *+ar0(1),*+ar0(1),r0 || addf r0,r0,r2`,
  `ldi *ar1,r3 || sti r6,*-ar2(1)`.
- TI's `3` suffix is accepted (`addi3 r0,r1,r2`, `mpyf3 ... || addf3 ...`);
  `cmpi3`/`cmpf3`/`tstb3 a,b` select the three-operand opcode, `cmpi a,b`
  the two-operand one (objdump prints both as `cmpi a,b`).
- `nop` is `nop r0`; on the C4x `ie`, `if`, `iof` are accepted for `die`,
  `iie`, `iif`; a C4x `sti` immediate may be written -16..-1 for 16..31.
- Branches take the target word address: conditional branches, `dbCOND`,
  `callCOND` (and C4x `lajCOND`) are PC-relative (target - address - 1,
  delayed forms - 3; 16 bits); `br`, `brd`, `call`, `rptb` are an absolute
  24-bit address on the C3x and PC-relative (24 bits) on the C4x.
- `trapCOND n`: C3x n = 0..31, written as TI's vector 0x20 + n; C4x 0..511.

### Float immediates

`ldf 2.550781,r0`: any decimal number. It is rounded to the nearest 16-bit
short float (4-bit exponent -7..7, sign, 11-bit fraction; 0.0 is 0x8000)
and must be 0 or have a magnitude in [2^-7, 256); otherwise the statement
is an error. cdisasm prints the value with `%f` (6 decimals), which
identifies the encoding: all 61,440 non-zero short floats print distinct
texts and assemble back to the same word (catalog round trip). The 4,096
encodings with exponent -8 are all 0.0 and assemble to 0x8000.

## Syntax: tms320c30, tms320c30le

The text of `objdump -m tms320c30` as cdisasm prints it for
`CDISASM_TIC4X_CPU_C30` (a parallel pair on one line, joined by ` || `;
objdump prints the second half on a line of its own):

- three-operand and parallel mnemonics carry the 3: `addi3 r4,*+ar1,r0`,
  `mpyf3 *+ar1(ir0),*-ar2(ir0),r1 || addf3 r5,r6,r2`; `addi r1,r0,r2` is an
  error;
- `b`/`bd`, `dbu`/`dbd`, `trap`, `reti`, `rets` for the unconditional
  forms. `db` is xxasm's data directive and never reaches the backend:
  write `dbu ar1,5` for objdump's `db ar1,5` (`dbud` is taken for `dbd`);
- the operand of a conditional branch, `dbCOND` and `callCOND` is the
  signed 16-bit **displacement** (`b 16`, `dbned ar1,-4`), as objdump prints
  it, not a target; `br`/`brd`/`call`/`rptb` take the 24-bit field
  (`br 0x1FFFFF`);
- `*+ar1` in a three-operand or parallel instruction (TI's `(1)` is
  accepted), `*+ar2(5)` elsewhere; `@0x1234` (16 bits, no data page);
  `trap 0x5`; `ldp 0x120000` (the page shifted left by 16, 0..0xFF0000);
- floats are read with that objdump's value model: the exponent field is
  taken unsigned (0..15) and exponent 8 is 0.0, so the value must be 0 or
  in [1, 256), [512, 65536), [-256, -1) or [-65536, -512). objdump prints
  two decimals (`ldf 2.55,r0`), which do not identify the encoding: the
  nearest encoding is taken. A value half a mantissa step or more past the
  end of a range is an error and is not rounded in (`ldf 256,r0`,
  `ldf 65535,r0`, `ldf 65536,r0`, `ldf -512,r0`); only `-1.00`, the text of
  -1.000488, is taken (checked for all 65,536 values: the text
  assembles to a word that prints the same text; 47,162 are the same word);
- bits that objdump does not look at are written as TI defines them
  (`push`/`pop`, the rotates, `rpts`, the trap vector 0x20 + n,
  `swi` = 0x66000000);
- `ldi N,dp` with N = 0..255 is encoded as written; objdump (and cdisasm)
  print it as `ldp`;
- a text with a blank operand (`absf ,r3`, `addc3 r4,,r2`, `absf ar1`:
  cdisasm's and objdump's text for a register number 28..31 or an indirect
  mode 26..31) is not accepted.

## Checks

Commands are run under `systemd-run --user --scope -p MemoryMax=4G`;
binutils 2.47.

- cdisasm differential `cdisasm/tools/validation/tic4x_objdump_diff.py`
  (cdisasm text against objdump text, word for word):
  `--structured 2 --random 4000000` per CPU id (every value of the low 16
  bits for each value of the top 11 bits with two destination registers,
  every value of the top 16 bits with the low values 0..255 and
  0xFF00..0xFFFF, 4,000,000 random words, the level 1 set):
  306,350,390 words each for tms320c3x, tms320c4x and tms320c30,
  **0 differences** (invalid in objdump: 215,072,981 / 185,937,600 /
  127,523,525, invalid in cdisasm too). `--structured 1 --random 300000`
  (660,502 words per CPU id) plain, `--big`, `--no-track` and with
  `--vma 0x7ffff000`, `0xfffff000`, `0x123456789000`: 0 differences in
  all 18 runs. The ctest `cdisasm_tic4x_objdump_differential` runs
  `--structured 1 --random 20000` for the three ids.
- There is no residual class: the tms320c30 texts with blank operands are
  reproduced as they are.
- `cdisasm/tests/test_tic4x.c`: 6,427 checks (objdump-confirmed texts for
  the three ids, operands, flags, targets, data page, byte order, table
  consistency).
- `tests/test_tic4x.c`: 314 syntax, alias, range, byte-order, data
  directive and error checks; 78 C3x and 48 C4x encodings are the words
  `tic4x-coff-as -m30` / `-m40` emits for the same text, 78 C30 encodings
  those of `tic30-unknown-coff-as`.
- `tests/test_tic4x_catalog.c` (decode, print, assemble, compare; every
  form of every id), `--samples 64`, seeds 1 / 3 / 5:

  | CPU | forms | pass | equivalent | blank | gaps | mismatches |
  |---|---|---|---|---|---|---|
  | tms320c3x | 706 | 34,753 / 34,796 / 34,761 | 517 / 517 / 512 | 0 | 0 | 0 |
  | tms320c4x | 1,093 | 53,909 / 53,926 / 53,992 | 1,045 / 1,035 / 1,021 | 0 | 0 | 0 |
  | tms320c30 | 721 | 36,534 / 36,656 / 36,548 | 2,880 / 2,857 / 2,816 | 6,730 / 6,631 / 6,780 | 0 | 0 |

  "equivalent" = another word that prints the same text. C3x/C4x: a short
  float with exponent -8 (0.0 whatever the mantissa); a register in an
  indirect field of a parallel pair (`stf r7,r4 || ...`, which objdump
  prints from the bytes 0xE0..0xFF) where the table's first matching form
  is taken; C4x `*+arN(1)` operands, which exist both as a C3x indirect
  byte and as a C4x 5-bit-displacement byte. C30: float immediates (two
  decimals), an index-register indirect whose unused displacement bits
  are set, `swi` at 0x65/0x67, `nop` with a blank operand. "blank" = C30
  texts with a blank operand, which xxasm rejects by design. The ctest
  runs 48 samples per form.
- `cdisasm/tools/tic4x/as_xcheck.py` (cdisasm texts of 12 sampled words per
  form, assembled by xxasm and by gas; seed 1):

  | CPU / gas | texts | identical | gas rejects | gas emits another word | xxasm differs |
  |---|---|---|---|---|---|
  | tms320c3x / `tic4x-coff-as -m30` | 4,338 | 3,629 | 621 | 88 | 0 |
  | tms320c4x / `tic4x-coff-as -m40` | 7,279 | 6,399 | 719 | 161 | 0 |
  | tms320c30 / `tic30-unknown-coff-as` | 6,685 (+1,181 blank, skipped) | 5,032 | 1,155 | 498 | 0 |

  gas rejects, C3x / C4x: 565 / 644 "Register must be Rn" (objdump prints
  any register in a float or parallel register field, gas wants r0-r7 or
  r0-r11); 56 / 67 "Invalid operands" of a parallel pair (register where
  gas wants an indirect operand); C4x 8 `sti` immediates 16..31 ("too
  large": gas takes -16..15). gas emits another word, C3x / C4x: 84 / 157
  operands with a zero displacement (`*+arN(0)`, `*arN++(0)`), which gas folds to
  `*arN` (another, equivalent addressing mode; xxasm keeps the mode
  written); 4 / 4 float immediates where gas's conversion of the 6-decimal
  text gives the neighbouring mantissa (xxasm rounds to nearest and gets
  the word back).
  C30: 1,155 rejects "The first/second/third operand doesn't match" (same
  register-class rules); 239 `dbCOND ar,disp` for which that gas emits
  0xFFFFxxxx (not an instruction); 210 `trapCOND`, where that gas sets bit
  23 as well (objdump prints the same text; xxasm writes TI's
  0x74000020 + n, as tic4x-coff-as -m30 does); 49 float immediates (that
  gas uses another conversion, e.g. 0x7800 for -7686.00).

## Limits

- Labels count bytes; divide by 4 for branch targets (see Address units).
- No data-page tracking: `@addr` encodes the low 16 bits; the page is the
  program's business (`ldp`/`ldpk`).
- tms320c30: branch operands are displacements, `db` must be written
  `dbu`, blank-operand texts are not assemblable, floats outside that
  objdump's value model (e.g. 0.5, 300.0) have no encoding there. Use
  `tms320c3x` for the TI value model and target operands.
- Where several encodings print the same text, the first form of the
  table is used; the others cannot be selected.
