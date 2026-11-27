; Requires XXASM_USE_EXTRA_OPCODES=ON. Produces flat bytes only.
processor arm64
org 0x1000
entry:
    fadd d0,d1,d2
    add v0.16b,v1.16b,v2.16b
    aesd v0.16b,v1.16b
    ptrue p0.s
    add z0.s,z1.s,z2.s
    mrs x0,tpidr_el0
    ret
align 16
data: db 16 dup(0)
