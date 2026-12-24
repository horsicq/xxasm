# AMDGPU backend coverage

`src/xxasm_amdgpu.c` assembles AMD GCN, CDNA and RDNA shader code from
cdisasm's AMDGPU forms. Those are 10,924 forms in `cdisasm/tools/data/amdgpu/`,
probed from LLVM 21 as a black box. The backend has no table of its own. It
inverts each form's print template: every item (literal text, operand,
modifier, special printer) is matched against the input and written into the
form's bit fields. An encoding is accepted only if cdisasm decodes it back to
the same text on the selected processor. The backend needs cdisasm built with
`USE_ARCH_AMDGPU` and `USE_DISASM_FORMAT`; without them it reports that
AMDGPU support is disabled.

## Processors

One processor per ISA generation (`CDISASM_CPU_GROUP_AMDGPU | ordinal`). LLVM
processor names are accepted as aliases.

| Name | Aliases | Instructions |
|---|---|---|
| `gfx8` | gfx801, gfx802, gfx803, gfx805, gfx810 | 1,592 forms (GCN3/4) |
| `gfx9` | gfx900, gfx902, gfx904, gfx906, gfx909, gfx90c | 1,839 forms (Vega) |
| `gfx90a` | - | 1,829 forms (CDNA2, AGPRs, MFMA) |
| `gfx942` | gfx940 | 1,857 forms (CDNA3: `sc0`/`sc1`/`nt`) |
| `gfx10.1` | gfx1010-gfx1013 | 1,948 forms (RDNA1) |
| `gfx10.3` | gfx1030-gfx1036 | 1,859 forms (RDNA2) |
| `gfx6`, `gfx7`, `gfx11`, `gfx12` | gfx600-602, gfx700-705, gfx1100-1153, gfx1200-1201 | none: "no instruction tables in this version" |

The cdisasm decoder has no tables for gfx6, gfx7, gfx11 or gfx12 (see
`cdisasm/tools/amdgpu/README.md`), so the assembler rejects every
instruction for those processors.

## Syntax

- What `llvm-objdump --triple=amdgcn` prints, for example
  `v_add_f32_e32 v1, v2, v3`, `s_load_dwordx4 s[0:3], s[4:5], 0x10`,
  `global_load_dword v1, v[2:3], off offset:16 glc`,
  `buffer_store_dword v1, v2, s[4:7], 0 offen`,
  `image_sample v[0:3], v[4:5], s[8:15], s[16:19] dmask:0xf dim:SQ_RSRC_IMG_2D`,
  `v_mov_b32_dpp v0, v1 quad_perm:[1,0,3,2] row_mask:0xf bank_mask:0xf`,
  `s_waitcnt vmcnt(0) lgkmcnt(0)`, `s_sendmsg sendmsg(MSG_GS_DONE, GS_OP_NOP)`.
- Mnemonics are case-insensitive. Spaces may be added or left out around
  operands and `,`.
- Mnemonics are written exactly as LLVM prints them, encoding suffix
  included (`_e32`, `_e64`, `_sdwa`, `_dpp`).
- Branches (`s_branch`, `s_cbranch_*`): the operand is the simm16 word offset
  the disassembler prints (`s_branch 3`). Labels are not resolved.
- LLVM notes such as `/* Invalid immediate */` or
  `/* row_xmask is not supported on ASICs earlier than GFX10 */` may be left
  out. If the input has them, the encoding must print the same notes.
- Literal constants: a value that is not an inline constant gets the 32-bit
  literal dword.
- Defaults as llvm-mc chooses them. Bits the text does not show are zero,
  except the unused VOP3P `op_sel_hi` bits, which are 1 as llvm-mc sets them.
  Several encodings can print the same text (aliases); the assembler then
  emits one of them. `mc_xcheck.py` reports these as "equivalent": llvm-mc
  disassembles xxasm's bytes to the same text.
- Not supported: MIMG NSA forms (gfx10 non-sequential addresses; cdisasm does
  not decode them), labels, relocations and symbolic operands, and assembler directives such as `.amdhsa_kernel`.

## Checks

- `tests/test_amdgpu.c`: 49 checks. 35 encodings come from `llvm-mc-21
  -show-encoding` across the six processors with tables. The rest cover
  spacing and case, processor aliases, a branch, and 9 error cases
  (unknown mnemonic, bad operands, processors without tables).
- `tests/test_amdgpu_catalog.c`: every form's sample plus N random variants
  (`--samples N --seed S`) is decoded, printed, assembled and decoded again,
  and the texts are compared.
  - `--samples 0`: 10,924 texts: exact 9,274, alias 1,650, gaps 0,
    mismatches 0.
  - `--samples 8`, seeds 0 to 3: 17,049 / 17,039 / 17,001 / 17,080 texts,
    0 gaps, 0 mismatches.
- `cdisasm/tools/amdgpu/mc_xcheck.py --sweep-bin BIN --xxasm XXASM`: texts
  from the cdisasm sweep are assembled by xxasm and by llvm-mc. For every
  text both accept, the bytes are the same or llvm-mc decodes xxasm's bytes
  to the same text. See the AMDGPU report for the counts per processor.
