#include "debugmon.h"
#include "serial.h"
#include "string.h"
#include "io.h"

/* PIT is programmed for ~100Hz, so each tick is ~10ms. */
#define MS_PER_TICK 10

static volatile uint32_t tick_count = 0;

void debugmon_tick(void)
{
    tick_count++;
}

/* -----------------------------------------------------------------------
 * TSC-based wall clock, used once calibrated.
 *
 * tick_count (above) is driven by IRQ0 through kernel.c's original
 * wiring, but the scheduler later reinstalls its own IDT gate 32
 * handler for task switching, and — because task_yield() re-enters the
 * *same* vector via a software "int $32" — reliably telling a real PIT
 * tick apart from a software self-yield turned out to be fragile across
 * hypervisors (a PIC In-Service-Register check that worked under QEMU
 * did not hold up under VirtualBox). The TSC doesn't have this problem
 * at all: it's a free-running hardware cycle counter untouched by any
 * software interrupt, so once we know its frequency, elapsed wall-clock
 * time is just arithmetic — no interrupt-source ambiguity possible.
 * ----------------------------------------------------------------------- */
static uint64_t tsc_per_ms = 0;
static uint64_t calib_tsc0 = 0;

static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* The PIT's channel 2 counts down once, 30 ms at its fixed 1.193182 MHz, and shows on port 0x61 when it is through; the TSC is read before and after.
 * Nothing is counted in ticks (some hypervisors deliver them late or not at all) or in wraps of a counter (what channel 0 starts from is the
 * firmware's choice, and a machine that is held up for longer than a wrap loses it: both made the clock wrong). Being held up can only make a
 * measurement longer, so the shortest of several is right. */
#define CALIB_MS     30u
#define CALIB_COUNTS (1193182u * CALIB_MS / 1000u)

void debugmon_calibrate_tsc(void)
{
    outb(0x43, 0x34); outb(0x40, 0); outb(0x40, 0);          /* channel 0 from 65536, as a BIOS leaves it: busy_delay_ms() counts on that */
    uint8_t port = inb(0x61);
    uint64_t best = 0;
    for (int i = 0; i < 7; i++) {
        uint64_t flags = irq_save();
        outb(0x61, (uint8_t)((port & ~2u) | 1u));            /* counting, the speaker off */
        outb(0x43, 0xB0);
        outb(0x42, (uint8_t)CALIB_COUNTS);
        uint64_t t0 = rdtsc(), t = 0;
        outb(0x42, (uint8_t)(CALIB_COUNTS >> 8));            /* off it goes */
        uint32_t looks = 0;
        while (!(inb(0x61) & 0x20) && ++looks < 10000000u) {}
        t = rdtsc() - t0;
        irq_restore(flags);
        if (looks > 2 && looks < 10000000u && (!best || t < best)) best = t;
    }
    outb(0x61, port);
    tsc_per_ms = best / CALIB_MS;
    calib_tsc0 = rdtsc();
}

uint64_t debugmon_uptime_ms64(void)
{
    if (tsc_per_ms == 0)
        return (uint64_t)tick_count * MS_PER_TICK; /* pre-calibration fallback */
    return (rdtsc() - calib_tsc0) / tsc_per_ms;
}

uint32_t debugmon_uptime_ms(void)
{
    return (uint32_t)debugmon_uptime_ms64();
}

uint32_t debugmon_get_tsc_per_ms(void)
{
    return (uint32_t)tsc_per_ms;
}

uint32_t debugmon_get_tick_count(void)
{
    return tick_count;
}

static int append_str(char *buf, int pos, int cap, const char *s)
{
    while (*s && pos < cap)
        buf[pos++] = *s++;
    return pos;
}

static int append_uint(char *buf, int pos, int cap, uint32_t value)
{
    char digits[10];
    int n = 0;

    if (value == 0) {
        if (pos < cap) buf[pos++] = '0';
        return pos;
    }

    while (value > 0 && n < (int)sizeof(digits)) {
        digits[n++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (n > 0 && pos < cap)
        buf[pos++] = digits[--n];

    return pos;
}

static const char *detect_level(const char *msg)
{
    if (strstr(msg, "PANIC") || strstr(msg, "panic"))
        return "PANIC";
    if (strstr(msg, "[ERROR]") || strstr(msg, "ERROR"))
        return "ERROR";
    if (strstr(msg, "[WARN]") || strstr(msg, "WARNING"))
        return "WARNING";
    return "INFO";
}

void debugmon_log_line(const char *msg)
{
    char line[256];
    int pos = 0;
    int len = (int)strlen(msg);

    while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r'))
        len--;

    if (len == 0)
        return;

    pos = append_str(line, pos, (int)sizeof(line) - 2, "[");
    pos = append_uint(line, pos, (int)sizeof(line) - 2, debugmon_uptime_ms());
    pos = append_str(line, pos, (int)sizeof(line) - 2, "] [");
    pos = append_str(line, pos, (int)sizeof(line) - 2, detect_level(msg));
    pos = append_str(line, pos, (int)sizeof(line) - 2, "] [KERNEL] ");

    for (int i = 0; i < len && pos < (int)sizeof(line) - 2; i++)
        line[pos++] = msg[i];

    line[pos++] = '\n';
    line[pos] = '\0';

    serial_write(line);
}
