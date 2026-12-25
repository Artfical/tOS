#include "ata.h"
#include "blockdev.h"
#include "io.h"
#include "string.h"
#include "terminal.h"
#include "serial.h"
#include "scheduler.h"
#include "debugmon.h"
#include "memory.h"
#include "paging.h"
#include "pci.h"
ata_device_t ata_devices[ATA_MAX_DEVICES];
int ata_device_count = 0;

#define ATA_LBA28_LIMIT 0x10000000ULL
#define ATA_MAX_PER_CMD 256
#define ATA_FLUSH_EVERY 4096

static void ata_delay400(ata_device_t *dev)
{
    for (int i = 0; i < 4; i++) inb(dev->ctrl_base);
}

#define ATA_WAIT_MS 30000          /* a disk that is busy (or whose host is: a flush there may take many seconds) is not a broken one */

/* one look at the clock while the disk is busy; other programs run meanwhile, once it takes longer than a moment. 0 = the time is over */
static int ata_patience(uint64_t since, uint32_t ms)
{
    uint64_t t = debugmon_uptime_ms64() - since;
    if (t > ms) return 0;
    if (t > 5 && task_current()) task_yield();
    return 1;
}

static int ata_wait(ata_device_t *dev, uint32_t ms)
{
    uint64_t since = debugmon_uptime_ms64();
    do {
        for (int i = 0; i < 200; i++) if (!(inb(dev->io_base + ATA_REG_STATUS) & ATA_STATUS_BSY)) return 0;
    } while (ata_patience(since, ms));
    serial_write("ata_wait: TIMEOUT\n");
    return -1;
}

/* Waits for BSY to clear; fails on ERR/DF. With need_drq, also waits for DRQ. */
static int ata_poll(ata_device_t *dev, int need_drq)
{
    ata_delay400(dev);
    uint64_t since = debugmon_uptime_ms64();
    do {
        for (int i = 0; i < 200; i++) {
            uint8_t s = inb(dev->io_base + ATA_REG_STATUS);
            if (s & ATA_STATUS_BSY) continue;
            if (s & (ATA_STATUS_ERR | ATA_STATUS_DF)) return -1;
            if (!need_drq || (s & ATA_STATUS_DRQ)) return 0;
        }
    } while (ata_patience(since, ATA_WAIT_MS));
    return -1;
}

/* A sector in one string instruction: under a hypervisor every separate in/out of a word is an
 * exit to the emulator (20 MB of an update took minutes), while rep insw/outsw is handled a page
 * at a time; on real hardware it is the usual way too. */
static inline void pio_in_sector(uint16_t port, uint16_t *buf)
{
    void *d = buf; uint32_t c = 256;
    __asm__ volatile ("cld; rep insw" : "+D"(d), "+c"(c) : "d"(port) : "memory");
}

static inline void pio_out_sector(uint16_t port, const uint16_t *buf)
{
    const void *src = buf; uint32_t c = 256;
    __asm__ volatile ("cld; rep outsw" : "+S"(src), "+c"(c) : "d"(port) : "memory");
}

static void ata_hex(char *b, int *n, uint64_t v, int digits)
{
    const char *hex = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) b[(*n)++] = hex[(v >> (i * 4)) & 0xF];
}

static void ata_report(const char *what, ata_device_t *dev, uint64_t lba, uint32_t count)
{
    char b[96]; int n = 0;
    while (*what && n < 20) b[n++] = *what++;
    const char *p = " ERR status=";
    while (*p) b[n++] = *p++;
    ata_hex(b, &n, inb(dev->io_base + ATA_REG_STATUS), 2);
    p = " error=";
    while (*p) b[n++] = *p++;
    ata_hex(b, &n, inb(dev->io_base + ATA_REG_ERROR), 2);
    p = " lba=";
    while (*p) b[n++] = *p++;
    ata_hex(b, &n, lba, 10);
    p = " count=";
    while (*p) b[n++] = *p++;
    ata_hex(b, &n, count, 4);
    b[n++] = '\n'; b[n] = 0;
    serial_write(b);
}

