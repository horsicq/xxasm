# AutoLISP FAS bytecode

The `fas` processor (id `0x80014001`, mode 1) assembles the VM instructions
of AutoCAD compiled AutoLISP (FAS2/FAS3/FAS4 files, and the FAS modules
inside VLX bundles) in the syntax that xxbyte prints for
`XXBYTE_FAMILY_FAS`. It needs xxbyte with the FAS family (`XXASM_USE_FAS`,
`XXBYTE_USE_FAS`).

| processor | mode | xxbyte mode |
|-----------|------|-------------|
| `fas`     | 1    | `XXBYTE_FAS_MODE_FAS` |

## Spec-only

There is no oracle. No AutoCAD, no FAS compiler, no sample FAS file and no
reference disassembler was used, and no download was made. The container
layout, the FAS4 cipher and the instruction set are a reconstruction from
what is publicly known about the format, written down from memory in
`xxbyte/include/xxbyte/xxbyte_fas.h`. No code of any GPL reverse-engineering
tool was used or looked at.

The decoder is checked against that description, not against AutoCAD:
an independent Python decoder (`xxbyte/tools/fas/fas_ref.py`) is compared
with xxbyte on generated streams and files, and hand-made vectors are
checked by both. Real FAS files may use opcodes or layouts that differ; an
opcode byte outside the set is listed as `db 0xNN` and the listing goes on.
Treat mnemonics, operand meanings and the reconstructed symbol names as
triage hints.

## Instructions and confidence

Operands are little-endian. `v` is a u16 index into the module's vars table
(symbols and constants), `l` a u16 local index, `rel16`/`rel32` a signed
offset from the end of the instruction, `entry` a u32 offset in the
function stream.

Confidence: **medium** means the opcode, its role and its operand layout
match my recollection of several public descriptions of the FAS VM;
**low** means the opcode number, the operand layout or the role is a vague
recollection or an inference (for example from what the compiler must
emit). Nothing is **high**: nothing was verified against a real file.

| op | mnemonic | operands | group | confidence | note |
|----|----------|----------|-------|------------|------|
| 0x01 | `push_nil` | | | medium | push nil |
| 0x02 | `push_t` | | | medium | push T |
| 0x03 | `getval` | v | | medium | push the value of a global symbol |
| 0x06 | `setq` | v | | medium | set a global symbol from the stack |
| 0x09 | `push` | v | | medium | push a vars-table entry (quoted symbol or constant) |
| 0x0A | `pop` | | | medium | drop the top of the stack |
| 0x0B | `dup` | | | low | duplicate the top |
| 0x0D | `brf` | rel16 | CONDITIONAL | medium | branch if nil |
| 0x0E | `brt` | rel16 | CONDITIONAL | low | branch if not nil |
| 0x0F | `jmp` | rel16 | JUMP, STOP | medium | |
| 0x10 | `and_brf` | rel16 | CONDITIONAL | low | `and` short-circuit, keeps the value |
| 0x11 | `or_brt` | rel16 | CONDITIONAL | low | `or` short-circuit, keeps the value |
| 0x14 | `entry` | u16 locals, u8 min, u8 max, u8 flags | | low | function entry: number and layout of the fields are uncertain |
| 0x16 | `ret` | | RETURN, STOP | medium | end of a function |
| 0x19 | `clear` | u16 n, n x u16 local | | low | clear locals; the list form is an inference |
| 0x23 | `null` | | | low | |
| 0x24 | `atom` | | | low | |
| 0x2A | `car` | | | low | |
| 0x2B | `cdr` | | | low | |
| 0x2C | `cons` | | | low | |
| 0x32 | `push_int` | s8 | | medium | |
| 0x33 | `push_int32` | s32 | | medium | |
| 0x34 | `call` | u8 argc, v function, u8 flags | CALL | medium | call the function a symbol holds |
| 0x35 | `call_builtin` | u8 argc, v function, u8 flags | CALL | medium | call a built-in (subr); the flags byte is uncertain |
| 0x39 | `list` | u8 count | | low | build a list from the stack |
| 0x3A | `defun` | v name, u32 entry | | low | bind the code at entry to a symbol |
| 0x3B | `push_real` | f64 | | low | the real may be stored differently |
| 0x55 | `push_str` | u16 n, n bytes | | low | the length field width is uncertain |
| 0x56 | `push_symname` | u16 n, n bytes | | low | symbol by name (resource stream) |
| 0x57 | `jmp32` | rel32 | JUMP, STOP | medium | |
| 0x5C | `ld_local` | l | | low | the index width may be 8 bits |
| 0x5D | `st_local` | l | | low | the index width may be 8 bits |
| 0x67 | `brf32` | rel32 | CONDITIONAL | low | |
| 0x68 | `brt32` | rel32 | CONDITIONAL | low | |

