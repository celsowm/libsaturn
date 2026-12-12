/* sat_gte_mul_rot_sh2 (saturn/gte.h): r[i][j] = sat16(floor(sum_k a[i][k]*b[k][j] / 4096)), the
 * GTE's MVMVA with sf=1 lm=0. sat_gte_mul_rot_c in the header is the definition.
 *
 * MAC.W with S clear keeps the exact 64-bit sum. b's column j is read in place at a stride of
 * 6 bytes (one add #4 after each post-incremented mac.w), so b is not transposed.
 *   A sum s fits when MACH is the sign of MACL and s + 2^27 < 2^28; then s<<4 holds floor(s/4096)
 *   in its high half, which swap.w moves down and mov.w stores. Otherwise the result is 0x7FFF,
 *   or 0x8000 when MACH is negative (the saturation is out of line, so the common case takes no
 *   branch).
 * Registers: r3 a   r4 b   r5 out   r6 0x08000000   r7 0xF0000000; r0 r1 r2 and MAC as scratch.
 * Nothing else is touched, so assembly callers may keep r8 to r14 live. */

	.macro DOT off,ra,rb
	clrmac
	mac.w @r3+,@r4+
	add #4,r4
	mac.w @r3+,@r4+
	add #4,r4
	mac.w @r3+,@r4+
	.if \ra
	add #\ra,r3
	.endif
	add #\rb,r4
	sts mach,r1
	sts macl,r0
	mov r0,r2
	shll r2
	subc r2,r2
	cmp/eq r1,r2
	bf .Lsat\off
	mov r0,r2
	add r6,r2
	tst r7,r2
	bf .Lsat\off
	shll2 r0
	shll2 r0
	swap.w r0,r0
.Lput\off:
	mov.w r0,@(\off,r5)
	.endm

/* 0x7FFF + (MACH < 0): 0x7FFF or 0x8000. */
	.macro SAT off
.Lsat\off:
	shll r1
	movt r0
	mov #-1,r2
	shlr16 r2
	shlr r2
	bra .Lput\off
	add r2,r0
	.endm

/* void sat_gte_mul_rot_sh2(const sat_gte_matrix_t* a, const sat_gte_matrix_t* b,
 *     sat_gte_matrix_t* out)   out must be neither a nor b. */
	.section .text.sat_gte_mul_rot_sh2,"ax",@progbits
	.align 2
	/* bf reaches 256 bytes: the first five saturate before the entry, the rest after rts. */
	SAT 0
	SAT 2
	SAT 4
	SAT 6
	SAT 8
	.global _sat_gte_mul_rot_sh2
	.type _sat_gte_mul_rot_sh2,@function
_sat_gte_mul_rot_sh2:
	mov r4,r3
	mov r5,r4
	mov r6,r5
	mov.l .LK,r6
	mov.l .LM,r7
	DOT 0,-6,-12
	DOT 2,-6,-12
	DOT 4,0,-18
	DOT 6,-6,-12
	DOT 8,-6,-12
	DOT 10,0,-18
	DOT 12,-6,-12
	DOT 14,-6,-12
	DOT 16,0,-18
	rts
	nop
	SAT 10
	SAT 12
	SAT 14
	SAT 16
	.align 2
.LK:
	.long 0x08000000
.LM:
	.long 0xF0000000
	.size _sat_gte_mul_rot_sh2,.-_sat_gte_mul_rot_sh2
