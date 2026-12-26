<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# TMS320C6000 backend coverage

cdisasm decodes and `src/xxasm_tic6x.c` assembles the TI TMS320C6000 DSP
family (C62x, C64x, C64x+, C67x, C67x+, C674x) from one form table,
`cdisasm/tools/data/tic6x/tic6x_forms.txt`: 568 forms, 213 mnemonics; 356
32-bit forms (212 mnemonics) and 212 compact 16-bit forms (56 mnemonics),
plus 29 control registers for MVC (`tic6x_ctrl.txt`). xxasm has no table of
its own: each operand is parsed by its kind and written into the form's
fields, and an encoding is accepted only when cdisasm, in strict mode for the
processor, decodes it again to the same condition, unit and operands.

The table was written from TI's SPRU732 and SPRUFE8 (field layouts, fetch
packet header, compact formats) and from GNU binutils 2.47.20260726 run as a
black box (`objdump -m tic6x`, `tic6x-elf-as`); see
`cdisasm/tools/tic6x/README.md`. No binutils source or table was used.

## Processors

| xxasm name | CPU id | cdisasm constant | Forms (gas `-march`) |
|---|---|---|---|
| `c62x` | 0x002A0000 | `CDISASM_TIC6X_CPU_C62X` | 159 |
| `c64x` | 0x002A0001 | `CDISASM_TIC6X_CPU_C64X` | 261 |
| `c64x+`, `c64xp` | 0x002A0002 | `CDISASM_TIC6X_CPU_C64XP` | 314 + 212 compact |
| `c67x` | 0x002A0003 | `CDISASM_TIC6X_CPU_C67X` | 198 |
| `c67x+`, `c67xp` | 0x002A0004 | `CDISASM_TIC6X_CPU_C67XP` | 204 |
| `c674x`, `tic6x` | 0x002A0005 | `CDISASM_TIC6X_CPU_C674X` | 356 + 212 compact (every form) |

Each name with `be` appended (`c674xbe`, `tic6xbe`, `c64x+be`, ...) is the
big-endian processor (mode 1; cdisasm `CDISASM_TIC6X_MODE_BIG`); data (`dw`,
`dd`) follows the byte order. The numeric form is
`processor 0x002A0000+N, MODE`.

objdump has one TMS320C6000 machine and no `-M` option: it prints every form
for every CPU. So does cdisasm for every CPU id, unless
`CDISASM_TIC6X_MODE_STRICT` is set; then, and always in xxasm, a CPU has what
its gas accepts:

- the forms of its column above (the cpus column of the table: `2` C62x, `4`
  C64x, `p` C64x+, `7` C67x, `q` C67x+, `x` C674x);
- `[a0]` / `[!a0]` only on C64x, C64x+ and C674x;
- registers 16..31 not on C62x and C67x;
- the control registers of its gas (`tscl`, `ilc`, `ssr`, ... C64x+/C674x;
  `fadcr`, `faucr`, `fmcr` C67x/C67x+/C674x; `gfpgfr` C64x and up);
- fetch packet headers and compact instructions only on C64x+ and C674x.

## One cdisasm instruction

One decode is one 32-bit word, the unit that has an address of its own:

