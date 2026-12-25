<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# MicroBlaze backend coverage

`src/xxasm_microblaze.c` assembles the Xilinx (AMD) MicroBlaze, 32-bit, from
the forms of cdisasm's MicroBlaze table
(`cdisasm/tools/data/microblaze/microblaze_forms.txt`: 282 forms, 281
mnemonics, 52 of the 64 major opcodes). It has no table of its own: each
operand is parsed by its kind and written into the form's fields, the fields
must hold every value exactly, and the word must decode again as the same
form.

The table was derived from GNU binutils 2.47 (`all-objdump -m MicroBlaze`,
version 2.47.20260726) used as a black box: `cdisasm/tools/microblaze/probe.py`
ran it over all 2^32 words and recorded, per mnemonic, the count, the AND
and the OR of its words. Every mnemonic is exactly one mask/match cube
(count = 2^free bits) except `neg`, which is opcode 0x01 less `rsub`.
Names, operand syntax and the special register numbers are those of the
MicroBlaze Processor Reference Guide (UG984). No binutils source or table
was used.

## Processors

| Name | Byte order |
|---|---|
| `microblaze` | big-endian (objdump `-EB`) |
| `microblazeel` | little-endian (objdump `-EL`) |

Numeric form: `processor 0x00280000, MODE` (MODE 0 big, 1 little). Data
(`dw`, `dd`) follows the processor's byte order. cdisasm: CPU
`CDISASM_MICROBLAZE_CPU_MICROBLAZE` (0x00280000), mode bits
`CDISASM_MICROBLAZE_MODE_LITTLE` (1) and `CDISASM_MICROBLAZE_MODE_STRICT` (2).

There is one CPU: objdump has no MicroBlaze machine or `-M` option, and it
decodes every instruction regardless of the configured options (barrel
shifter, FPU, MMU, stream links). The 64-bit MicroBlaze instructions are
**not** covered: this objdump prints `.long` for all of them (major opcodes
0x33, 0x37, 0x3b, 0x3f and the 64-bit function codes), so there was no
oracle for them.

## Instructions

| Group | Mnemonics |
|---|---|
| Arithmetic | `add addc addk addkc rsub rsubc rsubk rsubkc cmp cmpu` and `addi`...`rsubikc`, `mul mulh mulhu mulhsu muli`, `idiv idivu` |
| Logic | `or and xor andn ori andi xori andni`, `pcmpbf pcmpbc pcmpeq pcmpne` |
| Shifts | `sra src srl sext8 sext16 clz swapb swaph`, `bsrl bsra bsll bsrli bsrai bslli bsefi bsifi` |
| Floating point | `fadd frsub fmul fdiv fcmp.un fcmp.lt fcmp.eq fcmp.le fcmp.gt fcmp.ne fcmp.ge flt fint fsqrt` |
| Load / store | `lbu lhu lw sb sh sw` with `r` (reversed) and `ea` (extended address) forms, `lwx swx`, `lbui lhui lwi sbi shi swi` |
| Branches | `br bra brd brad brld brald brk` and `bri brai brid braid brlid bralid brki`, `beq bne blt ble bgt bge` with `d`, `i`, `id` (24), `rtsd rtid rtbd rted` |
| Prefix | `imm` |
| Special registers | `mfs mts mfse mtse msrset msrclr` |
| Cache, sleep | `wdc wdc.flush wdc.clear wdc.clear.ea wdc.ext.flush wic`, `mbar sleep hibernate suspend` |
| Streams (FSL / AXI4-Stream) | `get put` and `getd putd` with every combination of the `t n e c a` prefixes (128 mnemonics) |

## Syntax

What cdisasm and objdump print, which is also microblaze-elf-as's syntax:

- `add r1, r2, r3`, `addik r1, r2, 6144`, `lwi r3, r1, -4`, `sext8 r1, r2`.
- `bsefi r1, r2, WIDTH, SHIFT`, `bsifi r1, r2, WIDTH, SHIFT` (bsifi's
  width field is stored as width + shift - 1, as gas does).
- `mfs r3, rmsr`, `mts rtlbx, r3`, `msrclr r1, 4`. Special registers:
  `rpc rmsr rear resr rfsr rbtr redr rslr rshr rpid rzpr rtlbx rtlblo
  rtlbhi rtlbsx` and `rpvr0`... (mfs/mfse only).
- `get r1, rfsl4`, `put r2, rfsl15`, `tput rfsl3`, `getd r1, r3`,
  `putd r2, r3`, `tputd r3`.
