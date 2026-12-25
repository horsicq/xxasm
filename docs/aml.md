# ACPI Machine Language (aml)

xxasm assembles ACPI Machine Language through the xxbyte `aml` family:
the term lists of DSDT, SSDT, PSDT and OSDT tables (ACPI 6.5, chapter
20). The source is the listing that `xxbyte_cli -f aml -F -A -B` prints,
and assembling that listing gives the table back byte for byte.

The processor is `XXASM_USE_AML`, which needs an xxbyte built with
`XXBYTE_USE_AML`. The opcode names come from xxbyte. Every assembled
instruction is decoded again with xxbyte.

| Processor | Id |
|---|---|
| `aml` (alias `acpi`) | `XXASM_PROCESSOR_AML(0)` = 0x8001D000 |

This is an assembler for the byte code, not an ASL compiler: one line is
one opcode, operands follow on their own lines, and every PkgLength is
written out.

## One opcode per line

AML is a prefix notation. A line holds an opcode and the fields that are
not terms themselves: the PkgLength, names, constant bytes, strings. The
operands that are terms are the following lines. Indentation is free;
xxbyte indents operands under their operator.

```
Method 0xB, M2, 0x02      ; Method (M2, 2) {
  Return                  ;   Return (Arg0 + Arg1)
    Add
      Arg0
      Arg1
      NullName            ;   (no target)
Store                     ; Local0 = M2 (1, 2)
  Call M2, 2
    One
    Byte 0x02
  Local0
```

gives `14 0B 4D 32 5F 5F 02 A4 72 68 69 00 70 4D 32 5F 5F 01 0A 02 60`.

Mnemonics are case-insensitive. Comments start with `;`. A table header
(36 bytes) is written with `db`/`dd`, as xxbyte lists it. `db` also
carries bytes that are not AML.

## Operands

- **PkgLength** (`Scope`, `Method`, `If`, `Buffer`, `Package`, `Field`,
  ... as their first operand): the value as the bytes hold it, that is the
  length of the package counted from the first PkgLength byte. It is
  encoded in the fewest bytes. `0x25:3` forces three bytes; `0x25:3:1`
  also sets the two reserved bits of the lead byte to 1. xxbyte prints
  the suffixes only when the table needs them.
  **The length is not computed.** After inserting or removing lines the
  enclosing lengths have to be corrected by hand; `xxbyte_cli -F` on the
  result shows `; to 0x...` for every package and reports what does not
  fit.
- **Names**: `ABCD`, `\_SB.PCI0`, `^^FOO`, `\` (the root), `^` (a parent),
  `null` (the null name, one 0x00 byte). A segment shorter than four
  characters is padded with `_`; xxbyte prints segments without trailing
  underscores (`_SB` is `_SB_`, `_` is `____`). Two segments use the
  DualNamePrefix, three and more the MultiNamePrefix. `<n>` before the
  first segment forces a MultiNamePrefix with n segments (`<1>ABCD`,
  `<0>`), for tables that use it where it is not needed.
- **Integers** (`Byte`, `Word`, `DWord`, `QWord`, and constant fields such
  as the Method flags): hexadecimal with `0x`, or decimal. The opcode
  fixes the width.
- **Strings**: `String "text"`, with `\"`, `\\` and `\xNN` (two hex
  digits; any byte but 0). `;`, `#`, `{`, `}` and `//` are plain
  characters inside the quotes.

## Opcodes

Every opcode of ACPI 6.5 by its ASL name: `Zero One Ones Alias Name Byte
Word DWord String QWord Scope Buffer Package VarPackage Method External
Local0..Local7 Arg0..Arg6 Store RefOf Add Concatenate Subtract Increment
Decrement Multiply Divide ShiftLeft ShiftRight And NAnd Or NOr XOr Not
FindSetLeftBit FindSetRightBit DerefOf ConcatenateResTemplate Mod Notify
SizeOf Index Match CreateDWordField CreateWordField CreateByteField
CreateBitField ObjectType CreateQWordField LAnd LOr LNot LEqual LGreater
LLess ToBuffer ToDecimalString ToHexString ToInteger ToString CopyObject
Mid Continue If Else While Noop Return Break BreakPoint`, and after the
ExtOpPrefix `Mutex Event CondRefOf CreateField LoadTable Load Stall Sleep
Acquire Signal Wait Reset Release FromBCD ToBCD Unload Revision Debug
Fatal Timer OperationRegion Field Device ProcessorOp PowerResource
ThermalZone IndexField BankField DataTableRegion`.

- `LNotEqual`, `LLessEqual` and `LGreaterEqual` are the two-byte forms
  `92 93`, `92 94` and `92 95`. `LNot` followed by `LEqual` assembles to
  the same bytes.
