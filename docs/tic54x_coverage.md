<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# TMS320C54x backend coverage

`src/xxasm_tic54x.c` assembles the TI TMS320C54x fixed-point DSP from the
forms of cdisasm's C54x table
(`cdisasm/tools/data/tic54x/tic54x_forms.txt`: 224 forms, 145 mnemonics;
13 of the forms are TI's parallel instructions and 5 sit on the 6Fxx page,
whose last word is a second opcode word). It has no table of its own: the
operands are matched against a form's operand kinds and written into its
fields, and the words must decode again as the same form.

The table was written from TI's TMS320C54x DSP Reference Set, Volume 2:
Mnemonic Instruction Set (SPRU172: opcode layouts, operand fields,
mnemonics, the parallel instructions) and checked against GNU binutils
2.47 (objdump `-m tms320c54x` and `tic54x-coff-as`, run as black boxes
only; `cdisasm/tools/tic54x/probe.py`, `as_xcheck.py`). No binutils source
or table was used.

## Processors

| Name | CPU id | Mode | Words |
|---|---|---|---|
| `tms320c54x`, `c54x`, `tic54x` | 0x002B0000 | 0 | little-endian (what `objdump -b binary` reads) |
| `tms320c54xbe` | 0x002B0000 | 1 | big-endian |

There is one CPU id: objdump has one C54x machine and decodes the far
(extended addressing) instructions always. Data (`dw`, `dd`) follows the
mode. The numeric form is `processor 0x002B0000, MODE`.

## Address units

The C54x is word-addressed (16-bit words).

- cdisasm: `code`, `code_size` and the decoder's return value are bytes (an
  instruction is 1, 2 or 3 words = 2, 4 or 6 bytes); the address passed in,
  `instruction.address`, every address operand and `branch_target` are word
  addresses. The next instruction is at `address + size / 2`.
  `cdisasm_tic54x_decode_words` works on words directly.
- `objdump -b binary -m tms320c54x` does the same (2 octets per address
  unit) and reads each word little-endian whatever `-EB`/`-EL` says.
- xxasm emits bytes; its location counter and labels count bytes, while
  pmad/dmad/far operands are word addresses written as they are. A label
  used as a C54x address must be halved: `b start/2`. No C54x instruction
  is PC-relative, so no encoding depends on the location.
- A branch, call or `rptb` target (pmad or far address) that is nothing but
  a label (`b start`) or the location counter (`b $`) is a byte address
  where a word address is needed. The value is encoded as written, and
  `xxasm_assemble_with_diagnostics` reports a warning
  (`XXASM_DIAGNOSTIC_WARNING`, "... write 'start/2'"). `start/2`, any other
  expression, an `equ` constant and a number are silent, and so are data
  operands (`stm #start,ar1`, `ld *(start),a`).

## Syntax

What cdisasm and objdump print, case-insensitive:

```
add *ar3+,a              ld #5,a                  stl a,DP+0x12
add *ar4(0x94c),14,a,b   mar *+ar3(5)%            ld *(0x1234),b
bc 0x1234,ntc, nbio      xc 2,aeq, aov            rc bgt
st a,*ar4 || add *ar3,a  ld *ar3,a || mac *ar4,b
ssbx st1,sxm             ldm ar2,a                portr pa5,DP+0x12
```

- Smem: `DP+0xNN` (direct), `*ARx`, `*ARx-`, `*ARx+`, `*+ARx`, `*ARx-0B`,
  `*ARx-0`, `*ARx+0`, `*ARx+0B`, `*ARx-%`, `*ARx-0%`, `*ARx+%`, `*ARx+0%`,
  and with an lk word `*ARx(lk)`, `*+ARx(lk)`, `*+ARx(lk)%`, `*(lk)`.
  Xmem/Ymem: `*ARx`, `*ARx-`, `*ARx+`, `*ARx+0%` with AR2..AR5.
- A parallel instruction (`st || add/sub/ld/mpy/mac/macr/mas/masr`,
  `ld || mac/macr/mas/masr`) is one statement and one opcode word.
