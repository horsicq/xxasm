# Glulx (xxbyte family GLULX)

xxasm assembles the Glulx code that xxbyte prints, so that decode, print and
assemble give the same bytes. The instruction set follows the Glulx VM
specification 3.1.3 (Andrew Plotkin, ifarchive.org `Glulx-Spec.md`): 150
opcodes, the float (0x190-0x1C9) and double (0x200-0x239) opcodes included.

| Processor | Id | Mode |
|---|---|---|
| `glulx` | `XXASM_PROCESSOR_GLULX(0)` = 0x8001B000 | 0 (spec 3.1.3) |

Build switch: `XXASM_USE_GLULX` (needs an xxbyte with `XXBYTE_USE_GLULX`).

## Syntax

Operands are written in the spec's order, loads and stores mixed, separated
by commas:

| Text | Addressing mode |
|---|---|
| `5`, `-1`, `0x1234`, `label` | constant: mode 0 for 0, then 1, 2 or 4 signed bytes |
| `[0x1A30]` | memory address, modes 5/6/7 |
| `[ram+0x10]` | RAM offset (from RAMSTART), modes 13/14/15 |
| `local4` | local at frame offset 4 (decimal), modes 9/10/11 |
| `sp` | stack (mode 8): pop for a load, push for a store |
| `discard` | store mode 0 |
| `rtrue`, `rfalse` | branch offset 1 / 0 (return 1 / 0) |

The branch operand (the last load of `jump`, `jz` .. `jleu`, `jfeq` ..
`jisinf`, `jdeq` .. `jdisinf` and `catch`) takes an absolute target address
or a label; the assembler writes the offset (target - end of instruction +
2) in the smallest width that reaches the target (4 bytes while a label is
not resolved yet). A target that would give offset 0 or 1 is rejected: write
`rfalse` / `rtrue`. A branch operand in any other mode (`sp`, a local,
memory) is the run-time offset itself.

Constant store operands are invalid (xxbyte rejects them too), as are the
unused modes 4 and 12.

Encodings a canonical assembler would not choose carry a marker, which
xxbyte prints and xxasm accepts:

| Marker | Meaning |
|---|---|
| `5:2`, `0:1`, `[0x10]:4`, `local4:2` | an operand with more data bytes than needed |
| `0x2A4:4`, `rfalse:1`, `rtrue:2` | a branch wider than the smallest reaching width |
| `add.2`, `nop.4` | the opcode number in a longer form (0x8000 + n, 0xC0000000 + n) |

Constants 0x80000000-0xFFFFFFFF are the same 32 bits as their negative
values; xxbyte prints the signed form (`-0x80000000`), decimal for
-255..255 and hexadecimal otherwise.

Every instruction is decoded back with xxbyte; the bytes must form exactly
the instruction written.

## Tests

`tests/test_glulx.c` (ctest `xxasm_glulx_roundtrip`):

- every opcode (150) in each opcode form it has (1, 2 and 4 bytes; 1 only
  for numbers below 0x80), 300 random encodings each with random load and
  store modes and data, decoded, printed and assembled at the same address:
  the same bytes and the same text (106,200 round trips in the last run);
- 200,000 random byte strings: each one that decodes makes the same round
  trip (9,525 in the last run);
- a program with labels (backward and forward branches, a call to a label),
  checked against the decoded text;
- fixed encodings and rejected input (operand counts, constant stores,
  widths that do not fit, an opcode number too large for its form, a target
  that gives offset 0, unknown mnemonics).

The decoder itself is checked against glulxa 0.51 (a black box) in xxbyte:
see `xxbyte/tools/glulx/README.md`.

## Limits

- No directives for function headers, strings or the game file header: the
  processor assembles code; data goes in with the generic data directives.
- glulxa's own syntax (`5.b`, `{4}.l`, `(sp)`, `~`) is not accepted.
