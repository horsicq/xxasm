<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# H8/300 family backend coverage

`src/xxasm_h8300.c` assembles the Renesas (Hitachi) H8/300 family:
H8/300, H8/300H, H8S and H8SX, each H8/300H, H8S and H8SX also in normal
(16-bit address) mode. It has no table of its own: a statement is matched
against the print templates of cdisasm's H8/300 form table
(`cdisasm/tools/data/h8300/h8300_forms.txt`, 11,514 forms, 165
mnemonics), each operand token is parsed by the kind the form gives it (a
register of the form's table, a number, a branch target) and written into
the form's fields, and an encoding is accepted only when cdisasm decodes the
bytes again, on that processor in strict mode, to the same template with
the same operand values.

The table was derived from GNU binutils 2.47 run as a black box only
(`all-objdump -b binary -m h8300 ... h8300sxn`, `h8300-elf-as`):
`cdisasm/tools/h8300/` (exploration, bit-flip field inference, fitting) and
`cdisasm/tools/validation/h8300_objdump_diff.py`. No binutils source or
table was used.

## Processors

| Name | CPU id | Level | Address mode |
|---|---|---|---|
| `h8300` | 0x001D0000 | H8/300 | 16-bit |
| `h8300h` | 0x001D0001 | H8/300H | advanced (24-bit) |
| `h8300hn` | 0x001D0002 | H8/300H | normal (16-bit) |
| `h8300s` | 0x001D0003 | H8S | advanced |
| `h8300sn` | 0x001D0004 | H8S | normal |
| `h8300sx` | 0x001D0005 | H8SX | advanced |
| `h8300sxn` | 0x001D0006 | H8SX | normal |

Code and data are big-endian. A form above the processor's level is an
error ("not available on ..."). The level of every form is the lowest of
h8300, h8300h, h8300s, h8300sx whose `h8300-elf-as` assembles cdisasm's
text of an instance to the same bytes (`cdisasm/tools/h8300/levels.py`);
`ldm.l` / `stm.l` (an H8S addition) are therefore H8/300H: `h8300-elf-as
-mach=h8300h` assembles them. Forms gas assembles on no processor (texts objdump prints but gas does not
read) are H8SX. objdump decodes the same set for every machine; the normal
modes print like the advanced ones, so they share the advanced level.

## Syntax

What objdump prints, which is also h8300-elf-as's syntax:

- `mov.w @(0x1234:16,er0),r1`, `mov.b @0x12:8,r2h`, `mov.l @er1+,er2`,
  `bset #3,@er2`, `adds #4,sp`, `rts/l er0-er1`, `bfld #0x8e,@er7,r4l`,
  `mova/b.l @(0x1234:16,r0l.b),er0`, `jsr @@0x10`.
- Operand sizes (`:2`, `:3`, `:8`, `:16`, `:24`, `:32`) may be left out:
  the shortest form that holds the value is used.
- Branch targets are absolute addresses or expressions; `.` and `$` are the
  instruction address (`bra .+4`, as in gas). objdump's `.+N (0xADDR)` is
  read by its address and must name that displacement.
- `@@N` takes objdump's repeated `(0xN)` or nothing.
- On `h8300` the registers are written as that machine prints them
  (`@r0`, `@r1+`); `er0` is read too. `sp` is `er7` / `r7`.
- Blanks inside operands are ignored; case is ignored.

Choice among the forms that hold a statement: a canonical form before an
alternative encoding of the same text (marked `alt` in the table, e.g. the
2-byte `jsr @@N` at 0x5d00), then a number written in the style the form
prints (`#4` / `#0x4`), then the shortest encoding, then on equal length
the smaller bytes (unused bits clear, as h8300-elf-as emits them).

Differences from h8300-elf-as (all found by `cdisasm/tools/h8300/as_xcheck.py`;
xxasm's bytes always decode back to the statement):

- gas reads some texts as another instruction: `mov.l er6,@(0x0:2,er7)` is
  assembled as `mov.l er6,@er7`; `shll.l #0x4,er4` (the H8SX shift by an
  immediate) as the H8S `shll.l #4,er4`; `bra .+126` with the 16-bit
  displacement form (`.+124`); an index register `r3h.b` / `e6.w` as
  `r3l.b` / `r6.w`. xxasm keeps the text: what it assembles decodes to it.
- objdump prints register lists (`ldm`/`stm`, `rts/l`, `rte/l`) and some
  operand spellings gas does not read ("Invalid register list for ldm/stm",
  "expected register"); xxasm reads them.
- Without `-mach`, gas accepts H8SX encodings on the H8/300 too; xxasm keeps
  each processor to its level.

## Checks

Run on 2026-12-24 (binutils 2.47.20260726):

- `cdisasm/tools/validation/h8300_objdump_diff.py` (defaults, seed 6), each
  of the 7 machines: 1,268,960 inputs (every first 16-bit word with 4 random
  tails plus zero / 0xff tails, all 256 next bytes for 960 prefix words, 16
  random fillings per form, 200,000 random strings): same 1,268,960,
  unexplained 0.
- Neighbour probe (every fixed bit of 2 instances of every form flipped,
  h8300sx and h8300 machines, seed 77): 832,162 inputs, unexplained 0.
- `xxasm_h8300_tests`: 8,608 checks (8,582 of them h8300-elf-as encodings
  from `cdisasm/tools/h8300/make_tests.py`), 0 failures.
- cdisasm `cdisasm_h8300_tests`: 11,692 checks (11,663 objdump cases), 0
  failures.
- `xxasm_h8300_catalog_audit`: 11,514 forms, 11,514 sampled, pass 76,468,
  equivalent 16,804, gaps 0, mismatches 0.
- `as_xcheck.py` texts / identical / gas-other-text / gas-rejects /
  different / xxasm-rejects:
  - h8300sx (seed 1): 109,832 / 109,700 / 27 / 105 / 0 / 0
  - h8300s (seed 2): 19,998 / 19,956 / 8 / 34 / 0 / 0
  - h8300h (seed 2): 19,220 / 19,178 / 8 / 34 / 0 / 0
  - h8300 (seed 2): 17,477 / 17,469 / 1 / 7 / 0 / 0
