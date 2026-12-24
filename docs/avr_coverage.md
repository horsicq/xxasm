# AVR backend coverage

`src/xxasm_avr.c` assembles Microchip (Atmel) AVR code from the forms of
cdisasm's AVR table (`cdisasm/tools/data/avr/avr_opcodes.txt`, 133 forms,
106 mnemonics plus 4 printed aliases). It has no table of its own: every
encoding is written into the form's bit fields, must hold each operand
exactly, and must decode again, as the same form, on the selected
processor.

The bit patterns come from the AVR Instruction Set Manual. Which family has
which instructions, the operand text and LLVM's decoder quirks were found by
running llvm-objdump-21 and llvm-mc-21 (LLVM 21.1.8) as black boxes; no LLVM
source or table was copied.

## Processors

Named after LLVM's AVR `-mcpu` families, plus the LLVM devices whose
instructions match no family.

| Name | Instructions |
|---|---|
| `avr1` | no SRAM: no PUSH/POP, LDS/STS, ADIW/SBIW, IJMP/ICALL; bare LPM only |
| `avr2` | classic core: + SRAM, ADIW/SBIW, IJMP/ICALL; no MUL, MOVW, JMP/CALL |
| `avr25` | avr2 + MOVW, LPM Rd,Z[+], SPM, BREAK (ATtiny85) |
| `avr3` | avr2 + JMP/CALL |
| `avr31` | avr3 + bare ELPM (ATmega103) |
| `avr35` | avr3 + MOVW, LPM Rd, SPM, BREAK (ATmega16U2) |
| `avr4` | avr25 + MUL/MULS/MULSU/FMUL* (ATmega88) |
| `avr5` | avr4 + JMP/CALL (ATmega328P) |
| `avr51` | avr5 + ELPM, ELPM Rd,Z[+] (ATmega128) |
| `avr6`, `avr` | avr51 + EIJMP/EICALL (ATmega2560) |
| `avrxmega1`, `avrxmega2`, `avrxmega4` ... `avrxmega7`, `avrxmega` (= `avrxmega6`) | avr6 + DES, SPM Z+ |
| `avrxmega3` | avr5 without SPM (tinyAVR 0/1/2, megaAVR 0, AVR Dx/Ex 64 KB parts) |
| `avrxmegau` | XMEGA + XCH, LAS, LAC, LAT (LLVM's `atxmega128a1u` and the other ...U devices) |
| `avrtiny` | reduced core: 16-bit LDS/STS (0x00-0x7F), no LPM, no ADIW/SBIW, no MUL; LDD/STD only with q = 0-7 (ATtiny10) |
| `at90s1200` | avr1 without LPM |
| `at86rf401` | avr2 + MOVW, LPM Rd |
| `attiny26` | avr2 + LPM Rd |
| `atmega8` | avr4 without BREAK (also ATmega8A/8515/8535) |
| `atmega161` | avr5 without BREAK (also ATmega163) |
| `at94k` | avr5 without BREAK and SPM |
| `avr128da28` | avr51 + SPM Z+ (AVR128Dx) |
| `avr64da28` | avr5 + SPM Z+ (AVR64Dx) |

cdisasm (`cdisasm_avr_cpu_from_name`) also maps all 354 other LLVM AVR device
names (`atmega328p`, `attiny85`, ...) to these CPUs
(`cdisasm/tools/data/avr/avr_devices.txt`, made by
`cdisasm/tools/avr/llvm_probe.py devices`); the xxasm `processor` directive
takes the names in the table.

## Syntax

- What llvm-objdump prints and llvm-mc accepts: `ldi r16, 0xff`,
  `std Y+5, r24`, `ldd r24, Y+63`, `ld r0, -X`, `st X+, r0`, `lpm r0, Z+`,
  `in r0, 0x3f`, `sbi 0x1f, 7`, `movw r30, r28`, `adiw r24, 1`, `des 4`,
  `xch Z, r0`, `spm Z+`. Mnemonics and registers in any case.
- Register pairs `movw r31:r30, r29:r28`, `adiw r25:r24, 1` (the high
  register must be the low one + 1).
- RJMP, RCALL and BRxx: `.+N`, `.-N` and a plain number are the byte offset
  from the next instruction, as llvm-objdump prints them and llvm-mc reads
  them (`rjmp .-2` is an endless loop, `rjmp .` is `rjmp .+0`). An expression
  with a label or `$` is the target address (`rjmp loop`, `rjmp $+2`).
- JMP and CALL take the byte address (`jmp 0x2468`); it must be even.
- 8-bit immediates of LDI, CPI, SUBI, SBCI, ORI, ANDI take -128..255; every
  other field must hold its value exactly: LLVM's assembler truncates
  (`ldi r16, 256`, `adiw r24, 64`, `ldd r0, Y+64`, `jmp 0x2469` are accepted
  by llvm-mc and rejected here).
- Aliases the disassembler prints: `lsl`, `rol`, `tst`, `clr`. Also the usual
  assembler aliases `ser`, `sbr`, `cbr`, `brcs`, `brcc`, `brbs s, k`,
  `brbc s, k`, `bset s`, `bclr s`.
- `ld Rd, Y`, `ld Rd, Z`, `st Y, Rr`, `st Z, Rr` are LDD/STD with
  displacement 0, as llvm-mc encodes them. LLVM's disassembler also reads the
  reserved words 1001 000d dddd 1000 / 1001 001r rrrr 1000 as `ld Rd, Y` /
  `st Y, Rr`; xxasm never writes them.
- Accepted though llvm-mc rejects them, so that every disassembled word
  assembles back: r0-r15 on `avrtiny`, and LD/ST/LDD/STD on `avr1` and
  `at90s1200` (LLVM's decoder prints them; its assembler wants SRAM).

## Checks

- `tests/test_avr.c`: 107 syntax, alias, branch, processor and error checks;
  encodings from `llvm-mc-21 -triple=avr -show-encoding`.
- `tests/test_avr_catalog.c` (decode, print, assemble, compare): every form,
  with and without aliases, on every CPU that has it. Default (16 samples):
  95,930 pass, 1,990 equivalent, 0 gaps, 0 mismatches; `--samples 64` with
  seeds 2, 3 and 4: about 383,600 pass and 8,000 equivalent each, 0 gaps,
  0 mismatches. "Equivalent" are words xxasm writes differently but that mean
  the same: the reserved `ld r, Y` / `st Y, r` words above, and on
  avr1/avrtiny the LDD/STD bits 11..10 that LLVM's decoder ignores.
- `cdisasm/tools/avr/mc_xcheck.py`: every first word that cdisasm decodes
  (random second word), printed with and without aliases, assembled by xxasm
  and by `llvm-mc-21 -filetype=obj`, on all 27 CPUs: 3,341,868 instructions
  byte-identical, 0 different; 49,472 texts llvm-mc rejects (see above) are
  counted, not compared.
- No GNU binutils oracle (avr-as is not installed).
