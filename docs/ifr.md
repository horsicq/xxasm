# UEFI HII IFR (ifr)

xxasm assembles the Internal Forms Representation of UEFI HII: the opcode
stream of a forms package (`EFI_HII_PACKAGE_FORMS`), which describes the
form sets, forms, questions and expressions of a firmware setup browser.
It goes through the xxbyte `ifr` family (`XXASM_USE_IFR`, which needs an
xxbyte built with `XXBYTE_USE_IFR`). The source text is what xxbyte
prints. Every assembled opcode is decoded again with xxbyte.

| Processor | Id | Layout |
|---|---|---|
| `ifr` | `XXASM_PROCESSOR_IFR(0)` = 0x8001F000 | IFR opcodes, UEFI 2.10 |

Source: UEFI Specification 2.10, section 33.3.8. **There is no oracle.**
Nothing was compared with another IFR tool; the checks are hand-written
vectors from the structures of the specification, and the round trip
between xxbyte and xxasm. The 100 opcode values and names, the field
order and sizes of every `EFI_IFR_*` structure and the `EFI_IFR_TYPE_*`
values were compared with the EDK II header
`MdePkg/Include/Uefi/UefiInternalFormRepresentation.h` (BSD-2-Clause-Patent,
read for facts only) and agree with it.

Every opcode starts with `EFI_IFR_OP_HEADER`: the opcode byte, then one
byte with the length in bits 0-6 (the whole opcode, 2..127) and the scope
flag in bit 7. xxasm computes the length. All fields are little-endian.

## Syntax

One opcode per line:

```
mnemonic [name=value {, name=value}] [, extra=HEX] [, scope]
```

- The mnemonic is the name in the specification, in lower case, without
  `EFI_IFR_` and `_OP`: `form_set`, `one_of_option`, `end`. Upper case is
  accepted too.
- The fields are those of the opcode's structure, in order, and each one
  is named. xxasm does not reorder them.
- `scope` sets the scope bit. `end` closes a scope. xxasm does not check
  that scopes balance.
- `extra=HEX` adds bytes after the structure.
- `;` and `//` start a comment. `db` lines pass through.

Values:

| Kind | Form |
|---|---|
| number, string id, question id, varstore id, form id, default id | an expression: decimal, `0x` hex, symbols (`name equ value`); a negative value wraps to the field width |
| GUID | `A04A27F4-DF00-4D42-B552-39511302113D` |
| name (varstore) | `"Setup"`, with `\"`, `\\` and `\xNN`; the NUL is added |
| list | space-separated: `values=1 2 3`, `classes=GUID GUID`, `methods=ID@GUID ID@GUID` |
| data, extra | hex digits, two per byte: `data=0A0B` |

Example (what `xxbyte_cli -f ifr -F -A -B` prints; the indentation and
the comments are optional):

```
form_set guid=A04A27F4-DF00-4D42-B552-39511302113D, title=0x2, help=0x3, flags=0x1, classes=93039971-8545-4B04-B45E-32EB8326040E, scope
  varstore guid=A04A27F4-DF00-4D42-B552-39511302113D, id=0x1, size=0x10, name="Setup"
  form id=0x1, title=0x2, scope
    numeric prompt=0x5, help=0x6, question=0x1, varstore=0x1, varinfo=0x0, qflags=0x0, flags=0x10, min=0x0, max=0xA, step=0x1, scope
      default id=0x0, type=0x0, value=0x3
    end
    suppress_if scope
      eq_id_val question=0x1, value=0x0
      ref prompt=0xB, help=0x6, question=0x3, varstore=0x0, varinfo=0x0, qflags=0x0, form=0x2
    end
  end
end
```

## Opcodes and fields

`QH` is the question header: `prompt, help, question, varstore, varinfo,
qflags` (`EFI_IFR_QUESTION_HEADER`; `varinfo` is `VarName` or
`VarOffset`). A part in brackets is optional and is read by the length;
optional parts are left out from the first missing one on.

