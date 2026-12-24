# AngelScript bytecode

Processors `angelscript`, `angelscript-stripped`, `angelscript32` and
`angelscript64` (`XXASM_PROCESSOR_ANGELSCRIPT(mode)`, `-p angelscript`)
assemble AngelScript 2.39 bytecode, one instruction per line, in the form
xxbyte prints it. They need an xxbyte built with the ANGELSCRIPT family;
CMake option `XXASM_USE_ANGELSCRIPT` (default ON, automatically off when
no ANGELSCRIPT-enabled xxbyte is available), `xxasm_has_angelscript()` at
run time.

| Processor | xxbyte mode | Bytes |
|---|---|---|
| `angelscript` | `XXBYTE_ANGELSCRIPT_MODE_STREAM` (0x027) | saved-bytecode stream (`asIScriptModule::SaveByteCode`): the opcode byte, then every argument as an encoded integer |
| `angelscript-stripped` | `STREAM | STRIPPED` (0x427) | the same instructions (the flag matters only to file listings) |
| `angelscript32` | `XXBYTE_ANGELSCRIPT_MODE_MEM32` (0x127) | in-memory bytecode (`asIScriptFunction::GetByteCode`), little-endian dwords, 4-byte pointers |
| `angelscript64` | `XXBYTE_ANGELSCRIPT_MODE_MEM64` (0x227) | the same with 8-byte pointers |

Opcode names and argument layouts come from xxbyte
(`xxbyte_angelscript_opcode_from_name`, `xxbyte_angelscript_opcode_layout`,
201 opcodes, `asBC_PopPtr` .. `asBC_Thiscall1`); every instruction is
decoded again with xxbyte before it is emitted. Names are case-insensitive.

## Arguments

| Text | Meaning |
|---|---|
| `v12`, `v-1` | a variable (stack offset in dwords), -32768..32767 |
| `5`, `-3` | decimal: int constants (CMPIi, ADDIi ...), unsigned constants (CMPIu, AllocMem, list sizes), function, import, type id and object-property indexes, the word of RET/COPY/GETOBJ ... |
| `0x1F` | hexadecimal constants (PshC4, SetV4, SetG4, PshC8, SetV8 ...) and, in memory, pointers (types, functions, globals); a decimal value is accepted too |
| `1.5`, `-0`, `1e-10`, `inf`, `-inf` | the float of CMPIf, ADDIf, SUBIf, MULIf; `0x7FC00000` writes the bits (xxbyte prints NaNs that way) |
| `g3`, `s0` | stream only: global property 3 (stored as 3*2+1), string constant 0 (stored as 0*2) |
| `+7`, `-4` | stream branches (JMP, JZ ... JLowNZ): instructions to skip after this one |
| `label`, `0x40` | in-memory branches: the target address (a label or an expression, the code starts at the origin); the stored offset is (target - (address + 8)) / 4 dwords |
| `[pad 0x123456]` | in-memory only, after the arguments: nonzero padding (byte 1 in bits 0-7, the unused word in bits 8-23 where the layout has one) |

Stream integers are written in the engine's encoding (`WriteEncodedInt64`):
the shortest form, sign and magnitude. INT64_MIN is written as the single
byte 0x80, as the engine's writer does (it then loads as 0; this is what
happens to the double -0.0 of SetV8/PshC8).

Text after `;` is a comment, so the lines of an `xxbyte_cli -F` listing
(instruction index, text, `; comment`) assemble once the address and byte
columns are cut off (`-F` with NO_ADDRESS | NO_BYTES prints `   12  JMP +3  ; -> 16`:
drop the index). Lines the listing prints as `db` (non-canonical encodings
the engine's reader accepts) assemble with the `db` directive.

## Examples

    ; stream
    SetV4 v1, 0xA
    CMPIi v0, 4
    JP +24
    JMPP v1
    JMP +3
    PGA s1
    CALLSYS 1, 9
    RET 0

    ; angelscript64
    loop:   SUSPEND
            IncVi v1
            CMPIi v1, 10
            JS loop
            PshC4 0x0 [pad 0x000100]
            RET 0

## Not supported

- Stream branches take instruction counts, not labels.
- Whole saved-bytecode files (types, functions, tables) are not
  assembled; xxasm writes instruction bytes only.
- The table/index arguments are numbers: names from a listing's comments
  (`; Foo::x`, `; module int fact(int)`) are not resolved.

## Tests

`tests/test_angelscript.c` (`xxasm_angelscript_roundtrip`): in all four
modes, every opcode with edge and random argument values (and random
padding in memory) is decoded, printed and assembled again to the same
bytes; random byte strings that decode get the same check; fixed vectors
cover labels, padding, floats, globals and rejected input.

## Credits

The bytecode layout and the stream encoding were taken, as facts, from the
AngelScript SDK 2.39.0 by Andreas Jonsson (zlib licence): `as_bytecode.h`,
`angelscript.h` (asBCInfo), `as_restore.cpp`. No SDK code is included.