/* ---- DMA: the controller (PCI class 01:01) carries the data itself, up to 64 KB for a command. One piece of memory of its own is used for all of
 * it: a caller's buffer may lie anywhere. */
#define DMA_BYTES   65536u
#define DMA_SECTORS (DMA_BYTES / 512u)
static uint16_t bm_base;
static uint8_t *dma_room;                    /* 64 KB, not across a 64 KB border */
static uint32_t *dma_list;                   /* its one entry: address, size (0 = 64 KB) and end mark */

static void dma_find(void)
{
    pci_device_t p[4];
    int n = pci_find_devices(0x01, 0x01, p, 4);
    for (int i = 0; i < n && i < 4 && !bm_base; i++) {
        if (!(p[i].prog_if & 0x80) || (p[i].prog_if & 0x05)) continue;       /* a bus master, on the ports of old (0x1F0, 0x170) */
        uint32_t bar = pci_get_bar(p[i].bus, p[i].device, p[i].func, 4);
        if (!(bar & 1) || !(bar & 0xFFF0u)) continue;
        uint8_t *m = malloc(2 * DMA_BYTES + 64);
        if (!m) return;
        uint64_t at = (V2P(m) + DMA_BYTES - 1) & ~(uint64_t)(DMA_BYTES - 1);
        if (at + DMA_BYTES > 0x100000000ull) { free(m); return; }
        dma_room = (uint8_t *)P2V(at);
        /* the list lies before or behind it, whichever has the room */
        uint64_t list = at - V2P(m) >= 16 ? (V2P(m) + 7) & ~7ull : (at + DMA_BYTES + 7) & ~7ull;
        dma_list = (uint32_t *)P2V(list);
        uint32_t cmd = pci_read_config(p[i].bus, p[i].device, p[i].func, 4) & 0xFFFFu;
        pci_write_config(p[i].bus, p[i].device, p[i].func, 4, cmd | 5u);
        bm_base = (uint16_t)(bar & 0xFFF0u);
    }
}

int ata_identify(ata_device_t *dev, int is_slave)
{
    outb(dev->io_base + ATA_REG_DRIVE, is_slave ? 0xB0 : 0xA0);
    outb(dev->io_base + ATA_REG_SECTORS, 0);
    outb(dev->io_base + ATA_REG_LBA_LOW, 0);
    outb(dev->io_base + ATA_REG_LBA_MID, 0);
    outb(dev->io_base + ATA_REG_LBA_HIGH, 0);
    outb(dev->io_base + ATA_REG_CMD, ATA_CMD_IDENTIFY);
    if (inb(dev->io_base + ATA_REG_STATUS) == 0) return -1;
    if (ata_wait(dev, 5000)) return -1;
    uint16_t buf[256];
    memset(buf, 0, sizeof(buf));
    for (int i = 0; i < 256; i++)
        buf[i] = inw(dev->io_base + ATA_REG_DATA);
    if (buf[0] == 0 || buf[0] == 0xFFFF) return -1;
    dev->present = 1;
    dev->slave = is_slave ? 1 : 0;
    memcpy(&dev->sectors_28, &buf[60], 4);
    dev->lba48 = (buf[83] & 0x400) ? 1 : 0;
    if (dev->lba48) memcpy(&dev->sectors_48, &buf[100], 8);
    for (int i = 0; i < 40; i += 2) {
        dev->model[i] = buf[27 + i / 2] >> 8;
        dev->model[i + 1] = buf[27 + i / 2] & 0xFF;
    }
    dev->model[40] = 0;
    dev->bm = 0;
    if (bm_base && (buf[49] & 0x100) && ((buf[53] & 4 ? buf[88] & 0x7F00 : 0) || (buf[63] & 0x0700)))      /* it can, and the firmware has chosen a mode */
        dev->bm = (uint16_t)(bm_base + (dev->io_base == ATA_SECONDARY_IO ? 8 : 0));
    return 0;
}

