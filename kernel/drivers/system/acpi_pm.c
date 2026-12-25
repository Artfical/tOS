#include "acpi_pm.h"
#include "acpi.h"
#include "blockdev.h"
#include "debugmon.h"
#include "io.h"
#include "klog.h"
#include "paging.h"
#include "string.h"

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* What the firmware's program for the machine (AML) says about state S5, "off": Name (_S5_, Package () { type for PM1a, type for PM1b, ... }) */
static int s5_types(const uint8_t *t, uint32_t *a, uint32_t *b)
{
    uint32_t len = rd32(t + 4);
    for (uint32_t i = 37; i + 16 < len && len < 0x1000000; i++) {
        if (memcmp(t + i, "_S5_", 4) || !(t[i - 1] == 8 || (t[i - 1] == '\\' && t[i - 2] == 8))) continue;
        const uint8_t *p = t + i + 4;
        if (*p++ != 0x12) continue;                          /* a package: its length in 1 to 4 bytes, then how many there are */
        p += (*p >> 6) + 1;
        if (*p++ < 1) continue;
        if (*p == 0x0A) p++;
        *a = *p++ & 7;
        if (*p == 0x0A) p++;
        *b = *p & 7;
        return 0;
    }
    return -1;
}

/* Turns the computer off. Comes back only if it could not. */
void acpi_poweroff(void)
{
    for (int i = 0; i < blockdev_count(); i++) { blockdev_t *d = blockdev_get(i); if (d) blockdev_flush(d); }
    if (acpi_init() != 0) { klog_write("acpi: no tables found\n"); return; }
    const uint8_t *f = acpi_find_table("FACP");
    if (!f || rd32(f + 4) < 72) return;
    uint32_t dsdt = rd32(f + 40), smi = rd32(f + 48), pm1a = rd32(f + 64), pm1b = rd32(f + 68), a = 0, b = 0;
    if (!pm1a || pm1a > 0xFFFF) { klog_write("acpi: no register to turn off with\n"); return; }
    int found = dsdt && !memcmp(P2V(dsdt), "DSDT", 4) && s5_types(P2V(dsdt), &a, &b) == 0;
    const uint8_t *s;
    for (int i = 0; !found && (s = acpi_nth_table("SSDT", i)); i++) found = s5_types(s, &a, &b) == 0;
    if (!found) { klog_write("acpi: the firmware does not say how to turn off\n"); return; }
    if (!(inw((uint16_t)pm1a) & 1) && smi && f[52]) {        /* the firmware still has these registers: asked for them */
        outb((uint16_t)smi, f[52]);
        uint64_t t = debugmon_uptime_ms64();
        while (!(inw((uint16_t)pm1a) & 1) && debugmon_uptime_ms64() - t < 3000) asm volatile("pause");
    }
    outw((uint16_t)pm1a, (uint16_t)((inw((uint16_t)pm1a) & ~0x3C00u) | a << 10 | 1u << 13));
    if (pm1b && pm1b <= 0xFFFF) outw((uint16_t)pm1b, (uint16_t)((inw((uint16_t)pm1b) & ~0x3C00u) | b << 10 | 1u << 13));
    uint64_t t = debugmon_uptime_ms64();
    while (debugmon_uptime_ms64() - t < 2000) asm volatile("pause");
    klog_write("acpi: the computer did not turn off\n");
}
