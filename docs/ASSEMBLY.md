# xxasm reference

Commands and inline paths are relative to the project root.

xxasm 0.9.0 is a pure C11 assembler library and command-line tool for flat instruction bytes
(shellcode). Native targets include x86 in 16/32/64-bit mode, ARM A32, Thumb T32 and ARM64 A64,
MIPS (MIPS I-V, MIPS32/MIPS64 Release 1-6, microMIPS, MIPS16e, nanoMIPS and
the vendor extensions cdisasm decodes; see [MIPS](#mips)) and the Motorola 68000
family (68000-68060, CPU32, 68881/68882, 68030/68040/68851 MMU), ColdFire
(ISA_A-ISA_C, MAC/EMAC, FPU; see [M68K](#m68k)), and PowerPC
(classic, VMX, paired-single, 64-bit/server, Book-E/SPE, VLE and A2/QPX
subsets; see [PowerPC](#powerpc)), and the separate SPU ISA
(required ISA 1.0 plus an explicit optional ISA 1.2 profile; see [SPU](#spu)).
It emits no PE/ELF/Mach-O headers, object files, relocations, imports or linker
stubs. Instructions are constructed directly by C opcode functions.

The optional extra backend uses the complete checked-in cdisasm instruction
catalogs as encoding recipes. Catalog retention and verified assembly coverage
are separate: the extended audit still identifies operand-form gaps. This
release does not claim that every instruction and operand combination works.
Unsupported forms produce a source-line error.

## Build

With the existing sibling `../xxfclib` and `../cdisasm` directories:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel 4
build/Release/xxasm.exe examples/x86.asm -o example.bin --hex
```

For other C11 toolchains, select the appropriate CMake generator. There is no
Qt, C++, Python, NASM, Keystone or external assembler runtime dependency.

All 47 native backend options default to `ON`. Set an
`XXASM_ENABLE_<ARCH>` option to `OFF` at configuration time to omit that
backend, for example `-DXXASM_ENABLE_RISCV=OFF`. The complete option list and
`_xxasm_architectures` selection are maintained in
[CMakeLists.txt](../CMakeLists.txt).

Targets are `xxasm::xxasm` and `xxasm_cli` (executable name `xxasm`).
Regression targets require the development test sources; `xxasm_tests` is
included when those tests and the x86 or ARM backend are enabled. Options:

| Option | Default | Purpose |
| --- | --- | --- |
| `BUILD_SHARED_LIBS` | OFF | Shared xxasm library instead of static |
| `XXASM_BUILD_CLI` | ON | Build command-line assembler |
| `XXASM_BUILD_SAMPLES` | ON at top level | Build the simple file-assembly API sample |
| `XXASM_BUILD_TESTS` | ON at top level when development tests are present; OFF otherwise | Build regression tests from `tests/` |
| `XXASM_BUILD_CATALOG_TESTS` | OFF | Build the extended cdisasm catalog audit tool |
| `XXASM_INSTALL` | ON at top level | Install/export CMake package |
| `XXASM_USE_EXTRA_OPCODES` | ON | Build the additional catalog-based instruction encoders |
| `XXASM_ENABLE_<ARCH>` | ON | Build a native backend; see the complete CMake list linked above |
| `XXASM_BUILD_PACKAGE_TESTS` | ON at top level when development tests are present; OFF otherwise | Run documentation and installation checks plus backend package matrices |
| `XXASM_XXFCLIB_RUNTIME_ONLY` | ON | Compile original xxfclib runtime sources, avoiding unrelated format readers |
| `XXASM_USE_SYSTEM_CDISASM` | OFF | Use installed cdisasm package |
| `XXASM_USE_SYSTEM_XXFCLIB` | OFF | Use installed xxfclib package, if supplied |

Dependency paths are configurable using `XXASM_CDISASM_SOURCE_DIR` and
`XXASM_XXFCLIB_SOURCE_DIR`. Existing parent-project dependency targets take
priority. `xxfclib` owns file/memory I/O and allocations. `cdisasm` supplies the
public CPU IDs and modes, validates target capabilities, and checks each final
instruction against the selected CPU. Data directives bypass instruction checks.

### Verify an exported source tree

Exported Qt5 source trees omit the development `tests/` directory.
`XXASM_BUILD_TESTS` defaults to ON only for a top-level build that contains
`tests/test_xxasm.c`; it defaults to OFF in an exported tree or a subproject.
Forcing it to ON without the test sources stops configuration with
`XXASM_BUILD_TESTS is ON but tests/ is absent from this checkout`.
With the option OFF, CTest has no xxasm regression suite to run.

The checked-in smoke example works without the development test sources:

```powershell
build/Release/xxasm.exe examples/smoke.asm -o build/smoke.bin --hex
```

For a single-configuration generator, use `build/xxasm` (or `build/xxasm.exe`
on Windows) in place of `build/Release/xxasm.exe`. The command must exit
successfully, print `12 34`, and write exactly those two bytes to
`build/smoke.bin`. It exercises CLI input and raw-byte output with any enabled
processor profile. Instruction-encoding regression coverage requires the
development suite.

### Run the development regression suite

In a development checkout containing the complete `tests/` sources:

```powershell
cmake -S . -B build-tests -DXXASM_BUILD_TESTS=ON
cmake --build build-tests --config Release --parallel 4
ctest --test-dir build-tests -C Release --output-on-failure
```

### Install

```powershell
cmake --install build --config Release --prefix install
```

An installed consumer uses `find_package(xxasm CONFIG REQUIRED)` and links
`xxasm::xxasm`. Embedded cdisasm and the minimal xxfclib runtime are installed
with their required headers and package dependencies.

#### Verify installed packages

The installed documentation includes every Markdown guide in `docs/`, with
relative links to the build options and API sample preserved. To check a built
package in a fresh temporary prefix (also in exported source trees):

```powershell
cmake -S . -B build -DXXASM_BUILD_PACKAGE_TESTS=ON
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release -R "^xxasm_installed_docs$" --output-on-failure
```

This documentation check requires Python 3.6+ and is skipped when no compatible
interpreter is available. It checks installed file targets, excluding six source-only PPC
audit links whose evidence files are absent from the public checkout. Web URLs
and fragment identifiers are not checked.

`XXASM_USE_EXTRA_OPCODES` is also a public numeric C define (`0` or `1`) in
`<xxasm/xxasm_config.h>`. CMake generates and installs the header with the
library's setting. Use `-DXXASM_USE_EXTRA_OPCODES=OFF` when configuring a smaller
build. Changing the define in a consumer cannot enable code omitted from its
linked library; a conflicting consumer definition produces a compile error.
`xxasm_has_extra_opcodes()` reports the linked library's setting at runtime.
Extra ARM encoders require the sibling cdisasm revision containing
`cdisasm_arm_validate_form` and `cdisasm_arm_validate_alias`; an older installed
cdisasm package must be rebuilt from that source first.

#### Linux shared installations

The default Linux shared install does not embed a prefix-relative runtime
library search path. For a non-system prefix, supply the directory selected
by `CMAKE_INSTALL_LIBDIR` when starting the CLI. This example fixes that
directory explicitly, so it also works on systems whose default is another
`lib` layout. Run it from the xxasm source directory:

```sh
xxasm_prefix="$PWD/xxasm-shared"
xxasm_libdir=lib64
cmake -S . -B build-shared -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_SHARED_LIBS=ON -DXXASM_BUILD_TESTS=OFF \
  -DCMAKE_INSTALL_LIBDIR="$xxasm_libdir"
cmake --build build-shared --config Release
cmake --install build-shared --config Release --prefix "$xxasm_prefix"
env -i LD_LIBRARY_PATH="$xxasm_prefix/$xxasm_libdir" \
  "$xxasm_prefix/bin/xxasm" --version
```

The last command starts with an empty environment and prints the xxasm
version. Use the same `LD_LIBRARY_PATH` assignment for assembly commands.
If the prefix is moved, update `xxasm_prefix`; if another relative libdir is
configured, use that same value in `xxasm_libdir`. External shared dependencies
installed elsewhere also need their directories in the loader's search path.

With package tests enabled, `xxasm_shared_install` builds a minimal shared
RISC-V variant and checks the Linux loader instructions with a nested libdir,
a moved prefix, and a clean runtime environment. It skips on other platforms:

```sh
ctest --test-dir build -C Release -R "^xxasm_shared_install$" --output-on-failure
```

## Source language

```asm
processor x86
org 0x1000
entry:
    call function
    ret
function:
    mov eax, 1
    add eax, 2
    ret
message: db "hello", 0
padding: db 4 dup (0x90, 2 dup (0))
length equ $ - message
```

Functions are ordinary labels followed by instructions. Labels support forward
and backward references and are case-sensitive. Mnemonics, registers and
directives are case-insensitive. A label must end with `:`; `name equ expression`
defines a constant. Dot-prefixed names are ordinary symbols, with no local scope.
Put `org` before labels: a label on an `org` line denotes the address before
that directive. One statement and at most one label are accepted per line.

| Directive | Behavior |
| --- | --- |
| `processor x86` / `x86-16` / `x64` | Generic cdisasm x86 CPU and selected mode |
| `processor arm` / `thumb` / `arm64` | Generic cdisasm ARM CPU and selected instruction state |
| `processor CPU_ID, MODE` | Numeric cdisasm CPU ID and architecture-specific mode |
| `bits 16` / `32` / `64` | Change mode for an x86 CPU |
| `org expression` | Set virtual start address once, before any bytes; emits no padding |
| `db`, `dw`, `dd`, `dq` | Emit 1/2/4/8-byte little-endian integers |
| `db "text", 'text'` | Emit byte strings, including UTF-8 source bytes |
| `db count dup (items)` | Repeat a data list; nested `dup` works for all data widths |
| `align boundary[, fill]` | Pad the current virtual address to a power of two; default fill is zero |
| `encoding shortest` / `longest` | Select the default encoding policy for following instructions |

Expressions use unsigned 64-bit arithmetic with wrapping `+ - *`, unsigned `/ %`
and logical `>>`, unary `+ - ~`, bitwise `& ^ |`, shifts and parentheses.
Negative integer literals are supported. Integers may be decimal, `0x` hex,
`0b` binary, `0o` octal, or NASM-style `1234h` / `101b`; underscores are allowed.
A radix prefix requires at least one digit after it. Underscores alone are
invalid. `0b` uses the binary suffix and means zero. `0b0` uses the binary prefix.
An explicit `h` / `H` suffix selects hexadecimal even when the digits begin
with `0b` / `0B`: `0BEEFh` is `0xBEEF`, while `0b101` remains binary.
A plain literal with a leading zero (`010`, `-0953`) follows the processor's
reference assembler: it is octal for the GNU-as/LLVM targets that read it so
(ARM, MIPS, M68K, PPC, SPU, IA-64, RISC-V, s390x, LoongArch, SPARC and the
other binutils/LLVM targets), where an `8` or `9` digit is an error, and
decimal for x86 (NASM), Z80, RL78, RX, TI C54x, TI C3x/C4x, M680X, 6502,
MCS-51, TriCore, XCore, NS32K and all bytecode formats. Division and
remainder by zero, and `INT64_MIN / -1` or `INT64_MIN % -1`, are errors.
Single-character literals work in expressions. `$` is the current emission
address, and `$$` is the origin. In data lists and repeated lists, `$` advances
for each emitted item. Strings accept `\n \r \t \0 \\ \' \" \xHH` escapes.
Comments start with `;` or `//` outside strings. ARM `#` denotes an immediate.

`org`, `align`, processor selections and index scales require known expressions
when encountered. Labels, constants, data values, repeat counts and branch sizes
otherwise resolve over repeated layout passes. Layout must converge within 128
passes. Source size is limited to 16 MiB, default output to 64 MiB, data lists to
256 items and nested `dup` to 32 levels. Output size is configurable through the
C API. Integer values and displacements are checked, not silently truncated.

## Encoding selection and MOV forms

`mov eax,ecx` has multiple encodings. These controls preserve operand meaning:

| Source | Target | Bytes | Length |
| --- | --- | --- | --- |
| `mov eax,ecx` or `{store} mov eax,ecx` | x86/x64 | `89 C8` | 2 |
| `{load} mov eax,ecx` | x86/x64 | `8B C1` | 2 |
| `{rex} mov eax,ecx` | x64 | `40 89 C8` | 3 |
| `{rex} {load} mov eax,ecx` | x64 | `40 8B C1` | 3 |
| `{rex2} mov eax,ecx` | x64 with APX | `D5 00 89 C8` | 4 |
| `{rex2} {load} mov eax,ecx` | x64 with APX | `D5 00 8B C1` | 4 |
| `mov eax,1` | x86/x64 | `B8 01 00 00 00` | 5 |
| `mov.long eax,1` | x86/x64 | `C7 C0 01 00 00 00` | 6 |
| `mov rax,1` | x64 | `48 C7 C0 01 00 00 00` | 7 |
| `mov.long rax,1` | x64 | `48 B8 01 00 00 00 00 00 00 00` | 10 |

`{rex}` is rejected outside x64: the byte `40` is `inc eax` in x86-32.
`66` changes `mov eax,ecx` to `mov ax,cx`, and REX.W changes it to
`mov rax,rcx`; these are different operations. No arbitrary repeated prefixes
are added by the longest policy. A register-register MOV has no inherent wider
operand encoding, so `.long` alone keeps its length. Explicit `a16`, `a32`,
`a64` select address size. For example NASM accepts `a16 mov eax,ecx` in x86-32
as `67 89 C8`, and xxasm permits that explicit request. Intel documents address
prefixes on instructions without memory operands as reserved; that form is
excluded from automatic length selection.

Width controls:

```asm
add eax, 1           ; 83 C0 01: signed imm8
add.long eax, 1      ; 81 C0 01 00 00 00: imm32
jmp short target    ; require rel8, fail if out of range
jmp near target     ; require rel16/rel32 for current mode
jmp target          ; automatic relaxation
```

`.short`/`.long` suffixes and leading `short`/`long` select widths in supported
x86 encoders, including MOV immediates, arithmetic immediates, branches,
displacements, stack and unary forms. `encoding longest` selects wider supported
forms globally. `{load}`/`{store}` select ModR/M direction where supported.
With extra opcodes enabled, `{legacy}`, `{vex}`, `{evex}`, `{xop}` and
`{rex2}` restrict the encoding family. APX `{nd}`/`{no-nd}` select NDD and
`{nf}` requests the no-flags form and `{zu}` requests zero-upper semantics.
A requested family or modifier must have
a matching instruction form; it cannot add arbitrary prefix bytes.
Common scalar instructions use their compact encoding choices. Select an
encoding family explicitly to request additional catalog forms. The longest
policy does not enumerate every architecturally possible byte stream.
Explicit short ranges are validated.
The `movabs` spelling requires an x64 immediate64 or absolute moffs64 form;
ordinary register-based memory operands use `mov`.
Accumulator loads and stores automatically select moffs64 when an absolute
address cannot fit the sign-extended ModR/M disp32 form.

Relative branches respect the architecture's address wrapping: x86 near
branches use their encoded instruction-pointer width, A32/T32 use 32 bits,
and x64/A64 use 64 bits. XBEGIN uses 32-bit EIP arithmetic outside long mode.

Thumb `.n` requires a 16-bit form and `.w` a 32-bit form, preserving flag effects.
For example `movs.n r0,#1` and `movs.w r0,#1` set flags; a plain `mov r0,#1`
must not silently become `movs`. A32 and A64 instructions are always four bytes;
`.n` is rejected and `.w` retains their normal width.

A32 data-processing immediates also accept `imm8, #rotation`, as in
`movscs r9,#0x38,#30`, or an effective value with an explicit rotation,
`movscs r9,#0xe0,ror #30`. Both emit `38 9F B0 23`. Rotations must be even
within 0..30. This selects otherwise ambiguous immediate encodings whose carry
effects can differ when flags are set.

The design follows [NASM branch sizing](https://www.nasm.us/doc/nasm04.html#section-4.1.7),
[NASM strict widths](https://www.nasm.us/doc/nasm03.html#section-3.7) and
[GNU as encoding selectors](https://sourceware.org/binutils/docs/as/i386_002dMnemonics.html).
xxasm uses `.short`/`.long` rather than implementing NASM's `strict` syntax.
[NASM's 64-bit immediate discussion](https://www.nasm.us/doc/nasm13.html#section-13.2.1)
also describes a five-byte `mov eax,imm32` optimization for `mov rax,imm`;
xxasm keeps the requested register width and selects the seven/ten-byte forms.
See [Intel's opcode and prefix rules](https://cdrdv2-public.intel.com/858446/253666-088-sdm-vol-2a.pdf)
and [Arm's width specifiers](https://documentation-service.arm.com/static/6245c734b059dc5ff9a8bdab).

`xchg eax,ecx` also has accumulator and ModR/M encodings:

| Source | Bytes | Length |
| --- | --- | --- |
| `xchg eax,ecx` | `91` | 1 |
| `xchg.long eax,ecx` | `87 C8` | 2 |
| `xchg.long ecx,eax` | `87 C1` | 2 |
| `processor x64` then `{rex} xchg eax,ecx` | `40 91` | 2 |
| `processor x64` then `{rex} xchg.long eax,ecx` | `40 87 C8` | 3 |

Reversing XCHG's operands preserves its operation. In long mode, `90` is NOP;
`xchg eax,eax` uses `87 C0` because exchanging 32-bit registers clears their
upper halves. The longest policy does not add LOCK or REP, change register
widths, or change flag effects to increase instruction length.

## Instruction coverage

The compact backend is always built:

- **x86:** scalar `mov`, `lea`, `movzx`, `movsx`, `movsxd`; `add`, `or`, `adc`,
  `sbb`, `and`, `sub`, `xor`, `cmp`, `test`, `xchg`; `inc`, `dec`, `not`, `neg`,
  `mul`, `imul`, `div`, `idiv`; rotates/shifts; `push`, `pop`, flags stack;
  `jmp`, `call`, conditional branches, `ret`; common fixed control
  instructions, `int`, `int3`, `syscall`, `sysenter`.
- **A32:** conditional data processing (`and/eor/sub/rsb/add/adc/sbc/rsc/tst/teq/cmp/cmn/orr/mov/bic/mvn`),
  immediate/register-controlled shifts, `movw`, `movt`, `b`, `bl`, `bx`, register `blx`, `svc`, `nop`,
  `ldr`, `str`, `ldrb`, `strb`, `push`, `pop`.
- **Thumb:** narrow/wide `mov`, `mvn`, `add`, `sub`, `cmp`, `and`, `orr`, `eor`,
  `bic` where operands/flag effects allow; `movw`, `movt`, `b`, `bl`, conditional
  branches, `bx`, register/immediate `blx`, `svc`, `nop`, `adr`, `mul`,
  immediate/register-controlled shifts, simple loads/stores, signed loads, and `push/pop`.
- **A64:** `mov`, `movz`, `movk`, `movn`, `add/sub` and flag-setting variants,
  `cmp`, `cmn`, `and/ands/orr/eor/tst`, shifted-register and logical-immediate
  forms; `b`, `bl`, `b.cond`, `cbz`, `cbnz`, `br`, `blr`, `ret`, `svc`, `brk`,
  `nop`; `ldr/str`, byte/halfword variants, `ldur/stur`.

`XXASM_USE_EXTRA_OPCODES=ON` additionally builds native C inverse encoders:

| Reference inventory | Retained data |
| --- | --- |
| x86 | 10,994 descriptors representing 9,001 IFORMs, including legacy, VEX, EVEX/APX and XOP |
| Arm | 6,569 canonical A32/T32/A64 forms and 595 directly invertible aliases |
| Arm supplements | HINTE, 34 Apple descriptors, and 1,512 named A64 MRS/MSR register encodings |

The x86 backend includes MMX, x87, SSE/SSE2, AES, AVX/AVX2, AVX-512,
mask registers, and newer instruction families present in the reference.
The Arm backend includes floating point, NEON, crypto, SVE and SME recipes.
ARM `mrs`/`msr` accept architectural CPSR/SPSR/APSR names and field masks;
A64 system-register names retain their individual read/write permissions.
Floating instruction immediates use a decimal point independent of the host
locale and must match an encodable value exactly; they are not rounded to fit.
The tables retain operand fields and constraints; C functions construct the
instruction bytes. No witness-byte lookup or external assembler is used.
The numeric inventories above describe retained recipes, not a passing claim
for every form or operand value. Manifests and input hashes are in
`src/xxasm_x86_extra_manifest.json`, `tools/arm_extra_coverage.json`, and
`src/xxasm_arm_extra_sysregs.json`; xxasm is MIT-licensed (`LICENSE`), and
third-party licenses are in `THIRD_PARTY_NOTICES.md`.
See [the coverage evidence](../docs/coverage.md) for audit results and remaining
reference and operand-form gaps.

Examples with the extra backend:

```asm
processor x64
    paddd xmm0,xmm1
    vaddps ymm0,ymm1,ymm2
    {evex} vaddps zmm0{k1}{z},zmm1,zmm2
processor arm64
    add v0.16b,v1.16b,v2.16b
    mrs x0,tpidr_el0
    ld1w {z0.s},p0/z,[x1]
```

x86 memory syntax is Intel-style `[base + index*scale + displacement]`, with
`byte/word/dword/qword` where width cannot be inferred. x64 supports extended
registers, REX, and `[rel label]` for RIP-relative target addresses;
`[rip+expression]` denotes a literal displacement. ARM memory syntax is
`[base, #offset]`, and register lists use `{r0-r3,lr}`.

Currently unsupported source features: macros/includes, external symbols,
sections, linking, stateful ARM IT blocks, and A64 multi-instruction constant
materialization. The compact backend alone has no SIMD/x87, far-pointer or
segment-register encoders; these use the extra backend. Use explicit
`movw/movt` or `movz/movk` sequences
when a constant cannot fit one instruction. Unknown encodings fail with a
source-line diagnostic.

## MIPS

Built when `XXASM_ENABLE_MIPS=ON` (the default; cdisasm is then configured with
`USE_ARCH_MIPS=ON`). MIPS uses the same source language (labels, `equ`, `org`,
`db`/`dw`/`dd`/`dq`, `align`, expressions) with GNU/LLVM operand syntax:
`$2`/`$v0` registers, `$f0`, `$w0`, `$ac1`, `off($base)` memory, and `#`-free
immediates. Comments start with `;`, `//` or, on MIPS, `#`.

| Processor names | Meaning |
| --- | --- |
| `mips` = `mips32` = `mips32r2`, `mips32r1`, `mips32r3`, `mips32r5`, `mips32r6` | MIPS32 by release, every optional unit (FPU, DSP, MSA, MT, VZ, EVA, ...) available |
| `mips64` = `mips64r2`, `mips64r1` ... `mips64r6`, `mips1`-`mips5` | MIPS64 by release, legacy ISA levels |
| `micromips` (R3), `micromips32r5`, `micromips32r6`, `micromips64`, `micromips64r6` | microMIPS |
| `mips16` | MIPS16e |
| `nanomips`, `nanomips64` | nanoMIPS (little-endian by default) |
| `r3000`, `24kf`, `74kc`, `p5600-fpu-msa`, `i6400`, `octeon3`, `loongson3a`, `r5900`, `allegrex`, `xlp`, `jz4780`, ... | cdisasm CPU profiles: exact revision and optional units |

Every name takes an optional `el` (little-endian) or `eb` suffix; MIPS defaults
to big-endian, as GNU and LLVM do (`mipsel`, `mips64r6el`). `endian big|little`
switches byte order inside a source; it applies to instructions and to data
directives. `isa standard|micromips|mips16|nanomips` switches the instruction
encoding on the current processor. `processor CPU_ID, MODE[, REVISION[, ENCODING]]`
takes numeric cdisasm values and resets byte order to the corresponding
profile's default; use `endian` afterwards to override it.
`xxasm_options_set_processor()` accepts the same
names, and `xxasm --list-processors` prints them. `family NAME[, NAME...]` and
`nofamily NAME[, ...]` add or remove cdisasm vendor families on the current
profile (for example `family loongson_ext` for Loongson `gslq`/`gssq`).

GNU `as` spellings accepted on MIPS:

- Data and layout: `.byte`, `.half`, `.word`, `.dword`, `.ascii`, `.asciiz`,
  `.asciz`, `.string`, `.space`, `.align n` (2^n bytes), `.p2align`, `.balign`, `.org`.
  `.asciiz`, `.asciz`, and `.string` append a zero after each string in a
  comma-separated list, including empty strings; `.ascii` adds no terminators.
- Symbols: `.set sym, value`, `.equ sym, value`, `.equiv`, `sym = value`.
  Section and symbol directives (`.text`, `.data`, `.globl`, `.type`, `.size`,
  `.ent`, `.end`, `.frame`, `.mask`, ...) are accepted and ignored.
- `.set noat`/`at`, `.set reorder`/`noreorder`, `.set micromips`/`mips16`/
  `nomicromips`/`nomips16` (= `isa`), `.set arch=NAME`/`.set mipsN`
  (processor change keeping byte order); other `.set` options (`push`, `pop`,
  `macro`, `fp=`, `oddspreg`, `insn32`, ...) are accepted without effect.
- Named CP0 and hardware registers (`c0_status`, `hwr_ulr`), `cfc1`/`ctc1`
  with `$fN` control registers, implied `$0` for `di`/`ei`/`dvp`/`evp`,
  `jrc.hb`/`jalrc.hb`, Octeon `sync` aliases (`syncw`, `syncs`, ...), and GNU
  `save`/`restore` register lists.

Rules that differ from an assembler with relocations:

- Branch and jump operands are **absolute target addresses** (labels or
  numbers), as for x86 and Arm in xxasm. PC-relative data loads (`addiupc`,
  `lwpc`, `lwupc`, `ldpc`) also take the target address. `auipc`/`aluipc` take
  the raw upper immediate, as in GNU/LLVM.
- **Delay slots:** by default (GNU `.set noreorder`) xxasm never inserts or
  reorders instructions, and a branch or jump inside a delay slot is an error.
  Under `.set reorder` every delay-slot instruction is followed by a `nop`
  (microMIPS short-delay forms such as `jals`/`jalrs` get `nop16`); xxasm does
  not move instructions into the slot.
- `%hi(x)`, `%lo(x)`, `%higher(x)`, `%highest(x)` are expression operators with
  the GNU carry adjustment; `%lo` is sign-extended. On nanoMIPS `%hi` is the
  20-bit `lui` field and `%lo` the low 12 bits.
- Pseudo-instructions: `nop`, `ssnop`, `ehb`, `move`, `li`, `dli`, `la`, `dla`,
  `b`, `bal`, `beqz`, `bnez`, `beqzl`, `bnezl`, `neg`, `negu`, `dneg`, `dnegu`,
  `not`, two-operand ALU shorthand (`addu $2, $3` = `addu $2, $2, $3`),
  one-operand `jalr`, `jr rs` on Release 6, `break a, b`, `div $zero, rs, rt`,
  `mfc2/mtc2 rt, rd, sel`. `li`/`la` choose `addiu`, `ori`, `lui` or `lui`+`ori`
  like GNU and LLVM and never use `$at`; MIPS16 `li` with a small negative value
  is `li` + `neg`.
- Macros that use `$at` (rejected under `.set noat`): `blt`, `bge`, `bgt`,
  `ble` and the unsigned `bltu`/`bgeu`/`bgtu`/`bleu`, with a register or an
  immediate (GNU's `slt`/`slti` sequences; signed compares with zero become one
  `bltz`/`bgez`/`bgtz`/`blez`); `ulw`, `usw`, `uld`, `usd`, `ulh`, `ulhu`, `ush`
  (`lwl`/`lwr` pairs ordered by byte order, plain loads and stores on Release 6);
  `li.s`/`li.d` (built in `$at`, moved with `mtc1`/`mthc1`, or to the odd
  register of an FR=0 pair before Release 2; there is no literal pool); loads
  and stores whose offset does not fit 16 bits, or that name a bare address
  (`lui`/`addu` into `$at`, or into the destination of a GPR load, as GNU and
  LLVM do).
- microMIPS, MIPS16e and nanoMIPS pick the shortest encoding that fits
  (`addu` becomes `addu16` when the registers allow it), as GNU `as` does.
  `encoding longest` selects the 32-bit forms. Layout only grows between
  passes, so forward branches converge.
- `save`/`restore` (MIPS16e, microMIPS, nanoMIPS) use cdisasm's register-list
  syntax, for example `save {}, 32, {$31}`, or GNU's flat lists.

The backend has no hand-written instruction encoders. The catalog
`src/xxasm_mips_forms.inc` (5,600 forms, generated by
`tools/generate_mips_forms.py`) lists fixed opcode bits for every record in
cdisasm's pinned LLVM 21 MIPS inventory, cdisasm's own vendor and extension
tables (Octeon, Loongson, XLR/XLP, MXU, R5900, Allegrex, DSP, microMIPS
supplements, nanoMIPS), the MIPS16e opcode groups, and seeded spellings that
only cdisasm's hand-written decoders know (`tools/mips_discovered_forms.tsv`).
For each candidate form xxasm decodes probe words with cdisasm, learns which
instruction bits move each printed operand, solves the requested operands, and
accepts a word only when cdisasm decodes it under the selected CPU, revision,
encoding and byte order and prints exactly the requested operands. Forms whose
operand spelling depends on other fields (MT `mttr`/`mftr`, R5900 VU field
suffixes, MIPS16 `save`/`restore` lists) are re-seeded from a word printed in
the source's shape, and R5900 VU dest masks (`vabs.xyw`) not in the catalog are
derived from a sibling spelling. Unsupported combinations produce an error with
an example of the accepted operand form. Probe results are cached per assembly
call.

Verification (`ctest`; the tests live in the development tree only):

- llvm-mc 21 (`tools/generate_mips_tests.py`,
  [docs/mips_coverage.md](../docs/mips_coverage.md)): all 1,255 synthesized
  standard-encoding records and 672 of 690 microMIPS records are
  byte-identical; the 1,927 cases are `tests/mips_vectors.inc`.
- GNU binutils `.d` expectations pinned by cdisasm
  (`tools/generate_mips_gnu_vectors.py`,
  [docs/mips_gnu_coverage.md](../docs/mips_gnu_coverage.md)): 5,018 lines
  byte-identical, in `tests/mips_gnu_vectors.inc`.
- `xxasm_mips_tests` also checks pseudo-instructions, macros, GNU directives,
  byte order, layout, errors, and cdisasm round trips for nanoMIPS, MIPS16e and
  vendor forms (llvm-mc 21 cannot assemble MIPS16 or nanoMIPS).
- `xxasm_mips_catalog_audit` decodes sample words of every catalog form under
  41 CPU profiles, assembles the printed text and requires the same printed
  instruction back. `xxasm_mips_catalog_robustness` (label `slow`) repeats
  it with another operand stream (`--seed`, `--samples`).

## M68K

Built when `XXASM_ENABLE_M68K=ON` (the default; cdisasm is then configured with
`USE_ARCH_M68K=ON`). Processor names: `m68000` (`m68k`), `m68008`, `m68010`,
`m68020`, `m68ec020`, `m68030`, `m68ec030`, `m68040`, `m68lc040`, `m68ec040`,
`m68060`, `m68lc060`, `m68ec060`, `cpu32`, and `m68k-any` (every feature).
`m68020+fpu` / `m68030+fpu` add a 68881/68882; inside a source `fpu on|off`
and `pmmu on|off` (68851) do the same. ColdFire: `cf-isa-a`, `cf-isa-a-nodiv`,
`cf-isa-aplus`, `cf-isa-b`, `cf-isa-b-nousp`, `cf-isa-c`, `cf-isa-c-nodiv`,
`cfv4e` (EMAC + FPU), `coldfire` (every ColdFire feature) and the parts
`mcf5206e`, `mcf5307`, `mcf5407` (MAC), `mcf5249`, `mcf5282` (EMAC),
`mcf5475`/`mcf5485` (V4e); `mac on|off`, `emac on|off` and `fpu on|off` add or
remove the units. Code and data are big-endian and instructions must be at
even addresses.

Source syntax is Motorola, as cdisasm prints it:

- Registers `d0-d7`, `a0-a7`/`sp`, `fp0-fp7`, `pc`, `ccr`, `sr`, `usp`,
  control registers (`vbr`, `cacr`, ...), `fpcr`/`fpsr`/`fpiar`, MMU registers
  (`tc`, `srp`, `crp`, `mmusr`/`psr`, `tt0`, `tt1`), caches (`dc`, `ic`, `bc`,
  `nc`) and function codes (`sfc`, `dfc`). GNU's `%d0` spelling is accepted.
- Addressing: `(a0)`, `(a0)+`, `-(a0)`, `(8,a0)` or `8(a0)`,
  `(8,a0,d1.w*4)`, `(target,pc)`, `(target,pc,d0.l)`, `($1234).w`,
  `($12345678).l` or a bare address, `#imm`; 68020+ full format
  `(bd.l,a0)`, `([bd,a0,d1.l*4],od)`, `([bd,a0],d1.l,od)`, `za0`/`zpc` for a
  suppressed base. Lists `d0-d7/a0-a6`, `fp0-fp3/fp7`, `fpcr/fpsr`; pairs
  `d0:d1`, `(a0):(a1)`; bit fields `d1{5:8}`, `(a0){d2:d3}`; k-factors
  `(a0){#-1}`, `{d7}`.
- Numbers: `$hex`, `%binary`, `@octal`, C forms; `*` is the location counter;
  a line starting with `*` is a comment.
- Data: `dc.b/w/l`, `ds.b/w/l`, `even`, and the GNU directives (`.word` and
  `.short` are 16 bits, `.long` 32, `.align` in bytes).
- FPU immediates: float literals (`#1.5`, `#-2e10`) are converted to the
  operation format; `$hex` immediates are bit patterns (`.x`/`.p` take up to
  24 hex digits).
- ColdFire: indexes default to `.l` (the only size); control registers
  `cacr`, `asid`, `acr0`-`acr3`, `mmubar`, `vbr`, `pc`, `rombar0/1`,
  `rambar0/1`, `mpcr`, `edrambar`, `secmbar`, `mbar`; MAC/EMAC operands
  `Ry.u`/`Ry.l`, the shift attached to Rx (`d2.l<<`, `a1>>`), `(a0)&` for the
  mask, `acc`/`acc0`-`acc3`, `macsr`, `mask`, `accext01`, `accext23` (GNU's
  `%d1u`, a separate `<<` operand and `mac` without an accumulator = `acc0`
  are accepted; the MAC names are registers only on cores with a MAC unit).
  `trapf` is accepted for `tpf`; unsized FPU operations are `.d`.

Rules:

- Branch and PC-relative operands are **target addresses**. Unsized
  branches take the shortest of `.s`, `.w` and `.l` (68020+) that reaches;
  `bra.b` is `bra.s`; `dbra`, `bhs`/`blo`, `jbra`/`jbsr`/`jbcc` are accepted.
- Absolute addresses use abs.W when they sign-extend from 16 bits;
  displacements use d16 / brief d8 and fall back to full-format bd.w/bd.l on
  68020+. Layout only grows between passes; `encoding longest` picks the
  longest verified form.
- An unsuffixed mnemonic takes its only size, else `.w` (`.x` for FPU
  operations). The exact mnemonic wins; `add`/`sub`/`cmp`/`move` to An and
  `add`/`and`/`or`/`eor`/`cmp` with `#imm` fall back to `adda`/`addq`/`addi`/...
  only when the written form has no encoding. Monadic FPU operations accept
  one register (`fabs.x fp1`).

The backend has no catalog of its own. It walks cdisasm's public M68K form
table (`cdisasm_m68k_forms()`), fills the form's fields from the operands,
builds the extension words for each candidate size, and accepts a candidate
only when cdisasm decodes it under the selected CPU's features to the same
instruction with the same operand values.

Verification: `xxasm_m68k_catalog_audit` decodes sample words of every one of
cdisasm's 1,785 M68K forms under fifteen CPU profiles (seven 68000-family, eight
ColdFire with the MAC, EMAC and FPU options), assembles the printed text and
requires the same instruction back (0 gaps and 0 mismatches; about 290,000
round trips per seed with `--samples 40`). `tools/generate_m68k_cf_tests.py`
compares the ColdFire lines with GNU as 2.47: 8,190 byte-identical lines are
`tests/m68k_gnu_vectors.inc`, and the few others are gas canonicalizations
(`add.l #imm,Dn` as `addi.l`, `(0,An)` as `(An)`) or mnemonics gas lacks
(`intouch`, `movec Ry,pc`), listed in
[docs/m68k_coldfire_coverage.md](../docs/m68k_coldfire_coverage.md). `tools/generate_m68k_tests.py`
compares xxasm with llvm-mc 21 for the subset LLVM's experimental M68k target
implements: 1,245 byte-identical lines are `tests/m68k_vectors.inc`, and every
difference is an llvm-mc defect listed in
[docs/m68k_coverage.md](../docs/m68k_coverage.md) (`divu.l` remainder register,
`cas` displacement, `sr`/`ccr` operands).

## PowerPC

Built when `XXASM_ENABLE_PPC=ON` (the default; sibling cdisasm is configured
with `USE_ARCH_PPC=ON`). `xxasm_has_ppc()` reports the linked backend's
availability. The encoder fills cdisasm's public form fields and accepts bytes
only after decoding them under the same CPU, width, facilities, byte order and
address and comparing typed operands, controls, length and branch targets.
It has no separate PPC opcode catalog or external assembler dependency. The
shared catalog contains **2,961 forms, 1,522 aliases and 46 profiles**.
Release 0.8.0 uses cdisasm 12.20.0, adding 715 forms, 29 aliases, two exact
MPC5777M core profiles, 151 SPR records and 1,154 intended pairs over 0.7.0.
Earlier identities and profile contracts are preserved. The finite SPR
inventory has 3,492 records. Forward TBR symbols use
form-valid provisional operands and mandatory final decode-back validation.
The separate SPU backend is retained.
The installed [coverage document](ppc_coverage.md#final-remaining-gap-ledger)
records exact evidence classes and the final limitations.

| Processor names | Implemented scope |
| --- | --- |
| `ppc32` (`ppc`), `601`, `603`, `604`, `750` | Classic 32-bit scalar/FP/system inventories |
| `7400`, `7410`, `7450`, `7455`, `g4` (= `7450`) | Original AltiVec/VMX |
| `750cl`, `gekko`, `broadway` | Paired singles and eight quantized transfers; 750CL displacement availability is qualified, with independently audited console SPR tables |
| `ppc64`, `970`, `power4` through `power10` | Scalar 64-bit and explicit server-generation inventories |
| `403`, `405`, `440`, `460`, `476`, `e500v1`, `e500v2`, `e500` (= v2) | PPC4xx/Book-E inventories and e500 SPE; 476 has conventional FP |
| `403gcx` | 139 forms including the certified GCX MMU inventory and four high/low TLB aliases; separate from the `403` GA baseline |
| `460ex` | 218 forms for the documented 460EX/EXr/GT shared subset, including 51 scalar-FP forms; separate from FPU-less `460` |
| `e500mc`, `e5500`, `e6500` | Embedded system/cache/TLB/hypervisor forms and conventional FP; e5500/e6500 are 64-bit capable, e6500 adds AltiVec; no SPE |
| `vle`, `e200z0`, `e200z0h`, `e200z3`, `e200z4`, `e200z6`, `e200z7` | Explicit VLE, nine SCI8 families and core-specific SPE/EFPU/system forms; z0/z0h are VLE-only |
| `e200z425bn3`, `e200z710n3` | Exact MPC5777M VLE-only BE32 cores, with 916/238 forms, scalar EFP and three MPU operations; 678 LSP forms only on z425Bn3 |
| `a2`, `a2qpx`, `qpx` (= `a2qpx`) | Book-E64 subset with ERAT, guest/hypervisor, messaging and coprocessor forms; scalar FP/QPX and logical aliases on `a2qpx` |
| `power`, `power2` | Explicit original POWER/POWER2, 185/196 forms, 32-bit execution and historical five-bit SPR vocabulary |

The Job 12 audit added 31 descriptors for the 460EX/EXr/GT FPU
and the two profiles above. Its 329 new finite SPR name records bring the
shared inventory to 1,903 records across 28 audited profiles. The released
`403`, `440` and `460` instruction selections remain unchanged. GCX time-base
access uses `mfspr`, without XO371 `mftb`; the named 460EX/EXr/GT FPU excludes
record forms and square root. See the
[PPC4xx audit](../docs/ppc_coverage.md#job-12-ppc4xx-audit) for primary sources,
syntax and qualified core-SPR scope.

Names default to BE; append `le` or `be` for a buffer byte order, such as
`ppc32le`, `ppc64le` or `power7le`. The literal name `vle` selects VLE and
its instructions always use BE. Server, A2, e5500 and e6500 names default
to mode 64 and accept `bits 32`; the other profiles use mode 32. `ppc64` is a scalar
baseline without VSX: select `power7` or later for VSX. Facilities remain
profile-specific; `fpu`, `vmx`, `vsx`, `ps`, `spe`, `qpx`, `efp` and `lsp` accept `on|off`
only where available. Conflicting dialects cannot be combined. `endian
big|little` changes instruction and data storage, except VLE instruction
storage. Direct API callers set `XXASM_FLAG_BIG_ENDIAN` for BE and clear it
for LE; `xxasm_options_set_processor()` applies the named defaults.

GNU-style operand syntax accepts bare or named registers: `addi 3,4,8`,
`lwz r3,8(r1)`, `f1`, `v1`, `vs0`–`vs63`, `acc0`–`acc7`, and QPX
`q0`–`q31`. Register classes are checked. CR fields use `cr0`–`cr7`; CR
bits accept `lt`, `gt`, `eq`, `so` and expressions such as `4*cr2+eq`.
Labels, `.equ`/`.set`, forward references and expressions work normally;
`.` denotes the current address. `#`, `;` and `//` begin comments.
Semicolons are comments, not GNU statement separators. `.word`, `.long`,
`.int` and `.4byte` emit four bytes in the selected data byte order;
`.align n`/`.p2align n` align to 2^n bytes, while `.balign n`/`align n`
use bytes. Section directives do not create object-file sections.

Postfix expression fragments work on literals, symbols and parentheses:

| Expression | Result |
| --- | --- |
| `value@l` | Low 16 bits |
| `value@h` | Bits 31–16 |
| `value@ha` | `((value + 0x8000) >> 16) & 0xffff` |

Fragments are interpreted according to the operand's signedness: for
`0x12348000`, `@l` is -32768 in `addi` but 32768 in `ori`; `@h` is 4660
and `@ha` is 4661. Other out-of-range constants are rejected rather than
truncated. GOT/TOC/PLT/TLS relocations and unresolved externals are unsupported.

```asm
processor ppc32
org 0x1000
    lis r3, target@ha
    addi r3, r3, target@l
    b target
target:
    blr
processor power7le
    xxlor vs1,vs2,vs3
```

`li`, `lis` and `la` each emit one classic instruction; `pli` and `pla`
each emit one prefixed instruction. Shared reversible aliases include `mr`,
SPR aliases, rotate aliases, QPX logical aliases and branch aliases.
Prediction shorthand such as `beq+`/`beq-` is accepted; explicit `bc` operands
retain BO bits. There is
no implicit multi-instruction constant loading or long-branch expansion.

Branch operands are **target addresses**, including numeric operands.
Relative displacements are measured from the branch instruction, with
address-width wrapping. Classic `b`/`bl` require four-byte alignment and
range -33,554,432 through +33,554,428 bytes; `bc` forms require -32,768
through +32,764. AA absolute forms use their signed encoded address range,
not arbitrary full-width addresses. Misaligned, out-of-range or unresolved
targets fail. Prefixed instructions keep the prefix first in either endian,
enforce R/RA and scaled-displacement constraints, and reject a start at
offset 60 in a 64-byte block; use deliberate alignment to move them.

`processor vle`, `processor e200z0`, `processor e200z0h`,
`processor e200z425bn3` and `processor e200z710n3` enable VLE.
These exact e200 cores reject classic instructions; dual-mode e200z3/z4/z6/z7
start in classic mode and accept `.vle on|off`. Direct callers select the
CPU and set `XXASM_FLAG_PPC_VLE` explicitly. VLE instructions always emit
BE halfwords independently of data endian. Mixed 2/4-byte instructions are halfword aligned,
with form-specific branch ranges, reduced registers and displacement scales:

```asm
processor vle
    se_li r3,7
    se_add r3,r4
    e_add16i r5,r6,-8
```

SCI8 operands are expanded 32-bit constants. An optional final scale operand
preserves redundant zero/all-ones encodings, for example `e_addi r3,r4,0,2`.
Other constants must fit the F/SCL/UI8 expansion; they are not truncated.
The focused tests cover all 30,720 SCI8 encodings and 18,432 exact assembler
round trips. Applicable SPE instructions are shared by classic and VLE
streams; their 64-bit GPR lanes do not enable 64-bit e200 execution.

The Job 13 audit added e6500 elemental `sync L,E` and `esync`,
plus byte/halfword reservations on e200z4, e200z7 and e6500. e200 load hints
remain reserved; e6500 supports EH. Seven appended forms add 44 combinations.
After Job 13, the direction-aware SPR catalog had 3,019 records across 40 audited
profiles; e5500 remains a conservative subset pending its full manual.
All numeric SPR selectors remain available. Optional-APU/SoC and SPE2.1
source gaps are documented without speculative profile or opcode additions.

Job 14 adds original-A2 `wchkall` XO902, optional BF0 and reversible `wclr`
aliases. At that stage the finite SPR catalog had 3,306 records across all 42 profiles
(including documented incomplete subsets); AESR belongs to `a2qpx`, VRSAVE
to both A2 profiles. Original-A2 `dnh`/`rfdi` stay excluded.

Job 22 adds the original-A2 zero-immediate `attn` word (`00000200`),
all eight external-PID byte/halfword/word/doubleword transfers and distinct
XO371 `mftb` for `a2` and `a2qpx`, in both widths and storage byte orders.
These additions contribute 80 intended pairs through nine reused forms and
one appended form. Nonzero ignored `attn` immediates remain outside the admitted
subset; rejection does not assert a hardware trap. IBM's BG/Q SDK establishes
QPX-owned `AXUCR0` selector 976 for both read and write, exposed only on
`a2qpx`; its unspecified width stays unknown. Numeric SPR access remains
available independently of symbolic ownership. This is a finite encoding
addition, with no A2O inheritance or hardware/debug-execution claim.

Job 15 adds explicit original `power`/`power2` profiles, 196 forms, 113
historical aliases and five generated SPR aliases. Its retained inventory had
2,245 forms, 1,491 aliases, 44 profiles and 3,340 SPR records.

The current catalog inventory covers **43,957 form/profile/mode/endian/encoding
pairs** in 117 configurations and all four formatting styles. Each sample
requires 175,828 round trips; the three-sample test requires 527,484.
Fresh Job 30 assembly retains **43,853 exact, 40 equivalence-only and 64
unverified pairs**, totaling 43,957. Of 1,154 new exact-core pairs, 1,148
have exact independent witnesses; all 80 earlier A2 additions remain exact. The optional pinned Ghidra adapter retains all 18 exact nonzero
`ehpriv` tuples while preserving the primary rejections.
The remaining original 58 are six VLE `e_dnh`/`se_dnh`, four e6500 `sync 1,14`,
eight A2/A2QPX `wchkall` and 40 POWER/POWER2 control/address-field tuples.
Six new gaps are four DNH pairs on the new cores and two signed LSP
compares. Ten vendor-rejected LSP alias spellings are a separate limitation.
Strict assembly completeness still fails; no rejected attempt is hidden.
Pinned LLVM 10.0.1 retains exact evidence for all 472 QPX tuples and 48 logical
alias cases. Typed Capstone QPX decoding remains separate. Historical reports
retain their original counts, rejected attempts and classifications.
Commands, rejected attempts
and manual-backed KNOWN classifications remain recorded.
See [PowerPC coverage](../docs/ppc_coverage.md) for the counts, classifications
and strict disassembly results. Tests/tools are development-only; the runtime
uses checked-in tables under cdisasm's `src/`.

These are encoding inventories, not complete processor implementations.
The catalog includes masked prefixed MMA, paired-VSR/prefixed scalar-VSX
transfers, POWER10 vector/DFP additions, POWER6 paired-FPR transfers,
970 segment bridges, nonzero BH hints and expanded server controls/aliases.
The complete ISA 3.1/3.1B/3.1C encoding inventory has per-form dispositions.
Generic/classic/console/server and the audited PPC4xx SPR names use finite
published inventories.
Remaining gaps are POWER6 raw-mode `mffgpr`/`mftgpr`, complete POWER4–7
implementation SPR tables, original970-versus970FX applicability, the e5500 full SPR inventory, separate 440H6/464 core SPR/debug supplements, custom APUs and
unrelated 460 variants, full e200z7 SPE2.1 integer/complex and
combined-vector/addressing inventories, optional APUs/SoC variants, variant-specific
SPR lists and elemental-sync availability beyond e6500. Earlier server `tlbie`
retains released 32/64-bit encoding acceptance: SF=0 execution is undefined,
and effective-R/privilege conditions depend on execution state. Original-A2 `wchkall` XO902, reversible `wclr` aliases, debug exclusions
and finite SPR directions are implemented. Independent watch assembly remains
open; the eight external-PID transfers, XO371 `mftb`, zero-immediate `attn` and
QPX-owned AXUCR0 selector/directions are implemented. Nonzero ignored `attn`
fields and eight unnamed reserved-NOP rows remain outside scope. Explicit
original `power`/`power2` profiles now
implement the audited historical inventory, aliases and five-bit SPR vocabulary;
five POWER2-only SPR selectors remain unsourced. SPU has a separate backend
with its own profiles and encoding catalog. Xenon VMX128 still needs a permitted primary
shipped-opcode inventory. The
[coverage document](ppc_coverage.md#final-remaining-gap-ledger) records these
limits and all 64 external assembly evidence gaps (58 original plus six new).
The exact MPC5777M cores add LSP/scalar-EFP/MPU scope without claiming full
SPE2.1/SoC or cache-bypass/ISAT support; SIR/DBCNT/z425L1FINV0 and VLE-DNI
authority remain unresolved.
Historical job19 QEMU evidence has 1,497 GNU/xxasm case pairs (2,994
executions): 1,479 passing cases and 18 known `fres` numerical failures.
Job24 adds a POWER10/ISA3.1C campaign of 832 cases, with 768 passing and
64 known numerical failures. Job25 actually boots 18 privileged guests:
33 model/cases, 26 passing and seven known failing. These finite campaigns
have zero unexplained outcomes; known failures remain failures. Full numerical
and system conformance and physical silicon remain untested. The coverage
document records exact models, edition qualifications and collector results.

## SPU

Built with `XXASM_ENABLE_SPU=ON` by default. The independent `spu`, `cell-spu`
and `spu12-dp` profiles cover 194 required ISA 1.0 forms plus five explicitly
optional ISA 1.2 double-precision compare/test forms. The encoder consumes
cdisasm's public recipes and verifies every result by typed decoding.

Use IBM/GNU `$N` registers, `$LR`/`$SP`, numeric or profile-aware named channels,
labels and reversible single-instruction aliases. Instructions are always
four-byte big-endian; `endian` and `XXASM_FLAG_BIG_ENDIAN` select data byte
order separately. `.word` is four bytes. `;` and `#` start comments.
`xxasm_has_spu()` reports availability, and installed CMake consumers can
require `COMPONENTS spu` and link `xxasm::xxasm_spu`.

[SPU syntax, profiles and evidence](../docs/spu.md) documents facilities, local
store wrapping, exact alias policies and the independent-oracle limitations.
Encoding validation does not certify numerical behavior or hardware execution.

## File assembly sample

[`samples/assemble_file.c`](../samples/assemble_file.c) is a small C program that
reads an ASM file and writes its assembled bytes using the public xxasm API
and xxfclib file I/O. The sample defaults to x86/32 when enabled, then ARM A32, then the first enabled profile. The `processor` and `org` directives
in the input select the target and origin. Assembly errors include the source
line and leave an existing output file intact.

```powershell
cmake --build build --config Release --target xxasm_assemble_file
build/samples/Release/xxasm_assemble_file.exe samples/example.asm example.bin
```

The sample accepts exactly two arguments: input ASM path and output binary path.
It is built by default for a standalone project; use
`-DXXASM_BUILD_SAMPLES=OFF` to omit it.

## C API

```c
#include <xxasm/xxasm.h>

xxasm_options options;
xxasm_result result;
xxasm_error error;
xxasm_options_init(&options);
options.origin = 0x1000;
if (xxasm_assemble("mov eax,ecx\nret", &options, &result, &error)) {
    /* result.data = {0x89, 0xc8, 0xc3}; result.origin = 0x1000 */
    xxasm_result_free(&result);
}
```

`xxasm_assemble_io` reads from a borrowed `xx_io_device`, and
`xxasm_result_write` writes to one, handling short transfers. Devices remain
owned by the caller. Each assembly call has independent state. Free a previous
result before reusing it; assembly zeroes the result and leaves it empty on
failure. Errors report a one-based source line and a message. I/O/API errors
use line zero. CLI assembly completes before opening the destination file, so
syntax errors preserve existing output.

## Verification

The regression suite checks exact bytes, MOV alternatives, CPU/mode legality,
REX/high-byte constraints, memory addressing, branch relaxation, ARM/Thumb
widths, labels, nested `dup`, expression ranges, and xxfclib memory-device I/O.
Architecture vectors are compared with independent Clang assembler output
during development. The resulting bytes are never executed by the tests.

The optional catalog audit independently decodes source bytes with cdisasm,
formats varied operand values, assembles the text, and compares the decoded
result. It also synthesizes x86 descriptors and samples each canonical Arm
encoding. It reports assembly gaps, reference formatter gaps, rejected output,
semantic differences, and inventory coverage separately. Exact form validation
alone does not count as an operand-semantic roundtrip.

```powershell
cmake -S . -B build -DXXASM_BUILD_CATALOG_TESTS=ON
cmake --build build --config Release --target xxasm_catalog_tests
build/Release/xxasm_catalog_tests.exe --x86 --report build/x86-coverage.tsv
build/Release/xxasm_catalog_tests.exe --arm --report build/arm-coverage.tsv
```

The audit exits with 1 for invalid output or semantic differences, 2 for
coverage gaps, and 3 for usage/setup errors. `--allow-gaps` permits incomplete
coverage while preserving failure on invalid output or semantic differences.
Operand values are sampled; even a clean inventory run would not prove every
possible operand combination. Regeneration scripts under `tools/` are Python
development helpers; ordinary builds use the checked-in C tables.

The sibling cdisasm includes corrected T32 pre/post-index legality, FP16 and
multiple-transfer formatting, APX metadata, and additive exact-form/alias
validation APIs. These APIs let xxasm validate CPU and encoding
identity for catalog forms whose structured operands the public decoder cannot
yet return, while preserving implemented native reserved-operand checks.

MOS 6502/65C02/65C816/65C802 syntax, width-state declarations, fixed little-endian
data, `.db`/`.dw` aliases and exact reassembly are described in
[MOS65XX assembly](mos65xx.md).

For the Z80 family, use `processor z80`, `8080`, `8085`, `z180`, `hd64180` or
`sm83`. Zilog syntax is the default. `.syntax intel` is an explicit 8080/8085
choice; `.syntax zilog` restores the default. Processor selection resets the
dialect. `ex af,af'` treats the apostrophe as part of the register while quoted
characters and semicolon comments retain their existing meanings. Operands and
data are little endian, and `endian` overrides are rejected. See `z80.md` for
prefix scope, SM83 syntax and exact encoding selectors.
