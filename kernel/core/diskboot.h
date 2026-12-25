#ifndef DISKBOOT_H
#define DISKBOOT_H

#include <stdint.h>

/* the startup disk starts tOS with a BIOS or UEFI without the disc: diskboot.c, kernel/boot/diskboot.s */
int diskboot_build(void);       /* the build it starts by itself; 0 = none yet, -1 = its first block is somebody else's */
int diskboot_set(unsigned build, const char *kernel, const uint8_t *k, uint32_t klen, const char *initrd, const uint8_t *in, uint32_t ilen);

#endif
