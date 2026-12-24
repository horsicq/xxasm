# Harbour p-code

Processor `harbour` (`XXASM_PROCESSOR_HARBOUR`, `-p harbour`) assembles the
p-code of the Harbour 3.x compiler (Clipper language): the bytes of one
function as an HRB file or a `-gc0` C file holds them. It needs an xxbyte
built with the HARBOUR family; CMake option `XXASM_USE_HARBOUR`.

Opcode numbers and operand shapes come from xxbyte
(`xxbyte_harbour_opcode_from_name`, `xxbyte_harbour_opcode_operands`), and
every instruction is decoded again with xxbyte before it is emitted, so the
assembler accepts exactly what the xxbyte listing prints. Only the p-code is
written: the HRB container (symbol table, function table) is not.

## Syntax

One p-code per line, lower or upper case, `;` or `//` start a comment, a
label is `name:`. Numbers are decimal or `0x` hexadecimal and may be
expressions with labels.

| Form | Opcodes |
|---|---|
| `frame 3, 0`, `vframe 3, 1` | locals, parameters (u8, u8) |
| `largeframe 300, 1`, `largevframe` | locals u16, parameters u8 |
| `line 12`, `macropush 11`, `arraygen 3`, `send 2` ... | u16 or u8 count |
| `pushlocalnear -1`, `pushlocal 300` | local number, signed (negative: detached locals of a code block) |
| `pushfuncsym 12`, `pushsymnear 3`, `pushstatic 1` | symbol or static index |
| `pushbyte -5`, `pushint 300`, `pushlong 70000`, `pushlonglong 5000000000` | signed constants |
| `pushdouble 1.5, 10, 1` | value, width, decimals; `inf`, `-inf`, `nan:0xBITS` |
| `pushdate 0d20240101` | a Gregorian date, or a Julian day number |
| `pushtimestamp t"2024-01-02 10:20:30.400"` | or `day, milliseconds` |
| `pushstrshort "text"`, `pushstr`, `pushstrlarge` | the terminating NUL is added; `"text", 0x41` gives another last byte |
| `pushstrhidden 1, "text"` | type 1 is XOR 0xF3 of the text; other types `x"HEX"` (the stored bytes) |
| `jumpnear L`, `jump L`, `jumpfar L`, `jumpfalse*`, `jumptrue*`, `seqbegin L`, `seqend L`, `seqalways L`, `alwaysbegin L` | absolute target; the offset is from the opcode byte (s8, s16, s24) |
| `pushblockshort END` | end address of the block (after its `endblock`) |
| `pushblock END, 2, [4, 5]`, `pushblocklarge` | end, parameter count, outer locals it detaches |
| `threadstatics [1, 3]` | static indexes |
| `localname 1, "X"`, `staticname 1, 2, "S"`, `modulename "t.prg:MAIN"` | debug names (`-b`) |
| `parameter 17, 1`, `statics 18, 2` | symbol, number |
| `localnearaddint 4, 2`, `localaddint 300, -1` | local, s16 addend |
| `enumstart 1, 0` | variables, descending flag |
| `switch 2 [pushlong 1: jumpnear L1] [pushnil: jump L2]` | case count, then each case: a constant (`pushlong`, `pushlonglong`, `pushstrshort`/`pushstr`/`pushstrlarge`, `pushnil` for OTHERWISE) and a jump. `switch N` alone writes the count only: the cases can then follow as ordinary lines |

Strings are bytes: `\\`, `\"`, `\xNN`, `\n`, `\r`, `\t`, `\0`; other
characters are written as they are (Latin-1 or UTF-8 bytes of the source).
Names (`modulename`, `localname`, `staticname`) cannot hold a NUL.

Example (`FUNCTION Main(); LOCAL a := 1; ? a; RETURN a`):

        frame 1, 0
        line 2
        one
        poplocalnear 1
        line 3
        pushfuncsym 1
        pushlocalnear 1
        doshort 1
        line 4
        pushlocalnear 1
        retvalue
        endproc

## Checks

`tests/test_harbour.c`: every one of the 163 opcodes with six operand
patterns (range ends, negative locals, jumps both ways, strings with
quotes, escapes and a non-NUL last byte, hidden strings, blocks with
detached locals, switch tables with every case kind) is decoded, printed,
assembled at the same address and must give the same bytes; then 300000
random byte strings the same way; fixed vectors (a whole compiled
function with labels) and rejected input. `xxbyte/tools/harbour/hb_roundtrip.py`
does the same for whole functions compiled by Harbour (listing at address
0, assembled with `--org 0`).
