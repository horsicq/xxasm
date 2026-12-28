<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# ARC backend coverage

Synopsys ARC: the ARCompact cores ARC600, ARC601 and ARC700 and the ARCv2
cores EM and HS, in cdisasm (`src/arc/`, group `0x00260000`, `USE_ARCH_ARC`)
and xxasm (`src/xxasm_arc.c`, `XXASM_ENABLE_ARC`).

## Where the table comes from

`cdisasm/tools/data/arc/arc_forms.txt` holds 4,865 forms (668
mnemonics) in four spaces:

| Space | Instruction set | Size | Forms | Mnemonics |
|---|---|---|---|---|
| `cw` | ARCompact (ARC600/ARC601/ARC700) | 32-bit (+ limm, NPS-400 48/64-bit) | 1,694 | 353 |
| `ch` | ARCompact | 16-bit | 110 | 57 |
| `v2w` | ARCv2 (EM/HS) | 32-bit (+ limm) | 2,799 | 429 |
| `v2h` | ARCv2 | 16-bit (+ limm) | 262 | 65 |

The file is a priority list (the first matching line wins) of 6,899 lines:
the 4,865 forms and 2,034 lines that mark a cell objdump does not decode
(`.word`), which must come before a wider form. Per configuration: ARC600
1,005 forms / 257 mnemonics, ARC700 1,681 / 386, EM 2,311 / 427..446
(by extension), HS 2,710 / 458.

The table was learned from GNU objdump 2.47.20260726 run as a black box
(`cdisasm/tools/arc/arc_learn.py`): a decision-tree learner samples
instruction words, asks objdump for their text under each of the 22
(core, extension) configurations, splits the word space on opcode bits
until every cell prints one mnemonic with one operand layout, and fits each
operand as a sum of instruction bits (register number, immediate,
displacement, long immediate) that is then verified on fresh samples.
`arc_refine.py` audits the result and splits cells on counterexamples;
`arc_export.py` joins cells that differ in one bit and writes the forms.
The instruction formats (major opcode in bits 31..27, the 16/32-bit split,
the register and condition fields, the long immediate, delay slots) are
those of the Synopsys ARCompact and ARCv2 ISA programmer's reference
manuals. No binutils source or table was read or copied.

Because of this the forms are those of objdump's decoding, not one per
manual instruction: one instruction is several forms where its operands
change shape (a register field that holds the long-immediate code 62, the
"no destination" code, a condition field), and a displacement whose sign
bit sits apart may be cut into pieces. Every form is exact for the cell it
covers.

## Encoding rules covered

- 32-bit instructions are two 16-bit halves, the high half first, each in
  the CPU's byte order (mode 0 little-endian, mode 1 big-endian).
- 16-bit instructions: major opcodes 0x0C..0x1F on ARCompact, 0x08..0x1F on
  ARCv2 (the code-density set of EM/HS uses 0x08..0x0B).
- Long immediate (limm): register code 62 in a 32-bit instruction, code 30
  in the ARCv2 16-bit `h` field; the 4 bytes follow the instruction (two
  halves, high first), so an instruction is 2, 4, 6 or 8 bytes. objdump
  prints a 4-byte tail after 16-bit instructions too where the format has
  one. EZchip NPS-400 instructions of 6 and 8 bytes are forms whose second
  word carries operand fields.
- Delay slots: the `.d` suffix sets `CDISASM_ARC_FLAG_DELAY`; the slot
  instruction is decoded on its own.
- pc-relative operands are relative to the instruction address with the low
  two bits cleared (`pcl`); objdump prints the displacement and the target
  as a comment (`b 16 ;0x1010`), `CDISASM_ARC_FLAG_TARGET` /
  `branch_target` hold the target.
- Returns (`CDISASM_ARC_FLAG_RETURN`): `rtie`; a jump (`j`, `jcc`, `j_s`,
  with any of `.d`, `.f` and a condition, never `jl`, `bi`, `bih`) through
  `blink`, through the interrupt link register `ilink` (r29: ilink1 of
  ARCompact, ilink of ARCv2) and, on ARCompact only, through `r30`
  (ilink2; objdump prints `r30`, on ARCv2 it is a general register);
  `leave_s` with `pcl` in its list (it ends with `j [blink]`).
