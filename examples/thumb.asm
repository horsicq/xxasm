processor thumb
org 0x8000
entry:
    movs.n r0, #1
    movs.w r1, #2
    b.w done
    db 4 dup (0)
done:
    bx lr
