# MSP430 backend coverage

`src/xxasm_msp430.c` assembles TI MSP430 code from the forms of cdisasm's
MSP430 table (`cdisasm/tools/data/msp430/msp430_opcodes.txt`: 27 forms,
the 27 core instructions, plus 35 printed emulated instructions). It has
no table of its own: the addressing mode of each operand is written into
the As/Ad, register and extension-word fields, and the encoding must
decode again, as the same form and with the same length.

The encodings are those of TI's MSP430 family user's guides. Which
addressing modes LLVM decodes, the operand text and the emulated
instructions were found by running llvm-objdump-21 and llvm-mc-21 (LLVM
21.1.8) as black boxes; no LLVM source or table was copied.

## Processors

Named after LLVM's MSP430 `-mcpu` values.

| Name | Instructions |
|---|---|
| `msp430`, `generic` | the MSP430 CPU: 27 instructions, all addressing modes, constant generators |
| `msp430x` | the same: LLVM 21 has no MSP430X (CPUX) instructions |

Not supported, for any processor: the MSP430X extension words (0x1800-0x1FFF
prefixes) and the 20-bit address instructions (MOVA, CALLA, PUSHM/POPM,
RRCM/RRAM/RLAM/RRUM, the ...X forms). LLVM 21 decodes none of them (all of
0x0000-0x0FFF and 0x1380-0x1FFF is `<unknown>` with `--mcpu=msp430x` and
`--mattr=+ext`) and llvm-mc rejects their mnemonics, so there is no oracle.
The hardware multiplier features (`hwmult16`, `hwmult32`, `hwmultf5`) are
memory-mapped peripherals: they change no instruction.

## Syntax

- What llvm-objdump prints and llvm-mc accepts: `mov r14, r15`,
  `mov #4660, r15`, `mov 17(r1), r15`, `mov &512, r4`, `mov @r4+, r5`,
  `add.b @r4, 2(r5)`, `call #4660`. Mnemonics and registers in any case;
  registers `r0`-`r15` and `pc`, `sp`, `sr`, `cg` (r0-r3). Suffix `.w` is
  accepted, `.b` selects the byte operation.
- A bare operand `X` is the symbolic mode X(PC). A number is the raw offset
  word, as llvm-objdump prints it (`mov 4369, r15`) and llvm-mc reads it; an
  expression with a label or `$` is the target address, the offset is taken
  from the extension word's address (as llvm-mc writes label references).
  `X(r0)` and `X(r2)` are the symbolic and absolute modes.
- Immediates and extension words take -32768..65535 (llvm-mc truncates
  wider values; xxasm rejects them). `#0`, `#1`, `#2`, `#4`, `#8`, `#-1`
  written as a number use the constant generators, as llvm-mc does
  (`mov #-1, r4` is 2 bytes, `mov #65535, r4` 4 bytes); immediates with a
  symbol always take an extension word; BR and CALL immediates always do
  (`br #0` is 30 40 00 00, as llvm-mc writes it).
- Jumps take the target address: `jmp $+N` is N bytes from the jump, as
  llvm-objdump prints it (`jmp $` is the endless loop), and labels work.
  Note: llvm-mc reads `$+N` and a bare number in a jump as the raw 10-bit
  word offset (`jmp $+4` is the jump to `$+10` there).
- Emulated instructions llvm-objdump prints: `ret`, `nop`, `pop`, `br`,
  `clr`, `inc`, `incd`, `dec`, `decd`, `adc`, `sbc`, `dadc`, `tst`, `inv`
  (each with `.b` where LLVM has it), `clrc`, `setc`, `clrn`, `setn`, `clrz`,
  `setz`, `dint`, `eint`; also `rla`, `rlc` (ADD/ADDC src, src) and `jz`,
  `jnz`, `jc`, `jnc`.
- Encodings the hardware runs the same way are accepted as llvm-mc writes
  them: `mov @r2, r4` is `mov #4, r4`, `mov r3, r4` is `clr r4`.
- Rejected because LLVM's decoder does not read them back: `mov @Rn+, dst`
  with a memory destination, `push X(Rn)`, `push.b` other than a register,
  sources `@r0` and `X(r3)` (As=1 r3 is the constant #1, so llvm-mc's extra
  extension word would be executed as an instruction), `rrc #1`, `rrc @r0`,
  `swpb.b`, `sxt.b`, `call.b`, `pop.b`.
- Accepted though llvm-mc rejects them: `push @Rn` and `push @Rn+` (TI's
  PUSH modes; llvm-objdump-21 crashes on these 26 words, cdisasm prints them
  in its syntax).

## Checks

- `tests/test_msp430.c`: 155 syntax, addressing-mode, constant-generator,
  emulated-instruction, jump, label and error checks; encodings from
  `llvm-mc-21 -triple=msp430 -show-encoding` (labels: `-filetype=obj`).
- `tests/test_msp430_catalog.c` (decode, print, assemble, compare): every
  first word cdisasm decodes, with and without aliases, on both CPUs.
  Default: 113,306 decoded first words, 225,075 pass, 1,537 equivalent,
  0 gaps, 0 mismatches; `--samples 8 --seed 5`: 1,811,357 pass, 1,539
  equivalent, 0 gaps, 0 mismatches. "Equivalent" are extension-word
  immediates #0/#1/#2/#4/#8/#-1 that xxasm writes with the constant
  generators (compared without aliases; `push #0` is `push r3`).
- `cdisasm/tools/msp430/mc_xcheck.py`: every first word that cdisasm decodes
  (random extension words), printed with and without aliases, assembled by
  xxasm and by `llvm-mc-21 -filetype=obj`, on both CPUs (jumps rewritten to
  llvm-mc's offset reading): 226,508 instructions byte-identical, 0
  different, for each of seeds 1, 2 and 3; llvm-mc rejects 104 texts per
  run, all `push @Rn` / `push @Rn+` (see above), counted, not compared.
- No GNU binutils oracle (msp430-elf-as is not installed).