- Auxiliary register names (`lr r1,[status32]`) per core, as objdump has
  them for the values 0..0x1FFF and 0xFFFFF000..0xFFFFFFFF.

## CPU ids

`0x00260000 | core | features`; mode bit 0 is the byte order.

| Id | Core | objdump |
|---|---|---|
| `0x00260000` | ARC600 | `-m ARC600 -M cpu=arc600` |
| `0x00260001` | ARC601 (decodes as ARC600, as objdump does) | `-m ARC601 -M cpu=arc601` |
| `0x00260002` | ARC700 | `-m ARC700 -M cpu=arc700` |
| `0x00260003` | ARCv2 EM | `-m ARCv2 -M cpu=em` |
| `0x00260004` | ARCv2 HS | `-m ARCv2 -M cpu=hs` |

| Feature bit | objdump `-M` | Changes decoding on |
|---|---|---|
| `0x0010` DSP | `dsp` | EM, HS |
| `0x0020` SPFP | `spfp` (FPX single) | ARC700, EM, HS |
| `0x0040` DPFP | `dpfp` (FPX double) | ARC700, EM, HS |
| `0x0080` QUARKSE_EM | `quarkse_em` | ARC700, EM, HS |
| `0x0100` FPUDA | `fpuda` | EM, HS |
| `0x0200` FPUS | `fpus` | EM, HS |
| `0x0400` FPUD | `fpud` | EM, HS |
| `0x0800` NPS400 | `nps400` | ARC700 |

objdump's other cpu names select one of these: every `em*` name is `em`,
every `hs*` name is `hs`, `nps400` is `arc700` + `nps400`
(`cdisasm_arc_cpu_from_name` takes them, and `core+feature+...`).
A feature bit on a core where objdump ignores the option is ignored.

Extensions do not make instructions valid or invalid: objdump decodes an
extension instruction without its option as well and prints "Warning:
disassembly unreliable - not enough info available, use -M switch to
supply operand class"; cdisasm sets `CDISASM_ARC_FLAG_GUESSED`. Where two
extensions share an encoding the selected one is printed. With several
feature bits cdisasm takes a selected, not guessed, reading, and of two
such the one that is not the no-option guess (what objdump does for every
option pair probed on EM).

## Checks

All against GNU objdump (GNU Binutils) 2.47.20260726 (`all-objdump`), run
on the final table (the differential runs and the tests were repeated after
the review added the NPS-400 cells listed below).

- Learning audit (`tools/arc/arc_refine.py`): every cell of the two 32-bit
  trees is sampled again (random members, the special register codes
  60..63 in every register field and pair of fields, long immediates that
  are auxiliary register numbers, the words GNU as emits and their one-bit
  neighbours) and a counterexample splits the cell; the run ends after two
  clean audits. Last audits: ARCompact about 751,000 samples each (after
  the review repair; about 896,000 before it), ARCv2 about 734,000 each,
  no counterexample.
- Differential (`tools/validation/arc_objdump_diff.py`), text, length and
  the "guessed class" warning compared, a third of the inputs at an address
  that is 2 modulo 4:

  | Run | Configurations | Inputs | Unexplained |
  |---|---|---|---|
  | little-endian, `--random 100000 --per-form 8 --tails 2 --guess` | 30 (5 cores, every single feature, 7 feature sets) | 6,379,828 | 0 |
  | big-endian (`--be`), `--random 20000 --per-form 2 --tails 1 --guess` | 30 | 2,154,452 | 0 |
  | `-M hex` (`--hex`), `--random 20000 --per-form 2 --tails 1` | 30 | 2,154,452 | 0 |
  | addresses near 0xfffff000 (`--high`), same sizes | 30 | 2,154,452 | 0 |
  | 8 more feature sets (`em+dsp+fpus`, `em+fpus+fpuda`, `hs+dsp+fpud`, `hs+fpus+fpud`, `hs+dsp+spfp+dpfp`, `arc700+spfp+dpfp`, `arc700+nps400+dpfp`, `em+quarkse_em+dsp`), `--guess` | 8 | 575,864 | 0 |

  Every run holds, per configuration, all 16-bit instruction halfwords
  (each with random long-immediate tails), the random 32-bit words with a
  random long immediate and every form of the table with random fillings.
  No difference is classified as known: the list of explained differences
  is empty.
