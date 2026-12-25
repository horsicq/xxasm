# xxasm

All nine assembler families are enabled by default. Set any of the CMake options
`XXASM_ENABLE_X86`, `XXASM_ENABLE_ARM`, `XXASM_ENABLE_MIPS`, `XXASM_ENABLE_M68K`,
`XXASM_ENABLE_PPC`, `XXASM_ENABLE_SPU`, `XXASM_ENABLE_MOS65XX`, `XXASM_ENABLE_Z80`,
or `XXASM_ENABLE_M680X` to `OFF` to omit that backend. The bundled cdisasm
uses the same selection. Run `xxasm --list-processors` to see the profiles in
your build. Assembly defaults to x86-32, then ARM A32, then the first enabled
profile in that list.


A C11 assembler and command-line tool for x86, ARM, MIPS, Motorola 68000,
ColdFire, PowerPC, SPU, MOS 6502, Z80, and Motorola 8/16-bit families. It outputs raw instruction bytes. Coverage varies
by CPU and operand form.

Unpublished version **0.9.0** uses cdisasm **12.21.0**. R6 adds CSG65CE02,
HuC6280, enhanced HD6309 and eZ80 in 16-bit/ADL24 modes. Every encoding uses
the public catalog and is checked by typed decoding. The optional NMOS 6502 and Z80 opcodes and the enhanced
HD6309 instructions are community-documented. The 29 retro profiles contain 6,900 public forms
and 21,855 mode/state tuples;
the retained R6 audits pass 393,194 exact byte round trips with zero internal
gaps or mismatches. See [retro coverage and limitations](docs/retro_coverage.md).
Existing PPC/SPU scope is preserved. Retained PPC evidence has 43,891 exact
pairs, four equivalence-only pairs and 62 unverified pairs; strict completeness
remains failing. See [PPC coverage and remaining gaps](docs/ppc_coverage.md#final-remaining-gap-ledger).

Build with CMake and sibling checkouts of `xxfclib` and `cdisasm`.
Link `xxasm::xxasm` or run `xxasm examples/x86.asm -o example.bin --hex`.

See the [assembly guide](docs/ASSEMBLY.md) for syntax, build options, and the C API.
License: [MIT](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md).

MOS65XX support includes documented 6502, common 65C02, Rockwell R65C02, WDC
W65C02S, 65C816, 65C802, CSG65CE02 and HuC6280 profiles. See [MOS syntax and state](docs/mos65xx.md)
for explicit E/M/X declarations, address qualifiers, exact opcode selectors,
all 105 optional undocumented NMOS opcodes on `6502`, Z addressing and block transfers.
Non-one-hot HuC6280 TAM/TMA masks are also community-documented, not
manufacturer-documented. `XXASM_ENABLE_MOS65XX` defaults ON.

`XXASM_ENABLE_Z80` enables documented `z80`, `8080`, `8085`, `z180`, `hd64180`
and `sm83` (`gbz80`/`lr35902`) processors. These use fixed little-endian data and
16-bit code addresses. Zilog syntax is the default; `.syntax intel` explicitly
selects Intel mnemonics on 8080/8085 only. AF' is preserved as a register token.
The public cdisasm form catalog supplies all encoding recipes and each candidate
is verified by typed decoding. See [Z80 family syntax and coverage](docs/z80.md).
The default `z80` instruction set includes 1,076 independently witnessed community opcode cells;
six ED candidates and six repeated/ED-prefix chains remain excluded.
`ez80` defaults to 16-bit mode; `ez80-adl` defaults to 24-bit ADL mode.
`.adl 0/1` declares mode without emitting instructions; `.s/.l/.is/.il`
and combined suffixes select instruction widths. Existing profiles retain
their decoding. The eZ80 profiles include qualified F91 transfers and reject
source-illegal mixed-width immediate JP and repeated mode/index prefixes.

Every processor profile enables its supported undocumented opcodes by default.
Use `--no-undocumented` or set `XXASM_FLAG_NO_UNDOCUMENTED` to disable the
catalog's switchable encodings on x86, NMOS 6502 and Z80. Use `.undocumented off` or `.undocumented on` to override that choice in source. A new `processor`
directive restores the command-line or API setting. Each profile still
enforces its CPU and mode restrictions.

`XXASM_ENABLE_M680X` enables the distinct Motorola and Hitachi `6800`, `6801`,
`6803`, `hd6301`, `hd6303`, `6805`, `68hc05`, `68hc08`, `68hcs08`, `6809`,
`hd6309`, `68hc11` and `68hc12` profiles. Operands and data words use fixed big endian.
The 6809/HD6309 `.dp` declaration supplies explicit direct-page context; `.opXX` and
`.pbXX` selectors preserve exact opcode and control encodings. Every candidate
is checked by typed decoding. See [Motorola family syntax](docs/m680x.md).
HD6309 adds E/F/W/Q/V/MD/zero registers, enhanced indexed forms, TFM, bit
operations and divide/multiply instructions. These extensions are
community-documented, not manufacturer-documented.

Independent validation distinguishes exact mnemonic assembly from
`raw_directive_two_decoders` evidence: after retaining failed/canonicalized
mnemonic attempts, an independent assembler emits the exact bytes and two
independent decoder lineages confirm class, length and applicable operands
against the source and cdisasm. This closes the earlier 40 WDC NOP and six Z80
ED aliases, plus 20 distinct eZ80 mode/forms, without awarding mnemonic credit
or replacing internal catalog checks. The remaining AUG/PCR field limits,
excluded Z80 cells and unsupported 4510/45GS02/CPU12 extensions are detailed
in the coverage guide.

Optional Visual Basic 5/6 raw P-code assembly is available as `vb5pcode` and
`vb6pcode` when compatible xxbyte is present. See [VB P-code](docs/vbpcode.md)
for syntax, exact round trips, dependency behavior and current audit limits.

### IA-64 status

IA-64 assembly supports explicit bundles and automatic order-preserving packing,
all public cdisasm recipes, aliases, predicates, completers and MLX long forms.
Select `ia64`, `ia64-sdm23`, `itanium`, `itanium2`, `itanium9300` or `itanium9500`.
Write `;;` for explicit stops. Automatic mode inserts stops for modeled
hazards and mandatory boundaries; explicit/braced code preserves bytes and
reports dependency warnings, or errors with `--ia64-dependency-error`.
Missing or misplaced `srlz.d`/`srlz.i` serialization is reported as a warning;
xxasm never inserts a serialization instruction.
A label is a join: predicate and index-register knowledge is not carried
across it. Not checked: implementation-specific RSE state, register
values the source does not establish and the special cases the manuals leave
open. Successful assembly is not a
dependency-free certificate.
Two design decisions are open and not made in this release: whether xxasm may
insert `srlz` instructions (now it never does), and whether it gets directives
that restate predicate relations or register values after a label (GNU has
`.pred.rel` and `.reg.val`). Source frame/rotating declarations are supported;
`.framecheck strict` adds bounds checks against a declared frame.
Round A full-scope static/manual acceptance passes for all 123 formats, 2,812
recipes and 485 aliases, with zero pending ledger items. Native catalog checks
accept 12,515 profile/unit tuples and reject 2,180 unavailable combinations.
GNU source-to-byte assembly gives 2,314 exact / 2,939 catalog attempts and
639 exact / 641 alias attempts. W1 additionally decodes the emitted bytes with
GNU 2.40/2.47, yaxpeax-ia64, Ghidra-Rare and HP Ski: 2,314 catalog specimens
and all 641 alias specimens have complete exact external support. The final
catalog classes are 1,789 GNU exact, zero independent-only exact, 525
witness-disagreement/manual-resolved and 625 manual-only; aliases are 629 GNU
exact and 12 witness-disagreement/manual-resolved. There are zero unexplained
differences. The 625 manual-only entries and two GNU MLX source-spelling
rejections are separate limits; byte witnesses close both alias encoding gaps.
NaT, privilege, PSR/RSC faults and RSE spill/fill remain execution-only;
no IA-64 hardware execution is claimed.
See [IA-64 assembly](docs/ia64.md) for syntax and profile limitations.

VB decimal parsing uses exact midpoint comparisons with ties-to-even rounding.
VB5/VB6 intrinsic event tables are independently validated. Operand review covers all 2,296 mode/slot mappings and 1,519 handler entries
for the pinned VB5/VB6 DLLs after V0–V33, with zero pending or undecidable
mappings. V33
completion explicitly assumes that runtime-computed buffers do not overwrite
callee-saved register slots or return addresses unless derived from those slots;
this is a frame-safety assumption, not a proved memory-safety property.
See [VB evidence and limits](docs/vbpcode.md).
No compiler-produced real-procedure or runtime execution coverage is claimed.
