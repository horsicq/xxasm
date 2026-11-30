; Flat binary examples; processor declarations emit no bytes.
processor 6502
lda #$12
sta z:$34
processor 65816
.native
.a16
.i8
lda #$1234
ldx #$56
processor z80
ld ix,0x1234
ex af,af'
processor sm83
ldh (0x12),a
stop
processor 6809
.dp $12
lda <$1234
lda.opa6.pb88 0,x
