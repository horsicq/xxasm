# MCS-51 (8051) backend coverage

`src/xxasm_mcs51.c` assembles Intel MCS-51 code from the forms of cdisasm's
MCS-51 table (`cdisasm/tools/data/mcs51/mcs51_opcodes.txt`: 111 forms, 44
mnemonics, covering all 255 defined opcodes; 0xA5 is reserved). It has no
table of its own: the operand classes select the form, the Rn/Ri/addr11
fields go into the opcode, the operand bytes follow (MOV direct, direct:
source byte first; 16-bit operands high byte first), and the bytes must
decode again as the same form with the same length and the same operand
values. SFR and bit names come from cdisasm (`mcs51_sfrs.txt`).

**Spec-only.** There is no LLVM 8051 back end and no GNU binutils 8051 port,
so there is no disassembler or assembler oracle. Encodings and names are
those of Intel's MCS-51 Microcontroller Family User's Manual (instruction
set chapter, opcode map, 8051/8052 SFR maps). The checks below compare
cdisasm and xxasm with a second, independent decoder written by hand from
the same manual (`cdisasm/tools/mcs51/mcs51_ref.py`, Python, structured by
the opcode map's rows and columns, sharing no table with cdisasm). Two
readings of the same manual agreeing is not an external oracle: an error
made the same way in both would not be found.

## Processors

| Name | Instructions | Names |
|---|---|---|
| `8051`, `mcs51`, `i8051` | the MCS-51 instruction set | 8051 SFRs (P0-P3, SP, DPL, DPH, PCON, TCON, TMOD, TL0/1, TH0/1, SCON, SBUF, IE, IP, PSW, ACC, B) and their bits |
| `8052`, `i8052` | the same | plus T2CON, T2MOD, RCAP2L/H, TL2, TH2; bits ET2, PT2, T2, T2EX and the T2CON bits |

Not supported: Dallas DS80C390 24-bit contiguous mode (4-byte LJMP/LCALL/MOV
DPTR, 3-byte AJMP/ACALL), derivative-specific SFRs (use `equ`), and
extended (>64 KB) addressing. `dw` stores the high byte first (ASM51/A51
convention, as LJMP and MOV DPTR store their operands).

## Syntax

What cdisasm prints in every style, in any case:

- Registers and fixed operands: `a`, `c`, `ab`, `dptr`, `r0`-`r7`, `@r0`,
  `@r1`, `@dptr`, `@a+dptr`, `@a+pc` (blanks allowed: `@ a + pc`).
- `#data`: -128..255 (MOV DPTR: -32768..65535); numbers in any xxasm form
  (`0x12`, `12h`, `0FFh`, `'A'`).
- direct: a number 0..255 or an SFR name of the processor (`acc`, `psw`,
  `b`, `sp`, `dpl`, ...): `mov a, acc` is E5 E0.
- bit: a bit address 0..255, a bit name (`cy`, `ov`, `ea`, `ri`, `tr0`,
  ...), or `BYTE.N` with BYTE 0x20-0x2F or a bit-addressable SFR, by number
  or name (`0x20.3`, `acc.7`, `0xd0.7`, `flags.2` with `flags equ 0x21`);
  `/bit` for ANL/ORL C.
- rel, addr11, addr16: the target address; `$` is the instruction's address
  (`sjmp $`, `jnz $+129`, as cdisasm prints with
  `CDISASM_MCS51_FORMAT_RELATIVE`). rel must be -128..127 from the next
  instruction; an addr11 target must be in the 2 KB page of the next
  instruction; targets wrap at 64 KB (`org 0xfffe`, `jnz 0` is 70 00).
- `jmp ADDR` / `call ADDR` (ASM51's generic jumps) are LJMP / LCALL, always
  3 bytes; `jmp @a+dptr` is the real JMP.
- SFR, bit and register names are reserved: they are not looked up as
  symbols. Names of the other CPU are not known (`mov t2con, #4` is an
  error with `processor 8051`).

## Checks

- `tests/test_mcs51.c`: 146 syntax, operand, SFR/bit name, 8052, branch
  range, page, wrap, data and error checks; encodings from Intel's opcode
  map.
- `tests/test_mcs51_catalog.c` (decode, print, assemble, compare; the
  ctest): every opcode with every first operand byte and 16 second bytes,
  on both CPUs, in 6 text styles (default, NUMERIC, BITNAMES, BITADDR,
  RELATIVE, UPPER|BITNAMES), at random addresses: 111/111 forms hit,
  1,460,880 instructions, 1,460,880 pass, 0 gaps, 0 mismatches.
  `--second 256` (every instruction: 1,596,300 per CPU and style):
  111/111 forms hit, 19,155,600 instructions, 19,155,600 pass, 0 gaps,
  0 mismatches.
- `cdisasm/tools/mcs51/xxasm_xcheck.py`: the texts printed by the
  independent Python decoder (not by cdisasm) for every instruction, on
  both CPUs, in 7 option sets, assembled by the xxasm CLI (`--second 256`,
  1,596,300 instructions per CPU and option set): 22,348,200 give their
  bytes back, 0 differ.
- cdisasm side: `cdisasm/tools/validation/mcs51_ref_diff.py --full` compares
  cdisasm with the Python decoder on all 2^24 3-byte inputs (+ every
  truncated input) for both CPUs and 7 option sets: 235,802,112 inputs
  compared (234,793,384 valid instructions), 0 differences. The ctest
  (`--second 17`) runs a sampled subset of the same comparison.
