processor arm
org 0x8000
entry:
    push {lr}
    bl function
    pop {pc}
function:
    mov r0, #1
    add r0, r0, #2
    bx lr
