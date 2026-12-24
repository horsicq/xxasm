# SPARC backend coverage

`src/xxasm_sparc.c` assembles SPARC V8 (32-bit) and V9 (64-bit), with the
VIS, VIS2, VIS3, UA2005, UA2007, OSA2011 and crypto extensions and LEON's
`casa`. It uses the forms of cdisasm's SPARC table
(`cdisasm/tools/data/sparc/sparc_opcodes.txt`, 1,519 forms) and has no table
of its own. Each operand is matched against the form's print template (the
text llvm-objdump prints), written into the form's fields, and must fit its
field exactly. The word must then decode again on the selected processor as
a word of that form.

## Processors

| Name | cdisasm CPU | Instructions | Byte order |
|---|---|---|---|
| `sparc`, `sparcv8`, `leon2`, `leon3` | `CDISASM_SPARC_CPU_V8` | V8 (and the V8 coprocessor `cb*`, `%c` loads/stores) | big |
| `leon4`, `gr712rc`, `gr740` | `CDISASM_SPARC_CPU_LEON4` | V8 + `casa` | big |
| `sparcel` | `CDISASM_SPARC_CPU_SPARCEL` | V8 | little |
| `sparcv9`, `sparc64` | `CDISASM_SPARC_CPU_V9` | V9 | big |
| `ultrasparc` | `CDISASM_SPARC_CPU_ULTRASPARC` | V9 + VIS | big |
| `ultrasparc3` | `CDISASM_SPARC_CPU_ULTRASPARC3` | + VIS2 | big |
| `niagara`, `niagara2` | `CDISASM_SPARC_CPU_NIAGARA` | + UA2005 | big |
| `niagara3` | `CDISASM_SPARC_CPU_NIAGARA3` | + VIS3, UA2007 | big |
| `niagara4` | `CDISASM_SPARC_CPU_NIAGARA4` | + OSA2011, crypto (all) | big |

- The V8 processors use 32-bit addresses (mode 32) and the V9 ones 64-bit
  addresses (mode 64).
- `processor CPU_ID, MODE` takes any cdisasm SPARC id. Mode bit 0x100
  (`CDISASM_SPARC_MODE_LITTLE_ENDIAN`) or the sparcel id selects little-endian.
- `endian big|little` changes the byte order of code and data.

## Syntax

- **Text form.** Write what llvm-objdump prints and llvm-mc reads:
  - `ld [%o1+0x10], %g1`, `st %g1, [%sp+-4]` (or `[%sp-4]`),
  - `lda [%g2] #ASI_P, %g1`, `lda [%g2+4] %asi, %g1`, `lda [%g1+%g2] 10, %g3`,
  - `bne,a .+8`, `ble,pn %icc, label`, `brz,a,pt %o1, label`, `cwbe %g1, -16, label`,
  - `ta %xcc, %g1 + 5`, `membar #LoadLoad | #Sync`, `prefetch [%g1], #one_read`,
  - `rd %asr17, %g1`, `wrpr %g1, 5, %pstate`, `fmovrdnz %g1, %f2, %f4`.
- **Registers.** Integer registers are `%g0-%g7`, `%o0-%o7`, `%l0-%l7`,
  `%i0-%i7`, `%sp`, `%fp` and `%r0-%r31`. The other names are
  `%f0-%f63` (double and quad registers must be aligned), `%c0-%c31`,
  `%fcc0-%fcc3`, `%asrN` and the state registers LLVM names.
- **Branch and call operands** are target addresses: a number, a label, or
  an expression with `.`, the location counter. This is how llvm-objdump
  prints them. llvm-mc reads a bare number as a displacement instead
  (`ba 16` there is `ba .+16`). Write `.+N` or a label to get the same
  bytes from both.
- **Immediates.** A 13-bit immediate takes any value from -4096 to 8191, as
  llvm-mc does: `add %g1, 4096, %g2` is the same as `add %g1, -4096, %g2`.
  Values outside a field are errors. llvm-mc 21 truncates some of them
  silently (`add %g1, -4097`, `ld [%g1+8192]`, `sethi 0x400000`, `ta 128`,
  `ba .+2`); xxasm rejects them.
