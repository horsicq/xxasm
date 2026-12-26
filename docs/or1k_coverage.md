<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# OpenRISC 1000 (or1k) backend coverage

`src/xxasm_or1k.c` assembles OpenRISC 1000 code from the forms of cdisasm's
or1k table (`cdisasm/tools/data/or1k/or1k_forms.txt`: 141 forms, 141
mnemonics, one form per mnemonic). It has no table of its own: each operand
is parsed by its kind and written into the form's fields, the fields must
hold every value exactly, and the word must decode again to the same form.

The field layout and the semantics are from the OpenRISC 1000 Architecture
Manual (1.3/1.4). The set of forms and their fixed bits were found by
probing GNU binutils 2.47 (2.47.20260726: `all-objdump -m or1k` /
`-m or1knd`, and `or1k-elf-as`) as black boxes
(`cdisasm/tools/or1k/probe.py`). No binutils source or table was used.

## Instruction set

| Class | Forms | Instructions |
|---|---|---|
| ORBIS32 | 97 | `l.j l.jal l.bf l.bnf l.jr l.jalr l.rfe l.sys l.trap l.nop l.movhi l.macrc l.adrp`, `l.msync l.psync l.csync`, loads `l.lwz l.lws l.lbz l.lbs l.lhz l.lhs l.lwa`, stores `l.sw l.sb l.sh l.swa`, `l.addi l.addic l.andi l.ori l.xori l.muli l.mfspr l.mtspr l.maci`, `l.slli l.srli l.srai l.rori`, `l.sf{eq,ne,gtu,geu,ltu,leu,gts,ges,lts,les}` and their `i` forms, `l.add l.addc l.sub l.and l.or l.xor l.mul l.mulu l.muld l.muldu l.div l.divu l.sll l.srl l.sra l.ror l.cmov l.ff1 l.fl1`, `l.ext{b,h,w}{s,z}`, `l.mac l.macu l.msb l.msbu`, `l.cust1`..`l.cust8` |
| ORFPX32 | 22 | `lf.{add,sub,mul,div,rem,madd}.s`, `lf.itof.s lf.ftoi.s`, `lf.sf{eq,ne,gt,ge,lt,le,ueq,une,ugt,uge,ult,ule,un}.s`, `lf.cust1.s` |
| ORFPX64 on 32-bit register pairs | 22 | the same with `.d` |

This is exactly what objdump decodes. It decodes none of the following,
and neither cdisasm nor xxasm has them:

- the 64-bit loads and stores of the manual (`l.ld`, major opcode 0x20;
  `l.sd`, 0x34): every word of these opcodes is `*unknown*`;
- ORVDX64 (`lv.*`, major opcode 0x0a): objdump prints `*unknown*` for every
  word of that opcode, so no vector instruction is decoded;
- `l.cust1`..`l.cust8`, `lf.cust1.d`: only the bare mnemonic (objdump prints
  no operand; for `l.cust*` every other bit must be 0).

## Processors

| Name | CPU id | Byte order | Notes |
|---|---|---|---|
| `or1k` | `0x00290000` | big-endian | delay slot after jumps and branches |
| `or1knd` | `0x00290001` | big-endian | no delay slot |

Both assemble and decode the same instructions to the same words and text
(objdump shows no difference between `-m or1k` and `-m or1knd` in any of
the words compared). In cdisasm they differ in
`CDISASM_OR1K_FLAG_DELAY_SLOT`, set for `l.j l.jal l.bf l.bnf l.jr l.jalr`
on `or1k` only. `CDISASM_OR1K_FLAG_RETURN` is set for `l.jr r9` and for
`l.rfe` (return from exception; no delay slot). Data (`dw`, `dd`) is big-endian. The numeric form is
`processor 0x00290000+N, 0` (N 0..1; the mode must be 0).

## Syntax

What objdump prints, which is also or1k-elf-as's syntax:

| Operand | Text | Range |
|---|---|---|
| register | `r0`..`r31`, also `sp` (r1), `fp` (r2), `lr` (r9); case-insensitive | |
| register pair (`.d`) | `rN,rM`, M = N + 1 or N + 2 | objdump prints M up to `r33`; accepted as printed |
| 16-bit immediate | signed decimal (`l.addi l.addic l.xori l.muli l.maci l.sf*i`) or hexadecimal (`l.andi l.ori l.movhi l.mfspr l.mtspr l.nop l.sys l.trap`) | -32768..65535 for all of them (the field holds the low 16 bits) |
| shift count | hexadecimal | 0..63 |
| memory | `disp(rA)`, signed decimal | -32768..65535 |
| branch target | absolute address or label | pc + a multiple of 4 within 26 signed bits of words, wrapping at 32 bits; a target that is not a 32-bit address must be within that reach of the instruction (code above 4 GiB and its own labels) |
| `l.adrp` address | absolute address or label | any 32-bit address; its 8 KiB page is encoded |

