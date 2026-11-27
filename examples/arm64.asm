processor arm64
org 0x10000
entry:
    movz x0, #1
    add x0, x0, #2
    ret