- Targeted probes (review, 2026-12-26; the scripts are not part of the
  tree): instead of sampling, every value of one field and every pair of
  the special register codes in every sub-opcode cell of the general
  formats (majors 4..7, ARCompact 4..11: all 64 sub-opcodes, the four
  operand formats, both flag values), every single- and zero-operand
  sub-opcode, every load / store mode combination, every condition code
  of the branch formats, every 12-bit and every named auxiliary register
  of `lr` / `sr`, every form with each bit flipped, the NPS-400 48/64-bit
  forms bit by bit; then every value pair of two register fields in every
  sub-opcode cell and, for the NPS-400 major opcodes, every value of bits
  20..0. 89.5 million inputs in 84 runs (the 5 cores, every single
  feature, every pair of features, both byte orders, addresses around
  2^31 and just below 2^32) on the table as sampled, and 185 million more
  in the pair and bit sweeps. ARC600, ARC601 and ARCv2 (EM, HS): no
  difference. ARC700 / NPS-400: five groups that objdump decodes and the
  sampled table did not have: `jobget` / `jobget.cl` (a fixed register
  field), `schd.rw` / `.rd` / `.wft[.ie1|.ie2|.ie12]` (zero-operand
  sub-opcodes), `cp16` / `cp32` with `[xa:...]`, `cp32` with `[jid:...]`
  and `exc[.di][.f] r,r,[...]` (two fields that must be equal). They were
  added with `arc_refine.py --words` (the counterexample words; two more
  clean audits each time) and `arc_export.py`, and the sweeps were run
  again on the result: no difference.
- Exhaustive sweep of the 32-bit words (review follow-up, 2026-12-26;
  little-endian, addresses from 0x10000): every word of the 32-bit major
  opcodes against objdump, text and length. ARC700 + NPS-400
  (`cpu=arc700,nps400`): majors 0..11, 1,610,612,736 words. ARCv2 HS with
  DSP and both FPUs (`cpu=hs,dsp,fpus,fpud`): majors 0..7, 1,073,741,824
  words. The words are disassembled back to back, so an instruction with
  a long immediate or NPS-400 tail takes the following words as its
  operand; the words that take one (13,309,249 and 7,051,405) and the
  words they covered were disassembled once more, each padded with two
  `nop_s` (long immediate 0x78e078e0): 101,641,858 and 14,102,809 slots.
  No difference in either column, and no form to add. The other columns
  (ARC600/601, EM, the single features) and the 16-bit words (all
  65,536, in the differential runs) were not swept this way.
- `cdisasm/tests/test_arc.c`: 449 objdump-checked vectors (all cores, the
  extensions, both byte orders, long immediates, delay slots, 2-modulo-4
  addresses), the CPU id / mode / flag rules, truncated input, the review
  regressions, the return rule: 1,632 checks.
- `ctest -R cdisasm_arc_objdump_differential` runs the differential with
  `--random 30000 --per-form 4 --tails 1` when `all-objdump` is found.

## xxasm

`src/xxasm_arc.c` has no table of its own. A statement is matched against
the cdisasm forms of the processor (mnemonic, operand shape, suffixes),
each operand is parsed by the kind the form gives it and its bits are
solved from the form's field expression; an encoding is accepted only when
cdisasm decodes the bytes again as the same statement. Of the accepted encodings the shortest is
taken; of equal ones the one cdisasm prints exactly as written, then the
form GNU as emits (rank column of the table), then the first in table
order.

### Processors

| Name | CPU id | Notes |
|---|---|---|
| `arc600`, `arc601` | `0x00260000`, `0x00260001` | ARCompact |
| `arc700`, `arc700-spfp`, `arc700-dpfp`, `arc700-quarkse`, `arc700-nps400` (`nps400`) | `0x00260002` + feature | ARCompact |
| `arcem`, `arcem-dsp`, `arcem-spfp`, `arcem-dpfp`, `arcem-quarkse`, `arcem-fpuda`, `arcem-fpus`, `arcem-fpud`, `arcem-dsp-fpus`, `arcem-fpus-fpuda` | `0x00260003` + features | ARCv2 EM |
| `archs`, `archs-dsp`, `archs-spfp`, `archs-dpfp`, `archs-quarkse`, `archs-fpuda`, `archs-fpus`, `archs-fpud`, `archs-fpus-fpud` (FPUS+FPUD), `archs-dsp-fpud` | `0x00260004` + features | ARCv2 HS |
| available base-core and single-feature `eb` variants (`archseb`, `arc700eb-spfp`) | mode 1 | big-endian code and data |

