/* SPDX-License-Identifier: GPL-2.0-only
 * Optional GFX100S 2.13 HYB2 helpers. The packer places this flat, relocation-
 * free section after the original stub and checks each redirected instruction.
 */
.syntax unified
.arm
.text

#ifdef QUICK_BOOT
/* r0 = aligned payload + 12, r1 = length in bytes, returns IEEE CRC-32.
 * FFINIT turns the I-cache off before entering RAM. Use it locally for the
 * checksum, restoring SCTLR before returning even on a checksum mismatch.
 * Leave the MMU and D-cache alone throughout, including during NOR and DMA.
 */
quick_crc:
    push    {r4-r10, lr}
    mrc     p15, 0, r10, c1, c0, 0
    mov     r2, #0
    dsb     sy
    mcr     p15, 0, r2, c7, c5, 0
    dsb     sy
    isb
    orr     r2, r10, #0x1000
    mcr     p15, 0, r2, c1, c0, 0
    isb

    /* Four little-endian slicing tables. Their space is reused by the
     * metadata copy only after the checksum has been compared. */
    movw    r4, #0x1000
    movt    r4, #2
    add     r5, r4, #1024
    add     r6, r5, #1024
    add     r7, r6, #1024
    mvn     r2, #0
    lsrs    r3, r1, #2
    beq     2f
