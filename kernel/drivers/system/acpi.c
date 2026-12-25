#include "paging.h"
#include "acpi.h"
#include "string.h"
#include "memory.h"
static acpi_rsdp_t *look_in(uint64_t from, uint64_t len)
{
    for (uint64_t at = (from + 15) & ~15ull; at + 20 <= from + len; at += 16) {
        acpi_rsdp_t *r = (acpi_rsdp_t *)P2V(at);
        if (memcmp(r->signature, ACPI_RSDP_SIGNATURE, 8)) continue;
        uint8_t sum = 0;
        for (int i = 0; i < 20; i++) sum += ((uint8_t *)r)[i];
        if (sum == 0) return r;
    }
    return NULL;
}

/* A BIOS puts it into its own last 128 KB or the first of its data area; UEFI into the memory it keeps for ACPI. */
static acpi_rsdp_t *acpi_find_rsdp(void)
{
    acpi_rsdp_t *r = look_in(ACPI_EBDA_START, ACPI_EBDA_END + 1 - ACPI_EBDA_START);
    uint32_t ebda = (uint32_t)*(uint16_t *)P2V(0x40E) << 4;
    if (!r && ebda >= 0x80000 && ebda < 0xA0000) r = look_in(ebda, 1024);
    uint64_t base, len;
    for (int i = 0; !r && memory_acpi_range(i, &base, &len); i++) r = look_in(base, len);
    return r;
}

static acpi_sdt_t *root;
static int wide;                                             /* the root's entries are 64 bits (XSDT) */

int acpi_init(void)
{
    if (root) return 0;
    acpi_rsdp_t *r = acpi_find_rsdp();
    if (!r) return -1;
    if (r->rsdt_addr) root = (acpi_sdt_t *)P2V(r->rsdt_addr);
    else if (r->revision >= 2 && r->xsdt_addr && r->xsdt_addr < 0x100000000ull) { root = (acpi_sdt_t *)P2V(r->xsdt_addr); wide = 1; }
    return root ? 0 : -1;
}

void *acpi_nth_table(const char *signature, int n)
{
    if (!root || root->length < sizeof(*root) || root->length > 0x10000) return NULL;
    int size = wide ? 8 : 4, entries = (int)(root->length - sizeof(*root)) / size;
    for (int i = 0; i < entries; i++) {
        uint64_t at = 0;
        memcpy(&at, (uint8_t *)root + sizeof(*root) + (size_t)i * (size_t)size, (size_t)size);
        if (!at || at >= 0x100000000ull) continue;           /* (the direct map has all that is below 4 GB) */
        acpi_sdt_t *t = (acpi_sdt_t *)P2V(at);
        if (!memcmp(t->signature, signature, 4) && n-- == 0) return t;
    }
    return NULL;
}

void *acpi_find_table(const char *signature) { return acpi_nth_table(signature, 0); }

uint32_t acpi_get_lapic_addr(void)
{
    acpi_madt_t *madt = (acpi_madt_t *)acpi_find_table("APIC");
    if (!madt) return 0;
    return madt->lapic_addr;
}
