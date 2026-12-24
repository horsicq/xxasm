# Emacs Lisp byte-code (ELC)

xxasm assembles the code string of an Emacs Lisp byte-code function object
(the `CODE` of `#[ARGS CODE CONSTANTS DEPTH ...]` in a `.elc` file) from the
text that xxbyte prints for the ELC family, one instruction per line. Every
instruction is decoded again with xxbyte in the processor's mode before it is
accepted. The constants vector, the argument descriptor and the depth are not
part of the output: the assembler produces the bytes of the code string.

## Processors

| Processor | Mode | Opcode set |
|---|---|---|
| `elc`, `elc30` | 30 | Emacs 26-30: everything below plus `switch`; no `unbind-all`, no relative jumps |
| `elc26` | 26 | the same set as `elc` |
| `elc25` | 25 | Emacs 24.4-25: `pophandler`, `pushconditioncase`, `pushcatch`; `unbind-all` and `Rgoto*` |
| `elc24` | 24 | Emacs 24.1-24.3: lexical binding (`stack-ref`, `stack-set`, `stack-set2`, `discardN`) |
| `elc19` | 19 | Emacs 19-23: dynamic binding only |

The processor id is `XXASM_PROCESSOR_ELC(mode)` = `0x8000B000 | mode`, with
the mode the Emacs major version (the xxbyte ELC mode). `xxasm_has_elc()`
reports whether the processor is compiled in (`XXASM_USE_ELC`, which needs
an xxbyte built with the ELC family).

## Syntax

```
MNEMONIC                  dup, return, string=, switch, save-excursion
MNEMONIC N                constant 5, varref 0, varset 2, varbind 1,
                          call 2, unbind 1, stack-ref 3, stack-set 2,
                          listN 5, concatN 5, insertN 5,
                          discardN 2, discardN-preserve-tos 1
MNEMONIC byte N           the one-byte operand form of varref, varset,
MNEMONIC word N           varbind, call, unbind and stack-ref, the two-byte
                          form of those and of constant (constant2) and
                          stack-set (stack-set2)
constant2 N, stack-set2 N always the two-byte form
goto TARGET               goto, goto-if-nil, goto-if-not-nil,
                          goto-if-nil-else-pop, goto-if-not-nil-else-pop,
                          pushcatch, pushconditioncase (absolute 16-bit
                          offsets) and Rgoto, Rgoto-if-nil, ... (one-byte
                          relative jumps, elc19-elc25 only)
label:                    a label; TARGET may be a label or an expression
db 0x80                   raw bytes
```

Without a width keyword the assembler picks the encoding bytecomp uses: the
index in the opcode for 0-5 (1-5 for `stack-ref`; `stack-ref 0` is the
one-byte form, bytecomp writes `dup`), one operand byte up to 255, two above;
`constant` in the opcode for 0-63, `constant2` above; `stack-set` up to 255,
`stack-set2` above. xxbyte prints `byte N` / `word N` exactly when an
encoding is longer than that, so decode, print and assemble give the same
bytes for every encoding. Mnemonics are case-insensitive (the uppercase
listing reads back). `;` starts a comment, so the constant names that the
xxbyte file listing appends (`varref 0    ; x`) are ignored. A line is never
a `name = value` assignment (`string=` is a mnemonic).

Jump targets are offsets in the code string: keep the origin at 0 (the
default) so that labels have those values. A relative jump encodes
`target - (pc + 2) + 128`, which must be 0-255.

## Tests

`tests/test_elc.c` (ctest `xxasm_elc_roundtrip`): every opcode byte of every
processor with 15 operand values is decoded by xxbyte, printed and assembled
again to the same bytes (3053 forms); 4000 random byte strings, listed with
`db` for the bytes that do not decode, assemble to the same bytes; fixed
vectors for labels, aliases, width keywords and rejected input (opcodes
outside the processor's set, operands out of range, missing operands).
