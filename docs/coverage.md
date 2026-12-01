# Coverage evidence

The generated tables account for the pinned cdisasm reference inventory.
That is distinct from proving every legal combination of registers,
immediates, addressing modes, processor features, and encoding selectors.
The audit samples those operand domains and keeps missing reference sources,
formatter defects, rejected assembly, and semantic differences separate.

## x86

The 2026-10-08 final forced-catalog audits passed under both shortest and
longest policies: 63,418 attempts and 60,850 structured semantic comparisons
per policy, with no rejected assembly, invalid output, semantic mismatch,
or operand-verification gap. Both runs exercised 10,715 exact descriptors.
Separate predicate-source checks verified the 279 descriptors for which the
public decoder exposes zero or another IFORM identity. These sources are
constructed from reference encoding predicates, independently of the encoder.

| Descriptor evidence | Count |
| --- | ---: |
| Exact descriptor predicates and exact public IFORM identity exercised | 10,715 |
| Exact predicates, public IFORM identity absent; structured semantic roundtrip passed | 254 |
| Exact predicates, alternate public IFORM identity; structured semantic roundtrip passed | 25 |
| No admissible public-reference source observed | 0 |
| Total pinned descriptors | 10,994 |

These rows are disjoint and account for all 10,994 descriptors. The last three
previously unobserved records, 1124, 1127, and 1129, are the `0F 1E` NOP forms
`66 0F 1E C0`, `F2 0F 1E C0`, and `0F 1E C0`. A native decoder guard incorrectly
required F3 for the entire opcode. The correction preserves F3 for the allocated
ENDBR/RDSSP instructions and lets the other prefixes reach the P6 NOP path.
All three now pass independent descriptor construction and both policy audits.

