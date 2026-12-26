# Renesas M16C / M32C coverage (cdisasm + xxasm)

One target, two instruction sets: M16C (M16C/60 series; the R8C cores use
the same encodings) and M32C (M32C/80 series). cdisasm CPU group
`0x002D0000` (`USE_ARCH_M32C`), xxasm backend `XXASM_ENABLE_M32C`.

## Oracle

GNU binutils 2.47.20260726 run as a black box: `all-objdump` (ELF objects,
`EM_M32C` = 120, `e_flags` 0x75 for M16C and 0x78 for M32C; the same as
`-m m16c` / `-m m32c`) and `m32c-elf-as` (`-m16c`, the default, and `-m32c`;
it has no `-mcpu`). No binutils source or table was read; the facts are what
these two programs print and emit, each checked against the other.

No Renesas M16C/60 or M32C/80 software manual was available on the build
machine (none on disk, no downloads), so binutils is the only authority:
the decoder and the assembler do what binutils does, in one mode. See
"Binutils behaviours kept" for the three points where an earlier draft had
a second, unverified variant.

## CPU ids and processors

| cdisasm id | name | xxasm processor | objdump | assembler |
|---|---|---|---|---|
| group \| 0 | `m16c` | `m16c` | `-m m16c`, e_flags 0x75 | `m32c-elf-as -m16c` |
| group \| 1 | `m32c` | `m32c` | `-m m32c`, e_flags 0x78 | `m32c-elf-as -m32c` |

## Decoder

`tools/data/m32c/m32c_forms.txt` is written by hand from the probes: one
line per opcode pattern (bit string with named fields, mnemonic, operand
kinds). `tools/isa_codegen/generate_m32c.py [--check]` expands it to
`src/m32c/generated/m32c_forms.inc`: 673 forms (306 M16C, 367 M32C),
293 printed mnemonics (198 M16C, 269 M32C; a size and a format suffix
are part of the mnemonic: `mov.b:g`, `mov.w:s`, `add.l:q`).

- M16C: 1 to 8 bytes. One or two opcode bytes (maps 0x7c / 0x7d / 0x7e /
  0xeb and the two-operand rows), 4-bit general operand fields (registers,
  `[a0]`, dsp:8 / dsp:16 on a0 / a1 / sb, dsp:8[fb], abs16), short formats,
  bit instructions with the bit number in the displacement, 20-bit
  addresses (`lde`, `ste`, `jmp.a`, `jsr.a`, `jsri.w` / `jsri.a` dsp:20).
- M32C: 1 to 10 bytes. Two opcode bytes with 5-bit general operand fields
  split over both (registers, `[a0]`, dsp:8 / dsp:16 / dsp:24 on a0 / a1,
  dsp:8 / dsp:16 on sb and fb, abs16, abs24), the 0x01 opcode map, short
  and quick formats, string and index instructions, three control-register
  tables, and the indirect prefixes 0x09 / 0x41 / 0x49 as one-byte
  instructions.

Text is objdump's: `mov.w:g #1234,0x10[a0]`, `bclr:g 3,-4[fb]`,
`btst:g 0x7,r1l`, `pushm r0,r1,fb`, `ldc #0x123456,intb`, `sbjnz.b
#1,r0l,0x105`; operands joined with "," and no blank; fb and sp
displacements signed decimal, other displacements and addresses
hexadecimal; branch targets with "0x" (objdump prints bare hexadecimal and
`<symbol+offset>`), wrapped at 32 bits. objdump does not reduce a target
to the address space (at address 0 `fe 80` prints `jmp.b 0xffffff81`, at
0xffff0 `fe 7f` prints `jmp.b 0x100070`), and cdisasm follows it. `into`
is flagged as a conditional call (it traps only on overflow).

### Binutils behaviours kept

There are no mode bits: `mode` must be 0 (any other value is refused by
`cdisasm_m32c_decode`, `cdisasm_m32c_cpu_decode_flag_mask` and xxasm). An
earlier draft had a default mode with three behaviours taken from memory of
the Renesas manuals and a `CDISASM_M32C_MODE_GNU` bit for binutils'. No
manual could be found to confirm them, so they were removed and binutils'
behaviour is the only one:

