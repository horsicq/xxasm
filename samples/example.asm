processor x86
org 0x1000

entry:
    call function
    ret

function:
    mov eax, 1
    xchg eax, ecx
    ret

message: db "hello", 0
padding: db 4 dup (0x90)
