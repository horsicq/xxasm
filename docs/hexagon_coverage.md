# xxasm Hexagon (QDSP6) coverage

The Hexagon backend (`src/xxasm_hexagon.c`, `XXASM_ENABLE_HEXAGON`) uses cdisasm's Hexagon form table
(`USE_ARCH_HEXAGON`) to assemble the LLVM syntax that llvm-objdump-21 prints. The oracles are LLVM 21.1.8
llvm-mc-21 and llvm-objdump-21. They are used as black boxes: only their text and bytes are compared.

## Syntax

- **Packets.** `{ insn; insn }`, or one instruction per line between `{` and `}`. A packet may end with
  `:endloop0`, `:endloop1` or `:endloop01`. A line outside braces is a packet of its own (auto-packet).
- **Immediates and registers.**
  - Immediates take `#`. Write `##` to force a constant extender.
  - A printed `immext(#...)` is dropped, as llvm-mc does. Its value comes from the extended operand.
  - Registers, pairs (`r1:0`, `v3:2`, reversed `v2:3`), control, system and guest registers are written as
    llvm-objdump prints them. `sp`, `fp` and `lr` are also accepted.
- **Branch targets.**
  - Numeric branch and loop targets are PC-relative offsets, as in llvm-mc.
  - Labels and `$` expressions are resolved against `org`.
  - An offset in [2^31, 2^32) is taken as negative. llvm-mc rejects these, but llvm-objdump prints such targets.
- **New-value operands.**
  - `rN.new` / `vN.new` name a producer earlier in the packet. The 3-bit field is computed as llvm-objdump
    decodes it (probed):
    - A vector consumer (vmem store) counts only HVX instructions.
    - A pair producer selects its register with bit 0.
    - `vtmp.new` names a `.tmp` load.
- **Compound instructions.**
  - `p0 = cmp.eq(...); if (p0.new) jump:nt X` and similar pairs are joined into one compound word, as llvm-mc
    does. This happens only when the compound form takes the operands (p0/p1 and its target range).
  - When the compound would need an immext but two separate words would not, the words stay separate.
- **Duplexes.**
  - Two instructions that both have sub-instruction forms of a valid duplex class are packed into one duplex
    word. The packet must have no new-value operands.
  - The preferred form, in order: the one whose literal immediates match the text as written; then one without
    an extender; then one with fewer operands.
  - An instruction that exists only as a sub-instruction (e.g. `if (!p0) jumpr r31` next to a load) must pair.
- **Hints.** A conditional `jump`/`jumpr` without `:t`/`:nt` is taken as `:nt`, as llvm-mc does.
- **Extenders.**
  - An extender is added when a value does not fit the field.
  - Forms that are valid only after an immext (absolute-set, `##U32` addressing) always get one.
  - A misaligned branch offset is an error, unless the operand is extended (llvm-objdump prints such
    targets).
- **Verification.**
  - Every packet is decoded again by cdisasm on the selected processor. It must give back the same forms and
    operand values, and it must pass the packet rules cdisasm models:
    - .new-predicate writers;
    - at most two branches;
    - no branch in an end-of-loop packet;
    - register conflicts.
  - A packet that fails this check is an error.

Processors (`processor NAME` or `-p NAME`) are the cdisasm CPU ids: `hexagon` (everything LLVM 21 decodes),
`hexagonv5` ... `hexagonv79` (scalar), and `hexagonv60-hvx` ... `hexagonv79-hvx` (with 128-byte HVX of that
version).

## Results

| Check | Result |
| --- | --- |
| Syntax test `tests/test_hexagon.c` | 48 checks, 0 failures |
| Catalog round trip `tests/test_hexagon_catalog.c` | 2495 forms, 2441 sampled (48 reject rows are skipped; 6 forms gave no sample that decodes on the all-features id), 19452 pass, 76 pass with the extender left out (the value fits), 0 gaps, 0 mismatches |
| llvm-mc cross-check `tools/validation/hexagon_mc_crosscheck.py` (cdisasm) | 5649 packets, 0 differ, 0 mc-only (below) |

### llvm-mc cross-check

The source packets are printed by llvm-objdump-21 for these cases:
- every 32-bit, new-value, .new-predicate and duplex form, with random fields;
- extended forms after an immext;
- packets of 2 to 4 valid words.

Each packet is assembled by llvm-mc-21 (`-mcpu=hexagonv79`, all features, one run per packet) and by xxasm.
When the bytes differ, both results are decoded by llvm-objdump-21.

| Class | Packets | Meaning |
| --- | --- | --- |
| exact | 5277 | the same bytes |
| same-set | 217 | different bytes that decode to the same instructions (llvm-mc reorders by slot and pairs duplexes differently; xxasm keeps source order) |
| mc-range | 21 | llvm-mc encodes a numeric branch offset that does not fit and the target wraps, with no error; xxasm adds an immext and decodes to the source text |
| hint | 11 | `if (p0) jumpr r31` without a hint: xxasm uses the duplex sub-instruction (printed without a hint), llvm-mc uses 32-bit `jumpr:nt` |
| differ | 0 | different instructions (unexplained) |
| xxasm-only | 120 | llvm-mc rejects the text llvm-objdump printed: 58 branch/loop targets >= 2^31, 35 unaligned extended targets, 25 scalar new-value consumers of a vector producer, 1 empty packet left from a lone immext, 1 packet llvm-mc cannot place in slots |
| mc-only | 0 | xxasm rejects what llvm-mc takes |
| neither | 3 | both reject: `q`-register `.new` producers of scalar consumers |

## Not covered

- Packet resource rules are not modelled: slots, HVX resources, double writes, stores in slot 0. xxasm accepts
  any packet that cdisasm decodes back. llvm-mc may still reject it (the rejection is decode-equivalent in
  llvm-objdump).
- llvm-mc's slot reordering and its exact duplex choice are not reproduced. The bytes differ, but the decoded
  instructions are the same.
- Assembler directives beyond the shared xxasm set (`org`, `.set`, labels, `processor`), relocations and
  symbolic `##sym@...` operands are not supported.
