<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# C-SKY backend coverage

C-SKY (T-Head) in cdisasm (`src/csky/`, group `0x00270000`, `USE_ARCH_CSKY`)
and xxasm (`src/xxasm_csky.c`, `XXASM_ENABLE_CSKY`): the V1 instruction set
(CK510, CK610; 16-bit instructions) and the V2 set (CK801, CK802, CK803,
CK807, CK810, CK860; 16- and 32-bit instructions) with the DSP, FPU (v2 and
v3) and vector (VDSP) extensions, decoded and printed as GNU objdump 2.47
does.

## Where the table comes from

`cdisasm/tools/data/csky/csky_forms.txt` holds 1,997 decode cells
(1,146 mnemonics: 199 V1 cells, 129 V2 16-bit cells,
1,669 V2 32-bit cells). A cell is a mask, a match, the ISA flags that
enable it, a priority level, the operand text with one `%` per operand and
the operands as sums of bit fields.

No C-SKY manual was available offline and nothing was downloaded, so the
table is **not** written from the ISA manuals: every cell was derived from
the output of GNU binutils 2.47.20260726 (`all-objdump`, `csky-elf-as`),
run as black boxes. No binutils source or table was read or copied. The
scripts are in `cdisasm/tools/csky/`:

- a decision-tree learner asks objdump for instruction words (ELF objects
  with crafted `e_flags` and `.csky.attributes`), splits the opcode space
  into cells of one printed shape, fits every operand as a constant plus a
  sum of bit fields (plain, negated, sign-extended, relative to `pc`,
  `pc & ~3` or `(pc + 2) & ~3`), and merges cells; one run per ISA flag;
- a combiner probes words where cells of different flags overlap and
  derives the priority levels;
- `csky_sparse_scan.py` sweeps a large structured part of the 32-bit space
  (every low halfword under 1,984 high halfwords, 130,023,424 words per
  ISA flag set) to find encodings too sparse for sampling. It found three
  cells the learner had missed (`jmpix` 32-bit, `ldq` and `stq` 32-bit).

"Cell" is not "instruction form": the learner cuts an instruction into
several cells where objdump prints it differently (a register that is not
allowed, a shift amount objdump leaves empty, `push`/`pop` lists), so the
table also holds texts like `ldr.w r0, (r1, r2 << )` and `pop r4-r5,`, which
are what objdump prints for those words.

## CPUs, ISA flags, modes

| CPU id | Name | Set | ISA flags of `csky-elf-as -march` | General registers objdump prints |
|---|---|---|---|---|
| `0x00270000` | `ck510` | V1 | `0x1` | all |
| `0x00270001` | `ck610` | V1 | `0x4001` | all |
| `0x00270002` | `ck801` | V2 | `0x802` | r0-r8, r13-r15, r23-r25 |
| `0x00270003` | `ck802` | V2 | `0x2806` | r0-r15, r23-r25, r30 |
| `0x00270004` | `ck803` | V2 | `0xa84e` | all |
| `0x00270005` | `ck807` | V2 | `0xb1b81e` | all |
| `0x00270006` | `ck810` | V2 | `0xb1b83e` | all |
| `0x00270007` | `ck860` | V2 | `0x81bbfe` | all |

objdump does not use `-m csky:<cpu>` (with `-b binary` every machine gives
the same output). What it decodes is selected by the ELF object:

- `e_flags` gives the CPU: V1 or V2, and the general registers that exist.
  A register the CPU lacks prints as `unkown register` (objdump's spelling;
  cdisasm prints the same and sets `CDISASM_CSKY_OPF_UNKNOWN_REGISTER`).
  CK803, CK807, CK810 and CK860 give identical output.
- `.csky.attributes` gives 64 ISA flags (`Tag_CSKY_ISA_FLAGS` low,
  `Tag_CSKY_ISA_EXT_FLAGS` high). Without the section objdump turns every
  low flag on and every high flag off.

cdisasm follows that:

| Mode | ISA flags |
|---|---|
| `0` | objdump on an object without attributes: `0x00000000FFFFFFFF` |
| `CDISASM_CSKY_MODE_CPU_ISA` (2) | the CPU's flags from the table above |
| `cdisasm_csky_decode_isa()` | any 64-bit flag set |
| `CDISASM_CSKY_MODE_BIG` (1) | big-endian halfwords (may be combined) |

The flags that enable at least one cell (bit, set, cells, mnemonics, CPUs
whose `-march` has the flag, examples; the meaning of a flag is only known
from the mnemonics it enables):

| Bit | Set | Cells | Mnemonics | `-march` CPUs | Examples |
|---|---|---|---|---|---|
| 0 | V1 | 149 | 102 | ck510 ck610 | `bkpt`, `sync`, `rte`, `rfi`, `stop`, `wait`, `doze` |
| 14 | V1 | 10 | 9 | ck610 | `cprc`, `cpseti`, `cprgr`, `cpwgr`, `cpwir`, `cprsr`, `cpwsr` |
| 15 | V1 | 3 | 2 | - | `ldex`, `stex` |
| 18 | V1 | 6 | 5 | - | `mac`, `omflip0`, `omflip1`, `omflip2`, `omflip3` |
| 19 | V1 | 7 | 6 | - | `mflos`, `mfhis`, `mtlo`, `mthi`, `mflo`, `mfhi` |
| 20 | V1 | 19 | 18 | - | `mvtc`, `muls`, `mulsa`, `mulss`, `mulu`, `mulua`, `mulus` |
| 25 | V1 | 1 | 1 | - | `fabss` |
| 1 | V2 | 412 | 76 | ck801 ck802 ck803 ck807 ck810 ck860 | `bkpt`, `lrw`, `br`, `addi`, `subi`, `nie`, `nir` |
| 2 | V2 | 247 | 58 | ck802 ck803 ck807 ck810 ck860 | `mvc`, `rsub`, `ixh`, `ixw`, `incf`, `inct`, `decf` |
| 3 | V2 | 393 | 58 | ck803 ck807 ck810 ck860 | `rfi`, `rotlc`, `jmp`, `mulsh`, `abs`, `ixd`, `decgt` |
| 4 | V2 | 3 | 2 | ck807 ck810 ck860 | `ld.d`, `st.d` |
| 6 | V2 | 7 | 6 | ck803 ck860 | `mul.u32`, `mula.u32`, `mulall.s16.s`, `mul.s32`, `mula.s32`, `mula.32.l` |
| 7 | V2 | 2 | 1 | ck860 | `bnezad` |
| 8 | V2 | 34 | 33 | ck860 | `sync.is`, `bar.brar`, `bar.bwaw`, `bar.brwarw`, `tlbi.all`, `sync.i`, `tlbi.asid` |
| 9 | V2 | 3 | 2 | ck860 | `divul`, `divsl` |
| 11 | V2 | 2 | 1 | ck801 ck802 ck803 ck807 ck810 ck860 | `wsc` |
| 12 | V2 | 3 | 2 | ck807 ck810 ck860 | `pldr`, `pldw` |
| 15 | V2 | 2 | 1 | ck803 ck807 ck810 ck860 | `sce` |
| 16 | V2 | 5 | 4 | ck807 ck810 ck860 | `we`, `se`, `ldex.w`, `stex.w` |
| 17 | V2 | 9 | 7 | - | `bpop.h`, `bpop.w`, `bpush.h`, `bpush.w`, `jmpix`, `bmset`, `bmclr` |
| 20 | V2 | 17 | 16 | ck807 ck810 | `mulu`, `mulua`, `mulus`, `muls`, `mulsa`, `mulss`, `mulsha` |
| 21 | V2 | 7 | 6 | ck807 ck810 | `vmulsh`, `vmulsha`, `vmulshs`, `vmulsw`, `vmulswa`, `vmulsws` |
| 22 | V2 | 207 | 206 | - | `bloop`, `ldbi.b`, `ldbi.h`, `ldbi.w`, `pldbi.d`, `ldbi.hs`, `ldbi.bs` |
| 23 | V2 | 3 | 2 | ck807 ck810 ck860 | `mvtc`, `mulsw` |
| 25 | V2 | 43 | 40 | - | `fadds`, `fsubs`, `fmovs`, `fabss`, `fnegs`, `fcmpzhss`, `fcmpzlss` |
| 26 | V2 | 64 | 59 | - | `faddd`, `fsubd`, `fmovd`, `fabsd`, `fnegd`, `fcmpzhsd`, `fcmpzlsd` |
| 27 | V2 | 3 | 2 | - | `fmovis`, `flrws` |
| 28 | V2 | 3 | 2 | - | `fmovid`, `flrwd` |
| 29 | V2 | 380 | 379 | - | `vdup.8`, `vadd.u8`, `vadd.s8`, `vadd.eu8`, `vadd.es8`, `vcadd.u8`, `vcadd.s8` |
| 36 | V2 | 225 | 222 | - | `fadd.16`, `fadd.32`, `fsub.32`, `fmov.32`, `fabs.32`, `fneg.32`, `fcmphsz.32` |

