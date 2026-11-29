# PowerPC encoding coverage

Current Job32 evidence is **43,891 exact independent assembly pairs, four
PNOP equivalence-only pairs and 62 unverified pairs**. Strict completeness
remains **FAIL / exit 1**. An optional pinned, unmodified Ghidra extension
supplies the two signed LSP comparison witnesses using only register-class
prefix adaptation; standard Ghidra PowerPC grammar preserves all 36 verbatim
`dssall 3` sources. All original rejections and wrong bytes remain recorded.
The new external sweep matches 16,384/16,384 signed-LSP field combinations.
The 38 added compiled vectors and optional adapter change no runtime inventory.
The remaining pairs are ten VLE DNH, four e6500 sync, eight A2 watch and 40
historical POWER fields. Ten LSP alias spellings remain separately unsupported
by the tested external assemblers. See the unpublished adapter guide
`tools/ppc_ghidra_lsp.md` for pins, syntax mapping and reproduction.

Release xxasm 0.8.0 with cdisasm 12.20.0 consumes the Job 30 source inventory:
2,961 public forms and 1,522 aliases across 46 profiles, with 3,492 SPR name
records. Job 15 adds explicit
original `power`/`power2` profiles, historical aliases, five-bit SPR transfers
and POWER2 quad transfers, separately from the 601 compatibility subset.
Existing form IDs and CPU ordinals remain unchanged. Historical sections retain their original counts.
The current catalog inventory covers 43,957 intended pairs in 117 configurations
and requires 175,828 exact four-style reassemblies per sample. It implements
classic 32-bit PowerPC profiles `ppc32`, `601`, `603`, `604`, and `750`; G4
AltiVec/VMX profiles `7400`, `7410`, `7450`, `7455`; and paired-single profiles
`750cl`, `gekko`, `broadway`; and 64-bit-capable profiles `ppc64`, `970`,
`power4` through `power10`, in both byte orders. `g4` selects `7450`.
Server, A2, e5500 and e6500 names default to 64-bit execution; `bits 32` selects their
32-bit execution mode independently of their implemented instruction facilities.
Profile availability is determined by the catalog's manual-derived
facility and profile checks, not by an external assembler's permissiveness.

