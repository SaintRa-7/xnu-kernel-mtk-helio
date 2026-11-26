/*
 * a40 fbtest: the first code of ours on the Galaxy A40. Harmless by design.
 *
 * Samsung's S-Boot loads the boot image's "kernel" as a Linux arm64 Image and enters it at its first
 * byte, at EL1, MMU and data cache off, x0 = the device tree. Our "kernel" is:
 *
 *     [ this stub, padded to CHAIN (4 KB) ][ the real kernel Image, padded to 8 bytes ][ 4 KB for the mover ]
 *
 * The stub
 *   1. paints four bands at the top of the framebuffer S-Boot leaves on (0xEC000000, 1080 x 2340,
 *      4 bytes a pixel, pitch 4320 -- the A40's board.toml; a wrong pitch only slants the bands):
 *        0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF   (what colours appear tells the pixel format)
 *   2. waits about three seconds (the 26 MHz counter of the A40's device tree; CNTFRQ is not trusted)
 *   3. copies a few instructions (the mover) past the end of the real kernel, inside what S-Boot
 *      loaded, and jumps there; the mover copies the real kernel down onto this stub's own address --
 *      where an arm64 Image has to be -- invalidates the instruction cache and enters it with
 *      x0..x3 as S-Boot gave them.
 *
 * Every access is 8-byte aligned: with the MMU off all memory is Device memory, and an unaligned
 * access would fault. Built for any load address (position independent).
 */
#define FB_BASE         0xEC000000
#define FB_PITCH        4320            /* bytes a line */
#define BAND_LINES      200
#define DELAY_TICKS     (26000000 * 3)
#define CHAIN           0x1000          /* where the real Image starts in our "kernel" */

    .section .text
    .global _start
_start:
    /* Linux arm64 Image header (64 bytes). pack.py fills image_size and kernel_len. */
    b       entry                       /* code0 */
    .word   0                           /* code1 */
    .quad   0x80000                     /* text_offset: as the real kernel's */
    .quad   0                           /* image_size (pack.py: the real one's + what we add) */
    .quad   0x0a                        /* flags: little-endian, 4 KB pages, anywhere */
kernel_len:
    .quad   0                           /* res2: the real Image's length in bytes, a multiple of 8 */
    .quad   0x7473657462663034          /* res3: "40fbtest" */
    .quad   0                           /* res4 */
    .ascii  "ARM\x64"                   /* magic */
    .word   0                           /* res5 */

entry:
    mov     x19, x0                     /* S-Boot's arguments, kept for the real kernel */
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    adr     x23, _start                 /* where we were loaded: where the real kernel has to go */

    /* 1. the bands */
    ldr     x0, =FB_BASE
    ldr     x5, =0xFFFF0000FFFF0000
    bl      band
    ldr     x5, =0xFF00FF00FF00FF00
    bl      band
    ldr     x5, =0xFF0000FFFF0000FF
    bl      band
    mov     x5, #-1
    bl      band
    dsb     sy

    /* 2. about three seconds */
    mrs     x1, cntpct_el0
    ldr     x2, =DELAY_TICKS
    add     x1, x1, x2
1:  isb
    mrs     x2, cntpct_el0
    cmp     x2, x1
    b.lo    1b

    /* 3. the mover, to just past the real kernel (inside what was loaded), then there */
    ldr     x24, kernel_len             /* bytes of the real Image */
    add     x25, x23, #CHAIN            /* where it is now */
    add     x26, x25, x24               /* the mover's place: right after it */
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

/* fill BAND_LINES lines from x0 with x5 (two pixels a store); x0 is left at the next line */
band:
    ldr     x6, =(FB_PITCH * BAND_LINES)
    add     x6, x0, x6
3:  str     x5, [x0], #8
    cmp     x0, x6
    b.lo    3b
    ret

    .balign 8
/* copied before it runs: no literal pool, nothing PC-relative outside itself */
mover:
    mov     x1, x25                     /* from: the real Image */
    mov     x2, x23                     /* to: our own start, where it must be */
    add     x3, x25, x24                /* end of the source */
4:  ldr     x4, [x1], #8                /* (upwards: the destination is below the source) */
    str     x4, [x2], #8
    cmp     x1, x3
    b.lo    4b
    dsb     sy
    ic      iallu                       /* what was cached of the stub at that address is gone */
    dsb     sy
    isb
    mov     x0, x19
    mov     x1, x20
    mov     x2, x21
    mov     x3, x22
    br      x23
    .balign 8
mover_end:

    .ltorg