Six cells need two flags at once (`req` column): `fldms`/`fstms` with
flags 25 and 36, `fldmd`/`fldmm`/`fstmd`/`fstmm` with 26 and 36 (the FPU v2
multiple load/store with 5-bit register fields). Where cells of different
flags match the same word the lowest level that is enabled wins
(23 levels; the generator rejects two overlapping cells of one level).

An instruction is 2 bytes, or 4 when the first halfword of a V2 instruction
starts with two set bits; a 32-bit instruction is stored as two halfwords,
the high one first, each in the file's byte order. An invalid word prints
in objdump as `.short: 0x....` (V1) or `.long: 0x........` (V2, also for a
16-bit word); cdisasm returns 0 and `cdisasm_csky_length()` gives the size.

## Text

`mnemonic operands`, objdump's text without the tab after the mnemonic and
without the `// ...` comment: `addu r0, r1, r2`, `ld.w r5, (r1, 0x5c)`,
`ldr.w r0, (r1, r2 << 2)`, `push r4-r11, r15`, `mtcr r1, cr<1, 0>`,
`bt 0x1234` (absolute target), `fmovis fr1, 1.5`, `vmfvr.u8 r1, vr2[3]`.

Literal operands (`lrw`, `jmpi`, `jsri`, `flrws`, `flrwd`, `flrw.32`,
`flrw.64`): the decoder gives `pool_address` and `literal_size`. With the
literal (`cdisasm_csky_set_literal()`) the text is objdump's for a literal
inside the section: `lrw r1, 0x12345678`, `jmpi 0xABCDEF01` (upper-case
digits, as objdump), `flrws fr1, 2.5`. Without it the text is
`lrw r1, [pc, 4]`, which objdump prints for `lrw` and `flrw*` when the
literal is outside the section; cdisasm prints `jmpi [pc, N]` and
`jsri [pc, N]` in the same way (see the residuals).

## Differential against objdump

`cdisasm/tools/validation/csky_objdump_diff.py` (ctest
`cdisasm_csky_objdump_differential`, `--quick`) compares the text of every
instruction. Full run (`--count 400000`, seed 1):

