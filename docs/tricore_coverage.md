<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# TriCore backend coverage

`src/xxasm_tricore.c` assembles Infineon TriCore (TriCore 1.1 to 1.6.2,
AURIX TC2xx/TC3xx) from the forms of cdisasm's TriCore table
(`cdisasm/tools/data/tricore/tricore_forms.txt`: 1,030 forms, 390
mnemonics, 199 16-bit and 831 32-bit forms). It has no table of its own:
the operand text is matched against each form's template (the text cdisasm
prints), each operand is written into the form's bit segments, the
segments must hold every value exactly (ranges, scaling, even register
pairs, implicit `d15`/`a15`/`sp`), and the result must decode again, as
the same form, on the selected TriCore version.

## Oracle and credits

The form table was derived by probing **Capstone 5.0.9** (the `capstone`
pip wheel, BSD-3-Clause) as a black box: `cdisasm/tools/tricore/`
enumerates encodings, flips single bits and records the text Capstone
prints (`build.sh derive`). No Capstone, LLVM or GNU binutils source or
table was copied. Capstone is credited here as the oracle; the CS-DISP
classification below uses the branch-displacement rule of Infineon's
published TriCore instruction set manuals. There is no TriCore assembler oracle: xxasm
output is cross-checked by decoding it with Capstone.

## Processors

| Name | CPU id | Capstone mode | Forms (16 / 32-bit) |
|---|---|---|---|
| `tricore`, `tc1.6.2`, `tc162`, `aurix` | `0x00250000` | `CS_MODE_TRICORE_162` | 848 (116 / 732) |
| `tc1.6.1`, `tc161` | `0x00250006` | `_161` | 839 (116 / 723) |
| `tc1.6`, `tc16` | `0x00250005` | `_160` | 827 (116 / 711) |
| `tc1.3.1`, `tc131` | `0x00250004` | `_131` | 799 (110 / 689) |
| `tc1.3`, `tc13` | `0x00250003` | `_130` | 790 (110 / 680) |
| `tc1.2`, `tc12` | `0x00250002` | `_120` | 764 (109 / 655) |
| `tc1.1`, `tc11` | `0x00250001` | `_110` | 631 (110 / 521) |

Little-endian; `processor 0x00250000+N` selects by number. TriCore 1.1 has
its own 16-bit opcode map (180 forms are 1.1-only). The per-version sets
are what Capstone 5 decodes, including its quirks: `bisr` takes a 9-bit
constant with a wider mask on 1.6.1 only; the 16-bit `0x46` form is `nor`
up to 1.6.1 and `not` on 1.6.2; `crc32*`, `crcn`, `popcnt.w`, `shuffle`,
`lha`, `ftohp`, `hptof` are 1.6.2-only.

## Syntax

Capstone's text, which cdisasm prints:

- lower-case mnemonics; registers `d0`-`d15`, `a0`-`a15` (`a10` prints as
  `sp`, `CDISASM_TRICORE_FORMAT_A10` prints `a10`; both are accepted),
  pairs `e0`-`e14` and `p0`-`p14` (even numbers only);
- numbers `#9`, `#0xa`, `#-0x10`; `#` is optional on input;
- memory `[a4]#0x10`, `[a4+]#4` (post-increment), `[+a4]#4`
  (pre-increment), `[p0+r]` (bit-reverse), `[p2+c]#4` (circular),
  absolute `#0xf0000000`;
- half-word operand selectors as Capstone prints them: `d3l`, `d3u`,
  `d15ll`, `d4ul`, ...;
- branch, call and loop operands are the target address (`j #0x80001000`,
  `jne d1, d2, label`); labels and expressions are accepted; a target that
  is not defined yet takes the longest form until it is known;
- `%` before a register (GNU style) is accepted.

Where a text has a 16-bit and a 32-bit encoding, `encoding shortest` (the
default) takes the 16-bit one and `encoding longest` the 32-bit one.

## Known Capstone bug (CS-DISP)

