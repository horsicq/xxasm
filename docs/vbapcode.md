# VBA p-code (Office macros)

Select `vba3pcode` (Excel 5, Office 95), `vba5pcode` (Office 97),
`vba6pcode` (Office 2000-2007), `vba7pcode` (32-bit Office 2010 and later) or
`vba7-64pcode` (64-bit Office), and `vba5pcode-be` / `vba6pcode-be` for the
big-endian Mac p-code. Output is raw p-code for one module line or more; no
`_VBA_PROJECT`, `dir` stream, identifier table or compound file is created.

```
processor vba7pcode
LitStr 0x0005 "Hello"
ArgsCall (Call) id_0212 0x0001
Ld/0x08 id_0208
OnGoto 0x0004 id_0208, id_020A
```

The syntax is what xxbyte prints for the `vba` family.

- **Exact form** (`XXBYTE_FORMAT_EXACT`, `xxbyte_cli --exact`): the mnemonic
  carries the op type (`Ld/0x08`, `Imp/0x00`), every identifier is `id_XXXX`,
  object, function, variable, record, type and context offsets are `imp_XXXX`,
  `func_XXXXXXXX`, `var_XXXXXXXX` (plus its 16-bit word for op type 0x10),
  `rec_`, `type_`, `context_` (plus the second dword on 64-bit VBA7), and all
  inline data is a byte count followed by hex bytes. This form is lossless: it
  assembles back to the same bytes (the pad byte after odd-length data is
  zero).
- **Default form** (pcodedmp style) is accepted where it is unambiguous:
  op-type prefixes such as `(Call)`, `(Lng)`, `(Public Const)`, `(True)`,
  `(Preserve)`, `(Base 1)`, `(Resume Next)`, `(Next)`, `(WithEvents)` and
  `(For Binary Access Read Lock Write)`, a type-declaration suffix on the first
  name (`Ld x$`), `[name]`, built-in names (`MsgBox` is not one: names from
  the project's identifier table must be written `id_XXXX`), comma-separated
  label lists and `"text"` strings. Strings are literal between the first and
  the last quote except `\xNN`; a string that ends with a backslash or that
  holds a comment character after an odd number of quotes needs the exact
  form. Op-type bits the default form does not print (for example 0x10 on
  `DictSt`) come out as 0.

Every encoding comes from xxbyte's VBA opcode table
(`xxbyte_vba_opcode_of`, `xxbyte_vba_opcode_operands`) and is decoded again
by xxbyte before it is emitted. `tests/test_vbapcode.c` checks all 65,536
opcode words of each of the seven modes with three operand fillers: 341,330
exact lines rebuild their bytes and 338,642 default lines assemble to an
instruction that prints the same text (2,688 are rejected: odd-length label
tables and strings the default form cannot spell).

The opcode numbering was learned by probing pcodedmp 1.2.6 as a black-box
oracle; none of its (GPL) code or tables is part of xxbyte or xxasm.

`XXASM_USE_VBAPCODE` requests the backend. Like `XXASM_USE_VBPCODE` it is
effectively disabled when no compatible VBA-enabled xxbyte is available, and
`xxasm_has_vbapcode()` reports effective availability. When xxasm builds its
own xxfclib runtime the code-page sources are added, because xxbyte's VBA
project listing decodes strings in the project's code page.
