processor x86
org 0x1000

entry:
    call function
    ret

; Functions are ordinary labels and native instructions.
function:
    mov eax, 1
    add eax, 2
    ret

message: db "xxasm", 0
padding: db 4 dup (0x90)
