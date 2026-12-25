#include "scsi.h"
#include "blockdev.h"
#include "string.h"
#include "klog.h"

#define SCSI_WAIT_MS 30000
#define MAX_DISKS 8

static scsi_disk_t disks[MAX_DISKS];
static int ndisks;
static uint8_t sense[18];
static uint8_t room[512] __attribute__((aligned(16)));

static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A disk says once after a reset that it was reset (unit attention), and may be busy: asked again then */
static int run(const scsi_hba_t *h, int target, const uint8_t *cdb, int cdb_len, void *data, uint32_t len, int dir, uint32_t ms)
{
    int st = -1;
    for (int i = 0; i < 6; i++) {
        memset(sense, 0, sizeof(sense));
        st = h->command(target, cdb, cdb_len, data, len, dir, sense, ms);
        if (st <= 0) return st;
        int key = (sense[0] & 0x7F) >= 0x72 ? sense[1] & 15 : sense[2] & 15;
        if (st == 2 && key != 6 && key != 2 && key != 11) return st;     /* 6 attention, 2 not ready, 11 aborted */
    }
    return st;
}

static int probe(const scsi_hba_t *h, int target)
{
    uint8_t c[16];
    memset(c, 0, sizeof(c));
    c[0] = 0x12; c[4] = 36;                                              /* INQUIRY */
    memset(room, 0xFF, sizeof(room));
    if (run(h, target, c, 6, room, 36, SCSI_READ, 3000) != 0 || (room[0] & 0xFF) != 0) return 0;     /* 0 = a disk, there */
    if (ndisks >= MAX_DISKS) return 0;
    scsi_disk_t *d = &disks[ndisks];
    memset(d, 0, sizeof(*d));
    d->hba = h; d->target = target;
    int n = 0;
    for (int i = 8; i < 32; i++) {                                       /* vendor (8) and product (16), blanks taken together */
        char ch = (char)room[i];
        if (ch < 32 || ch > 126) ch = ' ';
        if (i == 16 && n && d->model[n - 1] != ' ') d->model[n++] = ' ';
        if (ch == ' ' && (!n || d->model[n - 1] == ' ')) continue;
        d->model[n++] = ch;
    }
    while (n && d->model[n - 1] == ' ') d->model[--n] = 0;

    memset(c, 0, sizeof(c));
    run(h, target, c, 6, 0, 0, SCSI_NONE, 10000);                        /* TEST UNIT READY */
    memset(c, 0, sizeof(c));
    c[0] = 0x25;                                                         /* READ CAPACITY */
    if (run(h, target, c, 10, room, 8, SCSI_READ, 10000) != 0) return 0;
    d->sectors = (uint64_t)rd32(room) + 1;
    d->sector_size = rd32(room + 4);
    if (rd32(room) == 0xFFFFFFFFu) {                                     /* more than 2 TB: the long form */
        memset(c, 0, sizeof(c));
        c[0] = 0x9E; c[1] = 0x10; c[13] = 32;
        if (run(h, target, c, 16, room, 32, SCSI_READ, 10000) != 0) return 0;
        d->sectors = ((uint64_t)rd32(room) << 32 | rd32(room + 4)) + 1;
        d->sector_size = rd32(room + 8);
    }
    if (d->sector_size != 512 && d->sector_size != 4096) return 0;
    if (blockdev_register_scsi(d) != 0) return 0;
    ndisks++;
    klog_write("scsi: "); klog_write(d->model); klog_write(" on "); klog_write(h->name); klog_write("\n");
    return 1;
}

int scsi_init(void)
{
    const scsi_hba_t *h[2] = { pvscsi_init(), mptscsi_init() };
    int n = 0;
    for (int i = 0; i < 2; i++)
        for (int t = 0; h[i] && t < h[i]->targets; t++) if (t != h[i]->own) n += probe(h[i], t);
    return n;
}

int scsi_rw(scsi_disk_t *d, uint64_t lba, uint32_t count, void *buf, int write)
{
    uint8_t c[16];
    int len = 10;
    memset(c, 0, sizeof(c));
    if (lba + count > 0xFFFFFFFFull) {
        c[0] = write ? 0x8A : 0x88;
        be32(c + 2, (uint32_t)(lba >> 32)); be32(c + 6, (uint32_t)lba); be32(c + 10, count);
        len = 16;
    } else {
        c[0] = write ? 0x2A : 0x28;
        be32(c + 2, (uint32_t)lba);
        c[7] = (uint8_t)(count >> 8); c[8] = (uint8_t)count;
    }
    return run(d->hba, d->target, c, len, buf, count * d->sector_size, write ? SCSI_WRITE : SCSI_READ, SCSI_WAIT_MS) == 0 ? 0 : -1;
}

int scsi_flush(scsi_disk_t *d)
{
    uint8_t c[10];
    memset(c, 0, sizeof(c));
    c[0] = 0x35;                                                         /* SYNCHRONIZE CACHE */
    int st = run(d->hba, d->target, c, 10, 0, 0, SCSI_NONE, SCSI_WAIT_MS);
    return st == 0 || (st == 2 && (sense[2] & 15) == 5) ? 0 : -1;        /* (5: a disk without a cache does not know it) */
}