- `mbar 6`, `sleep`, `hibernate`, `suspend`.
- A `// ...` tail (objdump's branch target comment) is ignored.
- Pseudo-instructions of gas: `nop` (`or r0, r0, r0`), `not rd, ra`
  (`xori rd, ra, -1`), `sub rd, ra, rb` (`rsub rd, rb, ra`), `neg rd, ra`
  (`rsub rd, ra, r0`).

### Immediates and the imm prefix

`imm HIGH` gives the high 16 bits of the immediate of the type B instruction
that follows it. objdump prints the two words on two lines and never joins
them, except in the `// target` comment of a PC-relative branch.

- cdisasm decodes one word per call; the caller passes the prefix on
  (`cdisasm_microblaze_decode_imm`, or the decode flags built by
  `cdisasm_microblaze_imm_flags`). The instruction then has
  `CDISASM_MICROBLAZE_FLAG_HAS_IMM`, `imm32` is the 32-bit value and
  `branch_target` uses it. `CDISASM_MICROBLAZE_FORMAT_IMM32` prints the
  32-bit value in place of the low half.
- xxasm: a 16-bit immediate written as a plain number is a 32-bit value
  (`0xffffffff` is -1). If it does not fit -32768..32767, xxasm emits
  `imm HIGH` and then the instruction with the low half (8 bytes), exactly
  as gas does: `addik r1, r2, 0x12345678` gives `b0001234 30225678`,
  `addik r1, r2, 0xffff` gives `b0000000 3022ffff`.
- `imm N` may also be written as its own statement (-32768..65535), which is
  what the disassembly looks like. gas refuses that ("An IMM instruction
  should not be present in the .s file").

### Branch operands

- A plain number is the displacement (PC-relative branches) or the address
  (`brai`, `braid`, `bralid`, `brki`), as printed and as gas takes it:
  `bri 16`, `beqi r2, -4`.
- Any other expression (a label, `$ + 8`) is the target address; a
  PC-relative branch stores target - address. Such an expression must fit
  16 bits: xxasm does not widen a statement whose size depends on a symbol.
  Reach further with an explicit `imm` statement and the low half.

## Residual differences from objdump

The default mode prints what objdump prints for every word, byte for byte
once objdump's tabs are read as single blanks, with these exceptions:

| Case | objdump | cdisasm | Class |
|---|---|---|---|
| The word 0x00000000 | prints nothing and ends the listing of the section there | `add r0, r0, r0` (UG984: a valid add) | objdump stops; nothing to compare |
| Text layout | `mnemonic<TAB>operands`, `<TAB><TAB>// target` | single blanks | cosmetic, by design |
| An `imm` before a branch | reads the previous word itself | the caller passes the prefix | API; identical in a linear listing |
| Invalid word | `.long 0x...` | decode returns 0 | API |

objdump is looser than UG984 in several places. The default mode follows
objdump; `CDISASM_MICROBLAZE_MODE_STRICT` follows the guide and is the set
microblaze-elf-as assembles:

| Case | Default (objdump) | Strict (UG984) |
|---|---|---|
| `bsrai` (0x64000200), `bslli` (0x64000400) | printed as `bsrli`; bits 10..9 ignored | `bsrai`, `bslli`; both bits set is invalid |
| Opcode 0x01 with a nonzero function field | `neg rd, ra` | invalid (gas's `neg` is `rsub rd, ra, r0`) |
| Bits that are neither opcode nor operand (rb of unary instructions, the low bits of `bsrl`, ra and bits 9..4 of `get`, ...) | ignored | must be zero |
| `mfs`/`mts` with an unnamed special register | `rpc`; `rpvrN` for every N up to 8191 | invalid; PVR0..PVR12 only |
| `bsifi` with width below 1, `bsefi` with width 0 or width + shift above 32 | printed (`bsifi r1, r2, -14, 31`) | invalid |
| `mbar`, `sleep`, `hibernate`, `suspend` | chosen by rd bits 4..3 with ra bit 1 and imm bit 2 set, other bits ignored | exactly `mbar N` (N 0..7) and mbar 16 / 8 / 24 |

Because of the first two rows a text printed in the default mode does not
always assemble to the same word: `bsrli` printed for a bsrai/bslli word
assembles to the real bsrli (the catalog test compares without the ignored
bits), `neg` assembles to gas's pseudo-instruction, and an unnamed special
register printed as `rpc` assembles to register 0. In the strict mode every
text assembles to its word.

## Checks

Run on 2026-12-25 with GNU binutils 2.47.20260726 (`all-objdump`,
`microblaze-elf-as`), both black boxes.

@CHECKS@

## Limits

- No 64-bit MicroBlaze instructions (no oracle: this objdump does not decode them).
- One CPU: instructions are not filtered by processor configuration
  (barrel shifter, multiplier, FPU, MMU, stream links, pattern compare).
- The all-zero word could not be compared with objdump (its listing ends there).
- cdisasm does not look behind a word for an `imm`; a caller that decodes
  from the middle of a pair sees the branch target of the low half only.
- A symbolic 16-bit immediate or branch target that does not fit 16 bits is
  an error in xxasm, not an automatic `imm`; gas would emit a relocation
  and an `imm` there.
- gas's macro forms with relocations (`la`, `@GOT`, `@PLT`, small-data
  references) are not implemented.
