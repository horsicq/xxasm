# Visual Basic 5/6 P-code

Select `vb5pcode` or `vb6pcode`. Output is one raw procedure; no executable,
pool, object metadata, runtime stub or relocations are created. Origin must be
zero. Ordinary labels are procedure-relative and branches use uint16 offsets.
Undefined `loc_HHHH` names are numeric offsets; defined labels take precedence.
OnErrorGoto 0/FFFE/FFFF and Resume FFFE/FFFF require immediate numeric spelling.

```
processor vb6pcode
start: LargeBos 0
Branch end
LitVarUI1.opFE3D var_8C, bits16(0xABCD)
end: Branch start
```

Mnemonic and operand prefixes are case insensitive. Frame offsets use signed16
`var_8C` or `arg_8`; indices use `const_0012`, `imp_0012`, `vt_02F8`.
Floats accept decimal, inf, -inf, nan, and exact `bits32`/`bits64` text from
xxbyte. Currency uses checked scaled integer arithmetic, including INT64_MIN.
Lists accept all encoded sizes (up to 65539 bytes), without an eight-operand
limit. Named-argument lists use the formatter's trailing braces. Exact opcode
selectors must match the name, mode and operand recipe. Default text chooses
the shortest encoding, then lowest opcode. Every encoding is decoded through
xxbyte and checked against parsed typed fields, including all lazy list entries.
For byte-preserving round trips use xxbyte's exact formatter/listing option.

`XXASM_USE_VBPCODE` requests the backend. It is effectively disabled when no
compatible VB-enabled xxbyte is available; `xxasm_has_vbpcode()` and generated
`XXASM_USE_VBPCODE` report effective availability. An explicit OFF is honored.
Set `XXASM_XXBYTE_SOURCE_DIR` to select a source or to an empty path to prevent
sibling discovery. Parent targets and found packages are authoritative.
Published builds without xxbyte remain supported. Enabled installed builds
require xxbyte's local CMake package; xxbyte itself is not published.

The V0-V33 operand review covers all 2,296 mode/slot mappings and 1,519
handler entries for MSVBVM50 5.2.82.44 and MSVBVM60 6.0.98.2, with zero
pending or undecidable mappings. This is completion for those two pinned
runtime versions under the explicit contracts below; the R3 release rerun
retains that scope.

| Pinned runtime | Valid slots | Invalid slots | Reviewed handler entries | Canonical names |
| --- | ---: | ---: | ---: | ---: |
| VB5 | 1,138 | 393 | 750 | 794 |
| VB6 | 1,158 | 373 | 769 | 813 |

All 3,062 dispatch cells agree with the pinned runtime tables. V33 completion
explicitly assumes that runtime-computed buffers do not overwrite callee-saved
register slots or return addresses unless derived from those slots; this is a
frame-safety assumption, not a proved memory-safety property. The recorded ABI,
normal-return and procedure-frame contracts also remain part of the review.
VB5/VB6 intrinsic event tables are independently extracted from the same DLLs.
Catalog round trips establish shared-decoder consistency, separately from this
runtime-derived review. No runtime execution or real compiler-produced procedure
coverage is claimed.

Decimal floats use exact integer midpoint comparisons to round to nearest, ties
to even, independently of locale and host long-double precision. Raw bit syntax
remains the way to preserve NaN payloads. Decimal exponents beyond +/-5000 are
rejected; finite overflow is rejected and underflow rounds to signed zero.

Current coverage is 2,296 exact mode/slot round trips, 2,296 patterned-operand
cases and 1,607 canonical name/mode cases, including all 345 extra VB6 aliases.
The catalog test makes 15,453 assembly attempts: 14,593 accepted and 860 expected
rejections, with zero failures. These include 766 invalid opcode selectors and
20 VB6-only selector rejections in VB5. All 20 variable slots per mode (17 names,
seven recipes) are represented: 148 exact cases, 84 malformed/overflow rejection
checks and 148 truncated inputs. These overlapping test dimensions are not
additional independent opcode coverage. Owned fixed-layout fixtures supply
7,920 assembler invocations across 1,980 mappings; 40 variable mappings retain
separate reviewed proofs. Decoder fixed-layout fixtures additionally check
20,384 truncated prefixes. The robustness suite covers 131,584 one/two-byte
mode inputs, 2,000,000 deterministic random/mutated inputs and 1,948,565
successful prefix comparisons (seed `0x5B6C011`). These overlapping checks do
not provide another runtime-version or execution witness. Runtime review is
complete under the assumptions above.
Repeated no-operand cases are not distinct boundary inputs. ParmAry1St.opFC8F's
second operand is a signed 16-bit element index: for example,
`ParmAry1St.opFC8F arg_0, -1` encodes `FC 8F 00 00 FF FF` in both modes.
Negative encoded indices do not assert valid runtime array bounds. The encoder
consumes xxbyte's corrected public recipe. The pinned-runtime operand-coverage gate passes under the recorded assumption.
Shared-decoder agreement is still distinct from runtime-derived review; other
runtime versions, execution and compiler-produced samples remain unverified. VB5/VB6 have
464/481 intrinsic event slots and 595/630 named ordinal exports respectively.

Remaining limits are other runtime versions, an independent full P-code operand
oracle, compiler-produced samples and runtime execution. For container listings,
external typelib and private names need metadata; ASCII code-page presentation,
overlong compound names and the shared PE overlap policy retain their existing
limits. Ordinary STOP-based trimming is heuristic; exact listings preserve the
original procedure extent. These container limits do not restrict raw-procedure
assembly.
