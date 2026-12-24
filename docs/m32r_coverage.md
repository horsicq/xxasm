<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# M32R backend coverage

`src/xxasm_m32r.c` assembles the Renesas M32R family (M32R, M32RX, M32R2)
from the forms of cdisasm's M32R table
(`cdisasm/tools/data/m32r/m32r_forms.txt`, 154 forms, 115 mnemonics:
97 16-bit and 57 32-bit forms). It has no table of its own: each operand is
parsed by its kind and written into the form's fields, the fields must hold
every value exactly, and the instruction must decode again.

The table was written from the Renesas M32R family software manuals (field
layout, mnemonics) and checked against GNU binutils 2.47 (objdump and
m32r-elf-as, run as black boxes only; `cdisasm/tools/m32r/probe.py`,
`probe_cpus.py`). No binutils source or table was used.

## Processors

| Name | CPU | Byte order | Instructions |
|---|---|---|---|
| `m32r` | M32R | big-endian | forms `m32r-elf-as -m32r` accepts; `||` only with a nop |
| `m32rx` | M32RX | big-endian | forms `m32r-elf-as -m32rx` accepts |
| `m32r2` | M32R2 | big-endian | forms `m32r-elf-as -m32r2` accepts (every form) |
| `m32rle`, `m32rxle`, `m32r2le` | the same | little-endian | the same |

Little-endian is objdump's `-EL`: the whole 32-bit word is stored
byte-reversed. Data (`dw`, `dd`) follows the processor's byte order. The
numeric form is `processor 0x00230000+N, MODE` (N 0..2, MODE 0 big, 1 little).

The per-CPU sets are what m32r-elf-as 2.47 accepts, not the manuals: its
`-m32rx` rejects `pcmpbz`, `jc`, `jnc`, `sc`, `snc`, `sat*`, the 3-operand
`mulwhi/mulwlo/macwhi/macwlo ...,a1` and `stb/sth @R+` (only `-m32r2`
takes them), and rejects `divb`, `divub`, `divuh`, `remb`, `remh`, `remub`,
`remuh` ("for the M32R2 only"), which its `-m32r` takes; `divh` and the
other M32RX instructions are taken by all three (its `-m32r` is permissive). objdump prints
every form for every machine; so does cdisasm unless
`CDISASM_M32R_MODE_STRICT` is set.

## Syntax

What objdump prints, which is also m32r-elf-as's syntax. One statement is
one 32-bit word:

- `ld24 r3,0x123456`, `add3 r1,r2,#-1`, `ld r1,@(4,r2)`, `bset #0x7,@(-1,r2)`:
  a 32-bit instruction.
- `add r1,r2`: a 16-bit instruction alone, stored as `add r1,r2 || nop`,
  the padding m32r-elf-as uses.
- `add r1,r2 -> ld r3,@r4` (sequential) and `add r1,r2 || ld r3,@r4`
  (parallel): two 16-bit instructions.
- A mnemonic with both sizes (`ldi`, `bra`, `bl`, `bc`, `bnc`, `bcl`,
  `bncl`) alone takes the 32-bit form, as cdisasm prints a 32-bit word
  without `->`/`||`; inside a pair the 16-bit one. `.s` / `.l` (`bra.s`,
  `bl.l`) and `ldi8` / `ldi16` choose the size, as in m32r-elf-as.
- Branch operands are absolute targets (numbers or labels; `$` is the
  current word). 16-bit branches are relative to the word address in both
  slots.
- Memory: `@r2`, `@r2+`, `@+r2`, `@-r2`, `@(disp,r2)`; `push`/`pop`
  (`st r1,@-sp` / `ld r1,@sp+` are accepted too).
- Registers `r0`-`r15`, `fp`, `lr`, `sp`; control registers `psw`, `cbr`,
  `spi`, `spu`, `evb`, `bpc`, `bbpsw`, `bbpc`, `cr0`-`cr15`; accumulators
  `a0`, `a1`. Defaults may be written out: `mulhi r1,r2,a0`,
  `rach a0,a1,#1`, `mvtachi r1,a0`.
- Immediates take an optional `#` before numbers; `ld24` takes either.

Differences from m32r-elf-as:

- Two 16-bit statements on separate lines are two words (each padded with
  `|| nop`); gas packs them into one sequential word. Write `a -> b` for
  that.
- gas relaxes a lone `ldi`/branch to the 16-bit form; xxasm takes the
  32-bit form (the same 4 bytes, the text cdisasm prints).
- gas rejects some parallel pairs (same execution pipeline, same
  destination register) and swaps `a || branch` into `branch || a`; xxasm
  takes every pair that decodes, in the written order (only on `m32r` must
  one of them be a nop).
- Reserved accumulator numbers print as `???` (as objdump prints them) and
  are not assemblable.

## Checks

- `tests/test_m32r.c`: 94 syntax, pair, padding, size-selection, branch,
  CPU, byte-order and error checks; encodings from m32r-elf-as 2.47
  (`-m32r2`) where it takes the same text.
- `tests/test_m32r_catalog.c` (decode, print, assemble, compare): every
  form, 16-bit forms in both slots. `--samples 40`, seeds 1, 3, 5, 7:
  9,604 / 9,644 / 9,620 / 9,626 texts pass, 0 equivalent, 0 gaps,
  0 mismatches; 298-318 texts per seed name a reserved accumulator (`???`)
  and are counted apart. The ctest runs 16 samples per form.
- `cdisasm/tools/m32r/as_xcheck.py`: cdisasm texts of random valid words
  (seeds 1-3, 20,000 each) assembled by xxasm (`m32r2`) and by
  m32r-elf-as 2.47 (`objcopy -O binary`): 17,495 / 17,575 / 17,613
  byte-identical, 0 different. Not compared: 147-193 texts per seed with
  `???`; 718-761 texts gas rejects (its parallel-pair checks: 379-418
  "same execution pipeline", 332-341 "same destination register"; 6-11
  sequential pairs of a branch or trap and an instruction with a `#` first
  operand, which gas's `->` parser misreads); 1,504-1,568 parallel pairs
  that gas assembles swapped (branch first). Little-endian is not
  cross-checked: this m32r-elf-as has no little-endian object format
  (`elf32-m32rle` unknown); `test_m32r.c` checks the byte order.
