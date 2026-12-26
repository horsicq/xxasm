<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# S12Z backend coverage

`src/xxasm_s12z.c` assembles the NXP/Freescale S12Z (CPU12Z, the MC9S12Z
families) from the forms of cdisasm's S12Z table
(`cdisasm/tools/data/s12z/s12z_opcodes.txt`: 129 forms, 94 mnemonics, on
page 1 and on page 2 after the `0x1B` prefix). It has no table of its own:
for every form the mnemonic can belong to it builds a candidate, keeps the
candidates cdisasm decodes back to the same mnemonic, size suffix and
operands, and takes the shortest (the first in table order on a tie).

The table and the postbyte decoders (general operand `xb`, shift `sb`,
multiply/divide `mb`, bit `bm`, bit field `bb`, loop `lb`, push/pull `pb`,
register pairs) were written from the S12Z CPU reference manual (CPUS12ZRM)
and checked against GNU binutils 2.47.20260726 (`all-objdump -m s12z` and
`s12z-elf-as`, run as black boxes only; `cdisasm/tools/s12z/probe.py`). No
binutils source or table was used.

## Processor

| Name | CPU id | Byte order | Notes |
|---|---|---|---|
| `s12z`, `cpu12z` | `0x002E0000` (`CDISASM_S12Z_CPU_S12Z`) | big-endian | 24-bit addresses; instructions of 1 to 11 bytes |

Data (`dw`, `dd`) is big-endian. There is one instruction set; cdisasm also
knows the CPU as `generic`.

## Syntax

What cdisasm prints, which is GNU objdump's text and (with the exceptions
below) s12z-elf-as's syntax, in any case:

- registers `d0`-`d7`, `x`, `y`, `s`, `p`, `cch`, `ccl`, `ccw`;
- immediates `#n`; bit fields `#width:offset` (`bfext d2, d3, #4:5`);
- general operands: `#n` (-1 and 1..15: the short immediate of the
  postbyte), a D register, an address, `[address]`, `(n,x)` `(n,y)` `(n,s)`
  `(n,p)` `(n,Di)`, `[n,x]` `[n,y]` `[n,s]` `[n,p]`, `(Di,x)` `(Di,y)`
  `(Di,s)`, `[Di,x]` `[Di,y]`, `(-x)` `(-y)` `(-s)` `(+x)` `(+y)` `(x-)`
  `(y-)` `(x+)` `(y+)` `(s+)`;
- branch operands: `*+N` / `*-N` (from the instruction's address), or a
  target address or label;
- `psh` / `pul`: a register list (`psh cch, d0, d3`), `ALL` or `ALL16b`;
- size suffixes `.b` `.w` `.p` `.l`; the two-size multiply/divide forms take
  two letters (`mulu.bw d2, (1,x), (2,y)`).

The shortest encoding is chosen: `ld d2, #1` is `90 00 01` only because the
immediate of `ld` has the register's size, but `mov.w #1, (1,x)` is
`1D 71 41` (the short immediate operand), `lea s, (-129,s)` is `0A E1 7F`
(9-bit displacement), `bra *+5` is `20 05`. An operand that names a symbol
always gets its widest encoding (24-bit address or displacement, 15-bit
branch displacement), so sizes do not depend on symbol values. Register
names are reserved words.

cdisasm's `CDISASM_S12Z_FORMAT_HEX` (numbers as `0x...`) and
`CDISASM_S12Z_FORMAT_ABSOLUTE` (branch targets as addresses) texts are
accepted as well.

## Differences from objdump

`cdisasm/tools/validation/s12z_objdump_diff.py` compares text and length
with objdump. Four classes differ; each is a rule that computes what objdump
prints, not a pattern that skips lines:

| Class | objdump 2.47 | cdisasm |
|---|---|---|
| shift-length | shifts whose general operand is not the last byte group (`sb` modes 01, and 11 with bit 2): reports 3 bytes whatever the operand's length; the text is right | the real length |
| bit-reg-number | `bclr`/`bset`/`btgl Di, #n` (and `brclr`/`brset` on `d0`/`d1`): prints `n` modulo 8 | the postbyte's number (`bclr d2, #8` is `EC 40`, which is also what gas encodes) |
| loop-cc | `tbCC`/`dbCC` with condition 6 or 7 (not in the manual): prints a name from beyond its table | not an instruction |
| illegal-reg | `tfr`/`clb` with register code 15: prints `<illegal reg num>` | not an instruction |

Everything else is identical, including the operands objdump prints for
encodings a CPU would not execute usefully (an immediate-mode operand as a
destination, `st d0, #1`; cdisasm decodes what objdump decodes).

## Differences from s12z-elf-as

`cdisasm/tools/s12z/gas_xcheck.py` assembles cdisasm's text with xxasm and
with gas and decodes both results again.

- gas does not always take the shortest operand encoding (`mov.w #1, (1,x)`
  is `0D 00 01 41`; `(u18,Di)` and other displacements are often one to
  four bytes longer). Both decode to the same text.
- `bset d4, d6` (bit number in a register, register operand): gas uses the
  byte form unless a suffix is written; xxasm uses the operand register's
  width and takes no suffix there. objdump and cdisasm print both without a
  suffix.
- gas rejects texts that objdump and cdisasm print for odd encodings: an
  immediate-mode operand where memory is expected (`clr.b #1`,
  `brclr.w #13, #5, *-45`, `asl.b d1, #2, (d3,y)`), and `andcc` / `orcc`
  immediates above 127 (its range check is signed).
- gas 2.47 encodes these wrongly (its bytes decode, in objdump too, to
  another instruction); xxasm encodes what was written:
  - `lsl d2, d3, #2` (and `lsr`/`asl`/`asr` with two registers): gas emits
    the `#1` encoding;
  - `[d,x]` `[d,y]` `[d,s]` `[d,p]` with a negative 24-bit displacement:
    gas sets bit 0 of the postbyte (`C6` becomes `C7`, another mode);
  - `(d,Di)` with -131072 <= d < 0: gas emits the unsigned 18-bit form
    (d + 262144);
  - an address operand in `0x40000`..`0x7FFFF`: gas emits the 18-bit form
    and loses bit 18;
  - `lsl.w d4, #1, #2` (immediate source): gas assembles `lsl d4, #1`.

## Limits

- `$` is xxasm's location counter, not a hexadecimal prefix (`$12` is an
  error; write `0x12` or `12h`). An operand whose text contains `$`
  depends on the address and therefore always gets the widest encoding,
  like any symbolic operand.
