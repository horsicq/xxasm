<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# H8/300 family backend coverage

`src/xxasm_h8300.c` assembles the Renesas (Hitachi) H8/300 family:
H8/300, H8/300H, H8S and H8SX, each H8/300H, H8S and H8SX also in normal
(16-bit address) mode. It has no table of its own: a statement is matched
against the print templates of cdisasm's H8/300 form table
(`cdisasm/tools/data/h8300/h8300_forms.txt`, @FORMS@ forms, @NAMES@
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
forms gas assembles on no processor (texts objdump prints but gas does not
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

The shortest encoding wins; on equal length the form with more fixed bits
(the one cdisasm tries first).

Differences from h8300-elf-as: @GASDIFF@

## Checks

@CHECKS@
