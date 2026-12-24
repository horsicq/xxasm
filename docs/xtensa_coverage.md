# Xtensa backend coverage

`src/xxasm_xtensa.c` assembles Xtensa (little-endian) from the forms of
cdisasm's Xtensa table (`cdisasm/tools/data/xtensa/xtensa_opcodes.txt`,
282 forms: 270 24-bit, 12 16-bit density forms; 200 special/user register
entries). It has no table of its own: every encoding is written into the
form's bit fields, must hold each operand exactly, and must decode again,
as the same form, on the selected processor.

The table was derived by sweeping all 2^24 24-bit words (which covers all
2^16 narrow words) through llvm-objdump-21 as a black box, with every
feature, with none, and once per `-mattr` feature. No LLVM, binutils or
Cadence source or table was copied.

## Processors

| Name | cdisasm CPU | Options |
|---|---|---|
| `xtensa` | `CDISASM_XTENSA_CPU_ALL` | every option LLVM 21 knows |
| `xtensa-generic` | `CDISASM_XTENSA_CPU_GENERIC` | LLVM's `generic` CPU: the core ISA only (no density) |
| `esp32` | `CDISASM_XTENSA_CPU_ESP32` | LX6 as in the ESP32: density, FP, loop, MAC16, windowed, bool, sext, nsa, mul16/32/32high, dfpaccel, threadptr, div32, debug, exception, interrupt levels to 7, coprocessor, rvector, timers3, prid, regprotect, miscsr, minmax, clamps |
| `esp32s2`, `esp32-s2` | `CDISASM_XTENSA_CPU_ESP32S2` | LX7 as in the ESP32-S2: as esp32 without FP, dfpaccel, loop, MAC16, bool, mul16, minmax, clamps |
| `esp8266` | `CDISASM_XTENSA_CPU_ESP8266` | LX106: density, nsa, mul16, mul32, extendedl32r, debug, exception, interrupt level 3, rvector, timers1, regprotect, prid |

LLVM 21 has no ESP CPUs; the ESP rows are `-mattr` feature lists (they are
what the differential passes to LLVM, `xtensa_sweep CPU --mattr`).

## Syntax

- What llvm-objdump prints: `l32i a2, a1, 8`, `add.n a2, a3, a4`,
  `rsr a2, ps`, `mula.dd.ll.lddec m0, a2, m1, m3`, `beqz a2, 0x1040`.
- Registers `a0-a15` (`sp` = `a1`), `f0-f15`, `b0-b15`, `m0-m3`. Special and
  user registers by name (as LLVM prints them, per instruction: `rsr ...,
  interrupt` but `wsr ..., intset`) or by number (`rsr a2, 230`); only the
  numbers LLVM accepts for that instruction and processor.
- PC-relative operands (branches, `j`, `call*`, `loop*`, `l32r`) are target
  addresses: a number (`j 0x1040`, as llvm-objdump prints it), a label or
  expression, or llvm-mc's relative form `. +8`, `. -4`, `. 0`.
- Immediates are the printed values: `addi.n` -1 or 1..15, `movi.n` -32..95,
  b4const/b4constu tables for `beqi`/`bltui`..., `slli` 1..32, `l32i`
  multiples of 4, `l32e` -64..-4, `entry` multiples of 8.
- `mov a, b` is accepted (`or a, b, b`), as llvm-mc accepts it.
- No relaxation and no macros: `add` is always 24-bit, `add.n` 16-bit (as
  llvm-mc encodes them); no `movi` literal expansion, no `.literal`.
- `movi.n aN, 32..47` with bits that are `break.n` on a processor with the
  debug option is rejected (it would decode as `break.n`).

## Checks

- `tests/test_xtensa.c`: 78 syntax, target, processor and error checks;
  encodings from `llvm-mc-21 -triple=xtensa -show-encoding`.
- `tests/test_xtensa_catalog.c` (decode, print, assemble, compare): every
  form, every accepted special/user register number, on the five
  processors, in three styles (absolute targets, `. +N`, numeric special
  registers), at addresses of all four alignments. `--samples 64` with
  seeds 2, 3, 4: 170,715 passes each, 0 gaps, 0 mismatches.
- `cdisasm/tools/xtensa/mc_xcheck.py`: cdisasm text (relative style)
  assembled by xxasm and by llvm-mc-21 (`-filetype=obj`, every feature).
  Seed 1 (64 per form): 17,920 texts byte-identical; seeds 2 and 3 (256 per
  form): 71,074 and 71,079 texts byte-identical. Left out, because
  llvm-mc's assembler rejects what its disassembler prints: `. 0` (a branch
  to itself, "unexpected token") and `slli ..., 32` (shift field 0,
  "expected immediate in range [1, 31]"): 8, 38 and 33 texts. xxasm
  accepts both, so every disassembled word assembles back.
- No GNU binutils Xtensa oracle (not installed).