GNU-style flat-binary syntax accepts bare or named registers, `@l`, `@h`, `@ha`,
`.` as the location counter, PPC `#` comments, and four-byte `.word`/`.long`.
Semicolons retain xxasm's comment convention; they are not statement separators.
`li`, `lis`, and `la` each emit exactly one instruction. No long-branch or arbitrary
constant-loading sequence is synthesized. External relocations are unsupported.
This is a GNU-style subset. The shared alias table includes branch prediction
shorthand such as `beq+`/`beq-`, register-branch aliases with optional BH hints,
and profile-specific named SPR transfers. Base `bc` operands preserve the
architectural BO prediction bits. The shared catalog determines
scalar 64-bit, VSX, ISA 2.07/3.0/3.1, decimal, transactional and MMA availability;
these named server profiles describe the implemented inventory, not complete
processor emulation. Remaining inventory gaps are summarized in the
[final remaining-gap ledger](#final-remaining-gap-ledger).
Named profiles default to BE; an appended `le` selects LE for classic
instruction storage. In VLE mode, byte-order selection affects data
directives only; instructions always use BE halfwords, including on the
new `e200z425bn3` and `e200z710n3` cores. Direct API callers set
`XXASM_FLAG_BIG_ENDIAN` for BE data/classic storage and clear it for LE.

`xxasm_ppc_catalog_tests` requires a sample for every available
form/profile/mode/endian/encoding combination and round-trips exact bytes in
all four formatting modes. Dual-mode e200 cores are audited in both classic
and VLE instruction mode.
`tools/generate_ppc_tests.py` records every LLVM/GNU attempt, including rejection,
resolves branch fixups with external ELF tools, and fails unexplained differences.
The GNU adapter uses `-mppc` for the 750 because GNU as has no `-m750`;
`-m750cl` removes the classic `mftb` encoding. The library independently enforces
the 750 profile. `fpu off`/`fpu on` select scalar-FP and paired-single availability
within a profile; VMX floating-point instructions use the separate VMX facility.

VMX accepts bare register indices and `v0` through `v31`. Paired singles use
the existing FPR class, `f0` through `f31`, with explicit W and I operands on
quantized transfers. All three paired-single profiles retain all eight D-form
and indexed transfers. The recovered 750CL Preliminary v1.0 manual documents
only indexed forms: its four released displacement forms remain an explicit
compatibility policy with unverified primary-source availability. The dialects
have overlapping encodings and are distinct
profiles; no profile or directive enables both. `dcbz_l` remains available
when `fpu off` disables paired-single floating-point operations.

`dssall` emits STRM=0. Its optional stream operand (`dssall 0` through
`dssall 3`) preserves the architecturally ignored STRM bits for exact round
trips, following AltiVec PEM Rev. 3 p6-9. Retained GNU/LLVM outcomes canonicalize
these ignored bits and remain classified as equivalent. Job32 Ghidra witnesses
preserve all36 `dssall 3` catalog sources and bytes exactly.

VSR operands accept `vs0` through `vs63`; MMA accumulator operands accept
`acc0` through `acc7`. DS displacements are checked for scale alignment before
encoding. Prefixed instructions emit two ordered words (each independently
byte-swapped in LE), require legal R/RA combinations, and reject a start address
at offset 60 within a 64-byte block. Alignment is deliberate; no bytes are
inserted. `pli` and `pla` emit one prefixed instruction. Paired VSR transfers
require even `vs0` through `vs62`. Masked MMA accepts explicit XMSK/YMSK/PMSK
fields and both architectural `pmxv...` and GNU `pmdmxv...` spellings.
`pnop N` retains a permitted noncanonical suffix; bare `pnop` uses zero.
`paste.` defaults its optional L operand to one; L=0 requires POWER10.

LLVM uses `-mattr=+altivec` for G4 and 970 profiles. Because LLVM ignores the CPU names
`7410`, `7455`, `750cl`, `gekko` and `broadway`, the adapter deliberately selects
`7400`, `7450` and `750` respectively; it captures stderr and rejects ignored
options. GNU uses the explicit PS CPU names; its missing classic `mftb` gets a
retained secondary `-mppc` check. GNU's missing `dcba` on `7400`, `7410` and
`7455` gets a retained secondary `-m7450` check. Every advertised
form/profile/endian pair must obtain independent verification, and strict
generation also rejects failed catalog-audit rows or unexplained outcomes.
The historical Job 21/22 evidence retains 58 original unverified pairs (six VLE dnh, four e6500 sync,
eight A2 watch and 40 POWER/POWER2 samples), after 18 exact Ghidra `ehpriv`
witnesses. All 80 Job 22 A2 pairs have exact independent witnesses. Job 30
retests and new-core results are accounted separately; the acceptance rule
still requires exact bytes from an independent assembler.

Embedded processor names are `403`, `403gcx`, `405`, `440`, `460`, `460ex`, `476`, `e500v1`,
`e500v2` (`e500` selects v2), `e500mc`, `e5500` and `e6500`. Their `le`
suffixed names select LE storage. SPE uses GPR operands and its own facility;
`spe off`/`spe on` control it on e500v1/v2. e500mc/e5500/e6500 have
conventional FP and no SPE; e6500 additionally has AltiVec. The profiles
never enable SPE and VMX together. Four extended-GPR64 SPE conversions are
available on e500v2; they do not change its 32-bit execution model.

`processor vle` selects the VLE baseline and its explicit instruction mode.
The named `e200z0`/`e200z0h` cores also start in VLE and reject classic
instructions. `e200z3`, `e200z4`, `e200z6` and `e200z7` start in classic
Book-E mode; `.vle` or `.vle on` selects VLE and `.vle off` selects classic.
Direct callers select the CPU and set `XXASM_FLAG_PPC_VLE`. VLE instructions
always emit BE halfwords, even when data directives use LE. Two-byte and four-byte instructions can
be interleaved at halfword boundaries. Range, reduced-register mapping,
displacement scaling and update constraints are checked before encoding.
For example:

```asm
processor vle
se_li r3,7
se_add r3,r4
e_add16i r5,r6,-8
```

All nine SCI8 families accept expanded 32-bit immediate constants. The
optional final SCL operand preserves redundant zero/all-ones encodings;
ordinary assembly chooses the lowest matching scale. Context/debug/system
forms are gated by the core inventory. Applicable SPE/EFPU primary-4 forms
are available in both classic and VLE streams. e200z7 includes 23 later
EFPU2 forms from the e200z760n3 manual, while SPE2.1 integer/complex and
additional combined-vector/addressing forms remain incomplete. Optional
APUs and per-SoC variants remain qualified; finite SPR inventories and
source-blocked subsets are documented by the jobs 11–14 audits.

`a2` selects the Book-E64 subset with ERAT, guest/hypervisor, messaging,
cache/TLB, DCR and coprocessor forms. `a2qpx` (or `qpx`) adds scalar FP
and QPX, defaults to 64-bit execution, and accepts `bits 32`. QPX operands
use q0–q31 (or bare indices); FPR/GPR/VR/VSR names are rejected for QPX
operands. `qpx off`/`qpx on` control the separate facility. All 118 canonical
QPX forms and the documented logical aliases are available. Preferred
aliases preserve encoded sources; canonical `qvflogical` preserves every
register and truth-table bit. LLVM 21/GNU do not support QPX assembly.
Job 9 adds separately pinned LLVM 10.0.1 BG/Q assembly for all 472 tuples;
typed Capstone decoding remains separate evidence. Historical reports below
retain their original decoder-only classification.

## Job 30: exact MPC5777M cores, LSP and MPU

`processor e200z425bn3` selects 916 forms and `processor e200z710n3` selects
238. Both default to VLE-only BE32 instruction storage. These are exact
MPC5777M core models from the General Market MPC5777MRM Rev.4 with Rev.4.3
addendum; they do not widen the existing `e200z4`/`e200z7` profiles or claim
every revision or optional APU. Neither supports classic instruction mode,
LE instruction storage, mode64, or SPE SIMD through these profiles.
`endian little` and an accepted `le` processor suffix still select LE data
directives; they do not change VLE instruction bytes.

Each core has 32 scalar EFPU2 forms under the separate `efp` facility.
`efp off`/`efp on` control these forms. Only z425Bn3 has LSP, controlled
independently by `lsp off`/`lsp on`. A directive cannot enable a facility
absent from its selected profile; `fpu` and `spe` do not substitute for EFP.
For example:

```asm
processor e200z425bn3
efsadd r3,r4,r5
efp off
zvaddh r6,r7,r8
efp on
lsp off
efsadd r3,r4,r5
mpure
```

The public manufacturer LSPAPURM Rev.3 supplies 678 forms and ten explicit
aliases. Even first registers denote adjacent GPR pairs; halfword immediate
bounds, scaled memory displacements and illegal update operands are checked.
Modify-indexed syntax exposes the control/index GPR and pointer GPR, rather
than implying ordinary base-plus-index addressing. Register-dependent
circular addressing and numerical behavior are not simulated. The three
MPU operations `mpure`, `mpuwe` and `mpusync` are privileged on both cores;
`mpusync` is a documented no-op. The defined `dcbz` encoding records its
unconditional Alignment interrupt on these exact cores.

The finite SPR catalogs add 75 z425Bn3 and 76 z710n3 name records. SIR's
conflicting selectors and DBCNT's unresolved model ownership remain unnamed;
DBCR3 is explicitly unimplemented. `e_dni` and `se_dni` remain outside the
encoding inventory because the recovered source names their behavior but
does not supply VLE diagrams. Numeric SPR encodings remain available.
The [source audit](../../cdisasm/tools/data/ppc/validation/job30_followup_research.json)
and [SPR audit](../../cdisasm/tools/data/ppc/validation/job30_embedded_sprs.json)
retain exact editions, pages, model boundaries and rejected leads.

Job 30 source evidence includes 676 exact vendor-assembler LSP witnesses
and two classified signed-comparison encoding defects. Ten manual alias
spellings lack direct vendor-assembler support even though their canonical
operations have exact witnesses. The Job 22/28 oracle tables below retain
their original 42,803-pair scope; they are historical evidence, not a
complete validation claim for the expanded Job 30 inventory.

## Job 22: original A2 additions and AXUCR0

Job 22 adds the original-A2 zero-immediate `attn` word (`00000200`),
all eight external-PID byte/halfword/word/doubleword transfers and distinct
XO371 `mftb` for `a2` and `a2qpx`, in both widths and storage byte orders.
These additions contribute 80 intended pairs through nine reused forms and
one appended form. Nonzero ignored `attn` immediates remain outside the admitted
subset; rejection does not assert a hardware trap. IBM's BG/Q SDK establishes
QPX-owned `AXUCR0` selector 976 for both read and write, exposed only on
`a2qpx`; its unspecified width stays unknown. Numeric SPR access remains
available independently of symbolic ownership. This is a finite encoding
addition, with no A2O inheritance or hardware/debug-execution claim.

The Job 22 inventory was 2,246 forms, 1,493 aliases, 44 profiles and 3,341 SPR
records, with 42,803 intended pairs in 115 configurations. Original A2 UM v1.3
section2.5.1 p85 permits the doubleword forms in both API execution modes.
AppendixA pp739/743/744/747/752/753 and Power ISA2.07B BookII p814 / BookIII-E
pp1059-1062 decide the instruction bindings. Section12.1.1 p481 plus original
A2I decode RTL resolves `attn` XO256 as word `00000200`. QPX section2.3 p4 and
the [IBM SDK selector](https://raw.githubusercontent.com/ibm-research/fusedos/262bddac412c2840883896d008ca6b3a0428fabb/include/hwi/include/bqc/A2_core.h)
and [read/write interface](https://raw.githubusercontent.com/ibm-research/fusedos/262bddac412c2840883896d008ca6b3a0428fabb/include/spi/include/kernel/firmware/process_impl.h)
establish AXUCR0 without importing their EPL tables. The manufacturer sources
define encoding/ownership; independent assembly and execution remain separate.

Fresh job 22 assembly is **42,705 exact, 40 equivalence-only and 58 unverified
pairs**. All 80 A2 additions have exact independent witnesses. Original
`wchkall` still has eight unverified tuples, and strict assembly completeness
remains failing with exit 1. Fresh GNU/LLVM numeric AXUCR0 checks give 16 exact
witnesses; named aliases remain a profile-scoped library annotation. The 472
QPX canonical tuples and 48 aliases retain fresh exact LLVM10 evidence.
All historical sections below retain their original scopes and counts.


## Job 12: PPC4xx audit

`processor 403gcx` selects 139 forms: the unchanged 134-form 403GA inventory
plus `tlbia`, `tlbre`, `tlbsx[.]`, `tlbsync` and `tlbwe`. WS is 0/1 for TLB
read/write. `tlbrehi 3,4` and `tlbrelo 3,4` mean `tlbre 3,4,0` and
`tlbre 3,4,1`; `tlbwehi`/`tlbwelo` behave similarly. These four aliases are
GCX-specific. Transfer RA=0 denotes GPR0, whereas search RA=0 is a zero base.
All registers and both search Rc values retain exact encodings; reserved
fields and later 440 WS=2 forms are rejected. GCX time-base names use `mfspr`,
and XO371 `mftb` is absent. Both byte orders use the same logical fields.

The deciding original IBM PPC403GCX UM13H6947 PDF was recovered from the
[IBM Embedded PPC December 1997 CD-ROM archive](https://ftpmirror.your.org/pub/misc/bitsavers/components/ibm/powerpc/cdrom/IBM_Embedded_PPC_Dec97.zip).
The rendered edition is First Edition (May 1997); extracted text retains
`Preliminary`, `Ver 0.04, 5/07/97` footer strings absent from inspected
rendered body pages. It is not the mixed May 1998 web reproduction.
Table 2-20, printed 2-46/PDF92, and definitions 11-167–11-173/PDF543–549
decide the complete six-entry MMU inventory. The
[GCX ledger](../../cdisasm/tools/data/ppc/validation/job12_gcx_ledger.json)
maps every Appendix A entry and the GA-to-GCX migration differences.

`processor 460ex` selects the 218-form 460EX/EXr/GT shared subset. Its
51 conventional scalar-FP forms comprise 31 new descriptors with Rc fixed
to zero and 20 existing fixed-control forms. Record spellings, square root
and later conversion forms are rejected; `fpu off` disables the FPU.
The [460 ledger](../../cdisasm/tools/data/ppc/validation/job12_460_ledger.json)
reconciles AppliedMicro PPC460EX/EXr/GT UM v1.22 (March 30 2012), chapter 41
and Appendix A, with five diagram errors adjudicated by Power ISA 2.07B.
The released `460` and generic `440` remain FPU-less. Other SoC blocks use
DCR/MMIO interfaces and do not imply additional instructions; unrelated
460 variants and custom APUs are outside this profile.

The [SPR audit](../../cdisasm/tools/data/ppc/validation/job12_spr_audit.json)
adds 329 finite name records for `403`, `405`, `440`, `460`, `476`, `460ex`
and `403gcx`. The catalog now contains 1,903 records across 28 audited
profiles, with source, direction, width and resource class retained. The
separate 440H6/464 core SPR/debug supplement is still unavailable, so `460`
and `460ex` expose only three established common SPR names. All 1,024 numeric
selectors remain encodable in both directions. Names do not establish
machine privilege, enabled hardware or execution behavior.

The GCX assembler tests cover 180,686 sources (296 negative), including
32,912 exact four-style reassemblies. Independent GNU and LLVM assembly
agrees on all 294,920 manual-packed MMU/alias encodings. The full fresh
assembly report retains 84,762 oracle outcomes, 404 secondary attempts and
2,002 source-mode adapters: 41,845 exact pairs, 40 documented equivalence
pairs and the unchanged 24 unverified pairs, with zero unexplained outcomes.
All 472 QPX tuples remain exact through LLVM 10. Strict completeness still
exits 1 for the 24 original gaps. See
[`ppc_job12_oracle_report.json`](../tests/ppc_job12_oracle_report.json);
earlier evidence remains historical and unchanged.

## Release inventory and historical validation

The two gap rounds add all 29 masked prefixed MMA forms, six paired-VSR
transfers, four prefixed scalar-VSX transfers, POWER10 vector insertion/
extraction and DFP quadword conversions, POWER6 paired-FPR transfers, 970
segment bridges, atomic/copy/cache-inhibited forms, server controls and
reversible branch/SPR aliases. All 176 non-MMA names in the inspected original
ISA 3.1 Book III section 2.9 Table 2 are represented; this does not claim a
complete ISA 3.1C errata audit. The ten new profiles are `e500mc`, `e5500`,
`e6500`, `476` and the six named e200 cores listed above. Their additions
include embedded hypervisor/cache/TLB/messaging forms, e6500 VMX transfers,
VLE SCI8/context/system forms, e200z7 EFPU2, A2 ERAT/system forms and QPX aliases.

Retained gap-round validation covers 40,987 intended
form/profile/mode/endian/encoding pairs in 107 configurations. Three samples
in four formatting modes produced **491,844 exact catalog round trips**, with
zero gaps, mismatches or missing samples. The independent 32-sample inventory
contains 1,311,584 samples. The VLE hand evidence has 30,859 GNU cases:
30,765 exact, 94 narrowly classified KNOWN and zero unexplained.

Each strict disassembly matrix uses four samples per intended pair:

| Oracle | Cases | Equal | KNOWN | Unexplained |
| --- | ---: | ---: | ---: | ---: |
| GNU 2.47.50.20261021 | 163,948 | 160,376 | 3,572 | 0 |
| LLVM 21.1.8 | 163,948 | 149,984 | 13,964 | 0 |
| Capstone 5.0.7 | 163,948 | 125,794 | 38,154 | 0 |

All three strict disassembly drivers exited 0. Independent assembly evidence
is a separate check: **40,923 retained vectors comprise 40,451 exact assembly
vectors and 472 typed Capstone QPX decoder vectors**. Another 40 pairs have documented
ignored-field equivalence, for **40,963/40,987 independently checked pairs**.
The remaining **24 pairs** comprise 18 sampled nonzero `ehpriv` operation
fields, three `e_dnh` and three `se_dnh`. Both installed assemblers reject
these samples. Manual-derived encodings and exact catalog round trips pass,
but strict assembly generation still exits 1 for their missing independent
evidence. There are zero unexplained outcomes, missing samples, missing
profiles, unexpected pairs or audit failures. The oracle table below retains
all attempts and classifications rather than hiding those rejected samples.

## Remaining gaps

- **POWER6 raw-mode extensions:** `mffgpr`/`mftgpr` need permitted primary
  encoding diagrams. The available IBM slides identify the extensions but
  do not supply their fields.
- **Execution behavior:** the completed ISA 3.1/3.1B/3.1C encoding audit is
  described in the Job 10 section below. It does not certify numerical or
  physical execution. `lxvkq UIM=0` remains reserved in all three editions.
  Server `tlbie` retains released 32/64-bit encoding acceptance; the audited
  generation-specific definitions require SF=1 for defined execution, and
  effective-R and privilege depend on runtime state.
- **Implementation-specific SPRs:** jobs 11–14 provide 42 finite published
  inventories or explicitly qualified subsets. Complete POWER4–7 implementation tables and original970
  applicability beyond the qualified970FX source remain unresolved. E5500
  retains its documented conservative subset. Numeric selectors remain representable.
- **PPC4xx:** GCX MMU and the named 460EX/EXr/GT FPU inventory are implemented
  in separate profiles. The 440H6/464 core SPR/debug supplement, custom APUs
  and unrelated 460 variants remain outside the audited scope. The `403` GA
  and `460` core instruction baselines remain unchanged.
- **e200 and embedded options:** complete e200z7 SPE2.1 integer/complex and
  combined-vector/addressing inventories, optional APUs, per-SoC variants
  and later sync E variants remain partial. The existing 23 EFPU2 additions
  do not imply complete SPE2.1 coverage. Job 30 closes LSP only for exact
  e200z425Bn3 and MPU for exact e200z425Bn3/e200z710n3. ISAT/AutoSAR,
  cache-bypass/write-through and VLE DNI diagrams remain source-limited.
- **A2:** original-A2 watch operations/aliases, debug exclusions and published
  SPR directions are audited. `wchkall` lacks exact independent assembly;
  Job 22 implements QPX-owned AXUCR0 selector/directions, the eight external-PID
  transfers, XO371 `mftb` and zero-immediate `attn`. Nonzero ignored `attn`
  fields and eight unnamed reserved-NOP rows remain outside scope.
  A2O-only availability is not evidence for A2.
- **Other architectures/dialects:** original POWER/POWER2 are implemented
  within the documented historical encoding scope below. Cell SPU ships as
  a separate backend with 199 forms and 587 independently assembled witness
  pairs. Its finite samples and qualified alias-oracle coverage do not prove
  execution behavior; no SPU execution evidence is available. Xenon VMX128
  still lacks a permitted primary shipped-opcode inventory.
- **External assembly completeness:** historical Job 22 retains 58 original
  unverified pairs separately from 40 equivalence-only pairs. Job 30 retests
  and new-core results are accounted separately. Only an unchanged-source exact independent
  assembly witness closes a tuple. Runtime tests or equivalence do not.

## Job 9 evidence foundation

No instruction, profile, form identity or descriptor binding changes in this
job. The 1,995 forms, 442 aliases, 40 profiles and 40,987 intended pairs remain
unchanged. `tests/ppc_oracle_report.json` and the historical evidence section
below retain their original results; new results are in
`tests/ppc_job9_oracle_report.json`.

Pinned LLVM 10.0.1 independently assembles **472/472 QPX tuples exactly**
(118 forms × modes 32/64 × BE/LE), and **12 logical aliases × four
configurations = 48/48 exact**. The adapter checks executable and library
SHA-256 values, actual loader resolution, version, stderr and complete
four-byte output. Its BG/Q 64-bit triple selects an oracle dialect for both
library execution modes; it does not establish processor availability.

Fresh assembly generation retains **82,918 primary attempts**, **390
secondary attempts** and **2,002 source-mode adapter attempts**. All **40,923
vectors have exact independent assembly evidence**; **40 additional pairs**
have documented ignored-field equivalence. The separate Capstone check
covers 472 QPX tuples (468 direct matches and four classified aliases).
There are **zero unexplained outcomes, missing samples, unexpected pairs,
missing profiles or catalog failures**. The same **24 pairs remain
independently unassembled**, so the strict completeness command still
**exits 1**. Decoder evidence cannot satisfy assembly completeness; without
the optional LLVM10 tool, its 472 pairs also remain unassembled.

Two public NXP vendor source releases were built without local source changes:
e200 1.1.3 (binutils 2.24.90.20141014) and 2017.R1 UP2 (binutils 2.28).
Their 12 capability smoke cases pass exactly. Across those releases and the
three GNU/LLVM baselines, all 129 attempts at the original 24 samples reject:
120 mnemonic/operand rejections, four unsupported selectors and five
unsupported targets. Twelve narrow, manual-backed KNOWN rules classify these
outcomes; none closes an assembly gap. The exact tuples, commands, diagnostics,
source reconstruction and binary hashes are retained in cdisasm's
`tools/data/ppc/validation/job9_vendor_oracle.json`.

The fresh audit selected four different legal e500mc indirect-branch samples
from the historical vector file. Both sample sets remain retained; all 472
QPX source/byte/configuration tuples are identical. The vector file retains
its original 40,923 rows, with only its evidence comment updated.

Reproduce the new complete assembly report after creating a catalog TSV with
`xxasm_ppc_catalog_tests --samples 1 --report FILE`:

```sh
/usr/bin/python3 -B tools/generate_ppc_tests.py --audit-report FILE \
  --base-only --strict --jobs 8 \
  --qpx-llvm-mc /path/to/llvm10/usr/bin/llvm-mc-10 \
  --qpx-library-dir /path/to/llvm10/usr/lib/x86_64-linux-gnu \
  --oracle-report /path/to/new-report.json \
  --vectors /path/to/new-vectors.inc --coverage-report /path/to/new-coverage.md
```

`tools/ppc_qpx_llvm10_pin.json` records package URLs and executable/library
hashes. `tools/ppc_qpx_llvm10.py` produces the separate 48-case alias report.
The new adapter regression suite has 20 passing checks. Primary-source
coverage, independent assembly, independent decoding and execution remain
separate: this job makes no execution or floating-point numerical claim.

## Retained oracle evidence

LLVM: `Debian LLVM version 21.1.8`. GNU: `GNU assembler (GNU Binutils for Debian) 2.47.50.20261021`.

40987 source attempts; 82446 primary oracle attempts plus 390 secondary oracle attempts and 2002 retained source-mode adapter attempts; 40923 exact independent vectors; 0 unexplained outcomes.

40963/40987 form/profile/endian pairs independently checked, including the explicitly classified dssall/pnop ignored-bit equivalences; 24 unverified pairs; 0 audit failures.

| Oracle | Outcome | Count |
| --- | --- | ---: |
| capstone-qpx | known:capstone-qpx-logical-alias | 4 |
| capstone-qpx | pass | 468 |
| gnu | known:gnu-a2-fpu-assembly-gap | 16 |
| gnu | known:gnu-g4-dcba-gap | 6 |
| gnu | known:gnu-job6-970-bridge | 12 |
| gnu | known:gnu-job7-a2-assembly-ehpriv | 8 |
| gnu | known:gnu-job7-a2-assembly-mfdcrux | 8 |
| gnu | known:gnu-job7-a2-assembly-mtdcrux | 8 |
| gnu | known:gnu-job7-e200-dnh-selector | 4 |
| gnu | known:gnu-job7-e200-e_dnh-selector | 3 |
| gnu | known:gnu-job7-e200-rfdi-selector | 8 |
| gnu | known:gnu-job7-e200-rfmci-selector | 4 |
| gnu | known:gnu-job7-e200-se_dnh-selector | 3 |
| gnu | known:gnu-job7-e200-wait-selector | 8 |
| gnu | known:gnu-job7-embedded-dcbzlep-rejected | 10 |
| gnu | known:gnu-job7-embedded-ehpriv-rejected | 10 |
| gnu | known:gnu-job7-embedded-mcrxr-rejected | 8 |
| gnu | known:gnu-le-execution-restriction | 256 |
| gnu | known:gnu-pnop-ignored-suffix | 4 |
| gnu | known:gnu-ps-classic-mftb-gap | 48 |
| gnu | known:gnu-qpx-assembly-gap | 472 |
| gnu | known:gnu-server-branch-ignored-z | 110 |
| gnu | known:gnu-spe-manual-spelling | 32 |
| gnu | known:oracle-dssall-ignored-stream | 36 |
| gnu | pass | 39913 |
| llvm | known:llvm-4xx-assembly-gaps | 216 |
| llvm | known:llvm-4xx-icbt-dialect | 8 |
| llvm | known:llvm-601-gap | 56 |
| llvm | known:llvm-classic-gap | 277 |
| llvm | known:llvm-job6-extended-tlb | 16 |
| llvm | known:llvm-job6-isa207-system | 60 |
| llvm | known:llvm-job6-isa300-system | 40 |
| llvm | known:llvm-job6-paired-fpr | 16 |
| llvm | known:llvm-job6-power-save | 36 |
| llvm | known:llvm-job6-slbia-ih | 20 |
| llvm | known:llvm-job7-a2-assembly-dcblc | 34 |
| llvm | known:llvm-job7-a2-assembly-dcbtls | 34 |
| llvm | known:llvm-job7-a2-assembly-dcbtstls | 34 |
| llvm | known:llvm-job7-a2-assembly-dci | 8 |
| llvm | known:llvm-job7-a2-assembly-ehpriv | 8 |
| llvm | known:llvm-job7-a2-assembly-eratilx | 8 |
| llvm | known:llvm-job7-a2-assembly-erativax | 8 |
| llvm | known:llvm-job7-a2-assembly-eratre | 8 |
| llvm | known:llvm-job7-a2-assembly-eratsx | 8 |
| llvm | known:llvm-job7-a2-assembly-eratwe | 8 |
| llvm | known:llvm-job7-a2-assembly-ici | 8 |
| llvm | known:llvm-job7-a2-assembly-icswepx | 8 |
| llvm | known:llvm-job7-a2-assembly-icswx | 8 |
| llvm | known:llvm-job7-a2-assembly-ldawx | 8 |
| llvm | known:llvm-job7-a2-assembly-mfdcrux | 8 |
| llvm | known:llvm-job7-a2-assembly-mfdcrx | 8 |
| llvm | known:llvm-job7-a2-assembly-msgclr | 8 |
| llvm | known:llvm-job7-a2-assembly-msgsnd | 8 |
| llvm | known:llvm-job7-a2-assembly-mtdcrux | 8 |
| llvm | known:llvm-job7-a2-assembly-mtdcrx | 8 |
| llvm | known:llvm-job7-a2-assembly-rfgi | 8 |
| llvm | known:llvm-job7-a2-assembly-tlbsrx | 8 |
| llvm | known:llvm-job7-a2-assembly-wclr | 8 |
| llvm | known:llvm-job7-a2-wait-server-xo | 8 |
| llvm | known:llvm-job7-e200-efpu2 | 69 |
| llvm | known:llvm-job7-e200-fma | 96 |
| llvm | known:llvm-job7-embedded-dcbal-rejected | 10 |
| llvm | known:llvm-job7-embedded-dcblq.-rejected | 4 |
| llvm | known:llvm-job7-embedded-dci-rejected | 2 |
| llvm | known:llvm-job7-embedded-dcread-rejected | 2 |
| llvm | known:llvm-job7-embedded-dnh-rejected | 10 |
| llvm | known:llvm-job7-embedded-dni-rejected | 4 |
| llvm | known:llvm-job7-embedded-dsn-rejected | 10 |
| llvm | known:llvm-job7-embedded-ehpriv-rejected | 10 |
| llvm | known:llvm-job7-embedded-icblq.-record-bit-omitted | 4 |
| llvm | known:llvm-job7-embedded-ici-rejected | 2 |
| llvm | known:llvm-job7-embedded-lbdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-lddx-rejected | 8 |
| llvm | known:llvm-job7-embedded-ldepx-rejected | 8 |
| llvm | known:llvm-job7-embedded-lfddx-rejected | 10 |
| llvm | known:llvm-job7-embedded-lhdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-lvepx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvepxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvexbx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvexhx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvexwx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvsm-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvswx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvswxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvtlx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvtlxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvtrx-rejected | 4 |
| llvm | known:llvm-job7-embedded-lvtrxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-lwdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-mfdcrux-rejected | 2 |
| llvm | known:llvm-job7-embedded-mfdcrx-rejected | 2 |
| llvm | known:llvm-job7-embedded-mftmr-rejected | 4 |
| llvm | known:llvm-job7-embedded-msgclr-rejected | 10 |
| llvm | known:llvm-job7-embedded-msgsnd-rejected | 10 |
| llvm | known:llvm-job7-embedded-mtdcrux-rejected | 2 |
| llvm | known:llvm-job7-embedded-mtdcrx-rejected | 2 |
| llvm | known:llvm-job7-embedded-mttmr-rejected | 4 |
| llvm | known:llvm-job7-embedded-mvidsplt-rejected | 4 |
| llvm | known:llvm-job7-embedded-mviwsplt-rejected | 4 |
| llvm | known:llvm-job7-embedded-rfgi-rejected | 10 |
| llvm | known:llvm-job7-embedded-stbdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-stddx-rejected | 8 |
| llvm | known:llvm-job7-embedded-stdepx-rejected | 8 |
| llvm | known:llvm-job7-embedded-stfddx-rejected | 10 |
| llvm | known:llvm-job7-embedded-sthdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-stvepx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvepxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvexbx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvexhx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvexwx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvflx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvflxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvfrx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvfrxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvswx-rejected | 4 |
| llvm | known:llvm-job7-embedded-stvswxl-rejected | 4 |
| llvm | known:llvm-job7-embedded-stwdx-rejected | 16 |
| llvm | known:llvm-job7-embedded-wait-server-xo | 18 |
| llvm | known:llvm-mftb-mfspr | 66 |
| llvm | known:llvm-mtfsb-record-gap | 152 |
| llvm | known:llvm-paired-single-gap | 228 |
| llvm | known:llvm-qpx-assembly-gap | 472 |
| llvm | known:llvm-server-assembly-gaps | 128 |
| llvm | known:llvm-server-signed-immediate-gap | 24 |
| llvm | known:llvm-spe-assembly-gaps | 84 |
| llvm | known:llvm-spe-evfscfui-wrong-xo | 16 |
| llvm | known:llvm-spe-evsel-operand-defect | 16 |
| llvm | known:llvm-vle-assembly-gaps | 872 |
| llvm | known:oracle-dssall-ignored-stream | 36 |
| llvm | pass | 37343 |

40451 vectors have exact independent assembly evidence. The 472 QPX vectors instead have independent typed Capstone 5.0.7 decoder evidence; installed LLVM/GNU QPX assembly remains a documented capability gap.

All attempts, stderr, commands, descriptor hashes and reproducing inputs are
retained in unpublished `tests/ppc_oracle_report.json`. Known classifications:

- `llvm-601-gap` (oracle capability gap): LLVM 21 PPC assembler omits these 601 POWER-compatibility instructions. Deciding manual: MPC601UM/AD Appendix A Tables A-1/A-2 and per-instruction descriptions.
- `llvm-mftb-mfspr` (exact alternative encoding): LLVM 21 assembles mftb as mfspr XO339 when an explicit mcpu is selected; classic mftb uses XO371. Deciding manual: MPC750UM 2.3.5.3 Move From Time Base; PowerPC PEM Book II Time Base.
- `llvm-paired-single-gap` (oracle capability gap): LLVM 21 omits paired-single arithmetic, quantized transfers and the dcbz_l spelling; every source is independently checked by GNU as. Deciding manual: IBM PowerPC 750CL User's Manual v1.0 Table 2-46 and Appendix B; IBM Gekko User's Manual v1.2 Table 2-43 and quantized D-form descriptions pp12-157..12-164.
- `gnu-ps-classic-mftb-gap` (oracle capability gap): GNU's paired-single and server CPU selections omit phased-out mftb XO371; the adapter also assembles that one mnemonic under -mppc. Deciding manual: IBM PowerPC 750CL User's Manual v1.0 Table A-25 p562 and Table 6-4 p239; IBM Gekko User's Manual v1.2 Table A-25 pA-18 (opcode31/XO371); Power ISA3.0C BookII section6.1 p900 states mftb XO371 is phased-out and equivalent to mfspr; PPC440 UM Rev1.09 section2.3.3 p43 and AppendixA TableA-3 p445: XO371; IBM476FP UM v2.2 AppendixB mftb XO371.
- `gnu-g4-dcba-gap` (oracle capability gap): GNU omits dcba under three G4 CPU names while accepting it under -m7450; the adapter retains a secondary -m7450 exact-byte check. Deciding manual: MPC7410UM (combined 7400/7410) section 3.5.3.6; MPC7450UM Rev.5 section 3.4.4.6 and Table A-29 pA-55.
- `oracle-dssall-ignored-stream` (explicitly documented ignored-bit equivalence): External assemblers accept only zero-operand dssall and encode STRM=0; xxasm's optional operand retains ignored STRM bits for exact reassembly. Deciding manual: AltiVec Technology Programming Environments Manual Rev.3 p6-9, Data Stream Stop: A=1 ignores STRM (https://www.nxp.com/docs/en/reference-manual/ALTIVECPEM.pdf).
- `llvm-classic-gap` (oracle capability gap): LLVM 21 omits these classic instructions. Deciding manual: MPC601UM/AD Appendix A Tables A-1/A-2 and per-instruction encoding descriptions.
- `llvm-mtfsb-record-gap` (oracle capability gap): LLVM 21 rejects the architecturally specified record variants. Deciding manual: MPC601UM/AD Appendix A; IBM AIX mtfsb0 instruction https://www.ibm.com/docs/en/aix/7.1.0?topic=set-mtfsb0-move-fpscr-bit-0-instruction.
- `gnu-le-execution-restriction` (oracle capability gap): GNU enforces LE execution restrictions; cdisasm/xxasm byte order describes storage and does not set MSR[LE]. Deciding manual: MPCFPE32B rev.2 (MPCFPE.pdf) 3.1.2 Byte Ordering and 4.2.3.5 Load/Store Multiple.
- `llvm-server-assembly-gaps` (oracle capability gap): LLVM21 lacks these documented spellings or operand variants; GNU checks their exact bytes. Deciding manual: Power ISA3.1 prefixed definitions; Power ISA3.0C BookI p149 fmrgew/fmrgow and p96 parity; IBM PEM64 v3.0 TableA-29 tlbiel L; IBM A2 UM v1.3 instruction tables pp88–98, branch Tables2-34/2-35 pp99–100.
- `llvm-server-signed-immediate-gap` (oracle capability gap): LLVM assembler rejects valid negative signed immediates; GNU checks exact bytes. Deciding manual: Power ISA3.0C BookI p201 dquai signed TE range -16..15; BookII pp894-895 tabortwci/tabortdci signed SI.
- `gnu-server-branch-ignored-z` (oracle capability gap): GNU rejects nonzero ignored BO bits; LLVM independently checks their exact bytes. Deciding manual: Power ISA3.0C BookI section2.3 Figures40-41 p33: BO=1z1zz unconditionally branches and z bits are ignored; IBM A2 UM v1.3 instruction tables pp88–98, branch Tables2-34/2-35 pp99–100.
- `gnu-server-explicit-zero-field` (exact alias/printing equivalence): Modern GNU syntax requires an explicit zero L operand for the catalog's classic fixed-zero tlbie form. Deciding manual: IBM PEM64 v3.0 TableA-29 tlbie L field; Power ISA3.0C BookIII tlbie operand encoding.
- `gnu-pnop-ignored-suffix` (explicitly documented ignored-bit equivalence): GNU provides only canonical zero-suffix assembly; exact library round trips preserve the permitted ignored suffix, while independent oracle evidence is a manual-decided equivalence rather than identical bytes. Deciding manual: Power ISA3.1C BookI section3.3.20 Prefixed No Operation: suffix is ignored except for the listed prohibited instruction categories.
- `capstone-qpx-logical-alias` (exact alias/printing equivalence): Capstone prints documented qvflogical aliases; reconstruction preserves every register and truth-table bit. Deciding manual: IBM QPX Architecture 2012-05-09 section4.9 p42; https://www.alcf.anl.gov/files/Qpx_3.pdf.
- `llvm-qpx-assembly-gap` (oracle capability gap): Installed assembler lacks QPX; a separate explicit Capstone QPX typed decoder check supplies independent evidence, not assembly evidence. Deciding manual: IBM QPX Architecture 2012-05-09 sections4.1–4.9 pp6–42; https://www.alcf.anl.gov/files/Qpx_3.pdf.
- `gnu-qpx-assembly-gap` (oracle capability gap): Installed assembler lacks QPX; a separate explicit Capstone QPX typed decoder check supplies independent evidence, not assembly evidence. Deciding manual: IBM QPX Architecture 2012-05-09 sections4.1–4.9 pp6–42; https://www.alcf.anl.gov/files/Qpx_3.pdf.
- `gnu-spe-manual-spelling` (exact alias/printing equivalence): GNU uses evmwhusiaa/evmwhusian for the manual's evmwhusiaaw/evmwhusianw; every operand and byte is verified. Deciding manual: E500CORERM Rev.1 AppendixD TableD-1 pD-14; SPEPEM TableB-1 pB-7, XO0x544/0x5c4; E200Z4RM/E200Z760RM core instruction inventories retain the named SPE encoding.
- `llvm-4xx-assembly-gaps` (oracle capability gap): LLVM lacks this exact instruction or operand dialect; GNU independently verifies the bytes. Deciding manual: IBM PPC405 User Manual Rev1.02 instruction definitions; PPC440 UM Rev1.09 AppendixA TableA-3 pp445–452; AMCC PPC460EX/GTUM BookE and 440 subset; IBM476FP UM v2.2 section2.4 andAppendixB supported4xx subset.
- `llvm-spe-assembly-gaps` (oracle capability gap): LLVM lacks this exact instruction or operand dialect; GNU independently verifies the bytes. Deciding manual: SPEPEM Rev0 instruction definitions and AppendixB TableB-1; E500CORERM Rev1 Table3-44, pp3-64/65 and cache-lock instruction diagrams; E200Z4RM/E200Z760RM core instruction inventories retain the named SPE encoding.
- `llvm-4xx-icbt-dialect` (oracle capability gap): LLVM lacks this exact instruction or operand dialect; GNU independently verifies the bytes. Deciding manual: PPC403GA/PPC405 UM icbt: opcode31 XO262; PPC440 UM Rev1.09 p270 instruction diagram XO22 with fixed-zero CT, overriding obsolete appendix XO262.
- `llvm-spe-evsel-operand-defect` (oracle capability gap): LLVM lacks this exact instruction or operand dialect; GNU independently verifies the bytes. Deciding manual: SPEPEM Rev0 evsel instruction definition; E500CORERM Rev1 AppendixD: rD,rA,rB,crfD with 3-bit CR field; E200Z4RM/E200Z760RM core instruction inventories retain the named SPE encoding.
- `llvm-vle-assembly-gaps` (oracle capability gap): LLVM lacks this exact instruction or operand dialect; GNU independently verifies the bytes. Deciding manual: VLEPEM Rev0 07/2007 chapter3 pp3-15..3-96 and chapter4 pp4-7..4-47; e200z6RM Rev1 chapter6 shared opcode31 inventory.
- `llvm-spe-evfscfui-wrong-xo` (oracle encoding defect): LLVM encodes the evfscfui spelling with XO0x28a; the manual diagram and independent GNU assembly agree on XO0x290. Deciding manual: SPEPEM Rev0 evfscfui p5-94; E500CORERM Rev1 AppendixD TableD-1: XO0x290; E200Z4RM/E200Z760RM core instruction inventories retain the named SPE encoding.
- `gnu-a2-fpu-assembly-gap` (oracle capability gap): GNU a2 selection omits these documented scalar FPU instructions; LLVM independently agrees on their bytes. Deciding manual: IBM A2 UM v1.3 Table3-20 p150 and Table3-22 p151; QPX Architecture chapter3 p5.
- `llvm-job6-paired-fpr` (oracle capability gap): The installed assembler lacks this manual-defined instruction; another retained oracle checks each exact encoding. Deciding manual: Power ISA3.1 BookI4.6.4 pp159–160 floating-point double-pair phased-out instructions; POWER6-only profile.
- `llvm-job6-power-save` (oracle capability gap): The installed assembler lacks this manual-defined instruction; another retained oracle checks each exact encoding. Deciding manual: IBM RFC02183 PowerISA Transactional Memory draft v1.4 2012-12-12 pp28–30 power-saving instruction diagrams.
- `llvm-job6-isa207-system` (oracle capability gap): The installed assembler lacks this manual-defined instruction; another retained oracle checks each exact encoding. Deciding manual: Power ISA3.1C BookI2.4 bctar; BookIII10.5 message instruction diagrams.
- `llvm-job6-isa300-system` (oracle capability gap): The installed assembler lacks this manual-defined instruction; another retained oracle checks each exact encoding. Deciding manual: Power ISA3.1C BookIII4.2 System Linkage, 6.9.3.2 slbiag RS,L and 10.5 message instruction diagrams.
- `gnu-job6-970-bridge` (oracle capability gap): The installed assembler lacks this manual-defined instruction; another retained oracle checks each exact encoding. Deciding manual: IBM970FX User Manual v1.7 section5.1.4 32-bit segment bridge, section2.1.4.7 hrfid; GNU power4 selector lacks these 970 instructions.
- `llvm-job6-slbia-ih` (oracle capability gap): LLVM accepts only the canonical zero-IH spelling; GNU checks the encoded nonzero selector. Deciding manual: Power ISA3.1C BookIII6.9.3 slbia IH field; IH5 reserved.
- `llvm-job6-extended-tlb` (oracle capability gap): LLVM assembler lacks the five-operand system dialect; GNU checks all operands and bytes. Deciding manual: Power ISA3.1C BookIII6.9.4 tlbie/tlbiel RB,RS,RIC,PRS,R diagrams.
- `gnu-job6-wait-pl` (oracle capability gap): GNU omits the valid nonzero-PL no-op variants; LLVM independently checks the exact encoding. Deciding manual: Power ISA3.1C BookII4.6.4 wait: WC2,PL1..3 are defined no-operations.
- `gnu-job6-waitimpl-spelling` (oracle spelling capability gap): GNU lacks the LLVM waitimpl alias; LLVM independently assembles its exact WC2,PL0 word. Deciding manual: Power ISA3.1C BookII4.6.4 wait WC2,PL0; original3.1 p1090.
- `llvm-job7-a2-assembly-msgsnd` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: Power ISA3.1 BookIII10.5 pp1327-1331 message instruction diagrams; ISA3.0C pp1143-1147; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-msgclr` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: Power ISA3.1 BookIII10.5 pp1327-1331 message instruction diagrams; ISA3.0C pp1143-1147; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-ehpriv` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-rfgi` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-eratre` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.3.1-2 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-eratwe` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.3.1-2 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-eratsx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.3.3 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-erativax` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.3.4 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-eratilx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.3.5 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-icswx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.5.1 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-icswepx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.5.2 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-tlbsrx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 ch12 and IBM A2O UM v0.666 section12.2.4 encoding diagram (A2 architecture); original A2 AppendixA confirms opcode and availability.
- `llvm-job7-a2-assembly-dci` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 sections5.2.2.3/5.5.12 and AppendixB; IBM A2O UM AppendixA dci/ici X forms; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-ici` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 sections5.2.2.3/5.5.12 and AppendixB; IBM A2O UM AppendixA dci/ici X forms; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-mfdcrx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-mtdcrx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-mfdcrux` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-mtdcrux` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-icbt` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; VLE baseline: VLEPEM Rev.0 Table3-1/AppendixB; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-dcblc` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-dcbtls` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-dcbtstls` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-icblc` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-icbtls` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: E500CORERM Rev.1 TableD-1 CT field; section3.3.1.8 cache controls; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434; IBM A2 UM v1.3 Tables2-22..2-27 pp95-97, sections5.4.3/6.6.3 cache-lock/hint definitions; A2O UM v0.666 sections11.5/12.2 corroborating diagrams; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-a2-assembly-ldawx` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 sections2.15/12.4.1 pp125/510; A2O UM v0.666 section12.4.1 p516 diagram primary31 XO212 Rc1.
- `llvm-job7-a2-assembly-wclr` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 sections2.15/12.4.3 pp125/512; A2O UM v0.666 section12.4.3 p518 diagram primary31 L9:10 XO934; L3 reserved.
- `gnu-job7-a2-assembly-mfdcrux` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.
- `gnu-job7-a2-assembly-mtdcrux` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.
- `gnu-job7-a2-assembly-ehpriv` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.
- `llvm-job7-a2-wait-server-xo` (oracle encoding bug): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM A2 UM v1.3 Table2-30 p98 and section2.8.4.6; EREF Rev.1 wait diagram XO62 vsserverXO30; exactXOR0x40 leavesWC unchanged; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-e200-fma` (oracle capability gap): LLVM does not implement these named e200 floating-point instructions; the cited manual diagrams and independently retained GNU -me200z4/-mspe2 assembly establish their bytes. Deciding manual: EB689 Rev0 Table2 p2; E200Z760RM Rev2 chapter5 instruction definitions and opcode Tables5-16/17.
- `llvm-job7-e200-efpu2` (oracle capability gap): LLVM does not implement these named e200 floating-point instructions; the cited manual diagrams and independently retained GNU -me200z4/-mspe2 assembly establish their bytes. Deciding manual: E200Z760RM Rev2 (06/2012) Tables5-16/17 pp5-111..114.
- `llvm-job7-embedded-msgsnd-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf Power ISA3.1 BookIII10.5 pp1327-1331 message instruction diagrams; ISA3.0C pp1143-1147; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-msgclr-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf Power ISA3.1 BookIII10.5 pp1327-1331 message instruction diagrams; ISA3.0C pp1143-1147; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-ehpriv-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. Nonzero OC has no passing external assembly oracle in the observed attempts; retain explicit unverified-assembly status.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `gnu-job7-embedded-ehpriv-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. EREF p6-100 permits the complete15-bit OC field; GNU only accepts implicit OC0. Nonzero OC has no passing external assembly oracle in the observed attempts; retain explicit unverified-assembly status..
- `llvm-job7-embedded-rfgi-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-wait-server-xo` (oracle dialect overlap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. EREF p6-371 embedded wait is opcode31/XO62; Power ISA server wait is XO30. LLVM selects the server instruction despite an embedded CPU; exact XOR0x40 preserves both WC/WH fields.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lbdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lhdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lwdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lfddx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB).; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stbdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-sthdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stwdx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB); E200Z760RM Rev.2 chapter3; E200Z4RM decorated storage.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stfddx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB).; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `gnu-job7-embedded-dcbzlep-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. LLVM21.1.8 independently assembles this exact external-PID line-zero encoding; GNU lacks the mnemonic. This is NOT an unverified encoding..
- `llvm-job7-embedded-dcbal-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dsn-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dnh-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf E200Z4RM Rev.0 3.11.1 pp3-8..3-10; E200Z760RM Rev.2 3.10.1 pp3-8..3-10; E500MCRM Rev.3 Table3-44; EREF Rev.1 p6-97 DUIS.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `gnu-job7-embedded-mcrxr-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf MPC601UM/AD Appendix A Tables A-1/A-2; mcrxr encoding; excluded server: PEM64 v3.0 Revision Log p657 obsolete in2.01; IBM970FX UM v1.7 p57 unsupported instructions; embedded scope: E500CORERM Rev.1 Table3-2/AppendixD; PPC405 UM AppendixA; PPC440 UM AppendixA; PPC403GA UM section2.14; VLE baseline: VLEPEM Rev.0 Table3-1/AppendixB; IBM A2 UM v1.3 Tables2-9..2-30 pp88–98; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434. E6500RM Table3-58 explicitly implements mcrxr; the encoding is identical to classic PowerPC..
- `llvm-job7-embedded-lddx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB).; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stddx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; decorated address is rB, rA carries decoration (not RA+RB).; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-ldepx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stdepx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dni-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dcblq.-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-icblq.-record-bit-omitted` (oracle encoding defect): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. E6500RM cache-lock query instruction inventory and EREF AppendixA specify icblq. Rc=1. LLVM clears only fixed Rc; GNU e6500 reproduces all expected bits.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mftmr-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mttmr-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvepx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvepxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvexbx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvexhx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvexwx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvtrx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvtrxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvtlx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvtlxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvswx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvswxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-lvsm-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvepx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvepxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvexbx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvexhx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvexwx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvfrx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvfrxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvflx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvflxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvswx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-stvswxl-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mviwsplt-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mvidsplt-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: EREF Rev.1 Chapter6 named encoding diagram and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3. https://www.nxp.com/docs/en/reference-manual/E500MCRM.pdf; https://www.nxp.com/docs/en/reference-manual/E6500RM.pdf; https://manuals.plus/m/6fd41bf29091ac4730ad772d90589041f944ce6762c032c2413e54d5d8b3335d.pdf EREF Rev.1 AppendixA X-form binary encodings (stvfrxl XO933; decimal mnemonic table has typo487); E6500RM Rev.0 Tables3-16/3-17/3-49/3-69; size0 marks address-dependent partial vector transfer.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dcread-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-dci-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 sections5.2.2.3/5.5.12 and AppendixB; IBM A2O UM AppendixA dci/ici X forms.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-ici-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 sections5.2.2.3/5.5.12 and AppendixB; IBM A2O UM AppendixA dci/ici X forms.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mfdcrx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mtdcrx-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mfdcrux-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `llvm-job7-embedded-mtdcrux-rejected` (oracle capability gap): This exact manual-defined encoding is absent or encoded differently in the selected oracle; unverified pairs remain explicit when no independent oracle matches.. Deciding manual: IBM PowerPC476FP UM v2.2 section2.4/AppendixB instruction encoding inventory. https://abcdocz.com/doc/305818 IBM476FP UM v2.2 section2.4 and AppendixB; IBM A2O UM AppendixA DCR indirect forms; D field6..10, RA11..15, RB reserved.; E200Z4RM/E200Z760RM core inventories and IBM476FP UM AppendixB retain this exact named encoding where listed.
- `gnu-job7-e200-wait-selector` (oracle capability gap): GNU e200 selector omits wait; secondary e500mc Book-E assembly must independently match the exact shared opcode31 word. Deciding manual: E200Z0CORERM Table5-5 p5-10; E200Z4RM Table21-2 p21-7; E200Z760RM BookE Wait inventory; EREF Rev1 wait XO62 diagram.
- `gnu-job7-e200-rfdi-selector` (oracle capability gap): GNU e200 selector omits this documented form; retained secondary e500mc assembly independently verifies the identical manual encoding. Deciding manual: ST UM0434 5.10.2; E200Z4RM Rev.0 3.11; E200Z760RM Rev.2 3.10.
- `gnu-job7-e200-rfmci-selector` (oracle capability gap): GNU e200 selector omits this documented form; retained secondary e500v2 assembly independently verifies the identical manual encoding. Deciding manual: E500CORERM Rev.1 AppendixD TableD-1; IBM A2 UM v1.3 Tables2-9..2-30 pp88–98; EREF Rev.1 Chapter6 instruction diagrams and AppendixA; E500MCRM Rev.3 Chapter3; E6500RM Rev.0 Chapter3; IBM PowerPC476FP UM v2.2 section2.4 and AppendixB instruction inventory/encodings; e200 core inventories E200Z0CORERM/E200Z4RM/E200Z760RM and ST UM0434.
- `gnu-job7-e200-dnh-selector` (oracle capability gap): GNU e200 selector omits this documented form; retained secondary e500mc assembly independently verifies the identical manual encoding. Deciding manual: E200Z4RM Rev.0 3.11.1 pp3-8..3-10; E200Z760RM Rev.2 3.10.1 pp3-8..3-10; E500MCRM Rev.3 Table3-44; EREF Rev.1 p6-97 DUIS.
- `gnu-job7-e200-e_dnh-selector` (oracle capability gap): GNU omits this manual-defined VLE debug instruction; independent assembly remains unverified and explicitly reported. Deciding manual: E200Z4RM Rev.0 3.11.1 p3-9; E200Z760RM Rev.2 3.10.1 p3-9.
- `gnu-job7-e200-se_dnh-selector` (oracle capability gap): GNU omits this manual-defined VLE debug instruction; independent assembly remains unverified and explicitly reported. Deciding manual: E200Z4RM Rev.0 3.11.1 p3-10; E200Z760RM Rev.2 3.10.1 p3-10.


## Job 10 ISA reconciliation

The current catalog has **41,195 intended pairs**. Fresh independent assembly
provides **41,131 exact pairs**, **40 ignored-field-equivalence pairs**, and
**24 unverified pairs**. The strict generator exits1 solely for the original
18 nonzero `ehpriv`, three `e_dnh` and three `se_dnh` tuples. No decoder-only
pair is counted as assembly evidence; all472 QPX pairs remain exact via LLVM10.
The fresh report is `tests/ppc_job10_oracle_report.json`; historical reports remain.

All three strict disassembly oracles compare164,780 normal samples and655,104
expanded server samples with zero unexplained outcomes. Normal equal/KNOWN:
GNU161,208/3,572; LLVM150,848/13,932; Capstone126,594/38,186. Expanded:
GNU650,420/4,684; LLVM642,520/12,584; Capstone557,848/97,256.

The manual audit adds four POWER10 hash operations, server `icbt`/`msgsync`,
generation-gated `sc` levels, reservation EH, `isel`, and FPSCR L/W controls.
It corrects six-bit `dtstsfi[q]` UIM and reserved `vshasigmad` SIX bits, excludes
POWER9 ultravisor message instructions, and preserves state-dependent TLB
encodings. Nine aliases and documented prefixed-memory/paddi defaults are
supported. Hash displacements are -512..-8, aligned to8, with nonzero RA.
`lxvkq` permits only UIM1–9,16–24; assembler acceptance of other values does
not override the manual. PNOP excludes unconditional context-synchronizing
`mtvscr`; interrupt-conditional traps/hash checks remain permitted suffixes.

The full ISA3.1/3.1B/3.1C inventory ledger and DFP/VMX, VSX/MMA, scalar-FP/prefix
and system definition ledgers are retained in development validation data.
This closes the encoding reconciliation gap; it does not certify numerical
execution. POWER6 raw moves still lack a permitted encoding source. Other
SPR, embedded, POWER/POWER2, Xenon, SPU and hardware gaps remain scheduled.


## Job 11: classic/server SPR audit

Profiles 0–20 now have finite published SPR inventories: 1,574 name records,
1,509 distinct profile/selector pairs and 2,800 resolvable name/direction cases.
All 1,024 numeric selectors remain encodable in both directions. Published
names do not imply successful privileged execution or enabled facilities.
Generic profiles inherit no implementation HID/PMU names. POWER4–7 complete
implementation inventories remain source-blocked; the 970 inventory is
explicitly qualified to the inspected 970FX manual. Embedded/A2 inventory
work remains scheduled. The four released 750CL displacement PSQ forms remain
an explicit compatibility policy with unresolved primary-source availability.

The assembler consumes the same public catalog and verifies every candidate
by typed decoding. Matching alias base IDs are selected once per instruction,
which avoids scanning all 837 aliases for every unrelated form. New aliases
also work where an existing embedded lookup already resolves the same selector
and direction; no embedded named-register inventory is added here.

Final full CTest: cdisasm **636/636**, xxasm **20/20**. The focused SPR assembler
test passes **3,543,215 checks**, including **122,880 numeric encodings**,
**491,520 four-style round trips**, **8,340 symbolic transfers**, **8,216 aliases**
and **18,466 negative name/alias cases**. ASan/UBSan and the independent intended
pair/four-style catalog checks pass. LeakSanitizer remains disabled for the
recorded environment limitation.

Normal strict GNU/LLVM/Capstone differentials each cover **164,780 samples**;
the expanded 32-sample profiles 0–20 matrix covers **847,424 samples per oracle**.
All have zero unexplained differences. Separate focused SPR oracle evidence
has **245,760 exact numeric encodings**; of **5,600 named attempts**, **1,815**
are exact and **3,785** are narrowly classified KNOWN, each with a successful
numeric secondary attempt. Named rejections and wrong bytes remain non-exact.

Fresh full independent assembly records **83,334 retained oracle outcomes** (82,390 primary GNU/LLVM
attempts, 472 LLVM 10 QPX attempts and 472 Capstone QPX checks):
**41,131 exact pairs**, **40 equivalence-only pairs**, and the unchanged
**24 unverified pairs**, with zero unexplained mismatches or missing samples.
The completeness command still exits **1**. All **472 QPX tuples** have exact
LLVM 10 assembly evidence. See `tests/ppc_job11_oracle_report.json` and
cdisasm's `tools/data/ppc/validation/job11_*.json`; historical evidence and
retained vector bodies are unchanged.

## Job 13: e200 and embedded reconciliation

Seven appended forms add 44 combinations: e6500 `sync L,E` with nonzero
four-bit E, and six byte/halfword reservation forms. EREF Rev.1 pp6-350–6-353
allows L=0/1 for every E=0..15; nonzero E ignores L in execution but the
library preserves its bits. E=0 retains the existing `sync`/`lwsync` IDs.
`esync E` follows TableB-36, including `esync 0` = `lwsync`, and preferred
alias spelling requires exact bits. POWER10's two-bit SC aliases remain
separate from the four-bit elemental field.

E200Z4RM section3.14 and E200Z760RM section3.13 specify `lbarx`, `lharx`,
`stbcx.` and `sthcx.`. Load bit31 is reserved on these cores; E6500RM
section5.5.5.5 delegates its EH=0/1 encoding to EREF. Stores require Rc=1.
The assembler accepts the conventional three-register load spelling with
EH=0 where the hint exists. Other e200/e500 variants remain excluded.

The SPR catalog adds 1,116 records across twelve embedded profiles, for
3,019 total records and 40 audited profiles. The independent fixture has
1,842 preferred name/direction entries and 48 display-only entries. The
complete numeric runtime matrix checks 59,392 transfers and 237,568 format
round trips, including VLE. e5500 retains a conservative 121-selector subset:
its full implementation inventory and some exact widths/directions need the
unavailable E5500RM. Uncertain hypervisor read names are suppressed. All
1,024 numeric selectors in both directions remain encodable.

The optional-APU ledger records 34 exact device/revision/core rows and 22
debug-property rows. Metadata identifiers do not define opcodes. Newer
VLE-only or scalar-FP SoC variants do not redefine released e200 profiles;
64-bit SPE lanes do not enable mode64. Four SPE2.1 inventory/addressing/binding
groups remain source-blocked after bounded acquisition of the account-gated
MPC5775KRM/SPE2PIM supplements. The finite ledger retains 526 named source
observations without treating them as an encoding table or assuming they
are all missing instructions.

All 41,953 catalog combinations round-trip exactly in four styles. Fresh
independent assembly gives 41,885 exact pairs, 40 documented ignored-field
equivalences and 28 unverified pairs. The original 24 unverified tuples are
preserved; four e6500 `sync 1,14` samples are new. Strict assembly completeness
still fails. The five-tool exhaustive elemental-sync probe separately finds
80 of 128 legal operand/context tuples with exact assembly and 48 with only
ignored-L canonicalization; that equivalence is not credited as exact bytes.
No hardware execution or numerical behavior is certified.


## Job 14: original A2 watch and SPR audit

The original IBM A2 Blue Gene/Q User’s Manual v1.3 (23 October 2012), section
12.4.2 p511 and Appendix A p755, defines `wchkall BF` with primary 31, XO902,
BF in bits 6:8, and reserved bits 9:20/31. Form 2048 appends this instruction
for `a2` and `a2qpx`, mode 32/64, BE/LE. Bare `wchkall` means BF0, as the same
definition permits. GNU’s XO182 is a recorded defect; it is never used as the
library encoding. All old form IDs and bindings remain.

Section 12.4.3 p512 defines `wclrone RA,RB` as `wclr 2,RA,RB`, and `wclrall L`
as `wclr L,0,0` for L=0/1. L=3 is reserved. Preferred formatting uses `wclrall`
only when both address fields are zero; other ignored address fields retain the
base spelling so reassembly preserves every bit. Original Appendix A marks
`dnh` and `rfdi` unimplemented. The debug audit retains these exclusions and
does not inherit A2O-only support.

Table 14-1 pp530–534 and the detailed register definitions supply 287 added SPR
records, bringing the finite catalog to 3,306 records across all 42 profiles,
including earlier explicitly incomplete inventories. The A2 scope has 504
preferred name/direction entries and ten display-only entries. DBSRWR306 and
TRACE1006 are write-only; EPTCFG350 is read-only. TB reads268, TBL writes284,
and TBU reads269/writes285. AESR913 belongs only to the QPX/AXU profile;
VRSAVE256 and ACOP/HACOP dispatch resources belong to both. All 1,024 numeric
selectors remain accepted in both directions. At job 14, AXUCR0 was named by
the QPX specification but no deciding selector had been recovered. Job 22
supersedes that gap with the manufacturer SDK selector/direction fact in the Job 22 section.

The instruction ledger adjudicates all 471 original Appendix A rows (346 Y, 125
N). It records ten pre-existing named instruction gaps outside row 14’s
specified additions: `attn`, the eight external-PID
byte/halfword/word/doubleword loads/stores, and XO371 `mftb`. The manual
establishes their availability; job 14 did not implement them. Job 22 adds
these ten names within the finite subset described in the Job 22 section. Eight unnamed
reserved-NOP rows are also recorded separately. This is a finite source audit,
not complete A2 coverage.

The catalog now has 2,049 forms and 1,373 aliases across 42 profiles. All
41,961 intended combinations pass 167,844 exact four-style round trips; the
three-sample regression performs 503,532 exact round trips. Normal 4-sample
strict GNU/LLVM/Capstone comparisons each cover 167,844 samples; expanded
32-sample A2/QPX comparisons each cover 82,688. All have zero unexplained
differences. Focused SPR oracles give 32,768 exact numeric encodings; 1,008
named attempts give 104 exact and 904 KNOWN, with all 904 numeric secondary
attempts exact. Wrong named encodings and rejections do not receive exact-byte
credit.

Fresh independent assembly gives 41,885 exact pairs, 40 documented ignored-
field equivalences and 36 unverified pairs. The original 24 and job 13’s four
e6500 sync tuples remain unchanged. The new eight are `wchkall 0` in all
A2/A2QPX mode/endian combinations; GNU emits XO182 and LLVM rejects it. Both
acquired unmodified vendor GNU releases reproduce the defect. Strict assembly
completeness therefore still exits 1. Encoding and oracle tests certify neither
instruction execution nor numerical behavior on hardware.


## Job 15: original POWER and POWER2

Select `power` or `power2` explicitly. Both use 32-bit execution and accept BE
or LE instruction-buffer storage; LE support does not imply that original
RS/6000 hardware executed in little-endian mode. They do not widen `ppc32`
or the 601 compatibility subset. The profiles append ordinals 42/43,
196 forms and 113 explicit historical aliases; five additional SPR aliases
are generated from the finite register catalog. Earlier IDs and descriptor
bindings remain unchanged. Totals are 2,245 forms, 1,491 aliases and 44
profiles, with 42,723 intended pairs across 115 configurations.

The complete 199-row AIX 5L 5.2 Appendix E inventory is adjudicated in
`job15_power_instruction_audit.json`. Detailed definitions exclude `eciwx`
and `ecowx`, which are PowerPC-only despite their appendix placement.
`fcir` and `fcirz` are POWER2-only. The resulting 197 supported source entries
include two `si` aliases; the remaining 195 entries map to 196 forms because
`svc` has two forms. POWER supports 185 forms and POWER2 supports all 196.
Separate forms preserve historical update/overlap rules, MQ operations,
five-bit SPR fields, `dcs`/`ics`, `svc`, `mfsri` and `mtsri` behavior. This
supports encoding and does not simulate execution or floating-point behavior.

POWER2 adds 11 operations, including all eight quad transfers. Quad loads
and stores use 16-byte memory operands and an FPR pair beginning at any
register; FPR31 wraps to FPR0. Displacements are signed 14-bit values scaled
by four. RA0 and odd FPRs are accepted. A recovered AIX 4.3 diagram resolves
the AIX 5.2 `stfqu` low-bit typo to 00. Original AIX 3 p5-137 resolves `lhzux`
to XO311, correcting both AIX 5.2 entries. Every source and adjudication is
retained in the development ledger.

Historical update forms accept RA0, and integer update loads accept RA=RT,
with conditional update suppression as documented. The public UPDATE flag
identifies the encoding; it does not model whether an update occurs at run
time. All BO values remain representable. SVC preserves LEV/FL1/FL2 or SV
and LK. Explicitly described undefined-effect Rc1/LK1 controls retain their
bits through lossless suffix extensions. Unused slash fields otherwise use
the documented zero-filled assembler encoding subset. Rejecting nonzero
slash fields or undocumented transfer Rc variants is a scope boundary, not
a claim that historical hardware traps on them.

Historical aliases include `lil`, `liu`, `si`, `br`, register-target branch
conditions, trap conditions, `mtcr`, rotate/extract/insert expressions and
four-operand circular-mask syntax. Canonical `cal` uses `RT,D(RA)`;
`cau` uses an unsigned 16-bit immediate. Aliases produce one instruction and
continue through public-form encoding and typed cdisasm decode-back.

The SPR catalog adds 34 rows and 56 preferred name/direction entries, for
3,340 rows across 44 finite profile inventories. Numeric selectors 0..31
follow the historical assembler container. RTCU/RTCL/DEC read and write
selectors differ; DEC read6 is nonprivileged and write22 privileged. POWER2
SDR0 is an assembler-vocabulary compatibility name, not proof of a physical
register. No deciding selectors were recovered for POWER2 IMR, DABR, DSAR,
TSR or ILCR. The three OEA forms `mtmsr`, `mtsr` and `mtsri` have primary
appendix opcode/shared-format evidence; their original individual definition
pages remain unavailable and are not claimed as diagram-certified.

The full three-sample catalog passes 512,676 exact four-style round trips.
Strict GNU, LLVM and Capstone decoding comparisons each cover 170,892
samples over all 115 configurations, plus 24,384 samples in the expanded
POWER/POWER2 matrix. All six reports have zero unexplained differences.
Independent assembly gives 42,607 exact pairs, 40 documented ignored-field
equivalences and 76 unverified pairs. The 36 earlier tuples remain unchanged;
40 new tuples cover explicit control/address fields in `clcs`, `clf`, `cli`,
`dclst`, `mfsr`, `mfsri`, `mtsri`, `rac`, `rfi` and `rfsvc`, across both
profiles and stored byte orders. Strict assembly completeness still exits 1.
Exact secondary assembly for historical `bcc`/`dclz` uses manual-backed
modern field layouts, and six LE string/multiple-transfer forms use BE
assembly with byte-order conversion. Original primary failures are retained;
these accommodations establish bytes, not equivalent execution semantics.

The Job 15 instruction, alias, SPR and coverage ledgers are under
`cdisasm/tools/data/ppc/validation/` in the development tree. Tests, catalogs,
manual downloads and oracle tools are not installed runtime dependencies.


## Historical release 0.7.0 evidence and current remaining gaps

The following Job 22/28 validation and assembly tables retain their original
counts. Current Job 30 source scope is stated above; the remaining-gap ledger
below includes its new dispositions.

## Historical Job 22/28 encoding validation

Fresh assembly covers all 42,803 intended pairs: **42,705 exact, 40
ignored-field equivalence-only and 58 unverified**. All 80 added A2 pairs
have exact witnesses. Strict completeness still exits 1 for the unchanged
six VLE dnh, eight A2 watch, four e6500 sync and 40 historical POWER-field
pairs. The 472 QPX canonical tuples and 48 aliases retain fresh exact LLVM10
witnesses. AXUCR0 numeric read/write probes match GNU and LLVM in all four
mode/storage contexts (16 exact witnesses); external named-alias rejections
remain classified separately from this library's symbolic annotation.

The pre-release all-architecture regression passed **661/661 cdisasm and
33/33 xxasm tests**, with generated verification OFF. Release verification
also enables the standalone generated/evidence checks after the MIPS refresh. The three-sample PPC catalog
passes **513,636 exact four-style round trips**, with no gaps, mismatches or
missing samples. ASan/UBSan passes the changed-path suites and one-sample
catalog (171,212 round trips); LeakSanitizer remains disabled for the existing
environment limitation. Formatting-disabled focused tests pass.

All strict decoder runs cover 115 contexts and have zero unexplained differences:

| Oracle | Normal4 same / KNOWN | Expanded32 same / KNOWN |
|---|---:|---:|
| GNU 2.47.50.20261021 | 167,144 / 4,068 | 1,339,460 / 30,236 |
| LLVM 21.1.8 | 155,980 / 15,232 | 1,247,247 / 122,449 |
| Capstone 5.0.7 | 131,462 / 39,750 | 1,046,677 / 323,019 |

Each normal run has 171,212 samples. Expanded32 results are retained from
job22, the last runtime/facility completion, with 1,369,696 samples per tool.
KNOWN outcomes remain classified disagreements, not matching results.

## Historical Job 22/28 assembly evidence

Primary definition, independent assembly, independent decoding and execution
remain separate axes. Assembly is **42,705 exact + 40 equivalence-only + 58
unverified = 42,803 pairs**; **strict completeness remains FAIL / exit 1**.
All 80 added A2 pairs are exact. Ghidra closes 18 original `ehpriv` pairs;
LLVM10 supplies 472 canonical QPX and 48 alias witnesses. Retained primary
outcomes total 86,568, plus 432 secondary and 2,018 source-mode attempts.
Primary rejections and wrong bytes remain visible after successful retries.

| Original independently unassembled family | Pairs |
| --- | ---: |
| `e_dnh 3,478` / `se_dnh`, VLE/e200z4/e200z7 | 3 + 3 |
| e6500 `sync 1,14`, both widths/storage orders | 4 |
| A2/A2QPX `wchkall 0` XO902, both widths/orders | 8 |
| POWER/POWER2 controls/address fields: `clcs`, `clf`, `cli`, `dclst`, `mfsr`, `mfsri`, `mtsri`, `rac`, `rfi`, `rfsvc` | 40 |

The separate 40 equivalence-only pairs are 36 `dssall` and four PNOP ignored
fields. Internal round trips, decoder matches, raw byte directives, execution
or locally patched oracles do not close exact independent-assembly gaps.

## Final remaining-gap ledger

| Area | Release disposition and remaining boundary |
| --- | --- |
| POWER6 raw transfers | `mffgpr`/`mftgpr` unsupported pending public IBM encoding diagrams and raw-mode applicability; no raw profile |
| ISA3.1C reconciliation and TLB policy | Declared encoding audit closed; later RFCs/POWER11 outside scope; execution preconditions remain separate |
| Generic/classic SPRs | Finite architectural/exact-model tables audited, with no undocumented-resource claim or implementation inheritance into generic profiles |
| 750CL | Preliminary v1.0 indexed transfers documented; four released displacement PSQ forms retained only as qualified compatibility pending a deciding erratum |
| Gekko/Broadway | Independently audited finite manufacturer tables; public-archive provenance retains historical confidentiality/preliminary labels; manuals are not redistributed |
| 970 | Inventory qualified to 970FX v1.7; original970 equivalence remains unproven |
| POWER4–7 SPRs | Complete implementation Book IV/HID/firmware/debug tables unrecovered; sourced architectural/PMU subsets only |
| POWER8–10 SPRs | Finite published tables audited; POWER9 L2QOSR width64 has qualified IBM test-metadata evidence; POWER9 GSR remains source-conflicted and POWER10 L2QOSR width remains unknown |
| 403/405/440/476/403GCX SPRs | Exact edition/core tables audited; GCX SMR selector unavailable; 476 optional CCR2 BO14/15 interpretation remains qualified |
| 460/460ex SPRs and APUs | Full PPC440H6/PPC464 core table unavailable; only proven XER/LR/CTR names; other460 variants and custom APUs outside scope |
| e500/e200 SPRs | Finite exact-core tables audited, including 151 MPC5777M records; SIR selector conflict, DBCNT ownership and z425L1FINV0 remain unresolved; genericVLE has only three proven common names; SoC/revision differences stay explicit |
| e5500 SPRs | Full E5500RM unavailable; conservative121-selector/114-spelling subset,46 preferred reads/105 writes/ten display-only rows |
| 403GCX MMU; 460EX/EXr/GT FPU | Declared inventories closed with714 independently assembled pairs; auxiliary DCR/MMIO engines do not imply new opcodes |
| Full SPE2.1 | Additional integer, complex/product, combined-vector/conversion/rearrangement and load/store/addressing encodings remain source-blocked; exact per-SoC bindings qualified |
| Optional embedded units | LSP closed for exact e200z425Bn3 and MPU closed for exact e200z425Bn3/e200z710n3; ISAT/AutoSAR, cache-bypass/write-through and other model bindings remain source-limited; VLE DNI diagrams remain missing |
| Existing embedded families | SCI8/context/eight FMA families/23 EFPU2 forms/enhanced reservations audited; metadata APU IDs do not establish opcode availability |
| Elemental sync | e6500 L0/1,E0–15 and reversible `esync` policy implemented; no inferred other-core availability; four exact assembly gaps remain |
| Original A2 | XO902 watch/wclr aliases/debug exclusions and finite SPR directions implemented; QPX-only AXUCR0=976 read/write added, width unknown |
| A2 finite additions | Eight external-PID transfers and distinct XO371 `mftb` implemented; `attn` admits only zero ignored immediate. Eight unnamed reserved-NOP rows remain outside scope |
| POWER/POWER2 | Declared AppendixE inventory closed; unused slash fields use a finite zero-filled subset, without asserting other words trap on hardware |
| Historical source limits | POWER2 IMR/DABR/DSAR/TSR/ILCR selectors missing; individual `mtmsr`/`mtsr`/`mtsri` OEA pages unrecovered, with explicit appendix/shared-format authority retained |
| Xenon VMX128 | Unsupported; public paper/patent formats do not supply a complete shipped opcode map; no profile or policy change to reverse engineering |
| SPU | Declared decoder/encoder inventory and587 independent pairs complete; sample/alias oracle limits remain; no execution evidence |
| Linux native identification | Conservative process-visible POWER4–10 auxv mapping; masked/conflicting/unknown data returns UNKNOWN, and guests never inherit physical-host identity |
| Other native detection | FreeBSD was booted but remains UNKNOWN because compatibility identity is ambiguous; AIX/Darwin are preparation only. Bare metal, classic/console/embedded/SoC/APU, ambiguous970, POWER, A2/QPX and VLE remain unsupported |
| Exact independent assembly | Job32: 43,891 exact + four PNOP equivalence-only + 62 unverified = 43,957 pairs; strict completeness remains FAIL. Signed LSP comparisons and all 36 dssall pairs now have exact witnesses. QPX retains exact LLVM10 witnesses; ten unsupported LSP alias spellings remain a separate limitation |
| Execution/numerical | Finite numerical and privileged QEMU campaigns below; known failures remain. Physical silicon and universal numerical/system conformance remain untested |
| Windows | AMD64 MinGW builds and Wine11 execution/package evidence; native Microsoft Windows and PE32 remain untested |

The development ledger retains 31 original-gap subitem dispositions, all 46
profile inventories, exact manual editions/pages and failed acquisition
attempts. Missing evidence means not obtained, not proved nonexistent.
New sources or implementations require a new reviewed change and validation.

## Execution and additional validation limits

These retained campaigns describe exact models and states, not universal
hardware or numerical conformance. QEMU11.1.2 job19 has 178 templates,
1,497 cases and 2,994 producer-stream executions: 1,479 passing cases and
18 known `fres` failures. The held ISA3.0C signed-half table contradicts its
general infinity rule; a table defect is an inference, not an official erratum.
The original failures and their edition qualification remain recorded.

The new POWER10/ISA3.1C job24 campaign has 416 templates, 832 cases and
1,664 executions: 768 passing cases and **64 known numerical failures**
(32 each BE64/LE64). For zero with ZE0, QEMU returns signed half instead of
signed infinity/FPRF. Enabled-exception cases retain 256 SIGFPE snapshots;
FE-disabled delivery is unsupported. MPFR supplies 192 scalar templates,
384 passing cases/768 executions; it does not define estimate/DFP/SIMD rules.
Dolphin passes 20 reciprocal helper inputs only, without instruction/state
or silicon credit. RPCS3 PPU/SPU attempts are unsupported, with zero executed
instructions. These sets overlap and must not be summed as coverage totals.

Job25 actually booted privileged QEMU guests: 18 boots, 33 model/cases,
**26 passing + seven KNOWN failing**, and 132 executions (104 pass/28 fail).
GNU/xxasm agree on 116 assembled regions; 110 execute. POWER10 LE64 SF1/radix
passes eight cases; ppce500 BE32 e500v2/e500mc/e5500/e6500 has 25 cases,
18 pass/seven fail. Failures are four model-specific trap SRR1 errors,
e6500 cache geometry and DCBZ32 readback, and e500mc L1CFG0 geometry.
Conformance mode still fails. e5500 geometry remains observational; SF0,
HV, SMP/coherence and full interrupt behavior remain untested. The original
39 other profiles plus the two Job 30 exact cores give 41 currently untested
profiles for this privileged execution campaign.

Job26 Linux uses real kernels: 12 boots (11 pass/one unsupported pre-main
LE64 VSX-masked startup), 17 actual auxv observations (five POWER10 positives,
12 UNKNOWN), separately 680 injected cases and 51 additional errno checks.
BE32/BE64/LE64 processes and compatibility/masked negatives were exercised.
Full-guest POWER10 LE64 ASan+UBSan and standalone UBSan each pass the real
collector and 40 fixtures; the old user-mode timeout remains historical.
LeakSanitizer stays disabled (`detect_leaks=0`). Three actual FreeBSD15.1
PPC64LE boots give 21 interface queries and three correct UNKNOWN results;
compatibility identity is insufficient for safe positive mapping.

Wine11 runs AMD64 PE suites and installed C/C++/DLL/CLI variants. It is
Windows-compatible evidence, not native Microsoft Windows validation.
Native Windows, PE32, AIX/Darwin target runs, Linux LE32, FreeBSD BE and all
physical PPC/console/A2/QPX/476 execution remain untested. Native bundles are
local preparation only; no account, upload, submission or physical action
was performed. Source-blocked POWER6/SPE2.1/Xenon and SPR scopes remain open.

Job 30 closes the optional `XXASM_ENABLE_M68K=OFF` 27-constant build defect
and both missing M68K samples, with exact independent GNU witnesses. It also
closes the 96 MIPS audit-sampling dispositions and the MIPS16 slow-case gap
through explicit family contexts and xxasm fixes. No `tools/data/mips/`
files change. These finite regression closures do not establish exhaustive
M68K/MIPS semantics or hardware execution.

## Job 30 encoding evidence

The fresh full inventory has **43,853 exact independent assembly pairs,
40 ignored-field equivalences and 64 unverified pairs = 43,957**.
Strict assembly completeness remains **FAIL / exit 1**. All original 58
unverified pairs remain; the six additions are four DNH pairs on the two
new cores and two signed LSP comparisons for which the vendor assembler
clears the required signedness bit. Of 1,154 new pairs, **1,148 are exact**.
No decoder result or canonical-alias witness is promoted to assembly of an
unsupported source spelling. All 89,560 oracle outcomes, including primary
rejections and wrong bytes, are retained in the development evidence.

The catalog passes **527,484 exact four-style round trips**, with zero gaps,
mismatches or missing samples. Persistent compiled tests include 1,148 new
independently assembled vectors alongside the existing 41,211 oracle vectors.
The strict decoder matrices cover all 117 contexts, with zero unexplained
differences. Counts below are **same / manual-backed KNOWN**:

| Oracle | Normal4: 175,828 samples | Expanded32: 1,406,624 samples |
| --- | ---: | ---: |
| GNU 2.47.50.20261021 | 168,952 / 6,876 | 1,353,888 / 52,736 |
| LLVM 21.1.8 | 156,816 / 19,012 | 1,253,941 / 152,683 |
| Capstone 5.0.7 | 132,058 / 43,770 | 1,051,423 / 355,201 |

The untouched pinned vendor GNU2.28 contributes 682 exact LSP/MPU witnesses
and two classified wrong-byte outcomes; its broad selector does not establish
hardware availability. Its 55 erroneous reserved-source acceptances and ten
unsupported alias spellings remain explicit limitations. No new physical,
numerical, privileged execution or native Windows evidence is claimed.