- One CPU, no instruction-set options; no linker relaxation (sizes are
  fixed in the first pass: constants get the shortest form, symbols the
  widest).
- `tbCC`/`dbCC` conditions 6 and 7 and register code 15 are not
  instructions (see above). On page 1, `0xEF` is not an instruction; every
  page-2 opcode has a form (those without a name of their own are `trap #n`).
- No names for peripheral registers or vectors; `trap #n` takes the page-2
  opcode number as objdump prints it.

## Checks

All run on 2026-12-25 with GNU binutils 2.47.20260726, in builds with
`-fsanitize=address,undefined` (no report).

- `cdisasm/tools/isa_codegen/generate_s12z.py --check`: the generated
  table is current.
- `cdisasm/tests/test_s12z.c`: 1,634 checks (text vectors for every
  postbyte family and addressing mode, lengths, flags, branch targets,
  both format options, truncated input at every length, API and error
  paths).
- `cdisasm/tools/validation/s12z_objdump_diff.py` (ctest
  `cdisasm_s12z_objdump_differential`: `--samples 3 --random 50000
  --strict`): every first byte with every second byte, on page 1 and after
  `0x1B`, with fixed and random tails, plus random byte strings. The ctest
  run: 443,216 inputs, 440,249 identical, 2,967 known (shift-length 1,392,
  bit-reg-number 1,142, loop-cc 224, illegal-reg 209), 0 unexplained. A run
  with `--samples 16 --random 2000000 --seed 7`: 4,097,152 inputs,
  4,064,454 identical, 32,698 known (shift-length 16,043, bit-reg-number
  12,292, loop-cc 2,436, illegal-reg 1,927), 0 unexplained; no input that
  objdump decodes is lost other than the loop-cc and illegal-reg classes.
- `tests/test_s12z.c`: 263 checks (211 encodings, 52 errors);
  encodings are s12z-elf-as's where gas gives the shortest form, the
  manual's elsewhere (noted in the file).
- `tests/test_s12z_catalog.c` (decode, print, assemble, compare; a longer
  or redundant input encoding that xxasm re-encodes shorter with the same
  text counts as canonical): the ctest run (2 tails per two-byte prefix,
  the four text styles in turn): 261,318 instructions, 258,055 pass, 3,263
  canonical, 0 gaps, 0 mismatches, 129 of 129 forms. `--tails 6 --styles`
  (all four styles each): 783,954 instructions, 3,096,460 pass, 39,356
  canonical, 0 gaps, 0 mismatches.
- `cdisasm/tools/s12z/gas_xcheck.py` (xxasm and s12z-elf-as on cdisasm's
  texts, both results decoded again):
  - seed 1 (1 tail, 2,000 random): 93,723 distinct texts: 84,216
    byte-identical, 7,024 gas-longer, 2 gas-equivalent, 1,714 rejected by
    gas, 767 gas-wrong (396 indirect-negative, 256 shift-by-2, 96
    address-19-bits, 16 register-base-negative, 3 shift-immediate-source),
    0 unexplained;
  - seed 2 (3 tails, 100,000 random): 264,623 distinct texts: 234,717
    byte-identical, 23,035 gas-longer, 19 gas-equivalent, 4,639 rejected by
    gas, 2,213 gas-wrong (1,479 / 256 / 411 / 59 / 8 in the same order),
    0 unexplained.
  Every gas-wrong class is a rule that predicts gas's bytes or text; xxasm
  never produced bytes that do not decode to the text, nor longer bytes
  than gas.
