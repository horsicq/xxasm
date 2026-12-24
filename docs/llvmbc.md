# LLVM bitcode (LLVM bitstream)

Processors `llvmbc` and `llvmbc-generic` (`XXASM_PROCESSOR_LLVMBC(1)`,
`XXASM_PROCESSOR_LLVMBC(2)`; base `0x80013000` | the xxbyte LLVMBC mode;
`bitstream` is an alias of `llvmbc-generic`) assemble LLVM bitstreams: the
container of LLVM bitcode (`.bc`, magic `BC` 0xC0DE), clang's precompiled
headers (`CPCH`), serialized diagnostics (`DIAG`) and optimization remarks
(`RMRK`). They need an xxbyte built with the LLVMBC family; CMake option
`XXASM_USE_LLVMBC` (default ON, automatically off when no LLVMBC-enabled
xxbyte is available), `xxasm_has_llvmbc()` at run time.

| Processor | Mode | Names |
|---|---|---|
| `llvmbc` | 1 (`XXBYTE_LLVMBC_MODE_IR`) | LLVM IR block and record names (llvm-bcanalyzer's, plus LLVMBitCodes.h) and the stream's BLOCKINFO names |
| `llvmbc-generic`, `bitstream` | 2 (`XXBYTE_LLVMBC_MODE_GENERIC`) | BLOCKINFO_BLOCK and its records, and the stream's BLOCKINFO names |

The source is what xxbyte prints for the family: one bitstream entry per
line. `xxbyte_disasm_file(XXBYTE_FAMILY_LLVMBC, ...)` (`xxbyte_cli -f llvmbc
-F FILE`) lists a whole file, and assembling that listing gives the file
back **bit for bit**: abbreviations, BLOCKINFO, non-canonical VBRs, nonzero
alignment padding, wrong block lengths, bytes outside the stream and an
undecodable rest (as raw bits) included. Every entry is decoded again by
xxbyte with the assembler's block state, and its fields must come back as
written; the assembler applies BLOCKINFO the way LLVM's reader does (see
below).

## Lines

    magic "BC\xC0\xDE"
    enter_subblock IDENTIFICATION_BLOCK_ID, 5, 5
      define_abbrev lit(1), array, char6
      record.4 STRING, "LLVM21.1.8"
      define_abbrev lit(2), vbr(6)
      record.5 EPOCH, 0
    end_block
    enter_subblock MODULE_BLOCK, 3
      record VERSION, 2
      ...
    end_block

| Line | Bits |
|---|---|
| `magic "BYTES"` | the bytes; the stream starts here (the 32-bit alignment of entries counts from it, and the block state and BLOCKINFO are reset); must be on a byte boundary |
| `wrapper VERSION, OFFSET, SIZE, CPUTYPE` | a Darwin wrapper header: 0x0B17C0DE and the four 32-bit fields, little-endian, as given |
| `raw_bits N, VALUE` | N bits (1..64) of VALUE, low bit first |
| `raw_bytes "BYTES"[, "BYTES"...]` | 8 bits per byte at the current bit position |
| `enter_subblock BLOCK, WIDTH[, WORDS][, pad=0xN]` | ENTER_SUBBLOCK: id 1, VBR8 block id, VBR4 abbreviation id width (1..32), alignment to 32 bits (padding N), 32-bit length in words. Without WORDS the length is that of the block up to its `end_block` (taken from the previous layout pass) |
| `end_block [pad=0xN]` | END_BLOCK: id 0 and the alignment |
| `define_abbrev [count@K,] OP, ...` | DEFINE_ABBREV: VBR5 count, then per operand `lit(V)` (1, VBR8 V), `fixed(W)` / `vbr(W)` (0, encoding 1 / 2, VBR5 W, W <= 32), `array`, `char6`, `blob` (0, encoding 3 / 4 / 5) |
| `record CODE[, count@K], V, ...` | UNABBREV_RECORD: id 3, VBR6 code, VBR6 count, VBR6 values (64 bits) |
| `record.N CODE, V, ...` | abbreviated record with id N, laid out by that abbreviation: the code and the values in order, literals included (they must match); an array takes `[alen@K,]` and its elements, all remaining values, or one `"string"` for a char6 array; a blob takes `[blen@K,] [bpad=0xN,] "BYTES"[, apad=0xN]` |

