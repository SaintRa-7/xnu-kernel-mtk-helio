/*
 * The Galaxy A40's microSD card, read only: /dev/sdcard0 (block), /dev/rsdcard0 (character).
 * See bsd/dev/a40_sdcard.c.
 */
#ifndef _SYS_A40_SDCARD_H_
#define _SYS_A40_SDCARD_H_

#include <stdbool.h>
#include <sys/types.h>

void a40_sdcard_init(void);
bool a40_sdcard_dev(dev_t dev);         /* one of its devices */

#endif /* _SYS_A40_SDCARD_H_ */
