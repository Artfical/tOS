#ifndef GDT_H
#define GDT_H

#include <stdint.h>

#define GDT_KERNEL_CS 0x08
#define GDT_KERNEL_DS 0x10
/* the user's as Linux has them: programs know them (Wine jumps to its 32-bit code through 0x23) */
#define GDT_USER32_CS 0x23
#define GDT_USER_DS   0x2B
#define GDT_USER64_CS 0x33
#define GDT_TLS_FIRST 12        /* set_thread_area: three segments of the running thread's own */
#define GDT_TLS_SLOTS 3
#define GDT_KERNEL_CS32 0xC0

void gdt_init(void);
void gdt_set_tss(uint64_t tss_addr, uint32_t size);
uint64_t gdt_descriptor(uint32_t base, uint32_t limit, uint8_t access, uint8_t granularity);
void gdt_tls_load(const uint64_t desc[GDT_TLS_SLOTS]);      /* the thread that runs now */

#endif