int ata_init(void)
{
    int bases[2] = { ATA_PRIMARY_IO, ATA_SECONDARY_IO };
    int ctrls[2] = { ATA_PRIMARY_CTRL, ATA_SECONDARY_CTRL };
    ata_device_count = 0;
    if (!bm_base) dma_find();

    for (int bus = 0; bus < 2 && ata_device_count < ATA_MAX_DEVICES; bus++) {
        for (int slave = 0; slave < 2 && ata_device_count < ATA_MAX_DEVICES; slave++) {
            uint16_t io = bases[bus];
            outb(io + ATA_REG_DRIVE, slave ? 0xB0 : 0xA0);
            io_wait();
            uint8_t st = inb(io + ATA_REG_STATUS);
            if (st == 0 || st == 0xFF) continue;

            ata_device_t *dev = &ata_devices[ata_device_count];
            dev->io_base = io;
            dev->ctrl_base = ctrls[bus];
            dev->present = 0;
            dev->slave = slave;

            if (ata_identify(dev, slave) == 0) {
                outb(dev->ctrl_base, 0x02); /* nIEN: polled PIO only, no IRQ14/15 */
                ata_device_count++;
            }
        }
    }
    return ata_device_count;
}

static uint64_t ata_capacity(ata_device_t *dev)
{
    return dev->lba48 ? dev->sectors_48 : (uint64_t)(uint32_t)dev->sectors_28;
}

/* Issues one READ/WRITE command for 1..256 sectors and leaves the device at
 * the first DRQ-ready sector. Chooses LBA28 or LBA48 by address range. */
static int ata_issue(ata_device_t *dev, uint64_t lba, uint32_t count, int write, int dma)
{
    int ext = dev->lba48 && (lba + count > ATA_LBA28_LIMIT);
    if (!ext && lba + count > ATA_LBA28_LIMIT) return -1;

    if (ata_wait(dev, ATA_WAIT_MS)) return -1;
    outb(dev->io_base + ATA_REG_DRIVE, 0xE0 | (dev->slave ? 0x10 : 0) | (ext ? 0 : (uint8_t)((lba >> 24) & 0x0F)));
    ata_delay400(dev);
    if (ata_wait(dev, ATA_WAIT_MS)) return -1;

    if (ext) {
        outb(dev->io_base + ATA_REG_SECTORS, (uint8_t)(count >> 8));
        outb(dev->io_base + ATA_REG_LBA_LOW, (uint8_t)(lba >> 24));
        outb(dev->io_base + ATA_REG_LBA_MID, (uint8_t)(lba >> 32));
        outb(dev->io_base + ATA_REG_LBA_HIGH, (uint8_t)(lba >> 40));
    }
    outb(dev->io_base + ATA_REG_SECTORS, (uint8_t)count); /* 256 encodes as 0 */
    outb(dev->io_base + ATA_REG_LBA_LOW, (uint8_t)lba);
    outb(dev->io_base + ATA_REG_LBA_MID, (uint8_t)(lba >> 8));
    outb(dev->io_base + ATA_REG_LBA_HIGH, (uint8_t)(lba >> 16));
    uint8_t cmd = write ? (ext ? ATA_CMD_WRITE_PIO_EXT : ATA_CMD_WRITE_PIO)
                        : (ext ? ATA_CMD_READ_PIO_EXT : ATA_CMD_READ_PIO);
    if (dma) cmd = write ? (ext ? ATA_CMD_WRITE_DMA_EXT : ATA_CMD_WRITE_DMA) : (ext ? ATA_CMD_READ_DMA_EXT : ATA_CMD_READ_DMA);
    outb(dev->io_base + ATA_REG_CMD, cmd);
    return ext;
}

