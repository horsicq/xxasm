<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# Lanai backend coverage

`src/xxasm_lanai.c` assembles Lanai (Google's 32-bit big-endian RISC) from
the forms of cdisasm's Lanai table
(`cdisasm/tools/data/lanai/lanai_forms.txt`, 515 forms, written by
`cdisasm/tools/lanai/make_forms.py`). It has no table of its own: each
operand is parsed by its kind and written into the form's fields, the
fields must hold every value exactly, and the word must decode again.
Instruction words and data (`dw`, `dd`) are big-endian.

## Processors

| Name | Instructions |
|---|---|
| `lanai` | every form (LLVM 21 has one Lanai CPU and no features) |

## Syntax

What llvm-objdump prints, which is also llvm-mc's syntax:

- ALU: `add %r1, 0x10000, %r3`, `and %r2, 0xffff1234, %r3`,
  `sh %r22, -0x2e6c, %r21`, `add.f.ugt %r6, %r7, %r3`, `sel.eq %r6, %r7, %r3`.
  The immediate is the operand's value: `add` takes `0x1234` or `0x12340000`,
  `and` takes `0xffffXXXX` or `0xXXXXffff`.
- Memory: `ld 21285[%r17], %r22`, `ld -4[*%r6], %r3` (pre-update),
  `ld 4[%r6*], %r3` (post-update), `[%r6++]`, `[--%r6]`, `0[%r6]` or `[%r6]`;
  `ld [%r6 add %r7], %r3`, `uld.h [*%r6 sub %r7], %r3`, `st.b %r3, [%r6 sha %r7]`;
  `ld.h 60[*%r6], %r3` (10-bit offset); `ld [0x61234], %r3` (absolute).
- Branches: `bt 0x79d67c` (absolute target, a number or a label),
  `bf.r 0x1230` (the printed BRR offset), `beq %r17 add %r19`, `bt %r27`.
- Others: `sne %r20`, `popc %r14, %rr1`, `leadz`, `trailz`,
  `mov 0x61234, %r3`, `mov %r6, %r3`, `nop`, `log_0`..`log_4`.
- Registers: `%r0`-`%r31`, `%pc`, `%sp`, `%fp`, `%rv`, `%rr1`, `%rr2`, `%rca`.
- Where two encodings print the same text, the one llvm-mc 21 chooses is
  used: offset 0 and `[%rN op %r0]` without update use P=0 Q=0; `mov` and
  `and` prefer the high-half immediate form (`0xffff` is `and %r1` with
  `0x0000ffff`); `bt %rN` uses rs2; an unaligned absolute address below
  0x8000 becomes `offset[%r0]`.
- Accepted though llvm-mc rejects them, so that every disassembled word
  assembles back: `add.f.f` and the other ALU `.f.f` mnemonics (flags and
  condition f), the register branches with an `add` operand
  (`bf %r17 add %r19`), `sh`/`sha` immediates outside -31..31, unaligned
  absolute addresses above 0x7fff.

## Checks

- `tests/test_lanai.c`: 49 syntax, alias, branch, memory, data and error
  checks; encodings from `llvm-mc-21 -triple=lanai -show-encoding`.
- `tests/test_lanai_catalog.c` (decode, print, assemble, compare): every
  form. `--samples 30`, seeds 1, 3, 5, 7: about 15,450 texts per seed,
  0 gaps, 0 mismatches; 1,550-1,601 "equivalent" (a different word that
  prints the same text, e.g. an ignored offset).
- `cdisasm/tools/lanai/mc_xcheck.py`: cdisasm text assembled by xxasm and by
  llvm-mc 21. Seeds 1-3 (21,115 texts each): 19,828 / 19,840 / 19,849
  byte-identical, 0 different. Not compared: the texts llvm-mc rejects
  (above, about 1,226 per seed), and the words where llvm-mc drops the
  P/Q update bits (an RRM address with index `%r0`, or an offset of 0 with
  `*`): xxasm keeps them so the word decodes to the same text.
