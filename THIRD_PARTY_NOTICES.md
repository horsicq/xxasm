# Instruction catalog provenance

The optional native encoders are generated from the sibling cdisasm project's
checked-in instruction descriptors and operand recipes. Their manifests record
the input and output hashes. xxasm builds and runs as C11; regeneration tools
are development tools and do not run during an ordinary build or assembly.

cdisasm code and transformed tables retain its MIT notice in
`LICENSES/cdisasm-MIT.txt`.

The x86 data originates from Intel XED `v2026.08.23`, commit
`0bcb6237345c5066726dcc08b3d87928df3b5b26`, licensed under Apache 2.0.
See `LICENSES/Apache-2.0.txt` and <https://github.com/intelxed/xed>.
The xxasm representation is a further transformation of the cdisasm tables.

The Arm data originates from the open Arm AARCHMRS A-profile FAT 2026-03
package, commit `47b5446cf08ef6a46c86147c7deb0d56caf99d93`.
Copyright 2010-2026 Arm Limited or its affiliates; BSD 3-Clause.
See `LICENSES/BSD-3-Clause-Arm.txt` and the
[AARCHMRS repository](https://kernel.googlesource.com/pub/scm/linux/kernel/git/maz/AARCHMRS/).
The named A64 MRS/MSR convenience table is transformed directly from that
release's `Registers.json`; its separate manifest retains the source version,
license, input hash, and access-direction metadata.

The MIPS form catalog (`src/xxasm_mips_forms.inc`) records fixed opcode bits
and operand-field bit positions from cdisasm's pinned LLVM 21.1.8 MIPS
instruction inventory (`tools/data/mips/llvm_instruction_inventory.json`,
derived from LLVM's MIPS TableGen definitions, Apache-2.0 WITH LLVM-exception;
see `LICENSES/Apache-2.0.txt`), plus mask/value pairs from cdisasm's generated
MIPS tables (MIT; their own provenance is recorded in cdisasm) and MIPS16e
opcode groups transcribed from the MIPS16e ASE specification. No operand
semantics are copied: placement is learned at run time from cdisasm.

These engines use encoding facts and operand recipes. They do not link to XED,
Keystone, LLVM, or another assembler engine at runtime.

The opt-in `6502-undoc` (`6510`) and `z80-undoc` profiles are
community-documented, not manufacturer-documented. Encoding facts are
original transcriptions from groepaz, "NMOS 6510 Unintended Opcodes - No More
Secrets" v1.0 (2025), and Young/Wilmans, "The Undocumented Z80 Documented"
v0.93 (2012), qualified by independent assembler/disassembler results.
Reference URLs, hashes and edition information are recorded in the development
source manifests. GPL oracle implementations and tables are not copied into
MIT runtime sources or shipped as runtime dependencies.

Enhanced HD6309 encodings are community-documented, not manufacturer-documented.
Original facts are transcribed from Chris Burke's *The 6309 Book*, Second
Edition, and Simpson/DeKok's *HD6309 Technical Reference Guide*, qualified by
independent external oracles. CSG65CE02, Hudson HuC6280 and Zilog eZ80 facts
come from their named hardware/software manuals. Source editions, URLs,
SHA256 hashes and corrections are recorded in the development manifests;
the manuals and oracle implementations are not runtime or published inputs.