For `call` (16- and 32-bit), `fcall`, the 32-bit `loop` and `loopu`,
Capstone 5.0.9 shifts the displacement left by one and then sign-extends
it again at the field's own width: a forward displacement whose field has
its second-highest bit set prints as a backward target (16-bit `call` with
disp8 `0x7f` at `0x1000` prints `#0xffe`, not `#0x10fe`). cdisasm decodes
the ISA target (`address + sign_extend(disp) * 2`) and xxasm encodes it;
`cdisasm/tools/validation/tricore_capstone_quirks.h` rebuilds Capstone's
text so every such difference is classified and counted, not ignored.

## Checks

Oracle: Capstone 5.0.9 (`capstone` pip wheel, core 5.0), modes
`CS_MODE_TRICORE_110` ... `_162`; each input decoded alone at `0x1000`.
Invalid must match invalid. Counts are per TriCore version.

- Exhaustive, in-process (`cdisasm/tools/tricore/csdiff.c`, `build.sh
  exhaustive`): every 16-bit halfword (32,768) and every 32-bit word with
  bit 0 set (2,147,483,648) on each of the 7 versions: **0 unexplained**.
  CS-DISP: 16-bit 0 on 1.1, 64 on the others; 32-bit 6,291,456 on 1.1,
  8,388,608 on 1.2 / 1.3 / 1.3.1, 12,582,912 on 1.6 / 1.6.1 / 1.6.2.
- Random: 10,000,000 32-bit words per version (half sparse), seed 12345:
  0 unexplained (CS-DISP 27,657 / 34,259 / 51,390 for 1.1 / 1.2-1.3.1 /
  1.6-1.6.2).
- ctest `cdisasm_tricore_capstone_differential`
  (`cdisasm/tools/validation/tricore_capstone_diff.py --strict`, via the
  `tricore_sweep` tool): every halfword, every form's fixed bits with 16
  random operand fillings, 100,000 random words: 147,265 inputs per
  version, 0 unexplained (CS-DISP 286 / 415 / 588). Runs when
  `CDISASM_TRICORE_CAPSTONE_PYTHON` names a Python with `capstone`;
  skipped (77) otherwise.
- `cdisasm/tests/test_tricore.c`: 76 checks (texts, operands, flags,
  versions, `a10` style, API edges).
- `xxasm/tests/test_tricore.c`: 89 syntax checks (both sizes, encoding
  policy, labels and forward references, case, `%` registers, versions,
  range and kind errors); expected bytes are encodings Capstone decodes to
  the source text.
- `xxasm/tests/test_tricore_catalog.c` (decode, print, assemble, compare)
  over every form on every version it decodes on, also in the `a10`
  style. Default ctest (8 samples): 1,030 of 1,030 forms sampled, pass
  28,091, ignored-bits 16,165, equivalent 548, gaps 0, mismatches 0.
  `--samples 16`, seeds 1 / 2 / 3: pass 54,221 / 54,185 / 54,267,
  ignored-bits 34,411 / 34,517 / 34,448, equivalent 1,021 / 1,014 /
  1,028, gaps 0, mismatches 0.
- Capstone cross-check of xxasm (no TriCore assembler oracle exists):
  `cdisasm/tools/tricore/cs_xcheck.py` decodes every encoding the catalog
  emitted (`--emit`) with Capstone on the same version: seeds 1 / 2 / 3:
  89,653 / 89,716 / 89,743 encodings, Capstone prints the source text for
  all but the CS-DISP cases (134 / 117 / 124, matching after the quirk),
  0 unexplained.

"ignored-bits": the original word had bits set that the form does not
decode (Capstone prints the same text for any value); xxasm writes them
as 0. "equivalent": xxasm chose another encoding (another size or form)
that cdisasm decodes to the same text.

## Limits

- The forms are what Capstone 5.0.9 decodes and prints, not a reading of
  the Infineon manuals: version sets follow Capstone (including the
  `bisr` and `nor`/`not` differences above); instructions Capstone does
  not decode are invalid here too. Only CS-DISP is corrected (to the ISA
  target); every other Capstone text is reproduced as is.
- No assembler oracle: xxasm is verified by its own decode check and by
  Capstone decoding its output, not against a TriCore assembler (no
  TriCore gas is in the binutils 2.47 oracle set).
- No GNU (`tricore-elf-as`) syntax beyond the optional `%` and `#`;
  no relaxation; no TriCore 1.8 (Capstone 5 has no mode for it).
