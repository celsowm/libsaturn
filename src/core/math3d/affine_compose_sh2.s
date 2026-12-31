/* Q16.16 3x4 affine composition with disjoint output.
 * r4 output, r5 left row, r6 right matrix then column cursor, r7 row count.
 * The four right-hand columns become contiguous triples on the stack.
 * MAC.L accumulates all three products before XTRCT takes bits 16..47. */
.macro transpose src, dst
    mov.l @(\src,r6),r0
    mov.l r0,@(\dst,r15)
.endm

.macro dot
    mov r5,r1
    clrmac
    mac.l @r1+,@r6+
    mac.l @r1+,@r6+
    mac.l @r1+,@r6+
    sts mach,r2
    sts macl,r0
    xtrct r2,r0
.endm

    .section .text.sat_affine_compose_sh2,"ax",@progbits
    .align 2
    .global _sat_affine_compose_sh2
    .type _sat_affine_compose_sh2,@function
_sat_affine_compose_sh2:
    stc sr,r0
    mov.l r0,@-r15
    and #253,r0
    ldc r0,sr
    add #-48,r15
    transpose 0,0
    transpose 16,4
    transpose 32,8
    transpose 4,12
    transpose 20,16
    transpose 36,20
    transpose 8,24
    transpose 24,28
    transpose 40,32
    transpose 12,36
    transpose 28,40
    transpose 44,44
    mov #3,r7
.Lrow:
    mov r15,r6
    dot
    mov.l r0,@r4
    dot
    mov.l r0,@(4,r4)
    dot
    mov.l r0,@(8,r4)
    dot
    mov.l @r1+,r2
    add r2,r0
    mov.l r0,@(12,r4)
    mov r1,r5
    dt r7
    bf/s .Lrow
    add #16,r4
    add #48,r15
    ldc.l @r15+,sr
    rts
    nop
    .size _sat_affine_compose_sh2,.-_sat_affine_compose_sh2
    .text
