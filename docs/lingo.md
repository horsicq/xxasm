# Director Lingo bytecode

Processor `lingo` (`XXASM_PROCESSOR_LINGO(1200)`, `-p lingo`) assembles
the bytecode of Macromedia/Adobe Director's compiled Lingo handlers (the
code in the Lscr chunks of Director 4 to 12 movies and casts). It needs an
xxbyte built with the LINGO family; CMake option `XXASM_USE_LINGO`
(default ON, automatically off when no LINGO-enabled xxbyte is available),
`xxasm_has_lingo()` at run time.

The output is the bytecode of every line, back to back. The opcode names,
the operand widths and how each operand is read come from xxbyte
(`xxbyte_lingo_opcode_from_name`, `xxbyte_lingo_default_width`,
`xxbyte_lingo_operand_signed`); every instruction is decoded again with
xxbyte before it is emitted. The bytecode is the same in every Director
version, so there is one processor (mode 1200).

## Syntax

One bytecode per line, as xxbyte prints it and as ProjectorRays' `.lasm`
files hold it:

    [pos] mnemonic[.width] [operand] [... translation]

    on mouseUp me
      [  0] pushint8 1
      [  2] pushint16 1000
      [  5] jmpifz [ 18]
      [  8] pushfloat32 0.5 ... 0.5
      [ 13] getlocal.4 0
      [ 18] ret
    end

- `[pos]` is optional. It is the position xxbyte and ProjectorRays print
  before a bytecode, counted from the handler's start. When it is there,
  branch targets `[N]` count from the same start (pc - pos), so a handler
  listing assembles at any address. Without it, `[N]` is the address N.
- `.width` (1, 2 or 4) is the operand's encoded width: opcode bytes
  0x40-0x7F take 1 byte, 0x80-0xBF 2, 0xC0-0xFF 4. Without it the width is
  `xxbyte_lingo_default_width`: 2 for jmp/jmpifz (0..65535, what
  Director's compiler writes), 4 for pushfloat32, 2 for `unk40 N`, else
  the narrowest width that reads back as the value. xxbyte's exact text
  (`--exact`, `XXBYTE_FORMAT_EXACT`) writes the suffix whenever another
  width was used, so exact listings assemble to the same bytes.
- Integer operands are decimal or `0x` hex. Where the read is signed
  (pushint8/pushint16 in 1 or 2 bytes, every 4-byte operand) the range is
  signed; a 4-byte operand also takes 0x80000000..0xFFFFFFFF.
- jmp, jmpifz and endrepeat take `[N]` or an expression (a label).
  endrepeat jumps backwards: its operand is pc - target.
- pushfloat32 takes a decimal or exponent number, `nan`, `-nan`, `inf`,
  `-inf`, or `0xXXXXXXXX` (the bits; xxbyte prints other NaNs so).
- An operand opcode without an operand encodes 0. `unk40` alone is byte
  0x40 with operand 0 (ProjectorRays prints that byte without its operand),
  `unk40 N` the 2-byte form.
- `...` after a blank starts ProjectorRays' decompiled translation, which
  is ignored.
- The structure lines of a listing (`on h a, b`, `method h`, `end`,
  `factory f`, `property a, b`, `global g`) emit nothing; `;` starts a
  comment, so xxbyte's `; ...` lines are comments.
- Mnemonics are case-insensitive. `unkXX` names the 0x40-based opcodes
  without a meaning (unk00, unk20, unk22-unk3F, unk40, unk47, unk4D,
  unk5E, unk68-unk6C, unk74-unk7F).

Opcodes without an operand (0x01-0x21): ret retfactory pushzero mul add
sub div mod inv joinstr joinpadstr lt lteq nteq eq gt gteq and or not
containsstr contains0str getchunk hilitechunk ontospr intospr getfield
starttell endtell pushlist pushproplist swap. With an operand (0x41-0x73):
pushint8 pusharglistnoret pusharglist pushcons pushsymb pushvarref
getglobal2 getglobal getprop getparam getlocal setglobal2 setglobal setprop
setparam setlocal jmp endrepeat jmpifz localcall extcall objcallv4 put
putchunk deletechunk get set getmovieprop setmovieprop getobjprop
setobjprop tellcall peek pop thebuiltin objcall pushchunkvarref pushint16
pushint32 getchainedprop pushfloat32 gettoplevelprop newobj.

## Limits

- The plain (ProjectorRays) text is not lossless: `pushint8 5` may have
  been written in 1, 2 or 4 bytes, and pushfloat32 text such as `0.0` names
  several floats. Plain text assembles to bytes that print the same plain
  text; use the exact text for the same bytes.
- Structure lines and translations go through xxasm's line parser, so
  their quotes must be balanced and `;` or `//` outside quotes ends them.
- Names are not resolved: operands are the numbers in the bytecode
  (name, literal, argument and local indexes as stored).

## Checks (tests/test_lingo.c, `xxasm_lingo_tests`)

- Every opcode byte 0x00-0xFF, each operand byte with 24 operand values
  (0, 1, sign and width edges, float bit patterns incl. NaNs, infinities
  and subnormals), at 4 addresses: 18,688 decodes whose exact text
  assembles to the same bytes, and whose plain text assembles to bytes
  that print the same plain text.
- 20,000 random byte strings decoded as one program, written as `[pos]`
  listing lines (some with a translation): every one assembles to the
  same bytes.
- The exact file listings of the five synthetic movies and casts of
  xxbyte's tests (RIFX and XFIR, Director 4, 5, 7, 8.5 and 12, two
  Afterburner files; 2,050 bytecodes) assemble to the bytes the listings
  show.
- Fixed vectors (widths, signed and unsigned operands, floats, branches,
  `[pos]` bases, labels, structure lines, translations) and 12 rejected
  inputs.