`archs-fpud` selects FPUD alone (`0x00260404`); `archs-fpus-fpud`
selects both FPUS and FPUD (`0x00260604`).
The named combined-feature profiles have no `eb` aliases; use the numeric
form below with mode 1 for big-endian combinations.

Any other combination: `processor 0x00260000+core+features, MODE`.
A statement is accepted when the processor's core, or one of its selected
extensions, decodes it; the plain cores take the extension instructions
too (objdump's guessed classes), as cdisasm prints them.

### Syntax

What objdump prints, which is also arc-elf-as's syntax:

- `add.f r0,r1,0x10`, `sub.ne r5,r5,r6`, `ld.ab r3,[sp,4]`,
  `st.aw r13,[sp,-4]`, `lr r1,[status32]`, `push_s blink`,
  `enter_s [r13-r15,fp,blink]`.
- Suffixes follow the mnemonic in objdump's order (`.f`, condition, `.d`,
  `.di`, `.ab`/`.aw`/`.as`, `.x`, `.nt`/`.t`).
- Registers `r0`..`r25`, `gp`, `fp`, `sp`, `ilink`, `r30`, `blink`,
  `r32`..`r59`, `lp_count`, `pcl`; `0` where an instruction has no
  destination.
- Numbers are expressions and may be labels. A value that does not fit the
  short forms takes the long-immediate form. An operand is 32 bits: a
  value from -2^31 to 2^32-1 is taken as written, anything wider is an
  error (it is never cut to fit). Addresses wrap at 4 GiB as the decoder
  prints them; a target must be a 32-bit value or lie in the same 4 GiB as
  the location counter.
- A pc-relative operand that is a plain number is the displacement, as
  objdump prints it and as arc-elf-as reads it (`b 16`, `bl.d 256`,
  `breq_s r0,0,8`); a label or any other expression (`b loop`, `b $+16`)
  is the target.
- `;` starts a comment, so objdump's ` ;0x1010` target comment may stay.

### Round trip and GNU as

- `tests/test_arc.c`: 444 statements whose bytes come from the objdump
  vectors (the bytes GNU as emits for them where as takes the statement),
  labels, both byte orders, data directives, errors, values wider than
  32 bits, the NPS-400 statements added by the review, auxiliary register names
  in the conditional `aex` forms: 545 checks.
- `tests/test_arc_catalog.c` (`xxasm_arc_catalog_audit`): for every form,
  decodable members of the form are formatted by cdisasm, assembled by
  xxasm and decoded again. With `--samples 4`: 4,865 of 4,865 forms
  reached, 19,456 statements, 12,648 the same bytes, 6,808 other bytes that
  decode to the same statement (numbers compared by value), 0 gaps, 0
  mismatches. (The ctest run uses the default sample count.)
