# MOS 6502, 65C02, 65C816, 65CE02 and HuC6280 assembly

The MOS65XX backend uses cdisasm's public form catalog as its only encoding
catalog. Every encoded instruction is decoded at the same address, profile and
E/M/X declaration, and its typed operands are checked before emission.

Processors are `6502`, `65c02` (common CMOS baseline), `r65c02`, `w65c02s`
(alias `65c02-wdc`), `65816` (aliases `65c816`, `w65c816s`) and `65802` (alias `65c802`).
Names are case insensitive. 65802 has 24-bit logical addresses and a 16-bit
external bus. In `xxasm`, `6502` accepts all 256 NMOS opcodes by default.
Use `.undocumented off` in assembly or set `XXASM_FLAG_NO_UNDOCUMENTED` in the API
to restrict assembly to the 151 manufacturer-documented opcodes. Use
`.undocumented on` or `XXASM_FLAG_UNDOCUMENTED` to enable the other 105 opcodes
explicitly. A `processor` directive restores the invocation’s undocumented
opcode setting. Within the MOS family, only the NMOS `6502` catalog contains
these instructions. `65ce02` and `huc6280` provide the CSG and Hudson
instruction sets, with 16-bit logical addresses.

Instructions and data are little endian. `endian` overrides and BIG_ENDIAN
options are rejected. Mode16 describes classic logical code addresses; mode24
is used by 65816/65802. Mode0 selects that profile default. API callers may use
`XXASM_FLAG_MOS65XX_NATIVE`, `XXASM_FLAG_MOS65XX_M16` and
`XXASM_FLAG_MOS65XX_X16`. The width bits require native state. Other processors
reject these flags. Selecting any processor resets them.

```asm
processor 65816
.native
.a16
.i8
lda #$1234
ldx #$12
.emulation
lda #$34
```

These declarations emit no instructions and do not track REP, SEP, PLP, RTI or
XCE. `.emulation` resets both widths to eight bits; `.native` preserves declared
widths. State resets on every layout/emission pass and processor selection.
REP/SEP, BRK/COP/WDM signatures and MVN/MVP bank operands always remain bytes.
MVN/MVP syntax is `source,destination`, while their bytes store destination
before source. `brk` emits `00 00`; `brk #$12` preserves its signature.

Use `$hex`, `%binary`, `0xhex`, character literals and ordinary expressions.
`*` and bare `$` mean the current instruction address; `$$` is the initial
origin. `<expr` and `>expr` extract the low and high byte in immediate expressions.
Multiplication keeps its usual meaning between operands. Semicolons
start comments; `#` denotes immediates. `.db`/`.byte` emit bytes, `.dw`/`.word`
emit little-endian words. `.org` remains a single initial origin declaration.

`z:`, `a:` and `f:` force encoded direct-page, absolute16 and long24 operands:
`lda z:$12`, `lda a:$12`, `lda f:$123456`. They reject values outside the field.
On 65816/65802, a plain small memory value uses absolute16 because the runtime
DP/DBR is unknown; a direct-page offset must be explicit, and long memory uses `f:` even with
`encoding longest`. Addressing syntax
such as `[$12],y` itself selects the appropriate indirect recipe. On classic
6502/65C02, `encoding shortest`/`encoding longest` control direct/absolute choice.
Forward labels are resolved through the normal multipass layout.

Exact cdisasm output uses address qualifiers and `.opXX` for duplicate NOP,
JAM, ANC and SBC encodings. For example, `nop.op02 #$12` and `nop.op5c #$1234` preserve ignored
payload bytes. The selector is validated against the mnemonic, operands and
processor; it cannot emit arbitrary bytes or enable another profile's opcode.
Readable NOP payload syntax without a selector chooses a canonical matching
opcode, using the shortest/longest policy; bare `nop` remains canonical `EA`.
Only exact formatting promises identical bytes.

Relative targets wrap inside a 16-bit program bank. 65816/65802 cross-bank
branches and instructions straddling a program-bank boundary are rejected in
flat output. Long address operands retain their explicit bank. This is an
encoding contract, not CPU execution validation.

`XXASM_ENABLE_MOS65XX` defaults ON. `xxasm_has_mos65xx()` reports the built
capability. Installed packages expose component `mos65xx` and interface target
`xxasm::xxasm_mos65xx`; enabled builds require cdisasm's matching public API.