34 opcodes; every other byte is invalid. The branch base (the end of the
instruction) has confidence low.

Container (all low):
- FAS header line `FAS2-FILE` / `FAS3-FILE` / `FAS4-FILE` (` ; Do not change it!`);
- two streams, function then resource, each `<length> <vars> $` followed by
  the code;
- FAS4: after each stream a key length byte and the key; byte i of the
  stream is XORed with `key[i mod n] ^ key[(i + 1) mod n]` (key length 0 or
  1: plain);
- the vars table is rebuilt in the listing by taking the resource stream's
  literal pushes, in order, as `v0`, `v1`, ... (a heuristic);
- VLX: `VRTLIB-1`, u32 file size, records of u32 size (from the size field
  to the end of the data), u16 type, u8 name length, name, data, padded to 4
  bytes, ended by a zero size. FAS records are found by content (the FAS
  header), not by the type number; the type names 0x0532 fas, 0x04D0 lsp,
  0x0537 dcl and 0x053C txt are guesses.

## Listing

`xxbyte_cli -f fas -F FILE` (or `xxbyte_disasm_file`) lists a `.fas` file
or every FAS module of a `.vlx` bundle: header, both streams (decrypted for
FAS4), the rebuilt vars table, the trailer and a triage summary. Each
function-stream line is commented with its control flow (`call`, `return`,
`jump`, `branch`), the vars entry of each symbol reference, and branch or
entry targets:

    +0034 0000005E  35 01 01 00 00     call_builtin 1, v1, 0  ; call v1 = symbol "COMMAND" [exec]
    +0044 0000006E  0D 03 00           brf +3  ; branch -> +004A
    +0054 0000007E  16                 ret  ; return

Function starts (`entry` opcodes and `defun` targets) get a
`; function at +NNNN (defun vN ...)` heading.

## Syntax

One instruction per line: the mnemonic (case-insensitive) and its operands
separated by `,`.

    push_nil
    getval v12
    setq v3
    brf +5
    jmp32 -30
    entry 3, 1, 1, 0
    call_builtin 2, v15, 0
    clear [l0, l4]
    defun v7, @120
    push_int -5
    push_int32 100000
    push_real 1.5
    push_real nan:0x7FF8000000000001
    push_str "acad.lsp\r\n"
    push_symname "COMMAND"

- Numbers are decimal or `0x` hex. `v<n>` and `l<n>` take 0-65535.
  Branches must carry a sign (`+0`, `-4`) and are relative to the next
  instruction; `@n` is an absolute function-stream offset.
- Reals are the shortest decimal that reads back (`inf`, `-inf`, `-0`
  included); a NaN is written with its bits, `nan:0x` and 16 hex digits.
- Strings are quoted, with `\"`, `\\`, `\n`, `\r`, `\t` and `\xHH` (exactly
  two hex digits). xxbyte prints every byte outside 0x20-0x7E as `\xHH`, so
  printed strings never contain a comment character outside quotes.
- The assembler writes plain stream bytes, not a container. For a FAS4 file,
  encrypt the assembled stream with `xxbyte_fas_crypt` and the stream's key
  (the cipher is its own inverse); `tests/test_fas.c` rebuilds whole
  containers that way.
- Every encoding prints in exactly one way, so decode, print and assemble
  gives the same bytes.

## Checks

`tests/test_fas.c` (`xxasm_fas_roundtrip`):
- every opcode with each edge value in every operand slot, plus 200 random
  operand sets per opcode, decoded by xxbyte, printed and assembled back;
- 300000 random byte strings: those that decode must assemble back;
- 300 random instruction streams printed as programs (one line per
  instruction) and assembled as a whole;
- 300 FAS2/FAS3/FAS4 containers with random keys (lengths 0-39): parsed,
  decrypted, printed, assembled, re-encrypted and spliced back; the file
  must come back byte for byte;
- fixed lines with their bytes, and rejected lines.

The xxbyte side (`xxbyte/tests/test_fas.c`, `xxbyte/tools/fas/`) has the
decoder vectors, listing checks, fuzzing and the Python comparison.