- GNU as (`arc-elf-as` 2.47.20260726, `tools/arc/arc_gas_xcheck.py` on the
  statements of that catalog run; as is tried with each `-mcpu` of the
  core's family). Of 19,456 statements (run again on the final table):

  | Class | Count | Meaning |
  |---|---|---|
  | same | 17,047 | as emits xxasm's bytes |
  | as-equivalent | 238 | other bytes; objdump prints both as the statement |
  | as-longer | 11 | `rflt b,c,u6` on ARC700: as takes the long-immediate form, xxasm the 4-byte form |
  | as-other | 142 | objdump prints as's bytes as another statement than the one given (below) |
  | as-reloc | 156 | as leaves a relocation; not compared |
  | as-rejects | 1,862 | objdump prints the statement, as refuses it (below) |

  as-other, by cause (counted on the 153 of the run before the review; the
  sample of each form moved when forms were added, the causes are the
  same): 109 static-prediction suffixes (as and objdump do not
  agree on the `.t`/`.nt` bit of `brcc`/`bbit0`/`bbit1` on ARCv2, and as
  accepts and drops `.nt` on `j`, `jl`, `bl`, `lp` and other instructions
  where objdump prints it for a condition-field value); 23 statements
  with two long-immediate operands (`adcs 0,0x2d,0x2d`), which objdump
  prints from as's bytes with a register in the last place; 10 with 64-bit
  register pairs (`vadd2 r0r1,r0r1,r58`); 11 where objdump prints as's
  bytes under another name or shape (`rsub r0,r0,0` as `neg r0,r0`, `ld`
  to no destination as `prefetch`/`prealloc`, `bnt 0` as `b 0`). In all
  of them xxasm's bytes are the ones objdump prints back as the statement.

  as-rejects, by message: odd register for a 64-bit pair operand 1,373
  (objdump prints the odd codes too), "inappropriate arguments" 256,
  "not supported for target" 116 (`arc700` 99, `em` 17), `lp_count` as
  destination 41, internal errors of as 37, a register that must be
  `pcl`/`blink` 19, flag mismatch 8, syntax error 8, other 4.

  Where equal encodings exist, xxasm takes the form as emits: the words of
  `tools/data/arc/arc_gas_words.txt` (as output for every mnemonic with a
  set of operand shapes, `tools/arc/arc_seeds.py`, and the pairs the cross
  check found) rank the forms (`P` column of `arc_forms.txt`).

## Known limits

- The table is objdump's decoding, learned by sampling. An encoding that
  objdump decodes differently in a cell smaller than what sampling, the
  audits and the as seed words reach would be decoded as the surrounding
  form; the checks above found none, they cannot prove there is none.
  Cases of this kind that were found and are handled: the NPS-400
  `mov3b`/`mov3bcl` printing of `mov4b`/`mov4bcl` (when two fields are
  equal), auxiliary register names for long immediates, and the NPS-400
  `jobget`, `schd`, `exc` and `cp16`/`cp32 [xa:...]`/`[jid:...]` cells found
  by the targeted probes of the review.
- cdisasm follows objdump, also where objdump is lenient: field values it
  prints are decoded (odd registers for 64-bit pairs, `lp_count`
  destinations), extension instructions are decoded without their option
  (`CDISASM_ARC_FLAG_GUESSED`), and ARC601 decodes exactly as ARC600.
  There is no per-instruction core validation beyond objdump's.
- Feature sets: every single feature, every pair of features of a core
  (targeted probes) and 15 sets of several (differential) were compared;
  the other combinations follow the same selection rule but were not run.
- Only the built-in instruction, register and auxiliary register names:
  extensions described in an ELF's `.arcextmap` section are not read.
- An auxiliary register name is a name only where an instruction takes one
  (`lr`, `sr`, `aex`); elsewhere it is an ordinary symbol. In those
  operands the built-in name wins over a label of the same name
  (`count0`, `debug`, `control0` ... cannot be used as labels there).
- An operand value no form takes gives the general message "invalid
  operands or not available on this ARC processor"; xxasm does not say
  which operand is out of range or what the range is.
- With a cdisasm that was built without its format layer
  (`USE_DISASM_FORMAT=OFF`) the ARC processors are still listed and data
  directives assemble, but every ARC instruction is refused with "ARC
  support is disabled in this xxasm build": the encoder compares candidate
  encodings by their text.
- xxasm emits no relocations and does not relax: an operand must evaluate
  at assembly time. It takes the syntax objdump prints; as spellings
  objdump does not print (`push blink` for `push_s blink`, `%r0`,
  `@symbol` operators) are refused.
- xxasm does not check that an instruction is legal in a delay slot, and
  it accepts every statement cdisasm prints, so also those as refuses.
- For 238 of the sampled statements as chooses another encoding that
  prints the same (its choice depends on operand values in ways the rank
  column does not express), e.g. `ld_s r0,[sp,0x4]`.
- The as cross check covers the processors the catalog test assembles
  for (the first configuration a form exists in): arc600, arc700,
  arc700-nps400, arcem, arcem-spfp, arcem-dsp, arcem-dpfp, arcem-fpus and
  archs. The other processors (quarkse, fpuda, fpud, the HS extension
  sets, the big-endian names) are covered by the unit vectors and, on the
  decoder side, the objdump differential.