- `l.nop` alone is `l.nop 0x0` (as gas).
- `hi(x)`, `lo(x)`, `ha(x)` give bits 31..16, bits 15..0 and the
  carry-adjusted high half of a constant expression (as gas).
- Stores write the base first: `l.sw -4(r1),r9`.
- `lf.cust1.d` and `l.cust1`..`l.cust8` take no operand.

## Differences from or1k-elf-as (known, classified)

1. **Constant branch and `l.adrp` operands.** gas takes a constant operand
   of `l.j/l.jal/l.bf/l.bnf` and of `l.adrp` as the raw displacement
   (`l.j 0x100` at 0x14 jumps to 0x114); xxasm takes the absolute address
   objdump prints, so that decode -> print -> assemble gives the same
   word. The two agree at address 0. With a label both mean the label.
2. **Unsigned 16-bit immediates.** gas silently truncates
   (`l.andi r1,r2,0x10000` -> 0, `l.nop 0x10000` -> 0); xxasm rejects
   values outside -32768..65535.
3. **`r32`, `r33`.** For a pair that starts at r30 or r31 with offset 2
   (or r31 with offset 1) objdump prints the computed second register;
   gas has no such register name. xxasm accepts them so that every word
   objdump prints can be assembled again.
4. **Relocations.** xxasm writes flat binaries: symbols are resolved,
   never emitted as `R_OR1K_*` relocations; the `got()`, `tpoff()`,
   `gottp()` ... operators of gas are not supported (`hi lo ha` are).
5. **`l.adrp` field width.** The field has 21 bits, a 32-bit address 19
   page bits. objdump ignores the two extra bits (it wraps at 32 bits);
   xxasm and gas write them as the sign extension of the page difference.
   A word with other values there decodes to the same text and
   reassembles to the sign-extended word ("equivalent" in the audits).

## Residual differences cdisasm vs objdump

None: 0 differences in every run. Notes on behaviour that is copied on
purpose:

- reserved bits are checked (a word with a reserved bit set is
  `*unknown*`), except the rB field of `l.ff1`/`l.fl1` and every non-opcode
  bit of `lf.cust1.d` that objdump ignores (bits 25..21 must still be 0
  for `lf.cust1.d`, and bit 10);
- the pair registers `r32`/`r33` above;
- `l.adrp` and branch targets wrap at 32 bits.

## Verification (2026-12-25, binutils 2.47.20260726)

| Check | Result |
|---|---|
| `generate_or1k.py --check` | clean (also checks that no two forms overlap) |
| cdisasm vs `all-objdump`, per major opcode (all 64), `or1k` and `or1knd`: structured words + every low half with four register settings + 1,000,000 random words per opcode, at 0xfff00000 (targets wrap) | 82,276,864 words per CPU, 0 differences |
| the same with 200,000 random words per opcode, at 0x7ffff000 (addresses cross 0x80000000) | 14,299,648 words per CPU, 0 differences |
| the same as the ctest (`cdisasm_or1k_objdump_differential`): structured + 20,000 random per opcode, at 0x10000 | 2,779,648 words per CPU, 0 differences |
| `cdisasm_or1k_tests` | 1,205 checks (3 words per form and 14 invalid words on both CPUs, texts from objdump) |
| `xxasm_or1k_tests` | 217 checks; 155 encodings are or1k-elf-as's |
| builds | or1k-only cdisasm and xxasm (Debug, ASAN/UBSAN, `-Wall -Wextra -Wunused`) and a Release or1k-only build: 0 warnings in or1k files; all-on build: or1k tests pass |
| `xxasm_or1k_catalog_audit` | 141 forms, 64 samples each (alternating processors, three addresses): 8,975 pass, 49 equivalent (`l.adrp`), 0 gaps, 0 mismatches |
| `cdisasm/tools/or1k/as_xcheck.py --count 256` (xxasm vs or1k-elf-as, each CPU) | 36,096 words: xxasm = sample 35,901, equivalent 195; gas = xxasm 35,487, gas != xxasm 0, gas rejects 0; 609 not given to gas (`r32`/`r33`) |

## Credits

OpenRISC 1000 Architecture Manual (OpenRISC community, 1.3/1.4) for the
instruction formats; GNU binutils 2.47 objdump and gas as black-box
oracles.
