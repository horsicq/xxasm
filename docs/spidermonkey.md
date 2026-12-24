# SpiderMonkey bytecode (JSOp)

The `spidermonkey` processor (`spidermonkey162` is the same) assembles the
bytecode of Mozilla's JavaScript engine, release 162, one instruction per
line, in the text xxbyte prints (`xxbyte_cli -f spidermonkey`, or the
bytecode lines of `xxbyte_cli -f spidermonkey -F file.xdr` without the
address and byte columns). It needs an xxbyte built with the SpiderMonkey
family (`XXASM_USE_SPIDERMONKEY`, on by default when that xxbyte is
available). Processor id: `XXASM_PROCESSOR_SPIDERMONKEY(162)` =
`0x8000C0A2`.

```
        org 0
top:    LoopHead 0, 1
        GetArg 0
        JumpIfFalse done        ; jumps are written as targets
        Int8 -3
        Double 1.5
        TableSwitch done, 1, 3, 0
        Goto top
done:   RetRval
```

- Mnemonics are the engine's opcode names (239 in release 162; case does
  not matter). Opcode numbers and operand layouts come from xxbyte, and
  every assembled instruction is decoded again by xxbyte.
- Integers are expressions (labels, `0x..`, arithmetic) and must fit the
  field: u8, i8 (Int8), u16 (argc, argument index, hops), u24 (local,
  resume index, slot), u32 (GC-thing, atom, object, scope... indexes, IC
  index) and i32 (Int32, TableSwitch low/high).
- Jump operands (Goto, JumpIfFalse, ..., the TableSwitch default) are
  absolute addresses in the script's bytecode; the instruction stores the
  signed 32-bit distance from its own address. Use `org` to assemble at the
  address a listing shows.
- `TableSwitch default, low, high, firstResumeIndex`: the case targets are
  not in the instruction but in the script's resume-offset table, which is
  outside the bytecode (xxasm writes the instruction only).
- `Double` takes a decimal number (the shortest round-trip form xxbyte
  prints), `inf`, `-inf`, `nan` (the canonical 0x7FF8000000000000) or
  `nan(0x7FF8000000000001)` for any other NaN bit pattern.
- `; ...` comments are ignored, so the GC-thing names that the file
  listing appends to an instruction can stay.

Only the bytecode is assembled: no XDR container, GC-thing lists, scope or
try notes are produced. Release 162 is the only mode (see
`xxbyte/tools/spidermonkey/README.md` for how the opcode table was taken
from the 162.0.2 js shell and why other releases differ).

`tests/test_spidermonkey.c` decodes every opcode with eight operand
patterns, prints it and assembles it again at its address (the bytes must
come back), does the same for Double special values and 2000 random bit
patterns, and for 400 random instruction streams assembled as one source;
labels and rejected input have their own cases.
