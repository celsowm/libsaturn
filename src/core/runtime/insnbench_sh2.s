/* The loops of sat_insnbench_run (saturn/insnbench.h). Each is
 *   void sat_insnbench_<op>(uint32_t groups in r4, uintptr_t scratch in r5)
 * and repeats an 8-unit body `groups` times. Every loop has the same frame: two register moves
 * that load the buffer pointers (r6, r7), the body, then dt and bf/s with a nop in the slot, the
 * top aligned to 4 bytes. PR is kept in r3 for the one body that calls. r1=1, r2=3, r0=0. The S bit
 * is left as the program has it (clear, so MAC.W and MAC.L keep their full sums). */

	.macro BEGIN name
	.section .text.sat_insnbench_\name,"ax",@progbits
	.align 2
	.global _sat_insnbench_\name
	.type _sat_insnbench_\name,@function
_sat_insnbench_\name:
	sts pr,r3
	mov #1,r1
	mov #3,r2
	mov #0,r0
	clrmac
	.endm

	.macro TOP name
	.align 2
.Ltop_\name:
	mov r5,r6
	mov r5,r7
	.endm

	.macro END name
	dt r4
	bf/s .Ltop_\name
	nop
	lds r3,pr
	rts
	nop
	.size _sat_insnbench_\name,.-_sat_insnbench_\name
	.endm

	BEGIN loop
	TOP loop
	END loop

	BEGIN nop
	TOP nop
	.rept 8
	nop
	.endr
	END nop

	BEGIN add
	TOP add
	.rept 8
	add r1,r0
	.endr
	END add

	BEGIN shll2
	TOP shll2
	.rept 8
	shll2 r0
	.endr
	END shll2

	BEGIN swapw
	TOP swapw
	.rept 8
	swap.w r0,r0
	.endr
	END swapw

	BEGIN mulsw
	TOP mulsw
	.rept 8
	muls.w r1,r2
	sts macl,r0
	.endr
	END mulsw

	BEGIN macw
	TOP macw
	.rept 8
	mac.w @r6+,@r7+
	.endr
	END macw

	BEGIN macl
	TOP macl
	.rept 8
	mac.l @r6+,@r7+
	.endr
	END macl

	BEGIN loadw
	TOP loadw
	.rept 8
	mov.w @r6+,r0
	.endr
	END loadw

	BEGIN loadl
	TOP loadl
	.rept 8
	mov.l @r6+,r0
	.endr
	END loadl

	BEGIN storew
	TOP storew
	.set k,0
	.rept 8
	mov.w r0,@(k,r7)
	.set k,k+2
	.endr
	END storew

	BEGIN storel
	TOP storel
	.set k,0
	.rept 8
	mov.l r0,@(k,r7)
	.set k,k+4
	.endr
	END storel

	BEGIN bnt
	TOP bnt
	cmp/eq r0,r0
	.rept 8
	bf .Lnt_end
	.endr
.Lnt_end:
	END bnt

	BEGIN bt
	TOP bt
	.rept 8
	bra 1f
	nop
1:
	.endr
	END bt

	BEGIN btf
	TOP btf
	.rept 8
	bra 1f
	add #1,r0
1:
	.endr
	END btf

	BEGIN call
	mova .Lleaf,r0
	mov r0,r2
	TOP call
	.rept 8
	jsr @r2
	nop
	.endr
	END call
	.align 2
.Lleaf:
	rts
	nop
