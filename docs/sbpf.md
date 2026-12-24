# Solana sBPF

`src/xxasm_sbpf.c` assembles Solana sBPF instructions (SBPFv0 to SBPFv4)
from the text that xxbyte prints for `XXBYTE_FAMILY_SBPF`. That text is the
text of the disassembler of the anza-xyz `solana-sbpf` crate 0.32.0
(Apache-2.0), so a decoded, printed instruction assembles back to an
instruction that prints the same, and raw program listings of
`xxbyte_disasm_file` assemble back to the program.

The backend needs an xxbyte built with sBPF (`XXBYTE_USE_SBPF`); it is
enabled by `XXASM_USE_SBPF` (default ON when such an xxbyte is available).
`xxasm_has_sbpf()` reports it at run time. It is separate from the eBPF
processors.

## Processors

| Name | Id | Version |
|---|---|---|
| `sbpf` | `XXASM_PROCESSOR_SBPF(3)` = 0x80019003 | SBPFv3 |
| `sbpfv0` .. `sbpfv4` | 0x80019000 .. 0x80019004 | SBPFv0 .. SBPFv4 |

What the version changes:

| | v0, v1 | v2 | v3, v4 |
|---|---|---|---|
| `lddw`, `le*`, `neg32/64`, `mul/div/mod` | yes | no | yes |
| PQR (`lmul32/64`, `uhmul64`, `shmul64`, `udiv`, `urem`, `sdiv`, `srem`) | no | yes | no |
| loads/stores | classes 1-3 (`0x61` ..) | moved into ALU32/ALU64 (`0x2c` ..) | classes 1-3 |
| `hor64` | no | yes | no |
| JMP32 (`jeq32` .. `jsle32`) | no | no | yes |
| `callx rN` register in | imm | src | dst |
| `call` | the loader's key (hash) | the loader's key | src 1: pc-relative; src 0 = `syscall` |

## Syntax

One instruction per line; names are case-insensitive; `;` starts a
comment; `name:` defines a label.

```
add64 r1, -5            ; ALU with an immediate (-2^31 .. 2^32-1) or a register
mov32 r2, r3
neg64 r3
le16 r2                 ; le16/le32/le64, be16/be32/be64 (and the other widths the crate prints, be7)
lddw r1, 0x1122334455667788    ; two slots, any 64-bit value
ldxw r1, [r10-0x8]      ; [rN], [rN+off], [rN-off]: off is an expression, -32768..32767
stb [r10-0x1], 255
stxdw [r10-0x8], r1
ja loop                 ; a label or byte address (8 per slot)
jeq r1, 7, lbb_12       ; an undefined lbb_N is slot N (address 8 * N)
jsgt32 r1, r2, done     ; v3, v4
syscall sol_log_        ; a known syscall name (xxbyte_sbpf_syscall_at) or a hash
call helper             ; v3/v4: pc-relative, src 1; "call 7" = src 2, imm 7
call function_13        ; v0..v2: the key of the function at slot 13 (murmur3 of the pc)
call entrypoint         ; v0..v2: the key of "entrypoint"
callx r3
exit
```

* A leading `N:` (the slot numbers of a raw `xxbyte_disasm_file` listing,
  `3: call lbb_4`) is skipped, and the `; version Vn` line and the labels
  of an ELF listing are a comment and labels, so both listings assemble
  as they are.
* `[invalid]` targets (outside the program) and `unknown opcode=` lines
  cannot be assembled.
* Fields the text does not show are 0 (for example `src` of an ALU
  immediate instruction, `off` of a call).

Every encoded instruction is decoded again with xxbyte (same size and
opcode) before it is emitted.

## Tests

`tests/test_sbpf.c` (`xxasm_sbpf_tests`):

* every opcode of every version (508 opcode/version pairs) with registers,
  offsets and immediates at the edges, in canonical form: decode, print,
  assemble, same bytes (127,000 round trips);
* 3,000 random valid programs of up to 60 slots, assembled from their raw
  `xxbyte_disasm_file` listing (slot numbers, `lbb_N` targets);
* the listing of an SBPFv3 ELF with function labels;
* spellings, expressions and rejected input (version gating, ranges,
  undefined labels, `[invalid]`).

The instruction text itself is checked against the crate by xxbyte's
`tools/sbpf/sbpf_diff.py` (see `xxbyte/tools/sbpf/README.md`).
