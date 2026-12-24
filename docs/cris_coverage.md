<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# CRIS backend coverage

`src/xxasm_cris.c` assembles Axis CRIS (v0..v10: ETRAX 1..100LX; the common
v10/v32 subset; CRISv32: ETRAX FS, ARTPEC-3) from the forms of cdisasm's
CRIS table (`cdisasm/tools/data/cris/cris_forms.txt`, 356 forms after
expansion, 190 mnemonics: 278 forms on v0..v10, 276 on the common CPU, 238
on v32). It has no table of its own: each operand is parsed by its kind and
written into the form's fields, the fields must hold every value exactly,
and the bytes must decode again as one instruction of the same size and
opcode word. Of the forms that take the operands, the shortest wins.

The table was written from the Axis CRIS / CRISv32 programmer's manuals
(field layout, addressing modes, mnemonics) and checked against GNU binutils
2.47 (objdump `-m cris`, `-m crisv32`, `-m cris:common_v10_v32` and
cris-elf-as `--march=...`, run as black boxes only;
`cdisasm/tools/cris/probe.py`). No binutils source or table was used.
objdump has no CRIS `-M` options.

## Processors

| Name | CPU id | objdump machine | cris-elf-as |
|---|---|---|---|
| `cris`, `crisv10` | `0x00220000` | `cris` | `--march=v0_v10` (`v10`) |
| `criscommon` | `0x00220001` | `cris:common_v10_v32` | `--march=common_v10_v32` |
| `crisv32` | `0x00220002` | `crisv32` | `--march=v32` |

Little-endian only; mode 0 (`processor 0x00220002, 0`). Instructions are
16-bit aligned. cdisasm's common CPU decodes what objdump's
`cris:common_v10_v32` prints: the v10 decoding (prefixes, branch offsets
from the address + 2 / + 4, `$pc`) of the opcodes both CPUs have.

## Syntax

What objdump prints (cris-elf-as takes the same text). Registers with or
without `$`: `$r0`..`$r15`, `$sp` (r14), `$pc` (r15, v0..v10 and common)
or `$acr` (r15, v32); special registers by name (`$srp`, `$mof`,
`$dcr1/mof`, either half of a slash name, `$ccs`, ...) or `$p0`..`$p15`;
v32 support registers `$s0`..`$s15`. Immediates are plain numbers or
expressions; `.` is the current address; branch operands are absolute
targets (labels or numbers).

One statement is what cdisasm decodes as one instruction, so an address
prefix (v0..v10, common) is written inside the memory operand:

- `[$r1]`, `[$r1+]`: the plain modes; `0x1234` the immediate ([pc+]).
- `[$r1+4]`, `[$r1-200]`: bdap with the offset; a decimal offset takes the
  shortest prefix (quick, then 16-bit, then 32-bit), a hexadecimal one
  (`[$r1+0x10]`) the 32-bit one, as objdump prints 32-bit offsets in hex.
- `[$r1+$r2.b]`: biap; `[$r1+[$r2].w]`, `[$r1+[$r2+].d]`: bdap with a memory
  offset; `[[$r2]]`, `[[$r2+]]`, `[0x1000]`: dip.
- `[$r3=...]`: the instruction's own mode is `[$r3+]` (objdump's assignment
  form).
- `add.d [$r1+4],$r3,$r2`: three operands after a prefix (the last one is the
  `[Rs]` register); with two operands Rs is Rd, as cris-elf-as does.
- `push Rd` / `push Pd` (bdap -N,$sp + move to [$sp+]), `pop` (v0..v10),
  `setf`/`clearf` with flag letters (`cvznxibm` v10, `cvznxiup` v32), `ret`,
  `reti`, `retb`, `test.S`, `nop` (each CPU's own word).
- Byte and word immediates are the 16-bit words objdump prints:
  `move.b 0xff80,$r0` (cris-elf-as takes only 8-bit values).

Not assemblable (objdump prints them, nothing to encode): an immediate after
a 2-byte form that does not read `[pc+]` (stores, `test`, `movem` to memory,
...: objdump prints the next words), `bug0x2a` (`clear`, `rbf`, `sbfs` with
`[pc+]`), `??0x...` words, and the `case N: -> target` lines objdump prints
after a switch dispatch.

Differences from cris-elf-as:

- gas picks its own branch size (an 8-bit form when the offset fits) and
  its own prefix size; xxasm picks the shortest form for decimal offsets
  and the 32-bit prefix for hexadecimal ones, so an objdump text assembles
  back to the bytes it came from.
- gas `--march=common_v10_v32` has no prefixes (bdap, biap, dip), no `nop`
  and no other instruction whose word differs between v10 and v32
  ("Unknown opcode"), encodes branches with the v32 offset base, and takes
  `$pc` as a source for the `[$pc+]` mode; xxasm's `criscommon` follows
  objdump's common decoding (v10 offsets, prefixes, `$pc` is r15).

## Checks

- `tests/test_cris.c`: 174 checks: 137 encodings taken from cris-elf-as
  2.47 for the same text (v0_v10, common_v10_v32, v32, at 0x1000), the
  objdump spellings gas does not take (16-bit byte immediates, hex prefix
  offsets, assignment with `$pc`), labels, sizes, numeric processor ids,
  data, and 20 errors.
- `tests/test_cris_catalog.c` (decode, print, assemble, compare): every form
  on every CPU that has it, random operand bits and extension words; every
  prefix form before random memory instructions; push pairs. `--samples 40`,
  seeds 1, 3, 5, 7 (356 of 356 forms sampled, 2,560 prefixed samples each):
  44,332 / 44,288 / 44,257 / 44,306 texts pass, 907 / 953 / 983 / 927
  equivalent (other bytes, same text: the `[Rs]` field objdump does not print
  after a prefix, a 16-bit immediate prefix whose value fits the quick one,
  an 8- or 16-bit branch), 41 / 39 / 40 / 47 phantom immediates or `bug0x2a`
  counted apart, 0 gaps, 0 mismatches. The ctest runs 16 samples per form.
- `cdisasm/tools/cris/as_xcheck.py`: see the cdisasm-side counts in
  `~/.cache/cris-m32r-work/REPORT.md` (run with cris-elf-as 2.47, 20,000
  random records per CPU and seed).