The 105 undocumented NMOS forms follow groepaz, *NMOS 6510 Unintended Opcodes - No
More Secrets*, v1.0 (24 December 2025), pp3-4 and the individual definitions
pp7-64. They are community-documented, not manufacturer-documented. The
canonical spelling uses `slo`, `rla`, `sre`, `rra`, `sax`, `lax`, `dcp`, `isc`,
`anc`, `alr`, `arr`, `axs`, `sha`, `shx`, `shy`, `tas`, `las`, `ane`, `jam`
and `nop`, plus duplicate `sbc`. Unambiguous reference spellings are accepted,
including `kil`, `xaa`, `ahx`, `lxa`, `sbx`, `asr`, `isb`, `ins`, `shs`,
`anc2` and `sbc2`. Ambiguous `xas` and `a11` are omitted. `sax #$12` is an
alias of `axs #$12`; `axs $12` aliases memory `sax $12`.

```asm
processor 6502
slo ($12,x)
ane #$34
lxa #$56
sha ($78),y
jam.opf2
anc.op2b #$12
sbc.opeb #$34
nop.opfc a:$1234,x
```

The 12 JAM/KIL encodings stop the processor until reset. ANE/XAA, immediate
LAX/LXA, SHA/AHX, SHX, SHY and TAS have chip-, bus- or execution-dependent
behavior described in the reference; encoding support makes no promise about
execution. Instability is documented here and does not alter emitted bytes.
The public catalog marks all 105 added forms with
`CDISASM_MOS65XX_FLAG_UNDOCUMENTED`. NMOS memory NOP forms preserve their real
addressing recipes; WDC reserved NOP payload conventions remain unchanged.

All 4,101 advertised profile/state/opcode tuples have exact round trips.
The 105 new cells have independent da65 and MAME instruction-decoding witnesses,
covering class, length, addressing recipe and operands. 64tass and ca65 each
assemble 70 cells exactly and canonicalize 35 duplicate opcodes; those35 receive
no exact mnemonic-assembly credit. The 151 inherited documented cells retain
their existing independent witnesses. Capstone5.0.7 lacks NMOS undocumented
support and receives no witness credit. The undocumented-opcode campaign
covers the 105 additional cells. Source URLs, editions, hashes,
per-tuple witness kinds and narrowly bounded oracle differences are retained in
the development evidence.


65CE02 exposes all 256 opcode cells, including Z-register instructions,
word branches, stack-vector indexing, PHW, ASW/ROW, INW/DEW and AUG. Its B
register relocates the base page, so an unqualified small memory address
uses absolute addressing; `z:` explicitly identifies the encoded page offset.
No effective address is inferred from unknown B, Z or stack state. Word
branches use the third instruction byte (PC+2) as their base, per the CSG
datasheet p6. `.op13` and the corresponding opcode selectors preserve long
branches even when the target would fit the short encoding. AUG's three
ignored bytes remain an explicit 24-bit immediate.

```asm
processor 65ce02
ldz #$12
lda (z:$34),z
lda ($56,s),y
phw #$1234
bpl.op13 *
aug #$123456
```

HuC6280 has 234 documented opcode cells, including the Rockwell bit
operations, five seven-byte block transfers, TST, TAM/TMA, ST0/ST1/ST2,
CSL/CSH and SET. The remaining 22 cells are rejected. Transfer operands
are `source,destination,length` with three little-endian 16-bit fields;
a zero length retains the encoded value zero. Memory addresses remain
logical; no physical address is invented from unknown MPR registers.
HuC6280 BRK is one byte as specified by Hudson S8-30, despite pushing PC+2.
Other MOS profiles retain their existing two-byte BRK signature convention.

```asm
processor huc6280
st0 #$12
tst #$34,z:$56
tst #$12,a:$3456,x
tii $1234,$5678,$9abc
tam #$41
tma #$01
bsr *
```

The Hudson manual's TAMi/TMAi forms describe single MPR selections. Other
raw mask values follow the pce-devel *HuC6280 Instruction Set* technical
wiki snapshot of 2026-11-29: these controls are **community-documented, not
manufacturer-documented**. All 256 mask bytes for each instruction are
independently checked with ASL and MAME. TMA with multiple bits set has
undefined execution behavior; support preserves its encoding only. The
4510 and 45GS02 remain separate, unsupported processors because their MAP,
EOM and further addressing extensions require their own source and oracle
campaigns.
