/*
 * sboot: what Samsung's S-Boot starts in place of a kernel (Exynos phones; the first is the Galaxy A40).
 *
 * S-Boot loads the boot image's "kernel" as a raw Linux arm64 Image (no gzip) somewhere in DRAM and
 * enters its first byte at EL1, MMU and data cache off, x0 = its device tree. Ours is
 *
 *     [ this code, padded to CHAIN ][ Android's own Image ][ ROOM: the mover, the log, the stack ]
 *
 * (pack.py makes it from the phone's own boot image). The C part (sboot.c) runs on a stack at the very
 * end of what was loaded; when it returns, Android's Image is copied down onto our own address --
 * where an arm64 Image has to be -- and entered with x0..x3 as S-Boot gave them. This hand-over is the
 * one proven on the A40 by a40-hackios/fbtest (2026-11-24).
 *
 * All of it is position independent: S-Boot chooses the address.
 */
#include "sboot_layout.h"

    .section .text.entry, "ax"
    .global _start
_start:
    /* Linux arm64 Image header (64 bytes); pack.py fills image_size and the Image's length */
    b       entry                       /* code0 */
    .word   0                           /* code1 */
    .quad   0x80000                     /* text_offset: as Android's kernel */
    .quad   0                           /* image_size (pack.py) */
    .quad   0x0a                        /* flags: little-endian, 4 KB pages, anywhere */
kernel_len:
    .quad   0                           /* res2: Android's Image's length, a multiple of 8 (pack.py) */
    .quad   SBOOT_MAGIC                 /* res3: "40fbtest", what pack.py checks */
    .quad   SBOOT_CHAIN                 /* res4: where Android's Image starts, and the room after it */
    .ascii  "ARM\x64"
    .word   0

entry:
    mov     x19, x0                     /* S-Boot's arguments, for Android's kernel */
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    adr     x23, _start                 /* our address: where Android's Image has to go */
    ldr     x24, kernel_len
    add     x25, x23, #SBOOT_CHAIN      /* Android's Image, now */
    add     x26, x25, x24               /* the room after it: the mover's place first */
    add     x1, x26, #SBOOT_CHAIN       /* the end of what was loaded: the stack's top */
    and     x1, x1, #~15
    msr     spsel, #1                   /* (an exception to EL1 then finds this same stack) */
    mov     sp, x1

    /*
     * While sboot runs (at EL1, the A40's case): SCTLR_EL1.A on -- a misaligned access faults, as it
     * does on the phone anyway with the MMU off, and now in QEMU too, which let the A40's first one
     * through (2026-11-25) -- and VBAR_EL1 at our own vectors, which say where it happened. Both are
     * put back (x27, x28) before Android; XNU sets its own.
     */
    mrs     x27, sctlr_el1
    mrs     x28, vbar_el1
    mrs     x1, CurrentEL
    cmp     x1, #(1 << 2)
    b.ne    3f
    adr     x1, vectors
    msr     vbar_el1, x1
    orr     x1, x27, #0x2               /* A */
    msr     sctlr_el1, x1
    isb
3:

    /* sboot_main(dtb, our address, Android's Image, its length, the room) */
    mov     x0, x19
    mov     x1, x23
    mov     x2, x25
    mov     x3, x24
    mov     x4, x26
    bl      sboot_main

    /* Android: S-Boot's settings back, the mover to its place, then there */
    mrs     x1, CurrentEL
    cmp     x1, #(1 << 2)
    b.ne    5f
    msr     sctlr_el1, x27
    msr     vbar_el1, x28
    isb
5:  adr     x1, mover
    adr     x2, mover_end
    mov     x3, x26
2:  ldr     x4, [x1], #8
    str     x4, [x3], #8
    cmp     x1, x2
    b.lo    2b
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    br      x26

/*
 * jump_to_kernel(entry_pa, boot_args_pa): XNU, as mtkloader's start.S enters it -- interrupts masked,
 * MMU and caches off (S-Boot left them off), the I-cache invalidated, x0 = boot_args. From EL2 (not
 * the A40's case: S-Boot enters at EL1) by an exception return to EL1h.
 */
    .global jump_to_kernel
jump_to_kernel:
    msr     daifset, #0xf
    mov     x16, x0
    mov     x0, x1
    mrs     x2, CurrentEL
    lsr     x2, x2, #2
    cmp     x2, #2
    b.ne    1f
    mov     x2, #(1 << 31)              /* HCR_EL2.RW: EL1 is AArch64 */
    msr     hcr_el2, x2
    mov     x2, #0x3c5                  /* EL1h, DAIF masked */
    msr     spsr_el2, x2
    msr     elr_el2, x16
    eret
1:  mrs     x2, sctlr_el1
    bic     x2, x2, #0x1                /* M: MMU off */
    bic     x2, x2, #0x4                /* C: data cache off */
    bic     x2, x2, #0x1000             /* I: instruction cache off */
    bic     x2, x2, #0x2                /* A: as it was before sboot turned it on */
    msr     sctlr_el1, x2
    isb
    ic      iallu
    dsb     sy
    isb
    br      x16

/*
 * sboot's exception vectors: whatever the exception, sboot_fault(ESR, FAR, ELR, which vector, our
 * address) shows it in red and lets the watchdog reset the phone. It never returns. (2 KB aligned
 * within the binary: S-Boot has loaded it at 4 KB-aligned addresses each time.)
 */
    .balign 2048
vectors:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    .balign 128
    mov     x3, #\n
    b       fault
    .endr
fault:
    msr     daifset, #0xf
    mrs     x0, esr_el1
    mrs     x1, far_el1
    mrs     x2, elr_el1
    adr     x4, _start
    ldr     x5, kernel_len
    add     x5, x5, x4
    add     x5, x5, #SBOOT_CHAIN        /* the room: where the RAM log is */
    mov     x6, sp
    sub     x6, x6, #1024               /* below whatever the fault left on the stack */
    and     x6, x6, #~15
    mov     sp, x6
    bl      sboot_fault
6:  wfe
    b       6b

    .balign 8
/* copied before it runs: nothing PC-relative outside itself */
mover:
    mov     x1, x25
    mov     x2, x23
    add     x3, x25, x24
4:  ldr     x4, [x1], #8                /* upwards: the destination is below the source */
    str     x4, [x2], #8
    cmp     x1, x3
    b.lo    4b
    dsb     sy
    ic      iallu                       /* what was cached of us at that address is gone */
    dsb     sy
    isb
    mov     x0, x19
    mov     x1, x20
    mov     x2, x21
    mov     x3, x22
    br      x23
    .balign 8
mover_end:
