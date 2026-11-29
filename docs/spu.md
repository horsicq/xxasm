# SPU flat-binary assembly — xxasm 0.8.0

SPU is a separate architecture from PowerPC, using the public cdisasm SPU
form, alias, profile and channel tables. xxasm constructs each instruction
from those recipes, decodes it again with the same profile and address, and
checks its typed operands, controls and exact encoding before accepting it.
There is no second SPU opcode catalog or external assembler dependency.

## Profiles and availability

| Processor | Instruction inventory | Channel vocabulary |
| --- | --- | --- |
| `spu` | Required ISA 1.0, 194 forms | Architectural SPU names |
| `cell-spu` | Required ISA 1.0, 194 forms | SPU and Cell MFC names |
| `spu12-dp` | Required ISA 1.0 plus five optional ISA 1.2 forms, 199 total | Architectural SPU names |

The optional operations are `dfceq`, `dfcmeq`, `dfcgt`, `dfcmgt` and `dftsv`.
The explicit ISA profile does not claim that every shipped Cell revision
implements them. All profiles use mode 0 or 32 for addressing; the 128-bit
register width does not imply 128-bit addressing. There are 587 intended
form/profile pairs, with stable form identities 0 through 198 and three
separate SPU CPU IDs. SPU uses no PPC profile bits.

`XXASM_ENABLE_SPU=ON` is the build default and configures sibling cdisasm with
`USE_ARCH_SPU=ON`. An external dependency must supply its enabled public
form/alias/channel API; configuration fails with a specific error otherwise.
`xxasm_has_spu()` reports the linked library's availability. The installed
`XXASM_ENABLE_SPU` macro is immutable: a contradictory consumer definition is
a compile error. A disabled backend returns a source/API error without bytes.
Installed CMake consumers may require `COMPONENTS spu` and link
`xxasm::xxasm_spu`; it shares the ordinary physical `xxasm::xxasm` library.

The encoder does not require cdisasm formatting. A formatting-disabled
cdisasm dependency is supported when other selected xxasm backends also
support it (the MIPS encoder requires formatting). Published runtime builds
need no tests, general tools, Python, downloaded manuals or oracle programs.
The install fingerprint rejects incompatible feature/linkage overlays.

## Source syntax

```asm
processor cell-spu
org 0x100
start:
    il $3,42
    a $4,$3,$3
    wrch MFC_Cmd,$4
    br done
1:
    ai $3,$3,-1
    brnz $3,1b
done:
    bi $LR
```

Registers accept IBM/GNU `$0` through `$127`, ABI aliases `$LR`/`$SP` for
registers 0/1, and bare numeric indices in register positions. Numeric channel
operands accept 0 through 127 or `$chN`; numeric SPR selectors accept `$spN`.
Channel names are profile- and direction-aware. MFC names require `cell-spu`;
a numeric channel preserves its encoded value without asserting that a
particular implementation supplies that channel.

The `dpcompare on/off` and `mfc on/off` directives restrict facilities present
in the selected profile. `on` cannot add an unavailable facility. The optional
five operations therefore require `spu12-dp`; an MFC name requires `cell-spu`.
Processor selection restores the selected profile's defaults.

Named labels, forward references, numeric local labels with `1f`/`1b`, symbol
expressions and the `.` location counter are supported. Use at most one label
per source line; a label may precede an instruction or processor directive.
Duplicate `.set` definitions are rejected under the common symbol policy.
Unresolved symbols,
object relocations and external-linker expressions fail. `value@h` and
`value@l` resolve the upper and lower 16-bit fragments locally, including
forward symbols and parenthesized expressions; signed 16-bit operands retain
the selected fragment bits. `@ha` is not an SPU modifier and is rejected.
Immediate width,
signedness, scaling, register limits, reserved controls and branch alignment
are checked before output. Aliases emit one instruction. In particular,
`nop N` preserves N as the false-dependency target register; it is not GNU's
instruction repetition syntax. `nop 0` and bare `nop` each emit four bytes.