- The Processor opcode is `ProcessorOp`, because `processor` is an xxasm
  directive.

| Line | Bytes |
|---|---|
| `Name NAME` | 08, name; the value is the next term |
| `Alias SOURCE, NAME` | 06, two names |
| `Scope PKG, NAME` | 10 |
| `Buffer PKG` | 11; then the size term and `ByteList` lines |
| `Package PKG, COUNT` | 12, one count byte |
| `VarPackage PKG` | 13; the count is the next term |
| `Method PKG, NAME, FLAGS` | 14; flags: bits 0-2 arguments, 3 serialized, 4-7 sync level |
| `External NAME, TYPE, ARGS` | 15 |
| `Mutex NAME, SYNC` / `Event NAME` | 5B 01 / 5B 02 |
| `Load NAME` | 5B 20; the target is the next term |
| `Fatal TYPE, CODE` | 5B 32, a byte and a dword; the argument is the next term |
| `OperationRegion NAME, SPACE` | 5B 80; offset and length are the next terms |
| `Field PKG, REGION, FLAGS` | 5B 81; then field elements |
| `Device PKG, NAME` / `ThermalZone PKG, NAME` | 5B 82 / 5B 85 |
| `ProcessorOp PKG, NAME, ID, PBLK, LEN` | 5B 83 |
| `PowerResource PKG, NAME, LEVEL, ORDER` | 5B 84 |
| `IndexField PKG, INDEX, DATA, FLAGS` | 5B 86; then field elements |
| `BankField PKG, REGION, BANK` | 5B 87; then the bank value term, `FieldFlags`, field elements |
| `DataTableRegion NAME` | 5B 88; three terms |

## What is not an opcode

Some bytes of AML have no opcode of their own; what they mean follows
from where they stand. xxbyte gives them names, and xxasm takes the same
names:

| Line | Bytes | Where |
|---|---|---|
| `Ref NAME` | the name | a name used as a term |
| `Call NAME, N` | the name | a method call; its N arguments are the next N terms. N is not encoded (the decoder knows it from the method's declaration); it may be left out |
| `NullName` | 00 | an omitted target (`Add (a, b)` without a result) |
| `DefName NAME` | the name | the name `CreateField` and its relatives declare |
| `MatchOp MTR\|MEQ\|MLE\|MLT\|MGE\|MGT` | one byte (or a number) | the two operators of `Match` |
| `FieldFlags N` | one byte | the flags of `BankField`, which follow its value term |
| `Timeout N` | a word | the timeout of `Acquire` |
| `ByteList HEX` | the bytes | buffer contents: `ByteList 0102ab`, `ByteList 01 02 AB`. xxbyte prints 16 bytes per line |
| `NamedField NAME, BITS` | name segment, PkgLength-coded bit count | field list |
| `ReservedField BITS` | 00, bit count | field list (`Offset`, unnamed bits) |
| `AccessField TYPE, ATTRIB` | 01, two bytes | field list (`AccessAs`) |
| `ExtAccessField TYPE, ATTRIB, LENGTH` | 03, three bytes | field list |
| `ConnectField` | 02 | field list (`Connection`); the next term is a name or a buffer |

The bit counts take the PkgLength suffixes (`0x18:2`).

`Zero` and `NullName` are both the byte 0x00, and `Ref X` and `Call X, 0`
are both the bytes of the name: the names only say how the decoder read
the position.

## Errors

A line is rejected when the mnemonic is unknown, an operand is missing or
left over, a number does not fit its field, a PkgLength does not fit the
forced size, a name is no NameString (lower case, more than four
characters in a segment, more than 255 segments), or a string holds a bad
escape.

## Limits

- PkgLengths are explicit (see above). There is no `{ }` block syntax and
  no ASL expression syntax.
- No table header is built and no checksum is computed: the header is the
  36 bytes of `db` the listing holds.
- Names are not checked against declarations: `Call NAME, N` is taken at
  its word.

## Tests

`tests/test_aml.c` (ctest `xxasm_aml_roundtrip`):
- every opcode of the xxbyte table with random fields (PkgLengths of one
  to four bytes with every reserved value, every NameString form,
  integers, strings with every byte): decoded, printed, assembled to the
  same bytes;
- every pseudo-instruction in its context, the same way;
- random grammatical term lists, with and without a table header: the
  listing of `xxbyte_disasm_file` without addresses and bytes assembles
  to the same file;
- the same for random and damaged bytes (what is not AML is listed as
  `db`);
- written-out sources with their bytes, and rejected lines.

`xxbyte/tools/aml/aml_iasl_diff.py --xxasm ...` checks xxasm against
iasl (ACPICA): hand-written xxasm sources are assembled, disassembled by
`iasl -d` and compiled again by iasl to the same term list. See
`xxbyte/tools/aml/README.md`.