/* One command of up to DMA_SECTORS, between the disk and dma_room. After an error the channel is reset and this disk goes on without DMA. */
static int dma_transfer(ata_device_t *dev, uint64_t lba, uint32_t count, int write)
{
    uint16_t bm = dev->bm;
    uint8_t dir = write ? 0 : 8;
    dma_list[0] = (uint32_t)V2P(dma_room);
    dma_list[1] = (count * 512u & 0xFFFFu) | 1u << 31;
    asm volatile("mfence" ::: "memory");
    outb(bm, dir);
    outb(bm + 2, (uint8_t)((inb(bm + 2) & 0x60) | 6));       /* its error and interrupt marks are cleared by writing them */
    outl(bm + 4, (uint32_t)V2P(dma_list));
    int ok = 0;
    if (ata_issue(dev, lba, count, write, 1) >= 0) {
        outb(bm, dir | 1);
        ata_delay400(dev);
        uint64_t since = debugmon_uptime_ms64();
        do {
            for (int i = 0; i < 50 && !ok; i++) {
                uint8_t s = inb(dev->ctrl_base), b = inb(bm + 2);
                if (b & 2) { ok = -1; break; }
                if (s & (ATA_STATUS_BSY | ATA_STATUS_DRQ)) continue;
                if (s & (ATA_STATUS_ERR | ATA_STATUS_DF)) ok = -1;
                else if (!(b & 1)) ok = 1;                   /* the disk is ready and the controller has brought all of it to its place */
            }
        } while (!ok && ata_patience(since, ATA_WAIT_MS));
    }
    outb(bm, dir);
    inb(dev->io_base + ATA_REG_STATUS);
    asm volatile("" ::: "memory");
    if (ok == 1) return 0;
    ata_report(write ? "ata_dma_write" : "ata_dma_read", dev, lba, count);
    for (int i = 0; i < ata_device_count; i++) if (ata_devices[i].bm == bm) ata_devices[i].bm = 0;
    outb(dev->ctrl_base, 0x06);
    ata_delay400(dev); io_wait();
    outb(dev->ctrl_base, 0x02);
    uint64_t since = debugmon_uptime_ms64();
    while (debugmon_uptime_ms64() - since < 5) asm volatile("pause");
    ata_wait(dev, ATA_WAIT_MS);
    return -1;
}

static int read_sectors(ata_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (!dev || !dev->present || count == 0) return -1;
    if (lba + count > ata_capacity(dev)) return -1;
    uint8_t *out = (uint8_t *)buf;
    while (count > 0) {
        if (dev->bm) {
            uint32_t k = count > DMA_SECTORS ? DMA_SECTORS : count;
            if (dma_transfer(dev, lba, k, 0) == 0) { memcpy(out, dma_room, (size_t)k * 512); lba += k; out += k * 512; count -= k; continue; }
        }
        uint32_t n = count > ATA_MAX_PER_CMD ? ATA_MAX_PER_CMD : count;
        if (ata_issue(dev, lba, n, 0, 0) < 0) { ata_report("ata_read", dev, lba, n); return -1; }
        uint16_t *ptr = (uint16_t *)out;
        for (uint32_t s = 0; s < n; s++) {
            if (ata_poll(dev, 1)) { ata_report("ata_read", dev, lba + s, n); return -1; }
            pio_in_sector(dev->io_base + ATA_REG_DATA, ptr + s * 256);
        }
        lba += n; out += n * 512; count -= n;
    }
    return 0;
}

static int flush_cache(ata_device_t *dev);

