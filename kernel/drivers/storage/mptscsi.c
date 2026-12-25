/* LSI Logic Fusion-MPT controllers: 53C1030 ("LSI Logic Parallel" in VMware, "LsiLogic" in VirtualBox) and SAS1064/1068 ("LSI Logic SAS").
 * They are spoken to in messages: the first ones through the doorbell register a word at a time, the others by the address of a frame in memory.
 * One command at a time, looked at instead of waited for by interrupt. */
#include "scsi.h"
#include "pci.h"
#include "paging.h"
#include "memory.h"
#include "string.h"
#include "klog.h"
#include "debugmon.h"
#include "scheduler.h"

#define DOORBELL     0x00
#define INT_STATUS   0x30
#define INT_MASK     0x34
#define REQUEST_FIFO 0x40
#define REPLY_FIFO   0x44

#define STATE(d)     ((d) >> 28)
#define READY        1u
#define OPERATIONAL  2u
#define IS_DOORBELL  1u                      /* it has written something into the doorbell */
#define IS_BUSY      (1u << 31)              /* it has not yet read what we wrote there */

#define FN_SCSI_IO     0x00
#define FN_IOC_INIT    0x02
#define FN_IOC_FACTS   0x03
#define FN_PORT_ENABLE 0x06
#define FN_UNIT_RESET  0x40
#define FN_HANDSHAKE   0x42

#define REPLIES      8
#define REPLY_SIZE   128u

typedef struct __attribute__((packed)) {
    uint8_t target, bus, chain, function, cdb_len, sense_len, reserved, flags;
    uint32_t context;
    uint8_t lun[8];
    uint32_t control;
    uint8_t cdb[16];
    uint32_t data_len, sense_addr, sge_flags, sge_addr;
} io_t;

static volatile uint8_t *mmio;
static uint8_t *frame, *sense_buf, *replies;                 /* three parts of a page */
static uint32_t context;
static scsi_hba_t hba;

static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(mmio + o) = v; }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(mmio + o); }

static int wait_for(uint32_t reg, uint32_t mask, uint32_t want, uint32_t ms)
{
    uint64_t since = debugmon_uptime_ms64();
    while ((r32(reg) & mask) != want) {
        if (debugmon_uptime_ms64() - since > ms) return -1;
        asm volatile("pause");
    }
    return 0;
}

/* a message through the doorbell; out gets at most max 16-bit words of the answer */
static int handshake(const void *msg, uint32_t bytes, uint16_t *out, uint32_t max)
{
    const uint32_t *m = msg;
    w32(INT_STATUS, 0);
    w32(DOORBELL, (uint32_t)FN_HANDSHAKE << 24 | (bytes / 4) << 16);
    if (wait_for(INT_STATUS, IS_DOORBELL, IS_DOORBELL, 5000)) return -1;
    w32(INT_STATUS, 0);
    if (wait_for(INT_STATUS, IS_BUSY, 0, 5000)) return -1;
    for (uint32_t i = 0; i < bytes / 4; i++) {
        w32(DOORBELL, m[i]);
        if (wait_for(INT_STATUS, IS_BUSY, 0, 5000)) return -1;
    }
    uint32_t words = 2;                                      /* the length is in the second one */
    for (uint32_t i = 0; i < words; i++) {
        if (wait_for(INT_STATUS, IS_DOORBELL, IS_DOORBELL, 10000)) return -1;
        uint16_t w = (uint16_t)r32(DOORBELL);
        w32(INT_STATUS, 0);
        if (i < max) out[i] = w;
        if (i == 1) words = (w & 0xFFu) * 2 < 2 ? 2 : (w & 0xFFu) * 2;
    }
    wait_for(INT_STATUS, IS_DOORBELL, IS_DOORBELL, 100);
    w32(INT_STATUS, 0);
    return 0;
}

/* gives the frame to the controller and waits for the answer to it: 0 = it went well and there is nothing to say, 1 = reply points at what it says */
static int post(uint32_t ms, const uint8_t **reply)
{
    static uint8_t copy[REPLY_SIZE];
    asm volatile("mfence" ::: "memory");
    w32(REQUEST_FIFO, (uint32_t)V2P(frame));
    uint64_t since = debugmon_uptime_ms64();
    for (;;) {
        uint32_t v = r32(REPLY_FIFO);
        if (v == 0xFFFFFFFFu) {
            uint64_t t = debugmon_uptime_ms64() - since;
            if (t > ms) return -1;
            if (t > 5 && task_current()) task_yield(); else asm volatile("pause");
            continue;
        }
        if (!(v & (1u << 31))) {
            if (v == context) return 0;
            continue;                                        /* the answer to one that was given up */
        }
        uint64_t at = (uint64_t)(v << 1), first = V2P(replies);
        if (at < first || at >= first + REPLIES * REPLY_SIZE) continue;
        memcpy(copy, (const void *)P2V(at), REPLY_SIZE);
        w32(REPLY_FIFO, (uint32_t)at);                       /* the frame is free again */
        uint32_t whose;
        memcpy(&whose, copy + 8, 4);
        if (whose != context) continue;
        *reply = copy;
        return 1;
    }
}