| CPU | Byte order | ISA sets | Runs | Instructions | Equal | `literal-outside-section` | Unexplained |
|---|---|---|---|---|---|---|---|
| ck510 | le | 7 | 7 | 458,752 | 458,738 | 14 | 0 |
| ck510 | be | 7 | 7 | 458,752 | 458,740 | 12 | 0 |
| ck610 | le | 7 | 7 | 458,752 | 458,736 | 16 | 0 |
| ck610 | be | 7 | 7 | 458,752 | 458,742 | 10 | 0 |
| ck801 | le | 7 | 21 | 4,544,064 | 4,543,798 | 266 | 0 |
| ck801 | be | 7 | 21 | 4,544,064 | 4,543,801 | 263 | 0 |
| ck802 | le | 7 | 21 | 4,544,064 | 4,543,824 | 240 | 0 |
| ck802 | be | 7 | 21 | 4,544,064 | 4,543,834 | 230 | 0 |
| ck803 | le | 7 | 21 | 4,544,064 | 4,543,887 | 177 | 0 |
| ck803 | be | 7 | 21 | 4,544,064 | 4,543,867 | 197 | 0 |
| ck807 | le | 7 | 21 | 4,544,064 | 4,543,775 | 289 | 0 |
| ck807 | be | 7 | 21 | 4,544,064 | 4,543,778 | 286 | 0 |
| ck810 | le | 7 | 21 | 4,544,064 | 4,543,794 | 270 | 0 |
| ck810 | be | 7 | 21 | 4,544,064 | 4,543,810 | 254 | 0 |
| ck860 | le | 7 | 21 | 4,544,064 | 4,543,825 | 239 | 0 |
| ck860 | be | 7 | 21 | 4,544,064 | 4,543,847 | 217 | 0 |
| total | | 112 | 280 | 56,363,776 | 56,360,796 | 2,980 | 0 |

Per CPU and byte order: 7 ISA flag sets (none, the `-march` set, all flags,
4 random sets). Per set a V1 CPU gets one run (all 65,536 words) and a V2
CPU three runs: the 49,152 16-bit words, 400,000 32-bit words and a mixed
stream of 200,000 instructions.

Classes of differences (anything else fails the run):

| Class | Count | What |
|---|---|---|
| `literal-outside-section` | 2,980 | `jmpi`/`jsri` whose literal lies outside the section: objdump prints `Address 0x... is out of bounds.` instead of an instruction; cdisasm prints `jmpi [pc, N]` |
| unexplained | 0 | |

Differences that are removed before the comparison, by design:

- objdump's `// ...` comments (targets, pool addresses, `imm9`/`imm4` of
  the float immediates) are not printed by cdisasm.
- The harness runs `csky_sweep ... objdump`, which copies one objdump bug
  in the tool (not in the library): in little-endian code objdump swaps the
  two halfwords of every 32-bit instruction in its copy of the section and
  reads literals from that copy, so a literal that overlaps its own
  instruction, or the instruction before it, shows swapped bytes. The
  library reads the literal the caller gives it.
- objdump prints an invalid V2 halfword as `.long: 0x0000xxxx`; the sweep
  tool prints the same.

Wide scan (`csky_sparse_scan.py`, text of every word, literal operands
compared by mnemonic only): for CPU ck860 and each of 25 flag sets
(none, all, and each of the 23 flags that enable V2 cells alone) every word
with one of 1,984 high halfwords (all major opcodes with bits 25:16 zero,
one bit, two bits and a set of dense patterns) and every low halfword:
130,023,424 words per set, 3,250,585,600 in all. The first pass found 28
differing words in 4 of the sets, all of three instructions that sampling
had missed (`jmpix` 32-bit, `ldq`, `stq`); their cells were added
(`tools/csky/learner/extra_forms.txt`) and the 4 sets were scanned again:
0 differences.

## xxasm

Processors `ck510`, `ck610`, `ck801`, `ck802`, `ck803`, `ck807`, `ck810`,
`ck860` (little-endian) and `ck510be` ... `ck860be` (big-endian halfwords
and data); numeric form `processor 0x00270000+N, MODE` with MODE bit 0
big-endian and bit 1 "only the CPU's ISA flags".

