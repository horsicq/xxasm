# JavaScriptCore bytecode

Processor `jsc` (`XXASM_PROCESSOR_JSC(248)` = 0x8000D0F8, `-p jsc`)
assembles the instruction stream of a JavaScriptCore (WebKit) unlinked
code block: the bytes JSC keeps in its `JSInstructionStream` and writes
into its bytecode cache. It needs an xxbyte built with the JSC family;
CMake option `XXASM_USE_JSC` (default ON, automatically off when no
JSC-enabled xxbyte is available), `xxasm_has_jsc()` at run time.

**Facts and their source.** Mode 248 is the `:Bytecode` section of
WebKit's `Source/JavaScriptCore/bytecode/BytecodeList.rb` at the tag
`webkitgtk-2.48.5` (196 opcodes), imported into
`xxbyte/tools/jsc/bytecodes_248.txt`. Opcode numbers are positions in
that section (it has `preserve_order`). WebKit (BSD) was read for facts
only. No `jsc` binary was run, so there is no oracle: the encoding rules
below come from WebKit's bytecode format, and the tests are built from
them.

The opcode table, operand names and operand kinds come from xxbyte
(`xxbyte_jsc_opcode_from_name`); every instruction is decoded again with
xxbyte before it is emitted, and each operand must decode to the value
written.

## Encoding

| Width | Layout | Size |
|---|---|---|
| narrow | opcode (1 byte), 1-byte operand slots | `length` |
| wide16 | `op_wide16`, opcode (2 bytes), 2-byte slots | `1 + 2 * length` |
| wide32 | `op_wide32`, opcode (4 bytes), 4-byte slots | `1 + 4 * length` |

`length` counts the opcode and the operands; an opcode with metadata has
a trailing `metadataID` operand. Slots are little-endian.

- **VirtualRegister**: narrow -128..-1 locals, 0..15 header/arguments,
  16..127 constants 0..111; wide16 the same with constants from 64;
  wide32 the register offset itself, constants at 0x40000000 + index.
  `loc<n>` is offset -1 - n; 0..4 `callerFrame`, `returnPC`,
  `codeBlock`, `callee`, `argumentCountIncludingThis`; 5 `this`;
  5 + n `arg<n>`.
- **BoundLabel**: signed offset from the instruction's first byte (the
  prefix, if any). 0 marks an out-of-line jump (the real offset is in
  the code block's out-of-line jump target table).
- **int**: signed slot. **unsigned**, **bool** and every other WebKit
  type (ECMAMode, GetPutInfo, ResolveType, OperandTypes, IndexingType,
  ...): unsigned slot.

## Syntax

What xxbyte prints, one instruction per line:

    enter
    get_by_id dst:loc5, base:arg1, property:0, valueProfile:2, metadataID:3
    jfalse condition:loc6, targetLabel:12(->40)
    mov.wide16 dst:loc200, src:const0

- Operands are positional and all are required, `metadataID` last. A
  `name:` prefix is optional; when it is written it must be the operand's
  argument name.
- A mnemonic without a suffix takes the narrowest width that holds every
  operand (`mov loc200, const0` is wide16); `.wide16` / `.wide32` force
  the width. `op_mov` is accepted for `mov`. JSC's own dumper writes the
  wide forms as `*mov` / `**mov`; xxasm does not accept that (a leading
  `*` starts a comment line).
- Opcodes with more than 8 slots (iterator_open, iterator_next,
  call_direct_eval) are written with all of them; xxbyte keeps the slots
  past the seventh in one BYTES operand and `xxbyte_jsc_operand` reads
  them.
- Switches (`switch_imm`, `switch_char`, `switch_string`) have only
  `tableIndex` and `scrutinee`: the case and default offsets are in the
  code block's jump tables, not in the stream.
- Registers: `loc<n>`, `this`, `arg<n>` (n >= 1), `const<n>`, and the
  header names above.
- Jumps: `N` (offset), `N(->T)` as printed (T must be the instruction's
  address + N; not checked for N = 0), or `->EXPR` with a target address
  or label (`loop: loop_hint` ... `jmp ->loop`). `->EXPR` may not give
  offset 0, the out-of-line marker; write `0` for that.
- int: signed decimal or `0x` hex; unsigned: decimal or `0x` hex up to
  0xFFFFFFFF; bool: `true`, `false` or a number.

Instructions are emitted back to back with no alignment (`op_nop`
padding, which JSC inserts on targets that need aligned wide32
operands, is written explicitly as `nop`).

## Tests

`tests/test_jsc.c` (`xxasm_jsc_roundtrip`): every opcode (194, without
the two prefixes) in the narrow, wide16 and wide32 forms with 12 operand
patterns each is decoded, printed and assembled back to the same bytes;
30,000 random byte streams are round-tripped the same way at 4 offsets
each; fixed vectors cover width selection, operand names, labels and
opcodes with more than 8 slots, and 19 inputs are rejected.

## Limits

- One mode (webkitgtk-2.48.5). Other WebKit versions number and shape
  opcodes differently; import their BytecodeList.rb as a new mode.
- Enumerated operands (ResolveType, GetPutInfo, ECMAMode, OperandTypes,
  IndexingType, DebugHookType ...) print as numbers: BytecodeList.rb
  names their types, not their values. Constants print as `const<n>`
  without their values.
- No container: the bytecode cache file layout is not read or written.