1:
    ldr     r8, [r0], #4
    eor     r2, r2, r8
    uxtb    r8, r2
    ubfx    r9, r2, #8, #8
    ubfx    r12, r2, #16, #8
    lsr     r2, r2, #24
    ldr     r8, [r7, r8, lsl #2]
    ldr     r9, [r6, r9, lsl #2]
    ldr     r12, [r5, r12, lsl #2]
    ldr     r2, [r4, r2, lsl #2]
    eor     r8, r8, r9
    eor     r2, r2, r12
    eor     r2, r2, r8
    subs    r3, r3, #1
    bne     1b
2:
    ands    r1, r1, #3
    beq     4f
3:
    ldrb    r3, [r0], #1
    eor     r3, r2, r3
    uxtb    r3, r3
    ldr     r3, [r4, r3, lsl #2]
    eor     r2, r3, r2, lsr #8
    subs    r1, r1, #1
    bne     3b
4:
    mvn     r0, r2
    dsb     sy
    mcr     p15, 0, r10, c1, c0, 0
    isb
    mov     r2, #0
    mcr     p15, 0, r2, c7, c5, 0
    dsb     sy
    isb
    pop     {r4-r10, pc}

/* HYB2 uses word-aligned, disjoint spans. r0 = source, r1 = destination,
 * r2 = bytes. Preserve r4-r11, including the saved kernel entry registers. */
quick_copy:
    lsrs    r3, r2, #5
    beq     2f
    push    {r4-r11}
1:
    ldmia   r0!, {r4-r11}
    stmia   r1!, {r4-r11}
    subs    r3, r3, #1
    bne     1b
    pop     {r4-r11}
2:
    ands    r2, r2, #31
    bxeq    lr
3:
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #4
    bne     3b
    bx      lr

/* r0 = destination, r1 = zero, r2 = bytes. Keep every cold-RAM clear. */
quick_zero:
    lsrs    r3, r2, #5
    beq     2f
    push    {r4-r11}
    mov     r4, #0
    mov     r5, #0
    mov     r6, #0
    mov     r7, #0
    mov     r8, #0
    mov     r9, #0
    mov     r10, #0
    mov     r11, #0
1:
    stmia   r0!, {r4-r11}
    subs    r3, r3, #1
    bne     1b
    pop     {r4-r11}
2:
    ands    r2, r2, #31
    bxeq    lr
3:
    str     r1, [r0], #4
    subs    r2, r2, #4
    bne     3b
    bx      lr
#endif

#ifdef BOOT_TRACE
/* Only Core 0 changes the already-configured green P14.3 output. Preserve
 * the red fault indicator and repeat the displaced instruction at each site.
 * No timer reads or busy waits. */
.macro green state
    movw    r0, #0x1380
    movt    r0, #0xfff4
    movw    r1, #\state
    movt    r1, #8
    str     r1, [r0]
    dsb     sy
.endm
trace_start:
    green   0
    movw    r4, #0
    bx      lr
trace_staged:
    dsb     sy
    green   8
    bx      lr
trace_loaded:
    green   0
    movw    r4, #0x1000
    bx      lr
trace_release:
    green   8
    movw    r5, #0x6fc
    ldr     pc, =0x0002059c
#endif

#ifdef START_MARKS
/* Test twin only. Core 0's cycle counter at seven places, and timer 7 (54 MHz, counts down)
 * at the last three, when stock's loader has started it. The last one puts the counter's
 * controls back and leaves the numbers in twelve unused words of the loader's own notes at
 * 0x1046C. The kernel copies those to 0x84B24. docs/BOOT_SPEED.md. r0 and r1 are free,
 * but stock's loader starts with r0 = 0. */
.macro mark n
    mrc     p15, 0, r0, c9, c13, 0
    adr     r1, marks
    str     r0, [r1, #4 + 4 * \n]
.endm
.macro mark_timer n
    movw    r0, #0xc348
    movt    r0, #0xfff3
    ldr     r0, [r0]
    str     r0, [r1, #32 + 4 * \n]
.endm
marks:                              /* name, 7 cycle counts, 3 timer values, 0, then the old controls */
    .word   0x314d5442, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
/* 0x20004. Repeats movw r4, #0. */
mark_start:
    adr     r1, marks
    mrc     p15, 0, r0, c9, c12, 0
    str     r0, [r1, #48]
    mrc     p15, 0, r0, c9, c12, 1
    str     r0, [r1, #52]
    mov     r0, #0x80000000
    mcr     p15, 0, r0, c9, c12, 1
    mov     r0, #5                  /* count every cycle, from 0 */
    mcr     p15, 0, r0, c9, c12, 0
    isb
    mark    0
    movw    r4, #0
    bx      lr
/* 0x20044, checksum compared. Repeats movw r5, #0x6fc. */
mark_checked:
    mark    1
    movw    r5, #0x6fc
    bx      lr
/* 0x200B8, both slots copied. Repeats dsb sy. */
mark_slots:
    mark    2
    dsb     sy
    bx      lr
/* 0x200C4, rooms copied, on the way to stock's loader. Repeats movw r12, #0x15dc. */
mark_staged:
    mark    3
    mov     r0, #0
    movw    r12, #0x15dc
    ldr     pc, =0x000200c8
/* 0x20418, Core 0 after the NOR load. Repeats movw r4, #0x1000. */
mark_loaded:
    mark    4
    mark_timer 0
    movw    r4, #0x1000
    bx      lr
/* 0x204AC, everything compared, nothing changed yet. Repeats ldr r11, [r4, #0x4c]. */
mark_compared:
    mark    5
    mark_timer 1
    ldr     r11, [r4, #0x4c]
    bx      lr
/* 0x20598, right before the other cores go on. Repeats movw r5, #0x6fc. */
mark_release:
    mark    6
    mark_timer 2
    ldr     r0, [r1, #52]
    tst     r0, #0x80000000
    moveq   r0, #0x80000000
    mcreq   p15, 0, r0, c9, c12, 2
    ldr     r0, [r1, #48]
    bic     r0, r0, #6              /* the reset bits are commands, not state */
    mcr     p15, 0, r0, c9, c12, 0
    /* The first ten of the sixteen notes stay for the loader. Its count is at 0xC20C. */
    movw    r0, #0xc20c
    ldr     r0, [r0]
    cmp     r0, #9
    bhi     2f
    push    {r4-r11}
    movw    r0, #0x04fc
    movt    r0, #1
    ldmia   r1!, {r4-r11}
    stmia   r0!, {r4-r11}
    ldmia   r1, {r4-r7}
    stmia   r0, {r4-r7}
    pop     {r4-r11}
2:
    movw    r5, #0x6fc
    ldr     pc, =0x0002059c
.ltorg
#endif

#ifdef LOADER_ICACHE
/* The boot ROM leaves the I-cache on, FFINIT turns it off before it enters RAM and
 * stock's loader never turns it on again. Run our two Core 0 stages with it, and put the
 * earlier SCTLR back before the NOR load and before the kernel. The MMU, the D-cache
 * and the other cores stay as they are. r0 to r3 are free at all four sites. */
.macro icache_on
    mrc     p15, 0, r0, c1, c0, 0
    adr     r1, icache_was
    str     r0, [r1]
    mov     r1, #0
    dsb     sy
    mcr     p15, 0, r1, c7, c5, 0
    dsb     sy
    isb
    orr     r0, r0, #0x1000
    mcr     p15, 0, r0, c1, c0, 0
    isb
.endm
.macro icache_off
    ldr     r0, icache_was
    dsb     sy
    mcr     p15, 0, r0, c1, c0, 0
    isb
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0
    dsb     sy
    isb
.endm
icache_was:                         /* SCTLR as it was */
    .word   0

/* 0x2000C, first look at the payload. Repeats ldr r5, [r4]. */
icache_stage:
    icache_on
    ldr     r5, [r4]
    bx      lr
/* 0x200C0, after the copies. Repeats mov lr, r11 and goes on behind it. */
icache_staged:
    icache_off
    mov     lr, r11
    ldr     pc, =0x000200c4
/* 0x2041C, Core 0 only. Repeats movt r4, #2. */
icache_verify:
    icache_on
    movt    r4, #2
    bx      lr
/* 0x20584, all of stock's code is in place and clean. The stub's own invalidate
 * follows. Leaves r0 = 0 like the instruction it replaces. */
icache_done:
    icache_off
    bx      lr
.ltorg
#endif

#ifdef ROOM
/* Extra room for mod code, see docs/ROOM.md. Header words +0x50..+0x5c give
 * the copy list (source offset, destination, bytes) and the check list
 * (address, bytes, two word sums).
 *
 * Right after both slots are staged. The payload CRC has already matched.
 * r4 = payload. Repeats the displaced mov r0, #0. */
room_stage:
    push    {r4-r7, lr}
    ldr     r5, [r4, #0x50]
    ldr     r6, [r4, #0x54]
    add     r5, r4, r5
    movw    r7, #0x0624
    movt    r7, #2
1:
    subs    r6, r6, #1
    blo     2f
    ldmia   r5!, {r0, r1, r2}
    add     r0, r4, r0
    blx     r7
    b       1b
2:
    dsb     sy
    mov     r0, #0
    pop     {r4-r7, pc}

/* After the NOR load, the identity checks and the old-word checks, before the
 * first change to stock RAM. r4 = metadata, r5 = patch count. If anything
 * wrote over a room, drop every patch and region and clear the slots and
 * rooms, so that the camera starts as plain stock. Repeats the displaced
 * ldr r7, [r4, #0x48]. */
room_check:
    push    {r6, r8-r10, lr}
    ldr     r12, [r4, #0x58]
    ldr     r7, [r4, #0x5c]
    add     r12, r4, r12
1:
    subs    r7, r7, #1
    blo     5f
    ldmia   r12!, {r0, r1, r8, r9}
    mvn     r2, #0
    mvn     r3, #0
2:
    ldr     r6, [r0], #4
    add     r2, r2, r6
    add     r3, r3, r2
    subs    r1, r1, #4
    bne     2b
    cmp     r2, r8
    cmpeq   r3, r9
    beq     1b
    mov     r5, #0
    str     r5, [r4, #0x10]
    str     r5, [r4, #0x14]
    mov     r0, #0x00e80000
    mov     r1, #0x00080000
    mov     lr, pc
    b       3f
    mov     r0, #0x00f80000
    mov     r1, #0x00080000
    mov     lr, pc
    b       3f
    mov     r0, #0x00da0000
    mov     r1, #0x00080000
    mov     lr, pc
    b       3f
    b       5f
3:
    str     r5, [r0], #4
    subs    r1, r1, #4
    bne     3b
    bx      lr
5:
    ldr     r7, [r4, #0x48]
    pop     {r6, r8-r10, pc}

/* Replaces the last call that cleans the D-cache, for slot B. Clean the rooms
 * to the same point. Every core invalidates its I-cache after this. */
room_clean:
    push    {r4, lr}
    movw    r4, #0x0664
    movt    r4, #2
    blx     r4
    mov     r0, #0x00da0000
    mov     r1, #0x00e20000
    blx     r4
    pop     {r4, pc}
#endif
