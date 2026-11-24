/* sboot's layout, shared by entry.S, sboot.c and (as numbers) pack.py. */
#ifndef SBOOT_LAYOUT_H
#define SBOOT_LAYOUT_H

#define SBOOT_MAGIC         0x7473657462663034  /* "40fbtest" in res3: pack.py's check (fbtest's format) */
#define SBOOT_CHAIN         0x8000              /* our code (32 KB at most), then Android's Image ... */
                                                /* ... and as much room after it: mover, log, stack */
#define SBOOT_ROOM_MOVER    0x0000              /* offsets in the room after Android's Image */
#define SBOOT_ROOM_LOG      0x0100              /* the log: SBOOT_LOG_SIZE bytes, "SBOOTLOG" first */
#define SBOOT_LOG_SIZE      0x4000
                                                /* the stack: the rest, down from the room's end */
#endif
