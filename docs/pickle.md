# Python pickle (pickle, pickle0 .. pickle5)

xxasm assembles Python pickle streams, protocols 0 to 5: the 68 opcodes
that `pickletools` of CPython 3.8 and later knows. It goes through the
xxbyte `pickle` family (`XXASM_USE_PICKLE`, which needs an xxbyte built
with `XXBYTE_USE_PICKLE`). The opcode table is xxbyte's, the source text
is what xxbyte prints (pickletools' names and argument values), and every
assembled opcode is decoded again with xxbyte and must print the same.

| Processor | Id | Opcodes |
|---|---|---|
| `pickle`, `pickle5` | `XXASM_PROCESSOR_PICKLE(5)` = 0x8000F005 | protocols 0-5 (all) |
| `pickle4` | `XXASM_PROCESSOR_PICKLE(4)` = 0x8000F004 | protocols 0-4 |
| `pickle3` | `XXASM_PROCESSOR_PICKLE(3)` = 0x8000F003 | protocols 0-3 |
| `pickle2` | `XXASM_PROCESSOR_PICKLE(2)` = 0x8000F002 | protocols 0-2 |
| `pickle1` | `XXASM_PROCESSOR_PICKLE(1)` = 0x8000F001 | protocols 0-1 |
| `pickle0` | `XXASM_PROCESSOR_PICKLE(0)` = 0x8000F000 | protocol 0 |

The low 12 bits are the xxbyte mode: the highest protocol whose opcodes
are accepted. An opcode that a later protocol introduced (pickletools'
`proto`, for example `MEMOIZE` 4, `NEWOBJ` 2, `SHORT_BINBYTES` 3) is an
error in a lower processor. `PROTO n` itself is not checked against the
processor: any byte 0-255 is written, as pickletools reads it.

## Syntax

One opcode per line, as xxbyte prints it:

```
PROTO 4
FRAME 21
SHORT_BINUNICODE 'os'
MEMOIZE
SHORT_BINUNICODE 'system'
MEMOIZE
STACK_GLOBAL
MEMOIZE
SHORT_BINUNICODE 'ls'
MEMOIZE
TUPLE1
MEMOIZE
REDUCE
MEMOIZE
STOP
```

- Mnemonics are case-insensitive (`proto`, `Short_BinUnicode`).
- `;` and `//` start a comment outside quotes. So the xxbyte file listing
  (`xxbyte_cli -f pickle -F -A -B --exact`) assembles back as it is: its
  `; pickle 1 at ...` headers, `; memo[0]` / `; import os.system` notes,
  error lines and the MARK indentation are ignored.
- `db` and the other data directives work as usual, for bytes that are no
  opcode.

Operands are Python literals:

- Integers: decimal or `0x` hexadecimal, with a sign. Any size where the
  opcode takes one (`INT`, `LONG`, `LONG1`, `LONG4`), otherwise the range
  of the argument: `BININT1`, `BINPUT`, `BINGET`, `EXT1` 0-255; `BININT2`,
  `EXT2` 0-65535; `BININT` -2^31 .. 2^31-1; `LONG_BINPUT`, `LONG_BINGET`,
  `EXT4` 0 .. 2^32-1 (EXT4 is signed in pickletools: -2^31 .. 2^31-1);
  `FRAME` 0 .. 2^64-1; `PROTO` 0-255.
- `True` and `False` for `INT` (the `I01` / `I00` lines of protocol 0), and
  for `PUT` / `GET`, where xxbyte prints them for the lines `01` / `00`.
- Floats as `repr()` prints them: `1.5`, `1e+16`, `-0.0`, `nan`, `inf`,
  `-inf` (`FLOAT`, `BINFLOAT`).
- Strings: `'...'` or `"..."` with Python escapes (`\n \t \r \\ \' \"
  \xNN \uNNNN \UNNNNNNNN`, octal); other characters are taken as UTF-8.
  `\ud800`-style lone surrogates are allowed where the pickle allows them
  (`BINUNICODE*`, `UNICODE`). `STRING`, `BINSTRING` and `SHORT_BINSTRING`
  hold Latin-1 characters only.
- Bytes: `b'...'` (`BINBYTES`, `SHORT_BINBYTES`, `BINBYTES8`,
  `BYTEARRAY8`).
- `GLOBAL` and `INST` take the module and the name, `'os', 'system'`, or
  one string `'os system'` as `pickletools.dis` prints it. `PERSID` takes
  one string.

The canonical bytes are those CPython's pickler writes: `repr()` of an int
or float with a newline (`LONG` with its trailing `L`), `ascii()` of a
`STRING` in single quotes where it can be, pickle's raw-unicode-escape for
`UNICODE`, the shortest two's complement for `LONG1` / `LONG4`, the NaN
`7FF8000000000000`, and for `GLOBAL`, `INST` and `PERSID` the UTF-8 with
backslash and newline escaped (pickletools reads those lines with
escapes, so a newline in a name is written `\n`).

### raw=

When a pickle holds other bytes for a value (an `INT` line ` 012`, a
`FLOAT` line `1e1`, a `STRING` in double quotes, a non-minimal `LONG1`, a
NaN with a payload), xxbyte adds a last operand `raw=b'...'`: the line
without its newline, the `LONG1` / `LONG4` payload, or the 8 `BINFLOAT`
bytes. xxasm writes those bytes, after checking that they decode to the
value given before them:

```
INT 4, raw=b'0004'
FLOAT 10.0, raw=b'1e1'
LONG1 0, raw=b'\x00'
BINFLOAT nan, raw=b'\x7f\xf8\x00\x00\x00\x00\x00\x01'
```

`raw=` must be the last operand and a bytes literal; opcodes with a
binary length-prefixed argument (`BINUNICODE`, `BINBYTES`, ...) take none,
because their bytes are always the value.

## Tests

`tests/test_pickle.c` (`xxasm_pickle_roundtrip`):

- every one of the 68 opcodes with up to 60 argument variants (edge
  integers, non-canonical lines, escapes, surrogates, long payloads), in
  every processor that has the opcode: decode, print, assemble, same bytes;
  and rejected in every processor below its protocol;
- 40,000 random byte strings: every instruction that decodes round-trips;
- eleven protocol 0-5 pickles listed with `xxbyte_disasm_file` (`-A -B`,
  exact, comments included) assemble back to the same bytes;
- accepted spellings and rejected input.

With an argument, `xxasm_pickle_tests CORPUS` runs a linear sweep over
every record of a `tools/pickle/pickle_diff.py --keep` corpus (in the
xxbyte tree) in every protocol and round-trips each instruction.

## Limits

- An argument longer than the formatter's buffer in the test (128 KiB of
  text) is not round-tripped by the test; the assembler itself has no such
  limit below 4 GiB - 1 bytes per instruction (xxbyte's limit).
- `FRAME` lengths are written as given; xxasm does not compute them.
- No labels or expressions in operands: pickle arguments are values, not
  addresses.
