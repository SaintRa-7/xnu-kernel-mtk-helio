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
    mov     sp, x1

    /* sboot_main(dtb, our address, Android's Image, its length, the room) */
    mov     x0, x19
    mov     x1, x23
    mov     x2, x25
    mov     x3, x24
    mov     x4, x26
    bl      sboot_main

    /* Android: the mover to its place, then there */
    adr     x1, mover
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
    msr     sctlr_el1, x2
    isb
    ic      iallu
    dsb     sy
    isb
    br      x16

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
