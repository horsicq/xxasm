# Excel 4.0 macro (XLM) formulas

Processor `xlm` (`XXASM_PROCESSOR_XLM`, `-p xlm`) assembles BIFF8 formula
token streams (the `Rgce` of [MS-XLS] 2.5.198), the code of Excel 4.0
macro sheets. It needs an xxbyte built with the XLM family; CMake option
`XXASM_USE_XLM` (default ON, automatically off when no XLM-enabled xxbyte
is available), `xxasm_has_xlm()` at run time.

The output is the token bytes of every line, back to back: one formula
per line with `formula`, or one token per line in the form xxbyte lists
them. Function and command numbers come from xxbyte's tables
(`xxbyte_xlm_function_from_name`, `xxbyte_xlm_function_params`); every
token is decoded again with xxbyte before it is emitted.

## Formulas

    formula EXEC("calc")
    formula IF(A1>2,GOTO(R5C1),HALT())
    formula CHAR(99)&xti_1!$B$2

An Excel formula without the leading `=`:

| Item | Tokens |
|---|---|
| `12`, `1.5`, `1e20` | ptgInt for whole numbers 0..65535, ptgNum otherwise |
| `"text"` | ptgStr; `""` is a quote, `\xNN` and `\uNNNN` are escapes, other backslashes are characters; UTF-16 when a character is above U+00FF |
| `TRUE`, `FALSE`, `#DIV/0!` ... `#N/A` | ptgBool, ptgErr |
| `{...}` | ptgArray (the values are not written) |
| `A1`, `$A$1`, `A1:B2` | ptgRef, ptgArea |
| `xti_N!A1`, `xti_N!A1:B2`, `xti_N!#REF!` | ptgRef3d, ptgArea3d, ptgRefErr3d (XTI index N) |
| `R[-1]C2`, `RC[1]:R2C3` | ptgRefN, ptgAreaN |
| `name_N` | ptgName (defined name N, 1-based) |
| `NAME(args)` | ptgFunc for a function with a fixed parameter count, ptgFuncVar otherwise; a macro command (ALERT, HALT ...) is ptgFuncVar with the command bit |
| `name_N(args)` | a user-defined call: ptgName, the arguments, ptgFuncVar 255 |
| `(x)` | ptgParen |
| empty argument or operand | ptgMissArg (`IF(,1)`, `1+`) |

Operators, tightest first: `:`, prefix `+` `-`, postfix `%`, `^`,
`*` `/`, `+` `-`, `&`, `=` `<` `>` `<=` `>=` `<>`; all left
associative. Operands of operators get the value class (ptgRefV,
ptgFuncV, ptgFuncVarV), everything else the reference class. Use token
lines where the class matters.

Not accepted: sheet names (write `xti_N!`), defined-name text (write
`name_N`), external references, array values, the space and comma
reference operators, and a leading `=` (XLM lines have no symbol
assignments).

## Token lines

What xxbyte prints for one token (`xxbyte_format`, the `-F` listing
without bytes):

    ptgStr "cmd /c "
    ptgStr u"wide"
    ptgInt 99
    ptgFuncV CHAR
    ptgConcat
    ptgRefV B1
    ptgFuncVar 1, EXEC
    ptgFuncVarV 2?, ALERT
    ptgFuncVar 1, CMD_999
    ptgAttrIf 7
    ptgAttrChoose 2 [8, 12, 16]
    ptgAttrSpace 0, 3
    ptgList xti_0, 0x0000, 1, 0, 0
    ptgArea3dV xti_1!$A$1:$D$3
    ptgRefN R2C[-1]
    ptgExp R1C2

Mnemonics are case-insensitive. Token strings double quotes and
backslashes (`"C:\\x"`); `u"..."` marks a UTF-16 string. Unknown
functions and commands are `FUNC_n` and `CMD_n`. `?` after a ptgFuncVar
count sets fPrompt. Unused bytes (ptgArray, ptgMem*, ptgRefErr,
ptgAreaErr and the 3-D error tokens) are written as zeros, the column
word of a relative ptgRefN / ptgAreaN column without bits 8-13.

Only `;` starts a comment, outside strings; `'` is not a quote and a
backslash is a character, as in Excel text.

## Checks (tests/test_xlm.c, `xxasm_xlm_roundtrip`)

- Every token byte 0x01..0x7F, ptgAttr and ptgExtend, with three operand
  patterns: decoded by xxbyte, printed, assembled, the same bytes back.
- 300,000 random 24-byte inputs: every one that decodes prints text that
  assembles to a token printing the same text (107,448 token round trips
  in all).
- 40,000 random well-formed token streams (constants, references, 3-D
  references, names, operators, parentheses, functions of every
  parameter count, commands, user-defined calls): xxbyte's formula text,
  compiled with `formula`, renders to the same formula text.
- Fixed vectors for both forms, and rejected input.