- **Address operators.** `%hi`, `%lo`, `%hh`, `%hm`, `%lm`, `%h44`, `%m44`,
  `%l44`, `%uhi` and `%ulo` of an expression are resolved by xxasm. There
  are no relocations.
- **Synthetic instructions.** These follow llvm-mc 21's expansions:
  - `set` (`mov`, `sethi` or `sethi`+`or`; a symbol always takes two
    instructions) and, on V9 only, `setx` (`mov`, two instructions or six).
  - `not`, `neg`, `inc`, `dec`, `inccc`, `deccc` (one or two operands);
    `clr` of a register or `[mem]`; `clrb`, `clrh`.
  - `btst`, `bset`, `bclr`, `btog`, `signx`; `mov` to and from `%y` and
    `%asrN`; two-operand `wr`.
  - `b`, `t`, `return` (V9 only), `illtrap`, `lduw`, `lduwa`; `call reg`
    and `jmp`.
  - The condition spellings `z`, `nz`, `geu`, `lu` and `gt`, the `,pt`
    suffix, and V8 trap syntax on V9 (taken as `%icc`).
  - Not accepted, because llvm-mc rejects them too: `setuw`, `clrx`,
    `return` on V8.
- **Comments.** `!` starts a comment.
- **Directives.**
  - `.register %gN, #scratch|#ignore` is accepted and has no effect.
  - `.word` is 4 bytes, `.half` 2, `.xword` 8 (V9 only), and `.nword` 4 or 8
    by address width.
  - `.align N` counts bytes.
- **Accepted beyond llvm-mc.** llvm-objdump prints some words that
  llvm-mc rejects. xxasm accepts them so that every disassembled word
  assembles back:
  - `sll`/`srl`/`sra` counts 32-63 (the decoder reads 6 bits);
  - `membar` masks above 127, and `membar` with no operand;
  - `popc imm`;
  - `fmovrq*` on V8;
  - the `cwbn`/`cwba`/`cxbn`/`cxba` spellings;
  - `cas`/`casl` on LEON4.

## Checks

- **Catalog round trip** (`tests/test_sparc_catalog.c`). Every form is
  sampled at 16 random fillings in each of the two immediate styles: decode,
  print, assemble, compare.
  - Result: 1,519 forms, pass 44,403, equivalent 4,204, ambiguous 1,
    gaps 0, mismatches 0.
  - "Equivalent" means a different word that prints the same text: bits
    the decoder ignores, or `[%g1+%g0]` printed as `[%g1]`.
  - "Ambiguous" is `jmpl %g0+N, %o7`, which llvm-objdump prints as
    `call N`, the text of a call to address N.
- **Syntax test** (`tests/test_sparc.c`). It has 316 cases, written by
  `cdisasm/tools/sparc/make_syntax_tests.py`. Every expected byte string
  comes from llvm-mc 21. The error cases are texts that llvm-mc rejects, or
  truncates (marked in the file).
- **llvm-mc cross-check** (`cdisasm/tools/sparc/mc_xcheck.py`, seed 1, 4
  fillings per form). Every text cdisasm prints, in both styles and for
  each of `sparc`, `leon4`, `sparcel`, `sparcv9` and `niagara4`, is
  assembled by xxasm and by llvm-mc into object bytes.

  | Processor | Texts | Compared | Same | Differ |
  |---|---|---|---|---|
  | `sparc` | 2,439 | 2,399 | 2,399 | 0 |
  | `leon4` | 2,454 | 2,414 | 2,414 | 0 |
  | `sparcel` | 2,439 | 2,399 | 2,399 | 0 |
  | `sparcv9` | 7,525 | 7,510 | 7,510 | 0 |
  | `niagara4` | 8,802 | 8,727 | 8,727 | 0 |

  The texts not compared are the ones llvm-mc rejects (listed in the
  previous section) and `call 0x0` (`jmpl %g0, %o7`), which crashes
  llvm-mc.

## Limits

- **`;`** is a comment in xxasm, as for the other non-IA-64 processors. In
  llvm-mc it separates statements.
- **`.align`** pads code with zero bytes; llvm-mc pads with `nop`.
- **Relocation-only syntax is not supported:**
  - `%hi(sym)` of a symbol that is never defined;
  - `%gdop`, `%tgd_*` and the other TLS operators;
  - `.section` flags beyond the ignored GNU directives.
