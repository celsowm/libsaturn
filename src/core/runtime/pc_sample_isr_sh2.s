/* sat_pc_sample's interrupt handlers (WDT interval timer), one per CPU.
 * Installed at their cache-through alias, they read their sampler through the
 * cache-through pointer sat_pc_sample_state[cpu] holds, so neither the code
 * nor the counts enter a cache.
 *
 * sat_pc_sample_t (include/saturn/pc_sample.h):
 *   0 blocks (cache-through), 4 base, 8 limit, 12 shift, 16 total,
 *   20 outside, 24 period (u16), 26 reload (u16), 28 count,
 *   32 zoom (cache-through), 36 zoom_count, 40 zoom_shift,
 *   44 zoom_block[8] (u16), 60 zoom_hits.
 * On entry the stack holds the interrupted PC, then SR. */

    .section .text.sat_pc_sample_isr,"ax",@progbits
    .align 2
    .global _sat_pc_sample_isr_master
    .type _sat_pc_sample_isr_master,@function
    .global _sat_pc_sample_isr_slave
    .type _sat_pc_sample_isr_slave,@function

_sat_pc_sample_isr_master:
    mov.l r0,@-r15
    mov.l r1,@-r15
    mov.l .Lstates,r1
    bra .Lcommon
    mov.l @r1,r0                /* sampler of CPU 0 */

_sat_pc_sample_isr_slave:
    mov.l r0,@-r15
    mov.l r1,@-r15
    mov.l .Lstates,r1
    bra .Lcommon
    mov.l @(4,r1),r0            /* sampler of CPU 1 */

/* r0 sampler; the stack: r1, r0, PC, SR. */
.Lcommon:
    mov.l r2,@-r15
    mov.l r3,@-r15
    mov.l r4,@-r15
    mov.l r5,@-r15
    mov r0,r3
    mov.l @(24,r15),r1          /* the interrupted PC */
    mov.l @(16,r3),r2
    add #1,r2
    mov.l r2,@(16,r3)           /* total */
    mov.l @(4,r3),r2
    sub r2,r1                   /* offset from base */
    mov.l @(8,r3),r2
    cmp/hs r2,r1                /* offset >= limit, unsigned: outside */
    bt .Loutside
    mov r1,r4                   /* the offset, for the zoom */
    mov.l @(12,r3),r2           /* shift, at least 1 */
.Lshift:
    dt r2
    bf/s .Lshift
    shlr r1
    mov r1,r5                   /* the block */
    mov.l @(36,r3),r2           /* zoom_count: while zooming, only fine blocks count */
    tst r2,r2
    bf .Lzoom
    add r1,r1                   /* the block's count is a u16 */
    mov.l @r3,r2
    add r2,r1
    mov.w @r1,r2
    extu.w r2,r2
    add #1,r2
    mov r2,r0
    shlr16 r0
    tst r0,r0
    bf .Lrearm                  /* at 0xFFFF it stays there */
    bra .Lrearm
    mov.w r2,@r1

/* The zoom (r2 = zoom_count): is the block one of zoom_block[0, zoom_count)? */
.Lzoom:
    mov r3,r1
    add #44,r1                  /* zoom_block */
.Lfind:
    mov.w @r1+,r0
    extu.w r0,r0
    cmp/eq r5,r0
    bt .Lfound
    dt r2
    bf .Lfind
    bra .Lrearm
    nop

/* r1 is two bytes past the match: k = (r1 - r3 - 46) / 2. The fine index is
 * (k << d) + ((offset >> zoom_shift) & ((1 << d) - 1)), d = shift - zoom_shift,
 * which sat_pc_sample_zoom keeps at least 1. */
.Lfound:
    sub r3,r1
    add #-46,r1
    shlr r1                     /* k */
    mov.l @(40,r3),r2           /* zoom_shift, at least 1 */
.Lfine:
    dt r2
    bf/s .Lfine
    shlr r4                     /* offset >> zoom_shift */
    mov.l @(12,r3),r2
    mov.l @(40,r3),r0
    sub r0,r2                   /* d */
    mov #1,r5
.Lbits:
    shll r5
    dt r2
    bf/s .Lbits
    shll r1                     /* k << d */
    add #-1,r5
    and r5,r4
    add r4,r1                   /* the fine index */
    add r1,r1                   /* a u16 */
    mov.l @(32,r3),r2           /* zoom */
    add r2,r1
    mov.w @r1,r2
    extu.w r2,r2
    add #1,r2
    mov r2,r0
    shlr16 r0
    tst r0,r0
    bf .Lzoomed                 /* at 0xFFFF it stays there */
    mov.w r2,@r1
.Lzoomed:
    mov.l @(60,r3),r2
    add #1,r2
    bra .Lrearm
    mov.l r2,@(60,r3)           /* zoom_hits */

.Loutside:
    mov.l @(20,r3),r2
    add #1,r2
    mov.l r2,@(20,r3)

/* WTCNT = 256 - period, then OVF cleared: read WTCSR, write it back with OVF 0
 * (word writes with their keys, 0x5A and 0xA5). */
.Lrearm:
    mov.l .Lwdt,r1
    mov.w @(26,r3),r0           /* 0x5A00 | (256 - period) */
    mov.w r0,@r1                /* WTCNT */
    mov.b @r1,r0                /* WTCSR, OVF read as 1 */
    and #0x7F,r0
    extu.b r0,r0
    mov.w .Lwtcsr_key,r2
    or r2,r0
    mov.w r0,@r1                /* WTCSR with OVF 0 */
    mov.l @r15+,r5
    mov.l @r15+,r4
    mov.l @r15+,r3
    mov.l @r15+,r2
    mov.l @r15+,r1
    mov.l @r15+,r0
    rte
    nop

    .align 2
.Lwtcsr_key: .word 0xA500
    .align 4
.Lstates: .long _sat_pc_sample_state + 0x20000000
.Lwdt:    .long 0xFFFFFE80
