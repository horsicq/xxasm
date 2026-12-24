# Tcl bytecode (tcl86, tcl90)

xxasm assembles the bytecode of Tcl's bytecode engine, as Tcl 8.6 and 9.0
compile it, through the xxbyte `tcl` family (`XXASM_USE_TCL`, which needs
an xxbyte built with `XXBYTE_USE_TCL`). The instruction tables are
xxbyte's, taken from the interpreters' own `TclGetInstructionTable()`;
every assembled instruction is decoded again with xxbyte.

| Processor | Id | Tables |
|---|---|---|
| `tcl86` | `XXASM_PROCESSOR_TCL(0x0806)` = 0x80009806 | Tcl 8.6 (190 opcodes) |
| `tcl90` | `XXASM_PROCESSOR_TCL(0x0900)` = 0x80009900 | Tcl 9.0 (191 opcodes) |
| `tcl` | same as `tcl90` | |

## Syntax

One instruction per line, as xxbyte prints it (which is the text of
`tcl::unsupported::disassemble` without the `(pc)` column):

```
push1 0
push4 300
loadScalar1 %v2
incrScalar1Imm %v2 +5
jump1 -9
jumpTrue4 +148
listIndexImm end-1
listRangeImm 1 end
strclass alnum
returnImm +1 0
startCommand +13 1
jumpTable 0
unsetScalar 0 %v16
```

- Mnemonics are the table names (`foreach_start`, `tclooNext`),
  case-insensitive. 8.6 has `lor`, `land`, `callBuiltinFunc1`,
  `callFunc1`, `foreach_start4`, `foreach_step4` and `dictDone`; 9.0 has
  `dictGetDef`, `strlt`, `strgt`, `strle`, `strge`, `lreplace4`,
  `constImm` and `constStk`. Opcode numbers differ between the two from
  `lor` on.
- Operands are separated by blanks or commas. Numbers are decimal or `0x`
  hexadecimal.
  - INT1 / INT4: signed (`+1`, `-5`, `1`).
  - UINT1 / UINT4: unsigned; `tcl86` also takes the sign-extended 64-bit
    number Tcl 8.6 prints for a UINT4 from 2^31 (`list
    18446744073709551615` is `list 4294967295`).
  - IDX4 (list and string indexes): `end`, `end-N` or a signed index
    (`-1` is "before the start").
  - LVT1 / LVT4 (compiled locals): `%vN` or `N`.
  - LIT1 / LIT4 (literals) and AUX4 (aux data: jump tables, foreach and
    dict update info): the index.
  - OFFSET1 / OFFSET4: the signed byte offset from the instruction
    (`jump1 +8`), as the disassembler prints it.
  - SCLS1: `alnum alpha ascii control digit graph lower print punct space
    upper word xdigit` or 0..12.
- `#` starts a comment, so the disassembler's `# "puts"`, `# var "x"`,
  `# temp var 16`, `# pc 45` and `# next cmd at pc ...` are ignored, and so
  is `;`. A leading `(pc)` is skipped: `(43) jump1 +8 	# pc 51`
  assembles.
- Only instructions are assembled: the literal, compiled-local and aux
  tables of a ByteCode are not, their indexes are plain operands.

## Checks

`tests/test_tcl.c` (`xxasm_tcl_tests`), for both processors:

- every opcode with edge and random operand values, and with every value
  of a 1-byte first operand: decoded, printed plainly, in uppercase and
  with a decode context (which adds the disassembler's comments), and
  assembled again to the same bytes;
- random byte strings: every instruction that decodes, listed one per
  line, assembles as one source to the same bytes;
- disassembler lines with `(pc)` and comments; rejected input (operands
  out of range, unknown mnemonics, the other release's instructions,
  wrong operand counts).

90,539 assemblies round-trip. xxbyte's own decoder is checked against the
interpreters' disassembler (tclsh 8.6.15, 8.6.18 and 9.0.4) by
`tools/tcl/tcl_diff.py` in xxbyte.