* Numbers are decimal or `0x` hexadecimal. `VALUE@K` writes a VBR with K
  chunks (K at least the shortest form; the chunks must stay below the
  field's 32 or 64 bits as LLVM reads them); `NAME@K` likewise for a
  block id or record code.
* `count@K`, `alen@K`, `blen@K` give the chunk count of a hidden VBR
  count (define_abbrev operand count, record operand count, array length,
  blob length) when it is not the shortest form.
* `pad=0xN`, `bpad=0xN`, `apad=0xN`: nonzero bits of an alignment to 32
  bits (after ENTER_SUBBLOCK's width / END_BLOCK; before and after a blob's
  bytes). N must fit in the padding.
* Strings take `\xNN`, `\\` and `\"` (also `\n`, `\t`, `\r`, `\0`).
* `BLOCK` and `CODE` are numbers or names. A name is looked up as the
  listing prints it: the lowest id whose name is that name, where a block's
  or record's name is the one the stream's BLOCKINFO gives (BLOCKNAME,
  SETRECORDNAME; the first SETRECORDNAME for a code wins) and else the
  built-in one of the processor's mode. Names are case-sensitive;
  mnemonics are not.
* `;` starts a comment (the listing's `; BYTE.BIT` address column).
* A lossy VBR (`5@13!`: LLVM drops nonzero high bits) cannot be written;
  the listing writes such an entry as `raw_bits`.

## Block state and BLOCKINFO

The assembler keeps, between lines, the partial last byte, the block stack
(abbreviation id width, block id, abbreviations) and the BLOCKINFO
contents, as LLVM's reader (llvm-bcanalyzer-21 on crafted streams):

* only `enter_subblock` is allowed at the top level (width 2); `end_block`
  needs an open block;
* a block starts with the BLOCKINFO abbreviations of its id at the time it
  is entered (ids 4, 5, ...), then its own `define_abbrev`s;
* inside a BLOCKINFO block (id 0) `define_abbrev` goes to the block of the
  last `SETBID`, and `BLOCKNAME` / `SETRECORDNAME` name it (they need a
  `SETBID` first);
* each BLOCKINFO block builds a new set of abbreviations and names, which
  replaces the previous set at its `end_block` (llvm-cat -b output has one
  per module); blocks entered before keep what they inherited.

The partial last byte is written (zero-filled) at the end of the source.
Data directives (`db` ...) write whole bytes and must not come while bits
of a partial byte are pending (an error). The layout passes of xxasm reset
the state at the start of each pass (the plugin's hook in xxasm.c).

## Errors

Rejected with a message: undefined abbreviation ids, ids that do not fit
the block's width, values that do not fit their field or do not match a
literal, abbreviations that LLVM rejects when they are used (an array or
blob first, an array not second to last, a literal / array / blob array
element), widths above 32, operand count 0, too few VBR chunks for a value
or too many for the field, padding that does not fit, unknown names,
records at the top level, BLOCKINFO records without SETBID, and
`enter_subblock` without WORDS whose block never ends.

## Tests

`tests/test_llvmbc.c` (`xxasm_llvmbc_roundtrip`): hand-written sources
with known bits (one as clang writes the IDENTIFICATION block, one block
without a length), 18 rejected sources, every built-in IR block and record
name (286), the xxbyte samples (clang -O1 and ThinLTO output, llvm-as
output with a Darwin wrapper, a wrapper built around clang output, llvm-cat
-b output, a DIAG stream with BLOCKINFO names, a random stream), 400
random well-formed streams (BLOCKINFO abbreviations and names, a second
BLOCKINFO set between top-level blocks, names that
hide or repeat built-in ones, every operand encoding, fixed(0) / vbr(0),
vbr(1) chunk runs, long VBRs, nonzero padding, wrong block lengths,
wrappers) in both modes, and damaged copies and random bytes (the listing
goes raw after the first error). With file arguments it round-trips those
files. `xxasm_llvmbc_corpus_roundtrip` (when clang-21 is installed) runs
it over xxbyte's corpus (`tools/llvmbc/llvmbc_roundtrip.py`): clang /
clang++ / llvm-as / llvm-cat output, wrappers, clang's DIAG / RMRK / CPCH
streams, and random and mutated streams. See xxbyte's
`tools/llvmbc/README.md` for the oracle and the counts.
