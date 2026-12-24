# Classic BPF (cbpf, cbpf-be, cbpf-bsd, cbpf-bsd-be)

xxasm assembles classic BPF: the packet filter programs of BSD bpf(4),
Linux socket filters (`struct sock_filter`) and seccomp. It goes through
the xxbyte `cbpf` family (`XXASM_USE_CBPF`, which needs an xxbyte built
with `XXBYTE_USE_CBPF`). The source text is what xxbyte prints, which is
libpcap's `bpf_image` text as `tcpdump -d` prints it. Every assembled
instruction is decoded again with xxbyte and must give the same fields.

This is not eBPF. The extended BPF of the Linux kernel is a separate
family with another instruction format.

| Processor | Id | Layout |
|---|---|---|
| `cbpf` | `XXASM_PROCESSOR_CBPF(0)` = 0x80016000 | little-endian, Linux names |
| `cbpf-be` | `XXASM_PROCESSOR_CBPF(1)` = 0x80016001 | big-endian, Linux names |
| `cbpf-bsd` | `XXASM_PROCESSOR_CBPF(2)` = 0x80016002 | little-endian, BSD |
| `cbpf-bsd-be` | `XXASM_PROCESSOR_CBPF(3)` = 0x80016003 | big-endian, BSD |

Each instruction is 8 bytes: `uint16_t code; uint8_t jt; uint8_t jf;
uint32_t k`. `code` and `k` are in the processor's byte order. The mode
is the xxbyte mode: bit 0 is big-endian and bit 1 is the BSD dialect.

## Syntax

There is one instruction per line. A line may start with the `(NNN)`
instruction number that `tcpdump -d` prints. If it does, the number must
match the instruction's position (origin + 8 * NNN).

```
(000) ldh      [12]
(001) jeq      #0x800           jt 2	jf 5
(002) ldxb     4*([14]&0xf)
(003) ld       [x + 14]
(004) ret      #262144
(005) ret      #0
```

- Loads:
  - `ld #k | #pktlen | [k] | [x + k] | M[k]`
  - `ldh` and `ldb` take `[k]` or `[x + k]`.
  - `ldx #k | #pktlen | M[k]`
  - `ldxb 4*([k]&0xf)`
- Stores: `st M[k]`, `stx M[k]`.
- ALU: `add sub mul div mod and or xor lsh rsh`, each with `#k` or `x`.
  Also `neg`, `tax` and `txa`.
- Jumps:
  - `ja T` (`jmp` is an alias);
  - `jeq`, `jgt`, `jge` and `jset`, each as `#k | x jt T jf F`. A comma
    may come before `jt`.
- Returns: `ret #k`, plus `ret` or `ret a` for the return of A.
- `k`:
  - a number or an expression, in decimal or `0x` hexadecimal;
  - negative values wrap to 32 bits (`ld #-1` is k = 0xFFFFFFFF);
  - values outside -2^31 .. 2^32-1 are rejected.
- Linux ancillary words: `cbpf` and `cbpf-be` take `[proto]`, `[type]`,
  ... `[vlan_tpid]` for the absolute loads at SKF_AD_OFF + 4n
  (k = 0xFFFFF000 + 4n). The BSD processors reject these names, because
  BSD prints such loads numerically (`ld [-4052]`).
- Jump targets:
  - A plain number is an absolute instruction number, as tcpdump prints
    it.
  - Anything else is an expression that gives a byte address, such as a
    label. It must name a later instruction.
  - jt and jf must fit in 0..255 after subtracting the next instruction's
    number. `ja` takes a 32-bit offset.
- Unused fields: `{jt=N, jf=N, k=N}` after an instruction sets the fields
  that it does not use. This is the suffix that xxbyte prints with
  `XXBYTE_FORMAT_EXACT`, so such words also read back exactly. It may not
  set a field that the instruction uses.
- `;` starts a comment. Mnemonics are case-insensitive.
- Labels and xxasm's common directives work as in the other processors.
- `unimp` and listing `db` lines are rejected. A word that does not
  decode cannot be written as an instruction.

## Checks

`tests/test_cbpf.c` (`xxasm_cbpf_tests`) runs these checks in all four
processors:

- **opcodes:** every one of the 49 opcodes, with many jt/jf/k patterns and
  at many instruction numbers. Each one is decoded, printed both plain and
  in the `(NNN)` form, and assembled again to the same bytes.
- **exact:** random instruction words with nonzero unused fields. Their
  `XXBYTE_FORMAT_EXACT` text must assemble to the same bytes.
- **programs:** random programs, listed by `xxbyte_disasm_file` with no
  address and no bytes (that is, `tcpdump -d` text), must assemble back to
  the same bytes.
- **vectors:** labels, the comma before `jt`, the ancillary names, `ret` /
  `ret a`, negative k, and rejected input. The rejected input covers:
  - a wrong `(NNN)`;
  - targets that are out of range or backwards;
  - a missing `jt` / `jf`;
  - wrong operand kinds;
  - k out of range;
  - a repeated or used field in `{...}`;
  - `unimp`;
  - `db`.

The last run printed `cbpf: 49 opcodes, 366024 round trips (160080 exact
random), 3000 programs`, with 0 failures under ASAN/UBSAN.

xxbyte's own decoder is checked against libpcap 1.11.1's `bpf_image`, and
against `tcpdump -d` (tcpdump 4.99.7), by `tools/cbpf/cbpf_pcap_diff.py`
in xxbyte. That script finds 0 differences. See `tools/cbpf/README.md`
in xxbyte.
