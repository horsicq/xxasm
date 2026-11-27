# xxasm

A C11 assembler and command-line tool for x86, ARM, MIPS, Motorola 68000,
ColdFire, PowerPC, and SPU. It outputs raw instruction bytes. Coverage varies
by CPU and operand form.

Build with CMake and sibling checkouts of `xxfclib` and `cdisasm`.
Link `xxasm::xxasm` or run `xxasm examples/x86.asm -o example.bin --hex`.

See the [assembly guide](docs/ASSEMBLY.md) for syntax, build options, and the C API.
License: [MIT](LICENSE). See [third-party notices](THIRD_PARTY_NOTICES.md).
