# PDP-11 backend coverage

`src/xxasm_pdp11.c` (`XXASM_ENABLE_PDP11`, needs cdisasm `USE_ARCH_PDP11`)
assembles DEC PDP-11 code from the forms of cdisasm's PDP-11 table
(`cdisasm/tools/data/pdp11/pdp11_opcodes.txt`, 200 forms: the base set,
limited and full EIS, FIS, the FP11 (FPP), CIS, CSM, MFPT, MTPS/MFPS, SPL,
TSTSET/WRTLCK and the KD11-K microcode instructions). It has no table of its
own: each operand is written into the form's field (plus its extension
word), and the words must decode again as the same form on the selected CPU.

## Processors

The CPU ids are cdisasm's (`CDISASM_PDP11_CPU_*`): GNU as's CPU models,
each with the extensions its `--help` text gives it.

| Name | Extensions |
|---|---|
| `pdp11`, `pdp-11` | all (what objdump decodes) |
| `ka11`, `kd11b`, `kd11d` | base set |
| `kd11a` | limited EIS (XOR, SOB, SXT, MARK, RTT) |
| `kb11` | EIS, SPL |
| `kd11e` | EIS, MTPS/MFPS |
| `kd11f`, `kd11h`, `kd11q`, `t11` | limited EIS, MTPS/MFPS |
| `kd11k` | EIS, MTPS/MFPS, LDUB/MED/XFC, MFPT |
| `kd11z` | EIS, MTPS/MFPS, MFPT, SPL, CSM |
| `f11` | EIS, MTPS/MFPS, MFPT |
| `j11` | EIS, MTPS/MFPS, MFPT, SPL, CSM, TSTSET/WRTLCK |
| `11/34a` | `kd11e` + FP11 |

cdisasm also takes gas' machine names (`cdisasm_pdp11_cpu_from_name("11/44")`).
gas 2.47 departs from its own `--help` text in three ways
(`cdisasm/tools/pdp11/probe_gas_models.py` checks this): `-mf11`, `-mj11` and
`-mt11` accept every extension, `-mkd11k` rejects MFPT, and `-m11/34a`
rejects the FP11 instructions. cdisasm and xxasm follow the `--help` text.
An instruction outside the CPU's extensions is an error
("ldf is not available on the PDP-11 CPU kd11e"); gas only warns.

## Syntax

Two dialects, chosen by the processor mode (0 or 1) or by
`.pdp11syntax gas` / `.pdp11syntax objdump` (each `processor` statement
returns to mode 0):

- **gas** (mode 0, the default): GNU as' numbers: `0x` hexadecimal, a
  leading `0` octal (`$0377`, `-02(r1)`), else decimal; `.` is the address
  of the instruction. This is what `CDISASM_PDP11_FORMAT_GAS` prints.
- **objdump** (mode 1): what objdump and cdisasm print by default. Plain
  numbers are octal (`mov $1234, r0`, `sys 377`, `mark 12`), and `$0x...` /
  `*$0x...` are PC-relative operands to that address (objdump's text for
  `X(pc)` and `*X(pc)`; JMP and JSR print them without the `$`).

Operands, both dialects:

| Text | Mode |
|---|---|
| `rN`, `sp`, `pc` | register |
| `(rN)`, `@rN`, `*rN` | register deferred |
| `(rN)+`, `@(rN)+`, `*(rN)+` | autoincrement (deferred) |
| `-(rN)`, `@-(rN)`, `*-(rN)` | autodecrement (deferred) |
| `X(rN)`, `@X(rN)`, `*X(rN)`; `@(rN)` = `@0(rN)` | index (deferred) |
| `$X`, `#X` | immediate, `(pc)+` |
| `*$X`, `@$X`, `@#X` | absolute, `@(pc)+` |
| `X`, `*X`, `@X` | PC-relative to the address X (deferred) |
| `frN`, `acN` | FP11 registers (accumulators `fr0`-`fr3`) |

Branch and SOB operands are target addresses (`br .+4`, `sob r1, loop`);
SPL, MARK, EMT, TRAP/SYS and XFC take a number (with or without `$`).
Values must fit a 16-bit word (-0100000 ... 0177777); gas truncates silently.
Names gas accepts besides objdump's: `trap` (= `sys`), `bhis`, `blo`, the
FP11 `d` names (`ldd`, `addd`, `std`, `clrd`, ...) and the conversion names
`ldcdf ldcfd stcfd stcdf ldcid ldclf ldcld stcdi stcfl stcdl`. objdump's
names for combined condition-code operations (`cl_3`, `se_0`, ...) are
accepted as it prints them. `#X` and `@#X` (MACRO-11) are xxasm extras.

Not supported: MACRO-11 syntax beyond `#`/`@#` (`^O`, `^D`, local `1$`
labels), gas local labels (`1f`, `1b`), relocations.

## Checks

- `tests/test_pdp11.c`: 105 syntax, dialect, CPU and error checks;
  encodings from GNU as 2.47 (`pdp11-aout-as`) or, for objdump's dialect,
  from objdump.
- `tests/test_pdp11_catalog.c` (decode, print, assemble, compare): all
  65,536 first words with 3 extension-word pairs each (196,608 inputs,
  every one of the 200 forms reached), in objdump's and in gas syntax:
  382,278 passes, 0 gaps, 0 mismatches.
- `cdisasm/tools/pdp11/gas_xcheck.py`: cdisasm's gas-syntax text for the
  same inputs plus 20,000 random strings (216,608 inputs, 124,577 distinct
  texts) assembled by xxasm (every input's bytes) and by GNU as 2.47:
  124,489 byte-identical, 88 differ only because the text has `fr6`/`fr7`
  (objdump's name for float-operand mode 0 with register 6 or 7, which the
  FP11 does not have; gas reads them as symbols), 0 rejected, 0 other
  differences.
- cdisasm's decoder (the source of every encoding check) agrees with
  objdump on all first words: `cdisasm/tools/validation/pdp11_objdump_diff.py`.

GNU binutils is GPL: it ran only as a black-box oracle; none of its source
was read.
