# Move bytecode

`src/xxasm_move.c` assembles Move bytecode (the instructions of compiled
Move modules and scripts, binary format versions 1 to 5) from the text that
xxbyte prints for `XXBYTE_FAMILY_MOVE`. That text is the `Debug` form of the
`Bytecode` enum of the Diem/Move `move-binary-format` crate
(`mv-binary-format` 0.3.2 on crates.io, Apache-2.0), so a decoded,
printed instruction assembles back to the same bytes.

The backend needs an xxbyte built with Move (`XXBYTE_USE_MOVE`); it is
enabled by `XXASM_USE_MOVE` (default ON when such an xxbyte is available).
`xxasm_has_move()` reports it at run time.

## Processors

| Name | Id | Binary version |
|---|---|---|
| `move` | `XXASM_PROCESSOR_MOVE(5)` = 0x80018005 | 5 (Aptos, Sui, Diem) |
| `movev1` .. `movev5` | 0x80018001 .. 0x80018005 | 1 .. 5 |

The version matters for one thing only: the vector bytecodes `VecPack` ..
`VecSwap` (0x40..0x47) exist from version 4 on. The address width (16, 20
or 32 bytes) and the container kind are xxbyte listing options; they do not
change the instruction encoding. Aptos and Sui use the same encoding as
Diem up to version 5; their later versions (Aptos v6+, Sui's own) are not
covered.

## Syntax

One bytecode per line; names are case-insensitive; `;` starts a comment.

```
LdU8(5)                    ; 31 05
LdU64(18446744073709551615)
LdU128(0xffffffffffffffffffffffffffffffff)
BrTrue(3)                  ; branch to instruction 3 of the code unit
CopyLoc(2)                 ; locals 0..255
Call(1)  Pack(0)  LdConst(7)  VecLen(2)       ; indices 0..65535
MutBorrowField(FieldHandleIndex(3))           ; or MutBorrowField(3)
ImmBorrowGlobalGeneric(StructDefInstantiationIndex(0))
VecPack(2, 3)              ; signature index, u64 element count
Ret
```

* Indices are written as ULEB128 in canonical form (no redundant trailing
  zero groups), as the crate's deserializer requires.
* Branch operands are instruction numbers inside the code unit, not byte
  addresses, so labels (byte addresses) do not apply; any expression that
  gives the number works.
* An index, local or count may be an expression (`Call(n + 1)`); LdU64 and
  LdU128 take literals (decimal or `0x`), LdU128 up to 2^128 - 1.
* The wrapper that xxbyte prints around some indices (`FieldHandleIndex`,
  `FieldInstantiationIndex`, `StructDefinitionIndex`,
  `StructDefInstantiationIndex`) is optional; another wrapper is an error.
* A leading `i:` (the instruction numbers of an `xxbyte_disasm_file`
  listing, `    0: LdU8(1)`) is skipped, so the code lines of a listing
  assemble unchanged.

Every encoded bytecode is decoded again with xxbyte (same size, opcode and
operand values) before it is emitted.

## Tests

`tests/test_move.c` (`xxasm_move_tests`):

* every one of the 71 bytecodes in every version that has it, with operand
  values at the encoding edges (all 256 u8 values and locals, indices around
  the ULEB128 group boundaries, u64/u128 edges): decode, print, assemble,
  same bytes (11,723 round trips);
* 4,000 random code units of up to 64 bytecodes, assembled from their
  printed form, plain and with `i:` numbers;
* the code lines of a hand-built module's `xxbyte_disasm_file` listing;
* spellings, expressions and rejected input (version gating, out-of-range
  values, wrong wrappers, missing or extra operands).

The instruction text itself is checked against the crate by xxbyte's
`tools/move/move_diff.py` (see `xxbyte/tools/move/README.md`).