`;` remains an end-of-line comment, and `#` also starts a comment in SPU
source. Semicolon-separated GNU statement lists are not accepted. These
rules are specific to this flat-binary source language and preserve other
architectures' syntax.

## Instructions, addresses and data

SPU instruction storage is always four-byte big-endian. Named processors
select big-endian data by default. `endian little` and `endian big` select
**data** byte order; they never swap instructions. Direct API callers use
`XXASM_FLAG_BIG_ENDIAN` for big-endian data and clear it for little-endian
data. No little-endian SPU instruction mode or PPC VLE flag is accepted.
`.word`, `.long`, `.int` and `.4byte` emit four-byte data in the selected data
order; instruction checking does not reinterpret data as opcodes.

Branch and hint fields retain their signed/scaled raw displacements. Relative
`. + offset` / `. - offset` expressions allow exact reconstruction at local
store wrap boundaries; an explicit relative displacement outside its encoded
range is rejected. Absolute target expressions may wrap through the local
store mask. The default local-store mask is `0x3ffff` (256 KiB),
matching ordinary cdisasm SPU decoding; generic SPU ISA does not mandate that
size. Address computation and alignment are separate from encoded-field
legality. The encoder does not insert instructions, synthesize distant
branches or provide an ELF linker.

## Evidence and finite scope

The single catalog is manually transcribed from IBM SPU ISA v1.2
(2007-01-27), Assembly Language Specification v1.6 (2007-09-03), ABI v1.8 and
CBE Architecture v1.01. It reconciles every Table A-1 entry and accounts for
199 forms, 31 alias recipes and 28 named channels. Generated runtime tables
are published under cdisasm `src/spu/generated/`; manuals and development
validation reports are not distributed with the libraries.

The independent assembler/decoder is unmodified GNU binutils 2.45.1
`spu-elf`. GNU's STOPD source order differs from the manual-field RA/RB/RC
order used here. Some ignored-field or undefined-effect spellings cannot be
reproduced exactly by GNU, including nonzero NOP false targets and the
nonzero-RA HBRP extension. Such rejected/canonicalized samples remain narrow,
manual-cited KNOWN outcomes and receive no exact-byte credit. Every declared
form/profile still requires an exact independent assembly witness. LLVM 21
and Capstone 5 have no validated SPU backend; they remain PPC oracles.

Encoding checks, independent assembly, independent decoding and execution
are separate evidence. These libraries do not execute SPU instructions and
make no SPU numerical, emulator or physical-hardware certification claim.


## Release evidence counts

| Normal4 evidence | Count |
| --- | ---: |
| Samples / internal exact four-style round trips | 2,348 / 9,392 |
| GNU decode same / manual-classified KNOWN / unexplained | 2,253 / 95 / 0 |
| Primary assembly exact / rejected / unequal bytes | 9,200 / 144 / 48 |
| Exact-byte outcomes with classified warning (subset of exact) | 288 |
| Actual STOPD reordered secondary exact | 12 |
| Alias exact / known rejected sources | 360 / 12 |
| Exact form/profile witnesses / exact pair/style witnesses | 587 / 2,348 |
| Equivalence-only pairs / unverified pairs / missing samples | 0 / 0 / 0 |

Earlier expanded32 evidence has18,784 samples,75,136 internal round trips,
18,225 same/559KNOWN decodes,73,008 exact/1,432 rejected/696 unequal primary
assemblies,324 exact STOPD secondaries and the same complete pair/style
coverage. GNU STOPD uses RC,RA,RB source order while the manual-field API
uses RA,RB,RC. The explicit nonzero-RA HBRP alias extension and certain
ignored-field/undefined-effect samples remain narrow oracle limitations.
Rejected or changed-byte attempts receive no exact credit; every primary
and secondary outcome remains retained.

There is **no SPU execution, numerical or physical-hardware evidence**.
Independent assembly/decoding and internal round trips establish encoding
coverage only. SPU's complete declared pair coverage does not waive PPC's
64 unverified assembly pairs or any of its source/execution gaps.