| | cdisasm / xxasm (= binutils) | removed variant (unverified) |
|---|---|---|
| M16C `jmpi.w` / `jmpi.a` with a0 / a1 and a long displacement | dsp:16, 2 bytes (`7d 2c 34 12`): what objdump prints and gas emits. `jsri.w` / `jsri.a` take dsp:20 (`7d 3c 34 12 00`) in both tools | dsp:20 for `jmpi` too |
| M32C indirect prefix 0x09 / 0x41 / 0x49 | a one-byte instruction `dest-indirect` / `src-indirect` / `src-dest-indirect` (what objdump prints; gas takes these words too); the instruction behind it is decoded on its own. xxasm takes the same lines and refuses `[[a0]]` | one instruction with `[ ]` around the operand the prefix names (`41 89 8b` = `mov.w:g [[a0]],r0`) |
| M32C `btst:s bit,abs16` (`00bb101b`) | the field is the bit number plus one, modulo 8 (gas: bit 1 -> `0a`, bit 0 -> `3b`; objdump prints 1 to 8) | the field is the bit number |

Also removed: M32C `jsri.w` / `jsri.a` dsp:16[a0] and dsp:16[a1]
(`c5 1f ..`, `c5 5f ..`, `94 01 ..`, `94 41 ..`). Binutils has no such
form: objdump prints `*unknown*` for them and gas assembles
`jsri.a 0x9401[a0]` to the dsp:24 form `96 01 01 94 00` (it has dsp:16 for
`jmpi`, and for `jsri` on sb / fb / abs16). cdisasm reports them as invalid
and xxasm emits the dsp:24 form, as gas.

## Differential results (cdisasm vs objdump)

`tools/validation/m32c_objdump_diff.py`. Every input sits in a 16-byte slot of its own with
a symbol, so objdump restarts on each. Inputs per CPU: every first two
bytes (65,536) with 3 operand tails (zeros, 0xff, random), the same after
the M32C 0x01 map byte, two sets of "palindromes" `b1 b2 b2 b1` + random
bytes (and `01 b2 b1 01` for the 0x01 map), and 100,000 random inputs. Length and text
are compared.

| CPU | inputs | cdisasm decodes | equal | cgen-swap | cgen-garbled | cgen-long | cgen-short | imm32-sign | btst-s | unnamed | unexplained |
|---|---|---|---|---|---|---|---|---|---|---|---|
| m16c | 427,680 | 421,918 | 379,924 | 15,443 | 0 | 31,921 | 0 | 0 | 0 | 392 | 0 |
| m32c | 755,360 | 427,011 | 579,702 | 68,790 | 333 | 99,205 | 0 | 25 | 1,446 | 5,859 | 0 |

A second run at VMA 0xf00000 (1 tail, 20,000 random inputs, another seed)
checks branch targets at high addresses:

| CPU | inputs | cdisasm decodes | equal | cgen-swap | cgen-garbled | cgen-long | cgen-short | imm32-sign | btst-s | unnamed | unexplained |
|---|---|---|---|---|---|---|---|---|---|---|---|
| m16c | 151,072 | 149,049 | 139,425 | 1,606 | 0 | 9,912 | 0 | 0 | 0 | 129 | 0 |
| m32c | 282,144 | 156,227 | 231,222 | 11,830 | 47 | 36,494 | 0 | 8 | 561 | 1,982 | 0 |

Classes (each is tested by the script, none is assumed; counts above):

- **cgen-swap / cgen-long / cgen-garbled / cgen-short**: one fault of this
  objdump build. For instruction forms of 4 bytes and more it compares the
  opcode with the first four bytes in *reversed* order, then reads the
  operands from the right places. So a real instruction of 4 or more bytes
  prints `*unknown*` (cgen-long: cdisasm decodes 4 to 10 bytes, objdump
  nothing), and other bytes print a long instruction they are not
  (cgen-swap: cdisasm decodes the slot with its first four bytes reversed
  to the same mnemonic and length; cgen-garbled: the reversed bytes are not
  the same instruction for cdisasm because objdump takes registers,
  conditions and modes from the real byte order, but cdisasm has a form
  with that mnemonic whose opcode bits match the reversed bytes). When the
  first four bytes are a palindrome the fault cannot show and the text must
  be equal; that is why the palindrome sets exist, and why the forms of 4
  bytes and more are checked a second time against the assembler (below).
