# Java Card bytecode (`javacard` processor)

Processor `javacard`, id `XXASM_PROCESSOR_JAVACARD(0)` = `0x80005000`
(`0x80005000 | xxbyte mode`; the only mode is
`XXBYTE_JAVACARD_MODE_DEFAULT` = 0). CMake option `XXASM_USE_JAVACARD`; it
needs an xxbyte built with the `JAVACARD` family (`xxasm_has_javacard()`).
Source: `src/xxasm_javacard.c`. Test: `tests/test_javacard.c`
(`xxasm_javacard_roundtrip`).

The assembler writes the bytecodes of one method body (the `bytecodes`
item of a CAP `method_info`, JCVMS Classic Edition 3.1 chapter 7). It does
not write method headers, exception tables or CAP components; for those see
`xxbyte/tools/javacard/make_cap.py`.

## How it works

The operand layout of each opcode is not tabled twice: the assembler
decodes the opcode once with zero operand bytes through xxbyte and lets the
operand list (type, width, signedness) drive the encoder. Every instruction
it writes is decoded again by xxbyte and must have the requested opcode and
length.

## Syntax

What xxbyte prints, one instruction per line. Mnemonics are
case-insensitive. Comments start with `;` or `//`. Labels (`name:`) and
expressions work as everywhere in xxasm.

| Form | Example |
|---|---|
| no operands, implicit constants/locals | `sconst_m1`, `aload_0`, `sadd` |
| immediates (`bspush`/`bipush` s1, `sspush`/`sipush` s2, `iipush` s4) | `bspush -3`, `iipush 100000` |
| locals (u1) | `sload 4`, `astore 1`, `ret 2` |
| `sinc`/`iinc` (u1, s1), `sinc_w`/`iinc_w` (u1, s2) | `sinc 0, -1`, `iinc_w 2, 300` |
| `dup_x`, `swap_x`: the m and n nibbles | `dup_x 2, 1` |
| branches: target address (expression or label) | `ifeq done`, `goto_w 0x1100` |
| constant-pool index (`#` optional) | `invokestatic #7`, `getfield_s_this #3` |
| `invokeinterface` nargs, index, method token | `invokeinterface 2, #7, 1` |
| `newarray` type | `newarray byte` (`boolean`, `byte`, `short`, `int`, or a number) |
| `checkcast`/`instanceof` type, index | `checkcast class, #5`, `instanceof reference, #6`, `checkcast byte, #0` |
| table switches (consecutive keys, low to high) | `stableswitch {0: a, 1: b, default: c}` |
| lookup switches (pairs kept in the given order) | `slookupswitch {-1: a, 7: b, default: c}`, `ilookupswitch {100000: a, default: c}` |

Branch offsets are `target - address of the branch opcode` (s1 for the
short forms, s2 for the `_w` forms, `jsr` and the switch tables); a target
out of range is an error, there is no automatic widening. Set
`xxasm_options.origin` to the address of the first instruction so that
targets printed by xxbyte (absolute offsets into the Method component)
assemble back to the same bytes.

Checked ranges: locals, the u1 constant-pool indexes and the method token
0..255; u2 indexes 0..65535; immediates by their signed width; `dup_x`/
`swap_x` nibbles 0..15 (all 256 mn bytes, as the decoder shows them; the
specification's limits on m and n are not enforced); table switch keys
within s2 (`stableswitch`) or s4 (`itableswitch`); at most 65535 lookup
pairs. `impdep1` and `impdep2` assemble (0xFE, 0xFF).

## Verification

`tests/test_javacard.c`:

- every one of the 187 opcodes with 300 random operand patterns each,
  decoded at a random address, printed and assembled at that address:
  56,100 instructions, the bytes must come back exactly;
- 20,000 random byte streams: the listing of the part that decodes,
  assembled as one source, must give the same bytes (16,361 streams had at
  least one instruction);
- fixed sources with labels, switch tables, comments and 14 rejected
  inputs.

The decoder side is checked against the JCVM specification text and a
second, independent Python decoder (`xxbyte/tools/javacard/README.md`).
There is no Java Card converter or VM in these checks.
