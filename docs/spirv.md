# SPIR-V instructions

xxasm has two SPIR-V processors:
- `spirv` (`XXASM_PROCESSOR_SPIRV(1)`, `-p spirv`) writes little-endian
  words;
- `spirv-be` (`XXASM_PROCESSOR_SPIRV(2)`) writes big-endian words.

Both assemble the instructions of a SPIR-V module (Khronos SPIR-V 1.0 to
1.6 and the extensions SPIRV-Tools 2026.4 knows). They need an xxbyte
built with the SPIRV family. The CMake option is `XXASM_USE_SPIRV`.

The output is the instruction words, back to back. There is no module
header: put the 5 header words (magic `0x07230203`, version, generator,
bound, schema) in front yourself. The grammar comes from xxbyte:
`xxbyte_spirv_opcode_operands`, `xxbyte_spirv_enum_from_name` and the
other lookups in `xxbyte/xxbyte_spirv.h`. Every assembled instruction is
decoded again by xxbyte before it is emitted. The module context
(`xxbyte_spirv_context`) types the literals and checks for ids that are
defined twice.

## Syntax

The syntax is the text of `spirv-dis` and `spirv-as` (SPIRV-Tools), one
instruction per line:

| Line | Words |
|---|---|
| `%5 = OpTypeInt 32 0` | a result id comes before `=` |
| `%uint = OpTypeInt 32 0` | any `%name` is an id |
| `OpStore %7 %8 Volatile\|Aligned 4` | enum and mask names, mask bits joined by `\|`, then the parameters of each bit in ascending bit order |
| `%9 = OpConstant %uint 42` | a literal typed by its result type, with as many words as the type is wide |
| `%10 = OpConstant %float 1.5`, `0x1.8p+0`, `0x1p+128` | floats in decimal or as hex floats; inf and NaN use the all-ones exponent, as `spirv-dis` prints them |
| `%11 = OpConstant %half 0x1.8p+0`, `%bfloat16 ...`, `%fp8e4m3 ...` | binary16 and the FP encodings (BFloat16, E4M3, E5M2, E2M3, E3M2, E2M1, E8M0, MXInt8) as hex floats |
| `%12 = OpConstant %3 0x0000002a` | a type that is not (yet) known takes raw hex words, as xxbyte prints the literal without a context; 16 hex digits make a word pair, low word first in the output |
| `OpSwitch %sel %default 1 %a -2 %b` | case literals typed by the selector's type |
| `%13 = OpExtInst %v4 %1 FAbs %6` | extended instructions by name; for an unknown number in a NonSemantic set, all the operands are ids |
| `%14 = OpSpecConstantOp %uint IAdd %7 %8` | the opcode without `Op` |
| `OpName %main "a\"b"` | strings; `\x` stands for `x` |

Other rules:
- Numbers are decimal or `0x` hex, with an optional `-`.
- An enum or mask value may also be a number.
- `;` starts a comment, so the header comments of `spirv-dis` are skipped.
- Mnemonics and names are case-sensitive.

### Ids

A `%<digits>` id keeps its number. Other names get ids in order of first
appearance, filling the gaps between the numbers the source uses. This is
what `spirv-as --preserve-numeric-ids` does.

A pass learns the numbers as it reads, so a pass that meets a number it
has already given to a name is provisional. The next pass knows every
number, and only the final pass reports errors.

A name that is defined twice, and id 0, are errors.

### Strings

Strings are packed the way `spirv-dis` prints them, in both byte orders:
the first character goes in the low-order byte of the word.

There is one exception. `spirv-dis` 2026.4 matches OpExtInstImport names
in file byte order, so `spirv-be` writes the import name that way:
`OpExtInstImport "GLSL.std.450"` puts the bytes "GLSL.std.450" in the file,
which is what makes the import valid.

`spirv-dis` and xxbyte print such a name in word order, so it comes out
garbled (`"LSLGdts.054."`) or cut short at a zero byte
(`"OpenCL.std"` prints as `"nepOs.LC"`). Those listing lines do not
assemble back: write the real name.

## Tests

`xxasm_spirv_tests` (`tests/test_spirv.c`) runs these checks:

- Modules: 400 random modules of 150 instructions each, over the whole
  grammar: every opcode, extended instructions, enum values and mask bits
  with their parameters, typed constants of 8 int and 15 float types,
  switches and spec ops. Each module is checked in both byte orders, which
  gives 800 checks. xxbyte lists each module.
  - The `--raw-id` listing assembles to the same words exactly.
  - The friendly-name listing assembles to a module that is the same up to
    a one-to-one renaming of ids.
  - Both byte orders list to the same text, except for the import names.
    In the big-endian listings the test puts back the real import names
    before assembling (see "Strings").
- Lines: typed literals, numeric ids and gap filling, masks with
  parameters, string escapes, OpExtInst.
- Errors: unknown names, missing and extra operands, bad literals, a name
  defined twice, id 0, an unknown import, a wrong spec-op opcode.
- Noise: 20000 random sources. Each one fails cleanly, or its output
  decodes back to back.

`xxasm_spirv_as_crosscheck` (`--spirv-as PATH --work DIR`) checks against
`spirv-as`. Its friendly-name listings of 200 little-endian modules are
assembled by `spirv-as --preserve-numeric-ids --target-env spv1.6`, and
the words must equal those xxasm writes. `spirv-as` accepts less than
`spirv-dis` prints, so these modules use only what it reads:
- integer literals in range;
- no int widths over 64 and no odd float widths;
- FP encodings only at their own width;
- no FP6 or FP4 types;
- one name in a required memory-access mask;
- no empty mask.

## Limits

- `spirv-dis` prints nothing for integer constants wider than 64 bits, or
  for float widths other than 16, 32 and 33..64. xxasm writes zero words
  there, so only zero values round-trip.
- A string that contains a line break cannot be written: a source line
  ends at the break. `spirv-dis` prints the break raw.
- Friendly names that contain an id number (`%_struct_12`) are names, not
  numbers, so they may get other ids. The module stays the same up to the
  renaming.
- `spirv-as` reads FP6 and FP4 hex floats differently from how `spirv-dis`
  prints them: denormals become 0, and E2M3 and E2M1 values are scaled.
  xxasm follows `spirv-dis`.
- No module-level validation is done, the way `spirv-val` would do it.

SPIRV-Tools (Apache-2.0) runs only as an external oracle. None of its code
or data is used.