- Also accepted, as TI's assembler and gas take them: a direct address
  without `DP+` (its low 7 bits are used), a memory-mapped register as
  `MMR(n)` or a number, a port as a plain number, a status bit as a number,
  `ssbx sxm` without the register, and optional operands written out
  (`add #5,0,a,a`).
- An immediate that fits a short and a long form (`ld #5,a`: `e805` or
  `f020 0005`; `rpt #5`) takes the short one when it is a plain number and
  the long one when it is an expression with symbols, so that the size
  never depends on a symbol's value.

## Validation

| Check | Result |
|---|---|
| cdisasm vs objdump, every opcode word (65,536) x 8 extension-word pairs + 1,000,000 random triples | 1,524,288 records, 0 differences |
| the same with big-endian words (cdisasm) at VMA 0x7f0000, 3 pairs + 200,000 random | 396,608 records, 0 differences |
| every second word and every third word (65,536 each) after 10 opcodes (6Fxx page with and without lk, 3-word forms, branches, far) | 1,310,720 records, 0 differences |
| xxasm catalog round trip (`xxasm_tic54x_catalog_tests --samples 400`) | 224 forms: 86,574 pass, 2,523 equivalent, 503 reserved, 0 gaps, 0 mismatches |
| xxasm vs `tic54x-coff-as -mfar-mode` (`as_xcheck.py --per-form 40 --seed 7`) | 6,877 texts: 6,794 identical, 65 rejected by gas, 18 other words from gas, 0 xxasm failures |
| syntax test (`tests/test_tic54x.c`) | 106 checks; of its 77 single-statement encodings 73 are what gas emits (the others are noted below) |

In the differential the text (objdump's trailing blanks removed) and the
length in words must both be identical.

## Known differences

Against objdump:

- objdump pads the mnemonic column even when nothing follows (`rc` with a
  condition code that tests nothing prints `rc     `); cdisasm writes no
  trailing blanks. Nothing else differs in `-b binary` output.
- When objdump disassembles an object file with symbols it prints address
  operands symbolically (`1234 <.text+0x1234>`); cdisasm prints what
  objdump prints for a raw binary (`0x1234`).
- cdisasm reproduces objdump's texts for codes TI does not define: the
  condition lists that test nothing (`bc 0x5,`), `a??`/`b??`/`??`
  conditions, `m1f` for MMR 0x1f, `MMR(n)` for unnamed registers, `idle 3`
  for both K codes 01 and 11, direct operands of `banz`, any register pair
  of `mvmm`. xxasm does not assemble the texts with an empty or `??`
  condition (counted as "reserved" in the catalog audit).

Against gas (`tic54x-coff-as`):

- gas does not take `DP+0xNN`, `paN` or `MMR(n)`; the cross-check hands it
  the plain numbers. It needs `.mmregs` for register names and
  `-mfar-mode` for the far instructions.
- gas rejects (65 of 6,877): `banz`/`banzd` with a direct operand (41; TI
  allows only an indirect one), `mvmm` with registers other than AR0-AR7
  and SP (20), `rnd` ("requires an LP cpu version", 4).
- `rc unc` / `rcd unc`: gas emits condition code 0, which is `ret`/`retd`;
  xxasm emits code 0x80, which decodes as `rc unc`.
- `add/sub/ld *ARx,0,dst` and `stl/sth src,0,*ARx` with an Xmem operand:
  gas picks the Smem form without a shift (the same operation, 18 texts);
  xxasm keeps the Xmem form that printed the text.
- `add *ar3+,a,a`: gas folds it to `add *ar3+,a`; xxasm takes the 6Fxx
  form, the only one with a destination operand.

## Limits

- Labels count bytes (see Address units).
- Every numeric operand may be a forward reference (a symbol defined
  further down): while it is unknown the layout passes take any form whose
  field could hold it, and the form (and so the size) is chosen again once
  the value is known; the final pass checks the range.
- No TI assembler directives or built-in symbols (`.mmregs` names beyond
  the registers objdump prints, `$`-functions, `.asg`).
- One text can have several encodings (a condition code with unused bits,
  bit 7 of an MMR operand, the short and long immediate forms, the 6Fxx
  forms with shift 0); xxasm emits the canonical one (TI's condition
  codes, the shortest form).