| Opcode | Mnemonic | Fields |
|---|---|---|
| 0x01 | `form` | id, title |
| 0x02 | `subtitle` | prompt, help, flags |
| 0x03 | `text` | prompt, help, text2 |
| 0x04 | `image` | id |
| 0x05 | `one_of` | QH, flags [, min, max, step] |
| 0x06 | `checkbox` | QH, flags |
| 0x07 | `numeric` | QH, flags [, min, max, step] |
| 0x08 | `password` | QH, min, max |
| 0x09 | `one_of_option` | option, flags, type [, value] |
| 0x0C | `action` | QH [, config] |
| 0x0D | `reset_button` | prompt, help, default |
| 0x0E | `form_set` | guid, title, help [, flags] [, classes] |
| 0x0F | `ref` | QH [, form] [, refquestion] [, formset] [, devicepath] |
| 0x10, 0x11 | `no_submit_if`, `inconsistent_if` | error |
| 0x12 | `eq_id_val` | question, value |
| 0x13 | `eq_id_id` | question1, question2 |
| 0x14 | `eq_id_val_list` | question, count [, values] |
| 0x18, 0x3F | `rule`, `rule_ref` | id |
| 0x1A, 0x1B | `date`, `time` | QH, flags |
| 0x1C | `string` | QH, min, max, flags |
| 0x1D | `refresh` | interval |
| 0x1F | `animation` | id |
| 0x23 | `ordered_list` | QH, max, flags |
| 0x24 | `varstore` | guid, id, size [, name] |
| 0x25 | `varstore_name_value` | id, guid |
| 0x26 | `varstore_efi` | id, guid, attributes [, size] [, name] |
| 0x27 | `varstore_device` | devicepath |
| 0x2B, 0x2C | `get`, `set` | varstore, varinfo, type |
| 0x40 | `question_ref1` | question |
| 0x42-0x45 | `uint8`, `uint16`, `uint32`, `uint64` | value |
| 0x49, 0x4C | `to_string`, `find` | format |
| 0x4E | `string_ref1` | string |
| 0x51 | `question_ref3` | [devicepath] [, guid] |
| 0x59 | `span` | flags |
| 0x5B | `default` | id, type [, value] |
| 0x5C | `defaultstore` | name, id |
| 0x5D | `form_map` | id [, methods] |
| 0x5F | `guid` | guid [, data] |
| 0x60 | `security` | permissions |
| 0x62 | `refresh_id` | group |
| 0x63 | `warning_if` | warning, timeout |
| 0x64 | `match2` | syntax |

The other 50 opcodes have no fields: `suppress_if` (0x0A), `locked`,
`and`, `or`, `not`, `gray_out_if`, `disable_if`, `to_lower`, `to_upper`,
`map`, `version`, `end` (0x29), `match`, `read`, `write`, `equal`,
`not_equal`, `greater_than`, `greater_equal`, `less_than`, `less_equal`,
`bitwise_and`, `bitwise_or`, `bitwise_not`, `shift_left`, `shift_right`,
`add`, `subtract`, `multiply`, `divide`, `modulo`, `question_ref2`,
`true`, `false`, `to_uint`, `to_boolean`, `mid`, `token`, `string_ref2`,
`conditional`, `zero`, `one`, `ones`, `undefined`, `length`, `dup`,
`this`, `value`, `catenate`, `modal_tag`.

Sizes that depend on other fields:

- `min`, `max`, `step` of `one_of` and `numeric` are `1 << (flags & 3)`
  bytes each.
- The value of `one_of_option` and `default` follows `type`
  (`EFI_IFR_TYPE_*`):

  | type | Fields |
  |---|---|
  | 0, 1, 2, 3 | `value` (1, 2, 4, 8 bytes) |
  | 4 (boolean) | `value` (1 byte) |
  | 5 (time) | `hour, minute, second` |
  | 6 (date) | `year, month, day` |
  | 7 (string) | `value` (a string id) |
  | 0x0C (ref) | `question, form, formset, devicepath` |
  | others | none; write the bytes with `extra=` |

- `classes` of `form_set` has `flags & 3` GUIDs, and `values` of
  `eq_id_val_list` has `count` numbers. xxasm rejects a list of another
  length.

Flag fields (`flags`, `qflags`, `attributes`) are plain numbers. xxasm
has no names for the flag bits.

## The GUID opcode

`guid guid=GUID, data=HEX` is `EFI_IFR_GUID_OP` with any payload. The
UEFI specification defines no payloads. Five forms of the EDK II "Tiano"
extension (`EFI_IFR_TIANO_GUID` 0F0B1735-87A0-4193-B266-538C38AF48CE plus
a one-byte extended opcode) have their own mnemonics:

| Mnemonic | Extended opcode | Fields |
|---|---|---|
| `tiano_label` | 0 | number |
| `tiano_banner` | 1 | title, line, align |
| `tiano_timeout` | 2 | timeout |
| `tiano_class` | 3 | class |
| `tiano_subclass` | 4 | subclass |

These five are not from the UEFI specification. They follow the EDK II
convention (MdeModulePkg, BSD-2-Clause-Patent) as recalled; they were not
checked against EDK II sources or tools (the header named above does not
define them). xxbyte prints them only when the
length matches exactly, and `guid ... data=` always works instead.

## Checks

`tests/test_ifr.c`:

- every opcode 0x01..0x64 at every length 2..127, with and without the
  scope bit, with eight payload fills: each one that xxbyte decodes is
  printed and assembled, and must give the same bytes. All 105 forms (100
  opcodes and the 5 `tiano_*` forms) must come up;
- random opcode streams with undecodable bytes in them, listed by
  `xxbyte_disasm_file` without addresses and bytes, assemble back to the
  same bytes;
- syntax vectors: symbols, comments, upper case, lists, names with
  escapes, and rejected input.

## Limits

- Spec-only; no oracle (see above).
- xxasm assembles the opcode stream only. It does not write the package
  header, the package list or string packages, and it does not check
  scopes, ids or expressions.
- A field whose size depends on `flags`, `type` or `count` needs that
  field to be known in the first pass (a constant or an earlier symbol).
- Flag bits and `EFI_IFR_TYPE_*` values have no names.
