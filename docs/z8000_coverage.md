# Z8000 backend coverage

`src/xxasm_z8000.c` assembles the Zilog Z8000 (Z8001 segmented, Z8002
non-segmented; big-endian words) from the forms of cdisasm's Z8000 table
(`cdisasm/tools/data/z8000/z8000_opcodes.txt`, 436 forms). It has no table
of its own: the fields, address and immediate words of every form of the
mnemonic are filled, and an encoding is kept only when cdisasm decodes it
again as the same form with the same length. Of the forms that fit, the
shortest wins (first in table order on a tie).

## Processors

| Name | cdisasm CPU | objdump / gas |
|---|---|---|
| `z8001` | `CDISASM_Z8000_CPU_Z8001` (segmented) | `-m z8001` / `z8k-coff-as` with `.z8001` |
| `z8002`, `z8000`, `z8k` | `CDISASM_Z8000_CPU_Z8002` (non-segmented) | `-m z8002` / `.z8002` |

## Syntax

What GNU objdump prints and z8k-coff-as reads:

- Registers `rh0-rh7 rl0-rl7`, `r0-r15`, `rr0-rr14`, `rq0-rq12`; objdump
  also prints odd pairs (`rr1`, `rq2`) from fields that hold them, and xxasm
  accepts them so that every decoded word assembles back (gas does not).
- Modes: `@rN`/`@rrN`, `#imm`, `addr`, `addr(rN)`, `rN(#disp)` /
  `rrN(#disp)`, `rN(rM)` / `rrN(rM)`.
- Conditions `f lt le ule ov/pe mi eq/z c/ult t ge gt ugt nov/po pl ne/nz
  nc/uge`; `setflg`/`resflg`/`comflg` `c,z,s,p` (and `v`); `di`/`ei`
  `vi,nvi`; `ldctl` `flags fcw refresh psapseg psapoff nspseg nspoff`;
  `ldctlb flags`. `jp`, `jr`, `ret` and `tcc` without a condition mean `t`.
- Relative operands (`jr`, `djnz`, `dbjnz`, `calr`, `ldr`, `ldrb`, `ldrl`,
  `ldar`) are target addresses, as objdump prints them.
- Byte immediates are stored in both bytes of the word, as Zilog's
  assemblers and gas do.
- Z8001 addresses are written as objdump prints them, `segment << 24 |
  offset`. The short (one-word) form is used when the offset fits in 8 bits
  and the expression has no symbol, else the long form; bit 31 set (gas's
  notation, `0x82005678`) forces the long form, `|addr|` the short one.
- objdump's texts for reserved and extended words (`rsvd...`, `ext...`,
  `brk...`) and `ldctl rN,<invld>` assemble back too.

## Checks

- `cdisasm/tests/test_z8000.c`: decoder texts from objdump, operands,
  flags, CPUs, API edges.
- `cdisasm/tools/validation/z8000_objdump_diff.py`: cdisasm vs objdump on
  all 65,536 first words for each machine with sampled extension words
  (two masked sets per second-word shape) and random inputs.
- `tests/test_z8000.c`: syntax, processor and error checks; non-segmented
  encodings from z8k-coff-as 2.47, the others decoded with objdump.
- `tests/test_z8000_catalog.c` (decode, print, assemble, compare): every
  first word with extension words 0000..., FFFF... and 2 random sets per
  second-word shape, on both CPUs; every form must be hit.
- `cdisasm/tools/z8000/as_xcheck.py`: xxasm vs z8k-coff-as on cdisasm text
  (up to 6 texts per mnemonic and operand shape), each text in its own
  8-byte slot. Differences it classifies rather than fails on:
  - gas leaves PC-relative displacements to the linker (no z8k linker is
    built), so those slots compare xxasm to the original bytes only;
  - relative `ldr`/`ldrb`/`ldrl`/`ldar` with a numeric operand: gas takes
    the number as `target - address`, objdump prints `address + 4 + disp`;
  - Z8001: gas does not read objdump's `segment << 24 | offset` notation
    for a plain number;
  - texts gas rejects: odd register pairs, `ldctl ...,flags` (gas has no
    `flags` name for `ldctl`), `<invld>` control registers, `rsvd`/`ext`/
    `brk` words.

The counts of the last runs are in the work report.