| Word | `slot_count` | Flags |
|---|---|---|
| a 32-bit instruction | 1 | |
| two compact instructions (the header's layout bit of the word is set) | 2 | `CDISASM_TIC6X_INSN_PAIR` |
| the fetch packet header (last word of the packet, bits 31..28 = 1110) | 0 | `CDISASM_TIC6X_INSN_HEADER` |

An execute packet (instructions joined by `||`) is not merged into one
instruction: it can cross words and fetch packets. Each slot has
`CDISASM_TIC6X_SLOT_PARALLEL` when its p-bit is set (the next instruction
runs in parallel with it) and `CDISASM_TIC6X_SLOT_PARALLEL_PREV` when it runs
in parallel with the instruction before it, which is when objdump prints
`|| `. A pair formats as `first -> second`, or `first || second`.

Three things outside the word decide what it is: the header of its fetch
packet, the p-bit of the instruction before it, and for SPKERNEL the
iteration interval of the SPLOOP before it.

- `cdisasm_tic6x_decode_buffer()` takes all three from the buffer, as objdump
  takes them from the section.
- `cdisasm_tic6x_decode()` (the generic entry) looks ahead for the header
  when `code_size` reaches the end of the fetch packet; the p-bit and the
  SPLOOP state are mode bits, and `cdisasm_tic6x_next_mode()` carries them
  from one word to the next in a linear sweep.
- `cdisasm_tic6x_decode_word()` and `cdisasm_tic6x_decode_slot()` take the
  header as an argument.

## Syntax

What objdump prints, one statement per instruction:

- `add .L1 a0,a4,a1`, `[!b0] ldw .D2T2 *+b15(4),b4`, `mvk .S1 -24635,a13`:
  optional condition, mnemonic, functional unit (`.L1`, `.S2X` with the cross
  path, `.D1T2` with the side of the data register), operands. The unit may
  be left out: the first form that fits is taken.
- `|| mvk .S1 5,a3`: in parallel with the instruction before it; sets that
  instruction's p-bit.
- Branch operands are absolute targets (numbers or labels); the displacement
  is from the address of the fetch packet.
- As in gas: `nop` is `nop 1`, `spkernel` is `spkernel 0,0`, `*a4` is
  `*+a4(0)`, and `*+b15[1]` (an element count) is `*+b15(4)` for a word.
- `spkernel fstg,fcyc` is encoded for the interval of the SPLOOP, SPLOOPD or
  SPLOOPW assembled before it.

Compact instructions exist only in a fetch packet with a header, and the
header says which words hold them and how they decode (DSZ, BR, SAT, RS). So
the header is declared before the packet's first instruction and written as
its last word:

```
.fphead 0xe8203000                 ; at a multiple of 32: declares it
mv .S1 a4,a5                       ; a word whose layout bit is set takes
|| add .L1 a0,a1,a2                ; two compact instructions, the others
...                                ; one 32-bit instruction
<fetch packet header 0xe8203000>   ; at offset 28: emits it (or .fphead)
```

The p-bit of a compact instruction is in the header: `||` after a compact
instruction is checked against it (and required when it is set), not set.
` || nop 5`, which objdump appends to every instruction of a packet whose
header has PROT set, is accepted there. A cdisasm listing with `.fphead
VALUE` added before each packet with a header assembles back.

Big-endian: the instruction at the lower address is the low half of the
big-endian word, which is stored last. The first compact instruction of a
word reserves the word's first two bytes and the second one writes both
halves, so a label between the two has the address of the second (word + 2),
as in a little-endian packet. The two instructions must follow each other
directly (data or a directive that emits bytes between them is an error), and
a big-endian pair starts at a multiple of 4.

Numbers: an immediate, branch target or SPKERNEL operand outside
-2^31 ... 2^32 - 1 is an error (it never wraps into range; gas truncates
`mvk .S1 0x100000005,a1` to `mvk .S1 5,a1` without a message).

## Limits

- gas never emits compact instructions for the text it is given by this
  syntax (`.nocmp` semantics); xxasm emits them only where a declared header
  says so. There is no automatic compaction, no automatic header, and no
  padding of execute packets at fetch packet boundaries.
- Of the encodings that print the same text the first form of the table that
  fits is taken, with the bits the decoder ignores clear (a double-precision
  source held in one register field is written as gas writes it). Three
  compact encodings (`add` 0x7866, `mvk` 0x1866 and 0x186e) print the same as
  an earlier form and are never produced.
- The assembler does not expire an SPLOOP after 384 instructions as the
  disassembler does; an SPKERNEL further away assembles and then lists as
  undefined.
- objdump's `<undefined instruction ...>` lines have no source form; use
  `dd`.
- Relocations, sections and the gas directives are out of scope (flat
  binary).

## Validation

All against GNU binutils 2.47.20260726 (`all-objdump -m tic6x`,
`tic6x-elf-as`), every run memory-capped. Scripts are in
`cdisasm/tools/validation` and `cdisasm/tools/tic6x`.

**cdisasm against objdump** (`tic6x_objdump_diff.py --random 2000000
--packets 300000 --compact-full --lookback 2000 --seed 2026`). Per byte order
16,699,902 objdump lines:

| Image | Lines |
|---|---|
| 2,000,000 words, half random, half with every value of bits 12..0 | 2,054,894 |
| 300,000 fetch packets: random layout, expansion, p-bits; 90% with a header | 3,540,570 |
| every 16-bit opcode under all 128 values of the header's expansion field (128 images) | 8,989,440 |
| every 16-bit opcode and every SPKERNEL field after an SPLOOP of each interval | 1,071,448 |
| 2,000 streams with an SPKERNEL 376..391 instructions after its SPLOOP | 1,043,550 |

Each image is decoded seven times: with each of the six CPU ids through
`cdisasm_tic6x_decode_buffer`, and through `cdisasm_tic6x_decode` +
`cdisasm_tic6x_next_mode`; both byte orders: 233,798,628 lines compared,
**0 differences** (rerun on 2026-12-26 with the 568-form table). (ctest runs
`--random 40000 --packets 4000 --compact 4 --lookback 200` when the objdump
is found: 21,625,828 lines, 0 differences.)

**Every 32-bit word** (2026-12-26): all 2^32 words, seven to a fetch packet
at offsets 0..24 with a zero word (NOP) at offset 28, so that no word is
read as a fetch packet header and no compact mode applies; the same image is
decoded by objdump and by `cdisasm_tic6x_decode` + `cdisasm_tic6x_next_mode`
(C674x), with the p-bits and SPLOOPs of the neighbouring words as context,
and every line (address and text) is compared:

| Byte order | Words | Lines (with the NOPs) | Differences |
|---|---|---|---|
| little-endian | 4,294,967,296 | 4,908,535,808 | 0 |
| big-endian | 4,294,967,296 | 4,908,535,808 | 0 |

No form is missing for a 32-bit word outside compact fetch packets. Words
are in numeric order, so an SPKERNEL is not preceded by an SPLOOP here; that
case is in the SPKERNEL and look-back images above.

**The table against gas** (`as_xcheck.py --samples 16 --xxasm`): 5,696
sample encodings of the 356 32-bit forms, their text assembled under each of
the six `-march` values:

- 23,099 (sample, CPU) pairs assemble; 22,216 give the sample's bytes, 883
  another encoding with the same text (see below); none prints differently.
- 32,511 strict-mode decodes agree with gas accepting the text for the CPU
  or rejecting it as not supported there. This includes the value ranges
  that depend on the CPU: the unsigned constant of `cmpgtu`/`cmpltu` is
  0..15 on C62x, C67x and C67x+ (0..31 from the C64x on).
- xxasm for the same CPU gives gas's bytes for all 23,099; the 1,296 CPU
  restrictions of gas tried (one per form and reason) are errors in xxasm
  too.
- Compact forms are not in this check: gas has no syntax that selects them.

**Round trips**

- `test_tic6x_catalog.c` (ctest, 12 samples per form, both byte orders, a
  compact form in both halves of a word): 568 of 568 forms sampled, 18,058
  reassemble to the same bits, 662 to an equivalent encoding, 0 gaps, 0
  mismatches. With `--samples 64`: 96,276 and 3,564, 0 and 0.
- `roundtrip.py --packets 20000 --samples 12 --objdump ...` (seeds 1, 2, 3):
  201,975, 202,212 and 201,875 lines per byte order (about 12,000 headers
  each) of valid instructions with random headers, PROT and p-bits:
  listing -> xxasm -> image lists identically, by cdisasm and by objdump.
- `test_tic6x.c` (xxasm, 148 checks; gas bytes for 26 statements in both
  byte orders) and cdisasm's `tests/test_tic6x.c` (4,566 checks; objdump's
  text for one sample of each of 211 mnemonics and for 7 fetch packets).

