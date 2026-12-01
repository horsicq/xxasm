# Retro coverage — xxasm 0.9.0 / cdisasm 12.21.0

The public cdisasm catalog supplies production encoding recipes. Separate
source transcriptions supply the intended tuple sets. Tuples include CPU
profile, undocumented-opcode flags for 6502/Z80, E/M/X state for 65816/65802, and current 16/24-bit mode for
eZ80. The counts below are retained R6 catalog/oracle evidence for the
unpublished versions above. Tests establish encoding behavior, not execution,
timing or peripherals.

| Family | Profiles | Forms | Intended tuples | Exact byte round trips |
| --- | ---: | ---: | ---: | ---: |
| MOS65XX | 8 | 516 | 4,101 | 57,414 |
| Intel/Z80/SM83/eZ80 | 8 | 5,014 | 14,120 | 140,168 |
| M680X | 13 | 1,370 | 3,634 | 195,612 |
| Total | 29 | 6,900 | 21,855 | 393,194 |

Every intended tuple is sampled and every form is reached. Internal gaps and
mismatches are zero. The eZ80 contribution is 64,372 exact byte round trips
plus 64,372 readable semantic round trips; it is not 128,744 exact-byte tests.
Readable semantic round trips total 326,589; canonicalizations and external
witnesses are counted separately.

Independent validation labels exact mnemonic output `mnemonic_exact`. If
mnemonic attempts cannot emit an alias exactly, retain those attempts and
require an independent assembler to emit the exact bytes through a raw-data
directive, plus two independent decoder lineages agreeing with the source
and cdisasm on instruction class, length and applicable operands. This
`raw_directive_two_decoders` evidence closes 40 earlier WDC NOP tuples, six
earlier Z80 ED aliases and 20 distinct eZ80 mode/forms. It receives no
mnemonic-assembly credit and cannot replace an implemented form, typed
decode-back or an internal exact round trip. GNU as/objdump count as one
lineage, as do ca65/da65; all original rejections and canonicalizations remain.

MOS profiles are `6502`, `65c02`, `r65c02`, `w65c02s`, `65816`, `65802`,
`65ce02` and `huc6280`. The `6502` profile enables its undocumented NMOS opcodes by default. The earlier documented
profiles retain 3,315 exact mnemonic witnesses and 40 WDC reserved-NOP tuples
witnessed by independent raw-data assembly plus two decoders. All 105 NMOS
additions use groepaz, "NMOS 6510 Unintended Opcodes - No More Secrets" v1.0
(2025) and two independent oracle lineages. They are **community-documented,
not manufacturer-documented**, including unstable encodings and JAM/KIL.
All 256 NMOS cells are covered. The 35 duplicate additions without exact
mnemonic output retain two exact decoder witnesses, without mnemonic credit.

65CE02 covers all 256 cells; HuC6280 covers 234 cells and rejects 22 holes.
All 490 new opcode/profile tuples have an exact external mnemonic witness.
CSG word branches use PC+2. HuC6280 BRK is one byte. Unknown base-page and
mapper registers never imply known physical addresses. All 512 TAM/TMA raw
mask controls agree with ASL and MAME; non-one-hot controls are
**community-documented, not manufacturer-documented** and multi-bit TMA has
undefined execution semantics. Zero-payload AUG has an ASL mnemonic witness;
nonzero ignored AUG payloads have internal exact round trips and MAME decoding,
without exact external mnemonic assembly credit. 4510/45GS02 are excluded:
MAP/EOM and their later addressing/control extensions need a separate source
inventory and oracle campaign. See [MOS syntax and state](mos65xx.md).

The earlier Intel/Z80 profiles retain 4,924 tuples and 1,832 forms. Their 3,150
documented tuples have 3,144 mnemonic and six ED63/ED6B raw-data/two-decoder
witnesses. The optional Z80 opcodes follow Young/Wilmans, "The Undocumented Z80 Documented"
v0.93 (2012), with two independent lineages for 1,076 added cells. These are
**community-documented, not manufacturer-documented**. The R2 candidate domain
also includes two covered indexed-CB transitions, six excluded prefix chains
and six ED cells lacking two agreeing witnesses: 5D/6D/7D disagree on RETN
versus RETI, while 77/7F/FE lack a second NOP witness. The six prefix chains
are DD/FD before DD/FD/ED. These exclusions remain; finite single ignored
DD/FD prefixes are available on `z80` with its default undocumented-opcode setting.

`ez80` and `ez80-adl` add 3,182 forms from 883 opcode cells and 1,416 legal
width-prefix variants. Both profiles accept either declared mode, producing
9,196 profile/mode/form tuples. The independent oracle denominator is 4,598
distinct mode/forms: 4,578 exact mnemonic witnesses plus 20 separately
classified raw-data witnesses decoded by GNU objdump and z88dk. GNU tools
count as one lineage. All canonicalized/rejected assembler attempts remain
recorded. UM0077 controls suffix legality; mixed-width immediate JP forms are
excluded even where an oracle accepts them. The profile includes the manual's
F91-specific LD I,HL / LD HL,I instructions. MBASE-dependent logical targets
are explicit; the API does not invent MBASE. Earlier derivatives are not
guaranteed to implement the F91 transfers. Repeated mode/index prefixes
remain excluded. UM0077 rev14 Table12 establishes 49h; its conflicting 59h
prose is corrected by a retained indexed rev15 revision-history receipt.
A complete rev15 PDF was not recovered. See [Z80 syntax](z80.md).

M680X now has 13 profiles, including enhanced `hd6309`. All 3,634 nominal
tuples have mnemonic witnesses: 3,632 ASL, one GNU HC11 TEST and one HSW12 HC12
WAVR. HD6309 has 436 legal opcode cells in a 768-cell page inventory. Its
additional facts are **community-documented, not manufacturer-documented**,
from Burke's Second Edition and Simpson/DeKok's 1994 reference. Hitachi's
manufacturer datasheet establishes compatibility only. Enhanced encodings
apply in emulation and native execution modes.

The enhanced-control audit checks 5,888 candidates: 4,445 legal and 1,443
invalid. ASL and MAME, or Capstone and MAME, give 4,439 exact two-lineage
results. Six ignored-register PCR aliases retain a Capstone computed-target
bug; both decoders agree on instruction class, length, operand form and raw
displacement. Those six source-adjudicated field limitations are not exact
typed matches. Sixteen ASL canonicalizations receive no exact-byte credit.
CPU12 factory TMP2/TMP3 controls, HCS12X and XGATE remain excluded. TEST needs
hardware test mode and WAVR is an interrupted-WAV resume entry. See
[Motorola syntax and direct-page context](m680x.md).

Strict campaigns retain original outputs and narrow source-cited KNOWN
results, fail unexplained differences, and verify source/tool/runtime pins.
Capstone 5.0.7 covers MOS/M680X; it has no eZ80,65CE02 or HuC6280 mode.
External text decoders do not expose every typed field. Manuals, tests and
oracle tools remain unpublished; no GPL/proprietary oracle tables are copied
into MIT implementation sources. The SM83 manual's historical confidentiality
marking and unverified release status remain recorded in the research cache.
