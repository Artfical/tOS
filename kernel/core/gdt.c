#include "gdt.h"
#include "string.h"

/* 0x08 kernel code (64-bit), 0x10 kernel data, 0x23 user code (32-bit, compatibility mode), 0x2B user data, 0x33 user code (64-bit),
 * then the TSS (two entries in long mode) and the three TLS entries, which the scheduler fills in for the thread that runs. */
#define GDT_TSS        8
#define GDT_KCODE32   24        /* 0xC0: kexec leaves long mode through it */

struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_middle;
    uint8_t access;
    uint8_t granularity;
    uint8_t base_high;
} __attribute__((packed));

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static struct gdt_entry gdt_entries[GDT_KCODE32 + 1];
static struct gdt_ptr gdt_ptr;

static void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran)
{
    gdt_entries[num].base_low = base & 0xFFFF;
    gdt_entries[num].base_middle = (base >> 16) & 0xFF;
    gdt_entries[num].base_high = (base >> 24) & 0xFF;
    gdt_entries[num].limit_low = limit & 0xFFFF;
    gdt_entries[num].granularity = (limit >> 16) & 0x0F;
    gdt_entries[num].granularity |= gran & 0xF0;
    gdt_entries[num].access = access;
}

void gdt_set_tss(uint64_t tss_addr, uint32_t size)
{
    gdt_set_gate(GDT_TSS, (uint32_t)tss_addr, size - 1, 0x89, 0x00);
    /* the upper half of the 64-bit base, in the next entry */
    uint32_t *hi = (uint32_t *)&gdt_entries[GDT_TSS + 1];
    hi[0] = (uint32_t)(tss_addr >> 32);
    hi[1] = 0;
    asm volatile("ltr %%ax" : : "a"(GDT_TSS << 3));
}

uint64_t gdt_descriptor(uint32_t base, uint32_t limit, uint8_t access, uint8_t granularity)
{
    return (uint64_t)(limit & 0xFFFF) | (uint64_t)(base & 0xFFFFFF) << 16 | (uint64_t)access << 40 |
           (uint64_t)((limit >> 16 & 0x0F) | (granularity & 0xF0)) << 48 | (uint64_t)(base >> 24) << 56;
}

void gdt_tls_load(const uint64_t desc[GDT_TLS_SLOTS])
{
    memcpy(&gdt_entries[GDT_TLS_FIRST], desc, GDT_TLS_SLOTS * 8);
}

void gdt_init(void)
{
    memset(gdt_entries, 0, sizeof(gdt_entries));
    gdt_ptr.limit = sizeof(gdt_entries) - 1;
    gdt_ptr.base = (uint64_t)&gdt_entries;

    gdt_set_gate(0, 0, 0, 0, 0);
    gdt_set_gate(1, 0, 0xFFFFF, 0x9A, 0xA0);     /* kernel code, 64-bit (L) */
    gdt_set_gate(2, 0, 0xFFFFF, 0x92, 0xC0);     /* kernel data */
    gdt_set_gate(4, 0, 0xFFFFF, 0xFA, 0xC0);     /* user code, 32-bit */
    gdt_set_gate(5, 0, 0xFFFFF, 0xF2, 0xC0);     /* user data */
    gdt_set_gate(6, 0, 0xFFFFF, 0xFA, 0xA0);     /* user code, 64-bit */
    gdt_set_gate(GDT_TSS, 0, 0, 0, 0);
    gdt_set_gate(GDT_TSS + 1, 0, 0, 0, 0);
    gdt_set_gate(GDT_KCODE32, 0, 0xFFFFF, 0x9A, 0xC0);   /* kernel code, 32-bit */

    asm volatile("lgdt %0" : : "m"(gdt_ptr));
    asm volatile(
        "mov %0, %%ds\n"
        "mov %0, %%es\n"
        "mov %0, %%ss\n"
        "xor %%eax, %%eax\n"
        "mov %%ax, %%fs\n"
        "mov %%ax, %%gs\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        :
        : "r"(0x10)
        : "rax", "memory"
    );
}
