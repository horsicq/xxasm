# Renesas RL78 coverage (cdisasm + xxasm)

Cores: RL78-S1 (G10), RL78-S2 (G13), RL78-S3 (G14). cdisasm CPU group
`0x001B0000` (`USE_ARCH_RL78`), xxasm backend `XXASM_ENABLE_RL78`.

## Oracle

GNU binutils 2.47 run as a black box: `all-objdump` (`-b binary -m rl78`,
and ELF objects with `e_flags` 0x4 / 0x8 / 0xc for G10 / G13 / G14) and
`rl78-elf-as` (`-mg10`, `-mg13`, `-mg14`). No binutils source or table was
read; the facts are what these programs print, checked against the Renesas
RL78 family user's manual (software).

## CPU ids and processors

| cdisasm id | name | xxasm processor | objdump | assembler |
|---|---|---|---|---|
| group \| 0 | `rl78` | `rl78` | `-b binary -m rl78`, e_flags 0 | rl78-elf-as without a core option (G13 set) |
| group \| 1 | `g10` | `rl78-g10` | e_flags 0x4 | `-mg10` |
| group \| 2 | `g13` | `rl78-g13` | e_flags 0x8 | `-mg13` |
| group \| 3 | `g14` | `rl78-g14` | e_flags 0xc | `-mg14` |

objdump decodes the G10 and the G13 exactly like an object without core
flags; the G14 adds the CE FB map (`mulhu`, `mulh`, `divhu`, `divwu`,
`divwu <old-encoding>`, `machu`, `mach`), which the other cores decode as
`mov 0xffffb, #n`. `CDISASM_RL78_MODE_STRICT` keeps only the forms the
core's assembler takes (here: the CE FB map only on the G14; gas -mg10
takes the same set as -mg13).

## Decoder

`tools/data/rl78/rl78_forms.txt`: 1,868 forms (83 mnemonics), one per ES:
prefix (0/1), opcode map (one-byte, 0x61, 0x71, 0x31, CE FB) and opcode
byte, plus `ei` / `di` (set1 / clr1 psw.7) for one operand byte. Derived by
`tools/rl78/probe.py` (objdump over every two bytes after each prefix set,
three operand tails) and `tools/rl78/infer.py` (fits every operand to one
of 20 field kinds, or fixed text); `tools/rl78/probe_gas.py` adds the
assembler columns. `tools/isa_codegen/generate_rl78.py [--check]` writes
`src/rl78/generated/rl78_forms.inc`.

Text is objdump's: `mov a, [hl+4]`, `movw ax, es:!0x1234`, `movw bc, sp`
(address 0xffff8), `btclr 0xfff00.0, $0x15`, `br $!0x1103`,
`call !!0x123456`, `callt [0x84]`, `sel rb1`, `#n` decimal below 1000 for
16-bit immediates (`#0x3e8` from 1000), branch targets as 32-bit values.
Any number of ES: prefixes is taken as one (as objdump does; cdisasm up to
250).

## Differential results (cdisasm vs objdump)

`tools/validation/rl78_objdump_diff.py`: every first two bytes (65,536)
after each of 11 prefix sets (none, 11, 61, 71, 31, 11 61, 11 71, 11 31,
CE, 11 CE, 11 11), 3 operand tails each, plus 100,000 random inputs: 2,262,688
inputs per CPU id, length and text compared.

| CPU | inputs | objdump *unknown* | differences |
|---|---|---|---|
| rl78 | 2,262,688 | 146,938 | 0 |
| g10 | 2,262,688 | 146,942 | 0 |
| g13 | 2,262,688 | 146,906 | 0 |
| g14 | 2,262,688 | 146,902 | 0 |

Plus 300,000 random inputs per CPU at `--adjust-vma` 0xffe00 and 0xfff8a000
(targets near the 20-bit and 32-bit tops): 0 differences.

## xxasm backend

`src/xxasm_rl78.c` has no catalog of its own: it matches the operands of
every cdisasm form of the mnemonic, writes the fields, decodes the bytes
again (the same form, or the ei/di alias of the same bytes) and keeps the
shortest; of equally long forms, the one rl78-elf-as picks (forms marked
`alt` were assembled by gas as another form: addresses 0xfff00-0xfff1f are
both saddr and sfr, and gas takes the sfr form of some instructions and the
saddr form of others). An ES: form is chosen only when an operand says
`es:`. Branch operands are absolute targets (`$target`, `$!target`); after
the `$` marker `$` is the location counter (`bz $$+5`).

* Catalog round trip (`tests/test_rl78_catalog.c`, every form, 24 samples):
  1,868 forms sampled, pass 27,105, equivalent 17,727 (texts that also fit a
  shorter form: mostly ES: forms whose operands objdump prints without
  `es:`), gaps 0, mismatches 0.
* Syntax test (`tests/test_rl78.c`): 55 checks, encodings from rl78-elf-as.
* gas cross-check (`tools/rl78/as_xcheck.py --forms --count 50000`, 4
  samples of every form plus 50,000 random instructions = 57,472 texts):

| core | identical | equivalent | gas relaxed | different | gas rejects | xxasm rejects |
|---|---|---|---|---|---|---|
| g14 | 55,958 | 0 | 7 | 0 | 1,507 | 0 |
| g13 | 55,966 | 0 | 7 | 0 | 1,499 | 0 |
| g10 | 55,966 | 0 | 7 | 0 | 1,499 | 0 |

gas rejects (its own rules): word operands at odd addresses (1,359),
shift count 0 (80), ES: before `[sp+n]` (58), `divwu <old-encoding>` (8),
a branch at the end of its range (2). gas relaxed: a short branch near
+127 (or one whose ES: prefix gas drops) becomes a reversed branch around
`br $!target`.

## Known limits

* xxasm accepts what objdump prints, so it also takes texts gas rejects
  (odd word addresses, `shl c, 0`, `es:[sp+n]`, `divwu <old-encoding>`).
* No gas pseudo-ops or relocation operators (`%lo16`, `%hi16`, ...); no
  branch relaxation: a `$target` out of 8-bit range is an error.
* The ES: forms objdump prints without `es:` (no memory operand, `[sp+n]`
  in some instructions, `!addr16` of branches) cannot be selected by text:
  xxasm emits the shorter form without the prefix.
