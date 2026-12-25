# xxasm changelog

## 0.9.0 — 2026-11-29

Unpublished release candidate; version remains 0.9.0. Pairs with cdisasm 12.21.0.

- Complete the A0–A6 IA-64 static/manual audit with cdisasm: 123 formats,
  2,812 recipes, 485 aliases, all 129 ledger items complete and zero pending.
  Full-scope static/manual acceptance passes. W1's complete external byte-witness
  gate still lacks 625 catalog specimens; all 641 alias specimens now have exact
  support, while two GNU MLX source spellings remain unsupported.
- Add GNU-compatible alloc/.regstk source-frame declarations, inN/locN/outN
  and indexed .rotr/.rotf/.rotp names, with optional strict/off frame policies.
  Source declarations are lexical; no runtime CFM or control-flow state is inferred.
- Use cdisasm's dependency analysis in automatic packing. Insert stops for
  modeled hazards, 42 mandatory trailing-stop forms and three leading-group
  forms, including dependencies on generated padding. Preserve explicit bytes
  and expose warnings via per-call callbacks or --ia64-dependency-error.
  Assembly is not a dependency-free certificate.
- Check serialization: place the stops a written `srlz.d`/`srlz.i` needs and
  report every other open requirement as a warning (an error with the option
  above). xxasm never inserts a serialization instruction.
  `xxasm_diagnostic` grew by a `semantics` member inside the unpublished 0.9.0
  line; it tells a serialization requirement from a stop-fixable conflict.
- Treat a label as a join: predicate and index-register knowledge from above
  the label is not used below it. Inside a braced bundle only a label on slot
  0 is a join.
- Analyze each emitted bundle once through cdisasm's incremental session API,
  and use constants loaded with `movl`/`adds`/`addl` and the `alloc` frame to
  prove or exclude index, region, UNAT-bit and rotating-register overlaps.
  A 10,000-line automatic source assembles in about 3 seconds.