- **imm32-sign** (M32C): `add.l:g` / `sub.l:g` / `cmp.l:g` / `mov.l:g
  #imm32` with a 16-bit displacement or address: objdump prints the
  immediate signed, with every other destination unsigned. cdisasm prints
  unsigned.
- **btst-s** (M32C): objdump prints the field of `btst:s` plus one without
  wrapping, so `btst:s 8,abs16` for what gas takes as `btst:s 0,abs16`
  (cdisasm's text). A print difference only: the bytes and the field are
  the same.
- **unnamed**: objdump prints `???` for a register, condition or control
  register number without a name; cdisasm reports the encoding as invalid.

## Assembler cross-check (cdisasm text vs gas, xxasm vs gas)

`tools/m32c/gas_xcheck.py`: the same input sets (2 tails, 50,000 random).
Every input cdisasm decodes is
printed (pc-relative targets as `.+N`), assembled by `m32c-elf-as`, and the
bytes compared. This is the oracle for the forms of 4 bytes and more.

| CPU | inputs | decoded and assembled | same | equivalent | fb-size | range20 | bit-reg | empty-list | other rejections | mismatch |
|---|---|---|---|---|---|---|---|---|---|---|
| m16c | 246,608 | 243,271 | 239,527 | 3,196 | 0 | 346 | 195 | 7 | 0 | 0 |
| m32c | 443,216 | 248,873 | 232,579 | 16,287 | 1 | 0 | 0 | 6 | 0 | 0 |

- **equivalent**: gas returns other bytes that cdisasm prints as the same
  text (a small displacement that the input held in a long field; gas
  picks the short one).
- **fb-size** (M32C): for `N[fb]` with N from 128 to 255 in some forms
  (seen in the 0x01 map, `tst.b:g 0xdc0f,183[fb]`) gas emits the
  8-bit displacement, which reads back as N - 256. Elsewhere it takes the
  16-bit form.
- **range20** (M16C): gas refuses a 20-bit address or displacement above
  0xfffff; the encoding has three bytes and cdisasm, like objdump, prints
  all 24 bits.
- **bit-reg** (M16C): gas refuses a bit number above 15 before a register
  (`bclr:g 0x50,r0`); the encoding has a byte.
- **empty-list**: `pushm` / `popm` with operand byte 0 print an empty
  register list.

With `--xxasm` the same texts (`.+N` as `$+N`; 30,000 evenly spaced texts
per run) go through the xxasm command-line tool and its bytes are compared
with gas:

| xxasm processor | texts | same bytes as gas | explained | gas-rejected | mismatch |
|---|---|---|---|---|---|
| `m16c` | 30,409 | 30,322 | 13 | 74 | 0 |
| `m32c` | 31,110 | 31,104 | 4 | 2 | 0 |

"explained": cdisasm prints the xxasm bytes as the text, and the gas bytes
are the input or fall in one of the classes above. "gas-rejected": gas
refuses the text (range20 / bit-reg / empty-list); cdisasm prints the xxasm
bytes as the text.

## xxasm

`src/xxasm_m32c.c` has no catalog of its own. The mnemonic is looked up in
cdisasm's form table, each operand text is matched against the form's
operand kind in every addressing mode the field allows, and an encoding is
accepted only when cdisasm decodes it again as the same form. The shortest encoding wins; of equally long ones the first of the
table.

- Syntax is cdisasm's text. Size and format suffixes are required
  (`mov.b:g`, not `mov`: gas can choose a format, xxasm does not). A source
  hook in `xxasm.c` keeps `:g` / `:q` / `:s` / `:z` after a mnemonic from
  being read as a label.
- Branch operands are absolute targets; `$` is the location counter.
  `adjnz` is accepted for `sbjnz` with the negated immediate. A target
  must be an address of the CPU (0 to 0xfffff for M16C, 0 to 0xffffff for
  M32C), anything else is an error; the distance is taken modulo the
  address space (`jmp.b 0x10` at 0xffff0 is `fe 1f`), not modulo 2^32.
  cdisasm prints such a wrapped branch with objdump's unreduced target
  (`0x100010`), which xxasm refuses as text.
- Values that the hardware or gas cannot encode are refused: an M16C
  20-bit address or displacement above 0xfffff (`lde`, `ste`, `ldctx`,
  `stctx`, `jsri` dsp:20, `jmp.a`, `jsr.a`; gas refuses them for `lde` /
  `ste` / `jsri`, xxasm for all), and a bit number above 15 on a register
  (`bclr:g 16,r0`). cdisasm still decodes bytes that hold such values and
  prints them in full, as objdump; the catalog audit counts them as
  "refused" and fails if xxasm assembles one.
- M32C indirect addressing is written as objdump prints it and gas also
  takes it: `src-indirect`, `dest-indirect` or `src-dest-indirect` on a
  line of its own, then the instruction. `[[a0]]` is refused.
- Register lists of `pushm` / `popm` in any order.
- Processors `m16c` and `m32c` only, mode 0 (`m16c-gnu` / `m32c-gnu` of
  the earlier draft are gone: they are what `m16c` / `m32c` now do).

Tests:

- `tests/test_m32c.c`: 131 syntax, encoding and error checks (encodings
  are gas's).
- `tests/test_m32c_catalog.c` (ctest `xxasm_m32c_catalog_audit`): for every
  form, 24 decodable samples with random field bits and operand bytes;
  decode -> print -> assemble -> compare: 673 forms, 673 sampled, pass 15,530, equivalent 108, refused 514, gaps 0, mismatches 0.

## Builds and tests

- One-target builds (only `USE_ARCH_M32C` / `XXASM_ENABLE_M32C` ON), Debug
  with ASan + UBSan and `-Wall -Wextra -Wunused`: no warning in an M32C
  file; both ctest suites pass, including `cdisasm_m16c_objdump_differential`
  and `cdisasm_m32c_objdump_differential` (1 tail, 20,000 random inputs).
- cdisasm unit test `tests/test_m32c.c`: 61 checks.
- xxasm fuzz (random mnemonics with random operand text, 400,000 sources)
  under ASan + UBSan: no finding.

## Known limits

- No Renesas manual was available (see Oracle). The table is what objdump
  prints and gas emits; an instruction that binutils does not have, or has
  wrong in both tools in the same way, is missing or wrong here too. In
  particular the three behaviours under "Binutils behaviours kept" and the
  missing M32C `jsri` dsp:16[a0] / dsp:16[a1] are binutils' and were not
  confirmed against a manual or hardware.
- An M32C indirect prefix is not tied to the instruction behind it: any
  instruction may follow `src-indirect` / `dest-indirect`, as in objdump,
  and the operands are not marked as indirect.
- gas with `[[a0]]` syntax picks the prefix byte by the place of the
  operand in the text, and computes the `sbjnz` displacement behind a
  prefix one higher; xxasm has no `[[a0]]` syntax, so neither applies.
- objdump's fault with forms of 4 bytes and more means those forms are
  compared with objdump only on palindromic opcode bytes; their operand
  layouts are confirmed by the gas round trip instead.
- gas refuses a0 / a1 as the byte source of M32C `exts.b` / `extz`, and
  objdump prints `*unknown*` for them; cdisasm does not decode them.
- 24-bit fields of 20-bit M16C addresses are printed in full (as objdump);
  xxasm takes 20 bits only (see xxasm).
- Label parsing: in M16C / M32C source a name followed by `:g`, `:q`, `:s`
  or `:z` and then a blank or the end of the line is a mnemonic with its
  format suffix, never a label. So a label line that holds nothing but
  one of those letters after the colon (`name:s`) is an error, and
  `foo:q equ 5` defines a symbol called `foo:q`. Write the label on its
  own line or put a blank after the colon.
- Speed: every addressing-mode alternative of every operand is evaluated
  on a copy of the assembler context (about 9,000 statements in 6 s in an
  ASan build). Fine for hand-written sources; a cheaper probe would be
  needed for very large ones.
- xxasm requires explicit size and format suffixes and does not relax
  branches (`jmp.s` / `jmp.b` / `jmp.w` / `jmp.a` are chosen by the
  mnemonic).
- R8C and M16C/80, M16C/Tiny variants have no CPU id of their own (R8C
  uses the M16C set; binutils has only the two machines).
