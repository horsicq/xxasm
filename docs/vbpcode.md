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

The runtime handler and VB5 intrinsic event audit is still incomplete. Catalog
round trips establish shared-decoder consistency, not independent runtime proof.
No runtime execution or real compiler-produced procedure coverage is claimed.