Intel documents these encodings as reserved opcodes with NOP behavior and normal
ModR/M/prefix decoding in [SDM Volume 3B, section 24.15](https://cdrdv2-public.intel.com/850979/253669-087-sdm-vol-3b.pdf#page=426).
AMD also marks the `0F 1E` slot as NOP, with F3 selecting RDSSP, in [AMD64 APM
Volume 3, revision 3.36, Table A-4, page 518](https://www.scs.stanford.edu/~zyedidia/docs/x86/amd-manual-v3.pdf#page=560).
Their reserved status still matters: [Intel's opcode-map guidance](https://cdrdv2-public.intel.com/874247/334569-090-sdm-vol-2d.pdf#page=158)
advises software not to depend on reserved-NOP encodings. The audit establishes
the pinned reference behavior, not a promise about future allocations.

The IFORM inventory has 9,001 entries. The public decoder exposed 8,824 exact
identities, all of which passed both final policy audits.
Of the remaining 177 identities, 169 have predicate-valid sources for which
the native decoder reports IFORM zero, and eight map to another public IFORM.
Their source semantics were checked separately. Those checks do not establish
the missing numeric identities. The full corpus includes varied registers,
immediates, memory addresses, and alternate encodings. Four additional native
reference patterns cover LOADALL286, LOADALL, VMGEXIT, and AMD PREFETCH using
their legal processor profiles.

The harness also supports longest encodings and forced catalog dispatch.
Forced dispatch is useful because the compact baseline encoder can otherwise
handle common instructions before the extra catalog encoder is reached.
The final reports are `catalog-x86-final-shortest.tsv` and
`catalog-x86-final-longest.tsv`. Their bounded retries are
`catalog-x86-final-descriptors.tsv` and
`catalog-x86-final-descriptors-longest.tsv`; the aggregate identity
classification is `catalog-x86-final-inventory.json`.

## ARM, Thumb, and AArch64

The pinned canonical inventory has 6,569 forms. The native extension inventory
adds 35 mask/value patterns, including Apple instructions and HINTE, with
their processor profiles retained. The generated named system-register table
contains 1,512 names, with independent MRS/MSR access permissions.

The final v6 audit sampled 87,101 cases with eight canonical/native samples.
It reported zero semantic mismatches and zero invalid outputs. The remaining
reference and operand-verification limits are retained rather than counted as
successful coverage:

| Evidence | Count |
| --- | ---: |
| Canonical identities observed | 6,033 / 6,569 |
| Canonical identities with an assembled semantic or opaque roundtrip | 5,319 |
| Native extension patterns exercised successfully | 35 / 35 |
| Structured semantic comparisons | 60,209 |
| Opaque text comparisons | 1,369 |
| Canonical recipe source attempts / completed roundtrips / rejected sources | 4,822 / 4,423 / 2 |
| Raw native formatter sources rejected by assembly | 10,193 |
| Reference formatter failures | 3,656 |
| Output operand-verification gaps | 398 |
| Reference illegal/unpredictable source words excluded | 7,572 |
| Misaligned reference source contexts excluded | 5 |
| Explicit reference scale annotations | 42 |

The 1,250 identities without a completed roundtrip comprise 536 for which no
admissible reference form was observed and 714 observed identities without a
completed check. The two rejected canonical spellings are an unaligned
`LDG #-1` offset and `SETE [xzr]!`, whose memory base is invalid. Canonical
recipe text can also omit mandatory datatypes, group endpoints, PSR selectors,
or architectural immediate transforms. Table presence is therefore distinct
from a verified source and operand roundtrip.

An independent LLVM 21.1.6 check classified all 9,110 distinct remaining raw
native reject spellings, not just the first per form. LLVM rejected 9,087;
its only 23 accepted spellings were 21 FMOV and two FCPY hexadecimal FP bit
patterns that it rendered uniformly as `#2.00000000`, losing the original
negative floating values. Their canonical decimal spellings already pass the
semantic audit. LLVM acceptance alone would have hidden that difference.
These results do not prove that every rejected spelling is architecturally
invalid, or that every legal operand variation is supported.

The final unit suite also passes 365 independently generated LLVM AArch64
exact-byte cases retained in `tests/extra_arm_llvm.inc`. A freshly linked final
API probe independently matched all 365 again; its
`llvm365_comparison_final.tsv` SHA-256 is
`4b0fe22cd084e983512e6b99f4f5b4a2af7fc8a7d370ef4c0169bac2cc10fdc6`.
An additional 25
Thumb register-offset load spellings matched LLVM bytes through the current
library; the comparison is retained as `llvm_thumb25_comparison.tsv` in the
independent audit workspace.

The LDPSW annotation recovers `SignExtend(imm7) * 4` only for its three pair
addressing patterns. Each correction records the raw instruction word,
raw-recipe FNV-1a hash, and corrected source. Independent LLVM bytes confirm
the affected examples:

| Source | Little-endian bytes |
| --- | --- |
| `ldpsw x3,x17,[x4],#-60` | `83 C4 F8 68` |
| `ldpsw x19,x14,[x18,#-12]` | `53 BA 7E 69` |
| `ldpsw x4,x15,[x0,#40]!` | `04 3C C5 69` |
| `ldpsw x14,x3,[x8,#12]!` | `0E 8D C1 69` |

Non-AL A32 HLT/BKPT/HVC words are constrained-unpredictable according to the
[Arm A32/T32 instruction manual](https://documentation-service.arm.com/static/66054b941bc22b03bca913ed),
BKPT page 67, HLT page 126, and HVC page 128. The same manual defines
writeback as `P == 0 || W == 1` for A32 LDR literal (page 164) and LDRB
literal (page 172), and marks that PC writeback unpredictable. These inputs
are excluded from ordinary legal source evidence. The MOV/DUPM comparison retains the exact destination
register and datatype and compares the resulting replicated bits; the
[Arm SVE reference](https://documentation-service.arm.com/static/67e40f3398aa3c3b6eea6a85)
documents MOV as a DUPM alias.

The final reports are `catalog-arm-v6.tsv`, `catalog-arm-v6.log`,
`catalog-arm-v6-groups.json`, and `catalog-arm-v6-llvm-all-gaps.tsv`/`.json`.
The LLVM manifest retains the report SHA-256, compiler version, and complete
feature commands. Earlier v4/v5 reports preserve the defects that led to
independent LLVM regression vectors and fixes, including LD1RO offset scaling,
SUNPK/UUNPK groups, PKHTB ASR #32, Thumb register-offset layout, predicate-pair
wrap, MOVT ZT0, and LUTI4 operand variations.

The audit keeps the following evidence boundaries:

- A public structured-operand comparison provides stronger evidence than an
  opaque formatter-text roundtrip. Opaque text checks are counted separately.
- Canonical recipe text can omit architectural transforms, mandatory types,
  group scaling, or flag/writeback syntax. A retry through that text does not
  by itself establish that the input has the original instruction semantics.
- Reference instructions marked illegal/unpredictable are excluded from
  assembler coverage evidence. Exact-form validation without usable operands
  is a verification gap, not a semantic pass or an invalid output.
- Native formatter omissions and explicitly annotated canonical retries are
  retained in the reports. Invalid SME group spellings and unaligned scaled
  offsets do not become supported instructions merely because a raw recipe
  once printed them.

## Reproducing the audit

The runtime remains pure C. Python is used only to regenerate developer audit
data. LLVM was used for independent expected-byte regression vectors; no
external assembler is called by the library or CLI.

```powershell
python tools/generate_catalog_tests.py
cmake -S . -B build-msvc -DXXASM_BUILD_CATALOG_TESTS=ON
cmake --build build-msvc --config Release --target xxasm_catalog_tests

build-msvc/Release/xxasm_catalog_tests.exe --x86 --mutations 4 --x86-samples 4 --report build-msvc/catalog-x86.tsv --allow-gaps
build-msvc/Release/xxasm_catalog_tests.exe --x86 --longest --force-catalog --report build-msvc/catalog-x86-forced-longest.tsv --allow-gaps
build-msvc/Release/xxasm_catalog_tests.exe --arm --mutations 4 --arm-samples 8 --native-samples 8 --report build-msvc/catalog-arm.tsv --allow-gaps

build-msvc/Release/xxasm_catalog_tests.exe --x86 --retry-descriptors build-msvc/catalog-x86.tsv --report build-msvc/catalog-x86-descriptors.tsv
python tools/audit_catalog_inventory.py build-msvc/catalog-x86.tsv --identity-report build-msvc/catalog-x86-descriptors.tsv --output build-msvc/catalog-x86-inventory.json
python tools/audit_arm_report.py build-msvc/catalog-arm.tsv --output build-msvc/catalog-arm-groups.json
python tools/classify_arm_gaps.py build-msvc/catalog-arm.tsv --output build-msvc/catalog-arm-llvm-gaps.tsv --work-dir build-msvc/llvm-arm-gaps
python tools/classify_arm_gaps.py build-msvc/catalog-arm.tsv --all-sources --output build-msvc/catalog-arm-llvm-all-gaps.tsv --work-dir build-msvc/llvm-arm-all-gaps
```

The LLVM classifier checks the first rejected native source for each form and
records the independent assembler's bytes or diagnostic. LLVM acceptance
identifies a source to investigate; it does not establish CPU-policy legality,
equivalent operands, or every source variation. LLVM rejection is likewise
kept separate from an architectural-invalid classification. `--all-sources`
checks each distinct mode, form, and assembly spelling; both the original and
LLVM-rendered source are retained to expose lossy numeric interpretations.

`tests/catalog_generated.json` records input and output SHA-256 hashes.
Regenerating the current 19,358 seed corpus twice produced the same output
hash, `68daf99d4ac73b4862a18d2ca12bab872982eaea015df88f71795a7f97d406e8`.
The system-register generator has its own source/version/license manifest
in `src/xxasm_arm_extra_sysregs.json`. Encoder manifests and third-party
notices are installed with the package.

Static extra-opcode ON and OFF packages and the shared-library consumer were
checked separately. The final static-ON and shared suites each passed 1,646
checks; the extra-opcode-OFF suite passed 543. Installed headers describe the compiled numeric
`XXASM_USE_EXTRA_OPCODES` value; a conflicting consumer definition fails to
compile. Consumers exercise xxfclib memory I/O and confirm that AVX assembly
is present with extras ON and rejected with extras OFF.
Shared CLI checks also cover Thumb and extra ARM64 examples and exact
register-offset Thumb load bytes `C0 56 00 5E`.

## MIPS

MIPS coverage is measured against llvm-mc 21 rather than by a forced-catalog
audit; see [mips_coverage.md](mips_coverage.md). Every emitted MIPS word is
decoded and printed by cdisasm and must reproduce the requested operands, so a
form either encodes exactly or reports an error. The llvm-mc comparison checks
that cdisasm's interpretation agrees with an independent assembler.

## Retro 8/16-bit families

Unpublished version 0.9.0 includes 29 MOS65XX, Intel/Z80/SM83/eZ80 and M680X
profiles: 6,900 forms and 21,855 mode/state tuples. The retained R6 catalog
audits pass 393,194 exact byte round trips with zero internal gaps/mismatches.
The NMOS 6502 and Z80 profiles enable their undocumented opcodes by default.
R6 adds 65CE02, HuC6280, enhanced HD6309 and eZ80 modes. The undocumented opcodes, HD6309 enhancements
and non-one-hot HuC6280 TAM/TMA masks are community-documented, not
manufacturer-documented.

External evidence separates mnemonic output from raw-directive emission
confirmed by two independent decoder lineages against the source and
cdisasm. The latter closes the earlier 46 documented aliases and 20 distinct
eZ80 mode/forms while retaining unsuccessful mnemonic attempts; it earns no
mnemonic-assembly credit and does not replace internal catalog coverage. See
the [retro coverage inventory and limitations](retro_coverage.md) for the
remaining Z80 exclusions, AUG/PCR field limits, unsupported 4510/45GS02/CPU12
extensions, and family operand/state contracts.
