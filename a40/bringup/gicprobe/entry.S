/*
 * gicprobe entry: as fbtest's stub (../fbtest/stub.S), with the probe in C in between.
 * S-Boot enters at the first byte: MMU and data cache off, x0 = the device tree. Our "kernel" is
 *
 *     [ this code + probe.c, padded to CHAIN (16 KB) ][ the real Image ][ 16 KB: mover + stack ]
 *
 * 1. probe_main() (probe.c) runs on a stack at the very end of what S-Boot loaded
 * 2. the mover goes right after the real Image, the real Image is copied down onto our address and
 *    entered with x0..x3 as S-Boot gave them
 * x19..x23 are callee-saved: probe_main() leaves them alone.
 */
#define CHAIN           0x4000          /* where the real Image starts in our "kernel" (pack.py reads it from res4) */

    .section .text.entry, "ax"
    .global _start
_start:
    b       entry                       /* code0 */
    .word   0                           /* code1 */
    .quad   0x80000                     /* text_offset */
    .quad   0                           /* image_size (pack.py) */
    .quad   0x0a                        /* flags: little-endian, 4 KB pages, anywhere */
kernel_len:
    .quad   0                           /* res2: the real Image's length (pack.py) */
    .quad   0x7473657462663034          /* res3: "40fbtest", what pack.py looks for */
    .quad   CHAIN                       /* res4: CHAIN, and the room after the real Image (pack.py) */
    .ascii  "ARM\x64"
    .word   0

entry:
    mov     x19, x0
    mov     x20, x1
    mov     x21, x2
    mov     x22, x3
    adr     x23, _start
    ldr     x24, kernel_len
    add     x25, x23, #CHAIN            /* the real Image, now */
    add     x26, x25, x24               /* right after it: the mover's place ... */
    add     x1, x26, #CHAIN             /* ... and the end of what was loaded: the stack's top */
    and     x1, x1, #~15
    mov     sp, x1

    bl      probe_main

    /* the mover, to its place, then there (as fbtest) */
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

    .balign 8
mover:
    mov     x1, x25
    mov     x2, x23
    add     x3, x25, x24
4:  ldr     x4, [x1], #8
    str     x4, [x2], #8
    cmp     x1, x3
    b.lo    4b
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    mov     x0, x19
    mov     x1, x20
    mov     x2, x21
    mov     x3, x22
    br      x23
    .balign 8
mover_end:
