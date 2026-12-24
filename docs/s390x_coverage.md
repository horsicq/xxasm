# s390x (IBM z/Architecture): cdisasm decoder and xxasm assembler

## Processors

| xxasm name | cdisasm id | Instructions |
| --- | --- | --- |
| `s390x`, `zarch`, `systemz` | `CDISASM_S390X_CPU_ALL` | everything (z17) |
| `z10` (arch8) | `CDISASM_S390X_CPU_Z10` | z/Architecture up to z10; the lowest level |
| `z196` (arch9) | `CDISASM_S390X_CPU_Z196` | + high-word, load/store-on-condition, distinct operands, interlocked access, ... |
| `zec12` (arch10) | `CDISASM_S390X_CPU_ZEC12` | + transactional execution, ... |
| `z13` (arch11) | `CDISASM_S390X_CPU_Z13` | + vector facility |
| `z14` (arch12) | `CDISASM_S390X_CPU_Z14` | + vector enhancements 1, ... |
| `z15` (arch13) | `CDISASM_S390X_CPU_Z15` | + vector enhancements 2, DEFLATE, ... |
| `z16` (arch14) | `CDISASM_S390X_CPU_Z16` | + NNP assist, ... |
| `z17` (arch15) | `CDISASM_S390X_CPU_Z17` | + vector enhancements 3, ... |

The table has 2,299 forms: base mnemonics and the extended mnemonics
(`jne`, `locgre`, `crje`, `vstrcb`, ...) as separate forms, each with its
lowest CPU level. A few forms change level with a field value (for example
`vclz` with element size 4 decodes as `vclzq` from z17 on); such rules are in
the last column of `cdisasm/tools/data/s390x/s390x_opcodes.txt`.

## Syntax

What cdisasm and GNU objdump print, without the space after commas:
`agr %r1,%r2`, `lg %r1,8(%r2,%r15)`, `mvc 0(8,%r1),0(%r2)`, `vl %v1,0(%r1)`,
`wfasb %f0,%f0,%v16`. Relative operands (branches, `larl`, `brasl`, ...) are
target addresses. On input xxasm also takes:

- registers as plain numbers (`agr 1,2`) and mnemonics in any case;
- trailing zero operands left out where the disassembler leaves them out
  (`risbg %r1,%r2,49,48`, `ipte %r1,%r2`, `nop`);
- `bc`, `bcr`, `brc`, `brcl` with an explicit mask (`brc 7,label` is `jne label`);
- `.machine z13` (also `z13+vx`, facility suffixes are implied) and
  `.machine default`;
- `dd` is the DIVIDE (long HFP) instruction; use `.long`/`.quad` for data.

Code and data are big-endian.

## Where the table comes from

No IBM manual was used and no LLVM or binutils source or table was copied.
The descriptor was derived by black-box probing of LLVM 21's SystemZ
disassembler (`llvm-objdump-21`, run only as an external program) with the
scripts in `cdisasm/tools/s390x/`:

1. `s390_enum.py`, `closure.py`: every opcode byte and secondary opcode, then
   random operand bits, until no new mnemonic appears (2,299 forms).
2. `analyze.py`, `infer.py`: single-bit flips per form give fixed bits and an
   exact linear model of every printed operand (fields, signedness, shifts,
   bias, register classes, storage-operand shapes).
3. `ref.py`, `validate.py`: a Python renderer of the model reproduces LLVM on
   745,403 inputs.
4. `levels.py`, `lvsplit.py`: the lowest CPU that prints each form, and the
   value-dependent level rules.
5. `to_txt.py`: writes the descriptor; `generate_s390x.py` turns it into
   `src/s390x/generated/s390x_forms.inc`.

## Checks

| Check | Result |
| --- | --- |
| `cdisasm_s390x_llvm_differential` (`tools/validation/s390x_llvm_diff.py`): every 2-byte word, every first byte × second byte, 16 samples per form, random words, for each of the 9 CPUs | 202,320 inputs per CPU, 0 unexplained; a 702,320-input run with seed 7: 0 |
| `cdisasm_s390x_tests` | 83 checks |
| `xxasm_s390x_catalog_audit`: decode → print → assemble → compare, every form, at its own CPU and z17 | 4 seeds × 40 samples: 367,923 pass, 0 gaps, 0 mismatches |
| `tools/s390x/mc_xcheck.py`: cdisasm text of 12 samples per form assembled by xxasm and by `llvm-mc-21 -show-encoding` (relative operands left out, llvm-mc takes them as offsets) | 25,840 texts, all byte-identical |
| `xxasm_s390x_tests` | 55 syntax, range, level and label checks |

Not done: GNU binutils (`binutils-s390x-linux-gnu`) as a second oracle (not
installed), and the PoP's privileged-instruction reserved-field rules where
LLVM does not check them (cdisasm follows LLVM there).

## Build switches

`USE_ARCH_S390X` (cdisasm) and `XXASM_ENABLE_S390X` (xxasm, needs the cdisasm
part). With `XXASM_ENABLE_S390X` only, the bundled cdisasm compiles its core
and `src/s390x/` and nothing else.