- Fix `brp` with a branch-register name in automatic mode ("layout changed
  during final emission"): a name such as `b1` is a label only when the source
  declares it. End the group at `br.ia`, which is taken unconditionally.
- Open, not decided in this release: whether xxasm may insert `srlz`
  instructions, and whether it gets directives that restate predicate
  relations or register values after a label (GNU has `.pred.rel` and
  `.reg.val`). Not checked, because the manuals do not settle them: the
  CR[GPTA] register number, CPUID, CR[LID] write-after-write, the CR[EOI]/
  CR[IVR] rows without a second instruction class and implementation-specific
  RSE state.
- Use checked shared alias expansion: generic break/nop/hint stays imm21 in
  MLX, unsigned decrement aliases reject zero, and cmp4 source notation retains
  its 2^32 endpoint. Share reviewed PSR/predicate/native-facility checks and keep
  existing form identities and canonical encodings stable.
- Enforce shared IA-64 AR/CR/unit/base-update restrictions and operand-sensitive
  IIB0/1 availability, including checked nop.i/break.i MLX aliases.
- Consume the corrected signed ParmAry1St element-index recipe in both VB modes;
  xxbyte also hardens import/pointer checks and complete UTF16 member rendering.
- Add IA-64 assembly over all 2,812 public cdisasm recipes and 485 aliases:
  explicit bundles, deterministic automatic packing, predicates, completers,
  MLX long forms, labels, exact selectors and typed verification of every slot.
  `XXASM_ENABLE_IA64` defaults ON; six names expose five profiles. Written stops
  are preserved; automatic mode adds boundaries for modeled hazards and required
  placement. Instructions are never reordered. Native availability
  follows the reviewed metadata; optional facilities and runtime-state limits
  remain explicit. See docs/ia64.md.
- Add optional `vb5pcode` and `vb6pcode` raw-procedure assembly through public
  xxbyte recipes and typed decode-back, including full variable-length lists,
  procedure-relative labels, opcode selectors and exact float/UI1 bit syntax.
  `XXASM_USE_VBPCODE` automatically disables when compatible xxbyte is absent;
  published builds do not require the unpublished xxbyte project.
- The VB catalog has 2,296 exact mode/slot round trips and 1,607 canonical
  name/mode cases. These are shared-decoder checks; real-procedure evidence remains open. VB5/VB6 intrinsic event
  tables now have separate runtime-backed provenance and reproducible generation.
  Fix decimal double rounding with exact integer midpoint comparisons; add
  rational-oracle boundary tests and allocator failure injection.
  V0–V33 operand review covers all 2,296 mappings / 1,519 handler entries, with
  zero pending or undecidable mappings, explicitly under V33's runtime-frame
  safety assumption. Fixed reviewed fixtures cover 1,980 mappings / 7,920 vectors;
  40 variable mappings retain separate proofs. See docs/vbpcode.md.
- Add 29 retro profiles across MOS65XX, Intel/Z80/SM83/eZ80 and M680X,
  with 6,900 public forms and 21,855 profile/form/state tuples. Preserve
  existing CPU/form identities and previously supported profile decoding.
- The base `6502` and `z80` profiles include their supported undocumented opcodes by default.
  Their 105 NMOS and 1,076 Z80 additions are community-documented, not
  manufacturer-documented, with named references and two independent oracle
  lineages. Six Z80 ED cells and six repeated/ED-prefix chains remain excluded;
  two indexed-CB candidate entries are covered dispatch transitions.
- Remove the `6502-undoc`, `6510` and `z80-undoc` selections. Select `6502`
  or `z80` directly. All profiles default to allowing supported undocumented
  opcodes. Use `--no-undocumented`, `.undocumented off` or
  `XXASM_FLAG_NO_UNDOCUMENTED` to disable the switchable encodings.
- R6 adds `65ce02`, `huc6280`, enhanced `hd6309`, `ez80` and `ez80-adl`.
  Support Z/base-page/word-relative forms, seven-byte block transfers,
  enhanced Motorola registers/indexing/TFM and explicit eZ80 16/24-bit modes
  with legal per-instruction width suffixes. HD6309 enhancements and HuC6280
  non-one-hot TAM/TMA masks are community-documented, not manufacturer-documented.
- Preserve explicit 65816/65802 E/M/X declarations, Intel or Zilog syntax on
  8080/8085, fixed family byte order, relative-address rules, BRK signatures
  (HuC6280 uses one byte), and exact opcode/postbyte selectors. Every encoder
  candidate is verified through the public catalog and typed decode-back.
- All 21,855 intended tuples have exact internal round trips: 393,194 byte
  comparisons with zero gaps or mismatches. External evidence remains separate.
  The earlier 9,703 documented tuples have 9,657 mnemonic witnesses plus 46
  raw-directive/two-decoder witnesses; R6 adds 490 MOS and 436 HD6309 nominal
  mnemonic witnesses. Its 4,598 distinct eZ80 mode/forms have 4,578 mnemonic
  witnesses plus 20 raw-directive/two-decoder witnesses.
- Raw-directive witnesses require retained mnemonic attempts, exact bytes
  emitted by an independent assembler, and two independent decoder lineages
  agreeing with the source and cdisasm on class, length and applicable operands.
  They receive no mnemonic-assembly credit and cannot replace catalog coverage.
- Retain explicit limits: 4510/45GS02, CPU12 factory TMP2/TMP3 controls and
  HCS12X/XGATE are unsupported; nonzero ignored 65CE02 AUG payloads lack exact
  external mnemonic witnesses; six HD6309 Capstone computed-PCR-target results
  remain nonexact. eZ80 includes the qualified F91 instruction set and a finite
  prefix grammar. Encoding checks make no execution, timing or peripheral claim.
- Add installed family components, static/shared and disabled-backend package
  checks, CXAsm processor/help integration and exact-byte CLI coverage. Runtime
  has no manual or oracle dependency. Existing PPC/SPU qualifications remain;
  retained PPC evidence is 43,891 exact, four equivalence-only and 62 unverified
  pairs.

## 0.8.0 — 2026-11-28

- Release exact MPC5777M `e200z425bn3` and `e200z710n3` profiles with
  cdisasm 12.20.0: 678 LSP forms, ten manual LSP aliases, 32 scalar-EFP bindings,
  three MPU operations and 151 SPR records. Both cores use 32-bit VLE with
  BE instruction storage; data byte order remains independent. Existing
  profile contracts and public IDs are preserved.
- The shared catalog has 2,961 forms, 1,522 aliases, 46 profiles, 3,492 SPR
  records and 43,957 intended pairs in 117 configurations. Of 1,154 new
  pairs, 1,148 have exact independent witnesses. SPU remains a separate
  199-form architecture with 587 independently assembled pairs.
- Retain 43,853 exact assembly pairs, 40 ignored-field equivalences and
  64 unverified pairs. Strict completeness remains FAIL: all original 58
  gaps survive, with four new DNH and two signed-LSP-compare pairs. Vendor
  wrong-byte results, 55 permissive reserved-source acceptances and ten
  rejected LSP alias spellings remain classified separately.
- Close the optional M68K-disabled build defect, both missing M68K catalog
  samples, 96 MIPS audit dispositions and the MIPS16 RESTORE slow-case gap.
  Preserve typed PPC decode-back, M68K/ColdFire behavior and all other
  architecture regressions.
- Publish the current exact-core scope and remaining-source ledger.
  Numerical failures (18 historical plus 64 POWER10), seven privileged
  emulator failures and untested physical/native-Windows platforms remain
  explicit; encoding validation does not establish execution conformance.

## 0.7.0 — 2026-11-27

- Release the original-A2 additions with cdisasm 12.19.0: zero-immediate `attn`,
  eight external-PID transfers and distinct XO371 `mftb`, plus QPX-owned
  AXUCR0 selector 976 read/write aliases. Preserve all prior IDs and profiles.
  Totals: 2,246 forms, 1,493 aliases, 44 profiles, 3,341 SPR records and
  42,803 intended pairs; all 80 added pairs have exact external witnesses.
- Preserve typed public-form encoding and fix provisional forward-symbol TBR
  selection without bypassing final validation. SPU remains 199 forms and
  587 independently assembled pairs in a separate architecture.
- Add pinned Ghidra evidence for 18 original `ehpriv` tuples; retain actual
  LLVM10 QPX assembly. PPC strict completeness remains FAIL: 42,705 exact,
  40 equivalence-only and 58 unverified. No decoder match substitutes for it.
- Reconcile finite numerical, privileged-QEMU and native-collector evidence.
  Preserve 18 historical and 64 POWER10 numerical failures, seven privileged
  model/case failures, FreeBSD UNKNOWN and the unsupported masked guest.
  No physical PPC or native Microsoft Windows execution is claimed.
- Refresh installed scope documents, CXAsm integration, Linux/MinGW/Wine
  publisher validation and native-Windows preparation; refresh retained MIPS
  evidence only after the final source freeze.

## 0.6.0 — 2026-11-24

- Release the cdisasm 12.18.0 PPC inventory: 2,245 forms, 1,491 aliases,
  44 profiles and 3,340 finite SPR records. Add explicit POWER/POWER2,
  403GCX and 460EX/EXr/GT profiles, source-backed server/embedded controls
  and original-A2 watch aliases, preserving identities and decode-back.
- Add the separate SPU encoder: 199 forms, 31 aliases, three profiles and
  28 channel names; IBM/GNU register syntax, channels, local-label fixups,
  endian-independent BE instructions and reversible single-instruction aliases.
  All 587 intended pairs and 2,348 pair/styles have exact independent witnesses.
- Publish installed PPC/SPU coverage and final scope qualifications. PPC
  assembly completeness remains a failing result: 42,607 exact pairs,
  40 equivalence-only and 76 unverified. QPX has actual LLVM10 assembly.
  Full PPC catalog regression has 512,676 exact round trips; strict GNU,
  LLVM and Capstone decoding has zero unexplained outcomes.
- Retain bounded QEMU execution evidence separately: 1,497 case pairs,
  1,479 passing expectations and 18 known fres signed-zero numerical failures.
  No physical-hardware, privileged-system or complete numerical claim.
- Integrate immutable SPU configuration, installed component/variant checks,
  CXAsm profile/help/smoke coverage and native/MinGW publisher builds.

## 0.5.0 — 2026-11-23

- **PowerPC gap-round release:** 1,995 forms, 442 reversible aliases and 40
  explicit profiles, adding 324 forms, 392 aliases and ten profiles while
  preserving earlier form IDs and CPU ordinals. Encoding still uses cdisasm's
  public descriptors with mandatory typed decode-back verification.
- Complete the declared modern/server additions: 29 masked prefixed MMA
  forms, paired-VSR and prefixed scalar-VSX transfers, POWER10 vector/DFP
  additions, POWER6 paired-FPR transfers, 970 segment bridges, atomics,
  cache/system controls, BH hints, reversible PNOP suffixes and SPR aliases.
- Add `e500mc`, `e5500`, `e6500`, `476`, `e200z0`, `e200z0h`, `e200z3`,
  `e200z4`, `e200z6` and `e200z7`, with per-core facility and mode checks.
  Add nine VLE SCI8 immediate families, e200 context/system and EFPU2 forms,
  e500v2 full-GPR64 conversions, e6500 VMX additions, A2 ERAT/system forms
  and QPX logical aliases. VLE instructions retain BE halfword storage.
- Retained validation: 491,844 exact catalog round trips across 40,987
  form/profile/mode/endian/encoding pairs; 40,451 exact independent assembly
  vectors and 472 independent typed-QPX decoder vectors. Three strict
  disassembly matrices each check 163,948 cases with zero unexplained outcomes.
  External assembly evidence covers 40,963 pairs, including 40 documented
  ignored-field equivalences. Strict assembly generation still rejects the
  24 independently unverified pairs: 18 nonzero `ehpriv` operations, three
  `e_dnh` and three `se_dnh`. No completeness requirement is waived.
- Publish the reduced remaining-gap inventory in `docs/ppc_coverage.md`,
  including primary-manual, implementation-specific SPR and oracle limits;
  named profiles describe their enumerated encoding scope.

## 0.4.0 — 2026-11-22

- **PowerPC backend** (`XXASM_ENABLE_PPC`, default ON): 30 explicit profiles
  cover classic 32-bit, original AltiVec/VMX, paired singles, scalar 64-bit
  and server-generation subsets through POWER10, PPC4xx/Book-E/SPE, VLE and
  A2/QPX. The encoder consumes cdisasm's 1,671 public forms and 50 aliases,
  accepting only candidates whose typed operands, controls and targets
  decode back exactly. Profile names denote the documented inventory,
  with modern/server, VLE and A2 gaps retained explicitly.
- GNU-style named/bare registers, CR-bit expressions, `@l`/`@h`/`@ha`, `.`,
  PPC `#` comments, endian/facility directives and four-byte `.word`.
  `li`/`lis`/`la` and prefixed `pli`/`pla` remain single instructions;
  branch alignment/ranges and prefixed 64-byte boundaries are checked.
  No external relocations or implicit long-branch sequences are added.
- Explicit VLE mode (`processor vle`, `.vle on|off`, `XXASM_FLAG_PPC_VLE`)
  emits mixed 16/32-bit BE instruction storage independently of data byte
  order. QPX retains its own register class and incompatible dialect gates.
- Retained verification: 366,444 exact catalog round trips across all
  30,537 form/profile/mode/endian pairs; 30,033 exact independently assembled
  vectors plus 472 QPX vectors checked by an independent typed Capstone
  decoder. The 61,546 primary and 308 secondary oracle attempts have zero
  unexplained outcomes; 32 additional `dssall` cases use documented
  ignored-bit equivalence. See `docs/ppc_coverage.md` for classifications
  and the distinction between assembly and decoder evidence.

## 0.3.0 — 2026-11-22

- **Motorola 68000 family** (`XXASM_ENABLE_M68K`): 68000/68008/68010/68020/
  68030/68040/68060 (plus LC/EC variants) and CPU32, with the 68881/68882
  FPU, the 68030/68040/68060 MMU instructions and the 68851 additions
  (`fpu on` / `pmmu on`, or `m68020+fpu`). No catalog of its own: the
  encoder fills cdisasm's M68K form table and accepts only words cdisasm
  decodes back to the same instruction and operand values.
- Motorola syntax (`move.l (8,a0),d1`, `8(a0,d1.w)`, `([bd,a0,d1.l*4],od)`,
  `d0-d7/a0-a6`, `d1{5:8}`, `$hex`, `%binary`, `@octal`, `*`), GNU `%`
  registers, `dc.b/w/l`, `ds.b/w/l`, `even`, `*` comment lines; data is
  big-endian. Branch sizes (`.s/.w/.l`), abs.W/abs.L and brief/full
  extension formats are chosen automatically (grow-only layout); exact
  mnemonics win over `adda`/`cmpa`/`addq` shortcuts. FPU immediates accept
  float literals (`#1.5`) or `$hex` bit patterns.
- **ColdFire** on the same backend: ISA_A (with/without divide), ISA_A+,
  ISA_B (with/without USP), ISA_C, CFV4E and MCF part names; `mac on`,
  `emac on`, `fpu on` add the units. MAC/EMAC syntax `mac.w d1.u,d2.l<<,
  (a0)&,d3,acc1` (GNU `%d1u` and separate `<<` accepted), ColdFire movec
  registers, long-only indexes. Checked against GNU as 2.47 (8,190
  byte-identical vectors, `tools/generate_m68k_cf_tests.py`,
  `docs/m68k_coldfire_coverage.md`) and by the catalog audit on eight
  ColdFire profiles.
- Oracles: 1,245 llvm-mc 21 vectors (`tools/generate_m68k_tests.py`,
  `docs/m68k_coverage.md`, llvm-mc defects listed there) and a catalog
  audit that round-trips every cdisasm M68K form under seven CPU profiles
  (`xxasm_m68k_catalog_audit`).
- GNU `.long`/`.int` are 4 bytes on every target (they were 2 on x86);
  `.align` takes bytes on M68K and x86.

## 0.2.0 — 2026-11-21

- **MIPS backend** (`XXASM_ENABLE_MIPS`): MIPS I–V, MIPS32/64 R1–R6, microMIPS,
  MIPS16e and nanoMIPS through a catalog of encoding forms solved against
  cdisasm (every emitted word is decoded and printed back before it is
  accepted). Vendor families (Octeon, Loongson, R5900, Allegrex, …) and the
  `family` / `nofamily` directives.
- GNU `as` compatibility for MIPS: `.byte/.half/.word/.dword/.ascii/.asciiz/
  .space/.align/.p2align/.balign/.org`, `.set` (`noat`, `at`, `reorder`,
  `noreorder`, `micromips`, `mips16`, `arch=`, `mipsN`; other options are
  accepted without effect), `.set sym, value` / `.equ` / `sym = value`, `#`
  comments, section and symbol directives accepted and ignored, named CP0 and
  hardware registers, `save`/`restore` lists, Octeon `sync` aliases.
- MIPS macros that use `$at`: `blt/bge/bgt/ble` (+ unsigned, register or
  immediate; compares with zero become `bltz`-style branches),
  `ulw/usw/uld/usd/ulh/ulhu/ush`, `li.s`/`li.d`, loads and stores with offsets
  beyond 16 bits or a bare address. `.set noat` rejects them.
- `.set reorder` fills delay slots with `nop` (microMIPS short-delay forms take
  `nop16`); xxasm never moves instructions.
- MIPS16 `li` with small negative values becomes `li` + `neg`.
- Solver robustness: forms whose operand spelling depends on other fields
  (MT `mttr`/`mftr`, R5900 VU suffixes, MIPS16 `save`/`restore` lists) are
  re-seeded from a word printed in the source's shape; R5900 VU dest masks
  missing from the catalog are derived (`vabs.xyw`); `(vi2)z` operands parse;
  an exact operand count is preferred over omitted trailing zeros.
  Seeded catalog entries were re-derived from several words each
  (`xxasm_mips_catalog_tests --refresh-discovered`).
- Oracles: 1927 llvm-mc vectors, 5018 GNU binutils `.d` vectors, and a catalog
  audit that round-trips every decodable form under 41 CPU profiles
  (`xxasm_mips_catalog_audit`: 0 gaps, 0 mismatches;
  `xxasm_mips_catalog_robustness`, label `slow`, with another operand stream).
- `XXASM_VERSION_STRING` and `XXASM_VERSION_MAJOR/MINOR/PATCH` in
  `xxasm_config.h`; `xxasm_version_string()` returns the CMake project version.

## 0.1.0

- x86/x64/x86-16, ARM/Thumb and ARM64 flat-binary assembler (renamed from
  xcasm).