static int write_sectors(ata_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (!dev || !dev->present || count == 0) return -1;
    if (lba + count > ata_capacity(dev)) return -1;
    const uint8_t *in = (const uint8_t *)buf;
    while (count > 0) {
        if (dev->bm) {
            uint32_t k = count > DMA_SECTORS ? DMA_SECTORS : count;
            memcpy(dma_room, in, (size_t)k * 512);
            if (dma_transfer(dev, lba, k, 1) == 0) {
                dev->unflushed += k;
                if (dev->unflushed >= ATA_FLUSH_EVERY && flush_cache(dev)) return -1;
                lba += k; in += k * 512; count -= k;
                continue;
            }
        }
        uint32_t n = count > ATA_MAX_PER_CMD ? ATA_MAX_PER_CMD : count;
        int ext = ata_issue(dev, lba, n, 1, 0);
        if (ext < 0) { ata_report("ata_write", dev, lba, n); return -1; }
        const uint16_t *ptr = (const uint16_t *)in;
        for (uint32_t s = 0; s < n; s++) {
            if (ata_poll(dev, 1)) { ata_report("ata_write", dev, lba + s, n); return -1; }
            pio_out_sector(dev->io_base + ATA_REG_DATA, ptr + s * 256);
        }
        if (ata_poll(dev, 0)) { ata_report("ata_write", dev, lba, n); return -1; }
        dev->unflushed += n;
        /* FLUSH CACHE is slow (an fsync on emulated disks); batch it */
        if (dev->unflushed >= ATA_FLUSH_EVERY && flush_cache(dev)) return -1;
        lba += n; in += n * 512; count -= n;
    }
    return 0;
}

static int flush_cache(ata_device_t *dev)
{
    if (!dev || !dev->present) return -1;
    if (dev->unflushed == 0) return 0;
    if (ata_wait(dev, ATA_WAIT_MS)) return -1;
    outb(dev->io_base + ATA_REG_DRIVE, 0xE0 | (dev->slave ? 0x10 : 0));
    ata_delay400(dev);
    outb(dev->io_base + ATA_REG_CMD, dev->lba48 ? ATA_CMD_FLUSH_EXT : ATA_CMD_FLUSH);
    if (ata_poll(dev, 0)) { ata_report("ata_flush", dev, 0, 0); return -1; }
    dev->unflushed = 0;
    return 0;
}

/* One command at a time on the controller: a PIO command is a sequence of register writes and
 * 256-word transfers, and two tasks interleaving theirs (a file system writing while the desktop
 * reads a file) made both fail. The file systems reach this driver directly, so the lock is here
 * rather than only in the block layer. The task holding it may take it again. */
static task_t *volatile ata_owner;
static int ata_depth;

static void ata_lock(void)
{
    task_t *me = task_current();
    if (!me) return;
    for (;;) {
        task_preempt_disable();
        if (!ata_owner || ata_owner == me) { ata_owner = me; ata_depth++; task_preempt_enable(); return; }
        task_preempt_enable();
        task_yield();
    }
}

static void ata_unlock(void)
{
    task_t *me = task_current();
    if (!me) return;
    task_preempt_disable();
    if (ata_owner == me && --ata_depth == 0) ata_owner = 0;
    task_preempt_enable();
}

/* tFS and the installer work with ATA disks: this lets them use a SATA or NVMe one the same way */
ata_device_t *ata_add_via(struct blockdev *bd, uint64_t sectors, const char *model)
{
    if (ata_device_count >= ATA_MAX_DEVICES) return 0;
    ata_device_t *dev = &ata_devices[ata_device_count++];
    memset(dev, 0, sizeof(*dev));
    dev->via = bd;
    dev->present = 1;
    dev->lba48 = 1;
    dev->sectors_48 = sectors;
    strncpy(dev->model, model, sizeof(dev->model) - 1);
    return dev;
}

int ata_read_sectors(ata_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    if (dev && dev->via) return blockdev_read(dev->via, lba, count, buf);
    ata_lock();
    int rc = read_sectors(dev, lba, count, buf);
    ata_unlock();
    return rc;
}

int ata_write_sectors(ata_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    if (dev && dev->via) return blockdev_write(dev->via, lba, count, buf);
    ata_lock();
    int rc = write_sectors(dev, lba, count, buf);
    ata_unlock();
    return rc;
}

int ata_flush(ata_device_t *dev)
{
    if (dev && dev->via) return blockdev_flush(dev->via);
    ata_lock();
    int rc = flush_cache(dev);
    ata_unlock();
    return rc;
}