There is no encoder table: the statement is matched against the operand
templates of cdisasm's cells, the operand values are written into the
cell's fields, and an encoding is accepted only when cdisasm decodes it
again to the same mnemonic, template and operands. Without mode bit 1 an
instruction is accepted when it exists under some ISA flag set of the CPU's
instruction set version (objdump's default flags first); with it only under
the CPU's own flags. Registers a CK801/CK802 lacks are rejected.

Syntax is cdisasm's text, plus:

- `sp`, `lr` (r14, r15; V1: r0, r15); V2 `crN` for `cr<N, 0>`;
- a register printed twice may be written once (`addu r1, r2` for V1's
  `addu r1, r1, r2`, `lsli r1, 5`, `not r4`), as csky-elf-as takes it;
- `nop` (`mov r0, r0`), `rts` (`jmp r15`), V2 `mov` between high registers
  (`lsli rz, rx, 0`), which csky-elf-as assembles and objdump never prints;
- branch operands are absolute targets (numbers or labels);
- literal operands are `[pc, N]` or `[label]` (the address of the literal,
  a multiple of 4). `lrw r1, 0x12345678` is rejected: xxasm has no literal
  pool, write the literal with `dd` and refer to it;
- a V2 mnemonic with both sizes takes the 16-bit form when the operands fit
  and the 32-bit one otherwise; the suffixes `16` and `32` force a size
  (`bt32 label`, `addu16 r0, r0, r1`). An operand that is not known yet is
  laid out with the 32-bit size and shrinks in a later pass.

Not done (xxasm encodes exactly the instruction the text names):

- no literal pools, no relaxation of out-of-range branches into `jmpi`
  sequences, no `jbt`/`jbf`/`jbr`/`jbsr` pseudo-instructions;
- no choice of an equivalent shorter instruction: for `and r0, r0, r1`
  csky-elf-as emits the 16-bit two-operand `and r0, r1`, xxasm the 32-bit
  three-operand form (write `and r0, r1` for the short one);
- no `bgeni` -> `movi`/`movih` rewriting, no `idly` operand clamping.

### Round trip (ctest `xxasm_csky_catalog_audit`)

Every cell: sample words -> cdisasm text -> xxasm -> compare.

`csky catalog: 1997 cells, 1997 sampled, pass 11613 (249 with a size suffix), equivalent 369, gaps 0, mismatches 0`

"Equivalent" are other words that print the same text (a field that two
operands share, e.g. register ranges; cells of two ISA flags with the same
text).

### Cross-check with csky-elf-as (`cdisasm/tools/csky/csky_gas_xcheck.py`)

Sample instructions of every cell, the text assembled by xxasm and by gas
(ten `-mcpu` values for V2, five for V1; branch targets written `. + N`
for gas):

| Class | Instructions |
|---|---|
| same bytes | 6,192 |
| `gas-other-form` | 100 |
| `gas-rejects` | 663 |
| mismatch | 0 |
| xxasm rejects | 0 |
| total (`--samples 4`) | 6,955 |

- `gas-other-form`: gas assembled another instruction than the text names
  (its bytes print differently, and xxasm gives exactly those bytes for
  that text): the 16-bit two-operand form of `addu`/`subu`/`addc`/`subc`/
  `and`/`andn`/`or`/`xor`/`nor`/`lsl`/`lsr`/`asr`/`rotl`/`mult`/`mulsh`/
  `addi`/`subi`/`bclri`/`bseti` when the first two registers are equal,
  `bgeni` as `movi`/`movih`, `idly n` with n below 4 as `idly 4`,
  `lrs.*`/`srs.*` with an absolute address (a relocation, zero in the
  object), `push`/`pop` lists that objdump prints with a trailing comma,
  FPU conversions and `fldm*` that gas encodes in another FPU version,
  `fmovi.32`/`fmovi.64` whose value has more than 7 significant digits (gas
  wants the exact decimal and gives an error or another immediate for
  objdump's rounded text; with the exact decimal the bytes are the same,
  checked for `fmovi.32 fr1, 0.306640625`).
- `gas-rejects`: gas takes no configuration for cdisasm's text: `[pc, N]`
  literals, the texts of undefined operand values (`ldr.w ... << )`,
  `push`/`pop`/`sext`/`zext` cells of reserved encodings) and instructions
  the built gas has no `-mcpu` for.

## Tests

Run on 2026-12-25 in a mirror of the tree with only the `csky` plugin
applied, GCC, Debug, `-fsanitize=address,undefined`, `-Wall -Wextra -Wunused`:

| Check | Result |
|---|---|
| `generate_csky.py --check` | ok |
| cdisasm, only `USE_ARCH_CSKY` ON | builds; 2 warnings, both in shared tests that exist without C-SKY (`tests/test_current_cpu.c:14` unused `expect_cpu`, `tests/test_decode.c:253` unused `explicit_flags`), 0 in C-SKY files; 15 of 15 ctests pass, and `cdisasm_csky_objdump_differential` (`--quick`) passes |
| `cdisasm_csky_tests` | `csky: 2569 checks, 0 failures` (119 vectors taken from objdump, in both byte orders; CPU, length, literal, branch, register and ISA flag cases; one decode per table cell) |
| xxasm, only `XXASM_ENABLE_CSKY` ON | builds; 0 warnings; 8 of 8 ctests pass |
| `xxasm_csky_tests` | `csky: 111 checks, 0 failures` (encodings taken from csky-elf-as) |
| `xxasm_csky_catalog_audit` | the line above |
| all-on builds of cdisasm and xxasm (106 options ON) | build; no warning in a C-SKY file; `cdisasm_csky_tests`, the differential, `xxasm_arch_selection_tests`, `xxasm_csky_tests`, `xxasm_csky_catalog_audit` pass |
| plugin applied twice | no file changes (13,730 files compared) |
| xxasm fuzz under ASAN/UBSAN | 1,500 random statements and 3,000 mutated instruction texts: 0 crashes or sanitizer reports |

## Limits

- Numbers: an immediate, displacement, branch target or literal address
  outside -2^31 ... 2^32 - 1 is an error (it never wraps into range;
  csky-elf-as: "immediate is overflow"); a float immediate that is not a
  finite number is an error.
- Float immediates (`fmovi*`) are decimal numbers with a `.`
  (`[+-]digits[.digits][e[+-]digits]`) and are read and printed the same
  way under every process locale (a host that called `setlocale(LC_ALL, "")`
  under de_DE or ru_RU included); the locale is never read through
  `localeconv` or changed. Hexadecimal floats are not taken.
- Flags: V1 `jmp r15` (00cf) is `branch, return` like V2 `rts` (which is the
  V2 encoding of `jmp r15`); the V1 `jmp` cell is split into five cells for
  that (r0-r7, r8-r11, r12-r13, r14, r15), the text is unchanged.
- Flags: the V2 `pop` cells are `branch, return` (pop restores the registers
  and returns through r15); objdump gives no such information, the flags
  are from the instruction set.
- The table is what objdump 2.47 prints, including its quirks
  (`unkown register`, empty operands such as `ldq , (r3)`, `fmovis` with
  no operands for the 16-bit word 0 under flag 27). It is not checked
  against the C-SKY manuals (none available offline).
- 32-bit coverage is by sampling, by cells and by the wide scan, not
  exhaustive: an encoding that needs specific values in bits 20:16 other
  than 0 and 24 together with a specific low halfword, outside major
  opcode 0x30, and that no sampled word hit, would be missing.
- Combinations of ISA flags were checked for the default set, the eight
  `-march` sets, the set of all flags and 4 random sets per CPU and
  byte order, not for all 2^23 sets.
- ISA flags are not named. objdump's other attribute tags (4, 5, 8, 9 and
  16 to 21: CPU name strings, DSP/VDSP/FPU versions and ABIs) did not change
  its decoding in a check of 150,000 words under two flag sets and are not
  modelled.
- The float text is `%.7g` as objdump prints it; cdisasm writes a `.` in
  every locale.
