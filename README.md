# xxasm

A C11 assembler and command-line tool for x86, ARM, MIPS, Motorola 68000,
ColdFire, PowerPC, and SPU. It outputs raw instruction bytes. Coverage varies
by CPU and operand form.

Release **0.8.0** uses cdisasm **12.20.0**, including exact MPC5777M
`e200z425bn3` and `e200z710n3` VLE profiles with LSP, scalar EFP and MPU
forms. Every encoding is checked by typed decoding. The PPC catalog has
43,853 exact independent assembly pairs, 40 equivalence-only pairs and
64 unverified pairs; strict completeness remains failing. See
[PPC coverage and remaining gaps](docs/ppc_coverage.md#final-remaining-gap-ledger).

Build with CMake and sibling checkouts of `xxfclib` and `cdisasm`.
Link `xxasm::xxasm` or run `xxasm examples/x86.asm -o example.bin --hex`.

See the [assembly guide](docs/ASSEMBLY.md) for syntax, build options, and the C API.
License: [MIT](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md).
