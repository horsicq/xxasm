processor x86
org 0x1000

    mov eax, ecx           ; 89 C8
    {load} mov eax, ecx    ; 8B C1
    xchg eax, ecx          ; 91
    xchg.long eax, ecx     ; 87 C8
    xchg.long ecx, eax     ; 87 C1
    mov eax, 1             ; B8 01 00 00 00
    mov.long eax, 1        ; C7 C0 01 00 00 00
    add eax, 1             ; 83 C0 01
    add.long eax, 1        ; 81 C0 01 00 00 00
    jmp short next         ; EB 00
next:
    jmp near routine       ; E9 00 00 00 00
routine:
    ret

processor x64
    {rex} mov eax, ecx     ; 40 89 C8 (REX is valid only in x64)
    {rex} xchg eax, ecx    ; 40 91
    {rex} xchg.long eax, ecx ; 40 87 C8
    mov rax, 1             ; 48 C7 C0 01 00 00 00
    mov.long rax, 1        ; 48 B8 01 00 00 00 00 00 00 00