In an ASAN + UBSAN build with only this target enabled (2026-12-26): both
unit tests, the catalog (12 samples per form), ctest's differential
(21,625,828 lines, 0 differences) and fuzzing of the decoder (1,501 buffers,
156,383 words, `cdisasm_tic6x_decode_buffer` against `cdisasm_tic6x_decode` +
`cdisasm_tic6x_next_mode`) and of the assembler (5,328 round trips, 6,607
mutated statements, 1,942 fetch-packet listings with `.fphead` and 3,508
mutated listings): no sanitizer report.

### Residual differences

| Difference | Count | Class |
|---|---|---|
| cdisasm text against objdump text | 0 | |
| gas emits other bits than the sample for the same text | 883 of 23,099 | bits objdump ignores (crhi of `mvc`, the second register field of `absdp`, `dpint`, `dpsp`, `dptrunc`, `rcpdp`, `rsqrdp`) or a second opcode that prints the same (`add .D`, `sub`, `ssub`, `subu` variants); xxasm emits what gas emits |
| gas rejects text that objdump prints, on every CPU | 13 of 2,832 samples (8 per form) | `sadd`, `ssub`, `sub` with a constant and a 40-bit operand whose x bit is set: objdump prints `.L1X`, gas has no cross path there; xxasm assembles it |
| xxasm reassembles a catalog sample to other bits | 662 of 18,720 | bits the decoder ignores are cleared; gas's layout of the six unary double-precision forms; three compact encodings (`add` 0x7866, `mvk` 0x1866 and 0x186e under their masks) print the same as an earlier form, which is taken |
| SPKERNEL more than 384 instructions after its SPLOOP | by design | objdump and cdisasm print it undefined; xxasm still encodes it |