static int command(int target, const uint8_t *cdb, int cdb_len, void *data, uint32_t len, int dir, uint8_t *sense, uint32_t ms)
{
    io_t *q = (io_t *)frame;
    const uint8_t *a;
    memset(q, 0, sizeof(*q));
    memset(sense_buf, 0, 32);
    context = (context + 1) & 0x0FFFFFFFu;
    q->target = (uint8_t)target;
    q->function = FN_SCSI_IO;
    q->cdb_len = (uint8_t)cdb_len;
    q->sense_len = 18;
    q->context = context;
    q->control = dir == SCSI_READ ? 2u << 24 : dir == SCSI_WRITE ? 1u << 24 : 0;
    memcpy(q->cdb, cdb, (size_t)cdb_len);
    q->data_len = len;
    q->sense_addr = (uint32_t)V2P(sense_buf);
    q->sge_flags = (0xD1u | (dir == SCSI_WRITE ? 4u : 0)) << 24 | len;     /* one piece, the last, 32-bit address */
    q->sge_addr = len ? (uint32_t)V2P(data) : 0;
    int r = post(ms, &a);
    if (r <= 0) return r;
    uint32_t ioc = (a[0x0E] | (uint32_t)a[0x0F] << 8) & 0x7FFFu;
    int scsi = a[0x0C], said = a[0x0D];
    if (said & 1) memcpy(sense, sense_buf, 18);
    if (ioc == 0x45 || ioc == 0x40) ioc = 0;                 /* less data than asked for; an error the controller got over */
    if (ioc || (said & 0x0C)) return -1;                     /* nobody there, or it ended without a status */
    return scsi;
}

static int start(void)
{
    if (STATE(r32(DOORBELL)) != READY) {                     /* the BIOS has used it */
        w32(DOORBELL, (uint32_t)FN_UNIT_RESET << 24);
        uint64_t since = debugmon_uptime_ms64();
        while (debugmon_uptime_ms64() - since < 50) asm volatile("pause");
        if (wait_for(DOORBELL, 0xF0000000u, READY << 28, 15000)) return -1;
    }
    w32(INT_MASK, 9);

    uint32_t facts[3] = { (uint32_t)FN_IOC_FACTS << 24, 0, 0 };
    uint16_t f[40];
    memset(f, 0, sizeof(f));
    if (handshake(facts, sizeof(facts), f, 40)) return -1;
    uint32_t devices = f[0x2E / 2] & 0xFF, buses = f[0x2E / 2] >> 8;

    uint8_t init[44];
    memset(init, 0, sizeof(init));
    init[0] = 4;                                             /* a driver of the machine */
    init[3] = FN_IOC_INIT;
    init[5] = (uint8_t)devices;
    init[6] = (uint8_t)(buses ? buses : 1);
    init[0x0C] = REPLY_SIZE;
    init[0x28] = 0x00; init[0x29] = 0x01;                    /* the messages of version 1.0 */
    uint32_t msg[11];
    memcpy(msg, init, sizeof(msg));
    if (handshake(msg, sizeof(msg), f, 40) || (f[0x0E / 2] & 0x7FFF)) return -1;
    if (wait_for(DOORBELL, 0xF0000000u, OPERATIONAL << 28, 15000)) return -1;
    for (uint32_t i = 0; i < REPLIES; i++) w32(REPLY_FIFO, (uint32_t)V2P(replies) + i * REPLY_SIZE);

    const uint8_t *a;
    memset(frame, 0, 12);
    frame[3] = FN_PORT_ENABLE;
    context = 1;
    memcpy(frame + 8, &context, 4);
    if (post(60000, &a) < 0) return -1;                      /* (SAS looks for its disks here) */
    hba.targets = devices && devices < 128 ? (int)devices : 128;
    return 0;
}

const scsi_hba_t *mptscsi_init(void)
{
    pci_device_t p[8];
    int n = 0, i;
    static const uint8_t subclass[] = { 0x00, 0x07, 0x04 };
    for (i = 0; i < 3; i++) {
        int k = pci_find_devices(0x01, subclass[i], p, 8);
        for (n = 0; n < k; n++)
            if (p[n].vendor_id == 0x1000 && (p[n].device_id == 0x0030 || p[n].device_id == 0x0032 ||
                p[n].device_id == 0x0050 || p[n].device_id == 0x0054 || p[n].device_id == 0x0056 || p[n].device_id == 0x0058)) break;
        if (n < k) break;
    }
    if (i == 3) return 0;
    uint64_t base = 0;
    for (int b = 0; b < 6 && !base; b++) {                   /* the first memory of its own (the I/O ports come before) */
        uint32_t low = pci_get_bar(p[n].bus, p[n].device, p[n].func, b);
        if (low & 1) continue;
        base = low & ~15u;
        if ((low & 6) == 4) base |= (uint64_t)pci_get_bar(p[n].bus, p[n].device, p[n].func, ++b) << 32;
    }
    if (!base) return 0;
    uint32_t cmd = pci_read_config(p[n].bus, p[n].device, p[n].func, 4) & 0xFFFFu;
    pci_write_config(p[n].bus, p[n].device, p[n].func, 4, cmd | 0x406u);
    mmio = paging_map_mmio(base, 0x4000);
    uint64_t page = alloc_physical_page();
    if (!mmio || !page) return 0;
    frame = (uint8_t *)P2V(page);
    memset(frame, 0, 4096);
    sense_buf = frame + 256;
    replies = frame + 512;
    hba.command = command;
    hba.own = p[n].device_id == 0x0030 || p[n].device_id == 0x0032 ? 7 : -1;
    hba.name = hba.own == 7 ? "LSI Logic SCSI" : "LSI Logic SAS";
    if (start() != 0) { klog_write("mptscsi: the controller did not start\n"); return 0; }
    if (hba.own == 7 && hba.targets > 16) hba.targets = 16;
    return &hba;
}
