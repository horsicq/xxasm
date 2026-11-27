; Requires XXASM_USE_EXTRA_OPCODES=ON. Illustrates encoding only.
processor x64
org 0x1000
entry:
    emms
    movq mm0,mm1
    movdqu xmm0,[rel data]
    pshufd xmm0,xmm0,0x1b
    vaddps ymm0,ymm1,ymm2
    vaddps zmm16{k1}{z},zmm17,zmm18
    ret
align 16
data: db 16 dup(0)
