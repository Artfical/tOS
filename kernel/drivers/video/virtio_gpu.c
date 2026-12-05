#include "virtio_gpu.h"
#include "pci.h"
#include "paging.h"
#include "memory.h"
#include "string.h"
#include "klog.h"

/* virtio-gpu over the modern (virtio 1.0) PCI transport, 2D only: one resource that is the whole screen, its pixels in memory of ours (the
 * caller draws into it, as into a framebuffer), and a transfer + flush of the rectangle that changed. The pointer is a second, 64x64 resource
 * on the cursor queue, moved without touching the screen's pixels. */

#define VG_CAP_COMMON 1
#define VG_CAP_NOTIFY 2

#define ST_ACK 1
#define ST_DRIVER 2
#define ST_DRIVER_OK 4
#define ST_FEATURES_OK 8

#define CMD_CREATE_2D 0x0101
#define CMD_UNREF 0x0102
#define CMD_SET_SCANOUT 0x0103
#define CMD_FLUSH 0x0104
#define CMD_TRANSFER 0x0105
#define CMD_ATTACH 0x0106
#define CMD_DETACH 0x0107
#define CMD_UPDATE_CURSOR 0x0300
#define CMD_MOVE_CURSOR 0x0301
#define RESP_OK 0x1100

#define FMT_B8G8R8A8 1
#define FMT_B8G8R8X8 2

#define RES_SCREEN 1
#define RES_CURSOR 2
#define CURSOR_DIM 64

#define MAX_PIXELS (1920u * 1080u)

typedef struct { uint32_t type, flags; uint64_t fence; uint32_t ctx, pad; } __attribute__((packed)) vg_hdr_t;
typedef struct { uint32_t x, y, w, h; } __attribute__((packed)) vg_rect_t;

typedef struct {
    volatile uint8_t *desc, *avail, *used;
    uint8_t *cmd;                               /* the command goes here, its answer 2048 bytes in */
    uint64_t cmd_phys;
    uint16_t size, last_used, notify_off;
} vg_queue_t;

static volatile uint8_t *common, *notify_base;
static uint32_t notify_mult;
static vg_queue_t ctlq, curq;
static int ready, dead;
static uint8_t *backing;                        /* the screen's pixels: MAX_PIXELS * 4 bytes, the same for every mode */
static int cur_w, cur_h, scanout_set;
static uint8_t *cur_backing;

#define C8(o) (*(volatile uint8_t *)(common + (o)))
#define C16(o) (*(volatile uint16_t *)(common + (o)))
#define C32(o) (*(volatile uint32_t *)(common + (o)))
#define C64(o) (*(volatile uint64_t *)(common + (o)))

static void say(const char *s) { klog_write(s); }
static void sayn(const char *s, uint64_t v)
{
    char l[96]; int n = 0;
    while (*s && n < 60) l[n++] = *s++;
    l[n++] = '0'; l[n++] = 'x';
    for (int sh = 60; sh >= 0; sh -= 4) if (sh == 0 || (v >> sh)) l[n++] = "0123456789ABCDEF"[(v >> sh) & 15];
    l[n++] = '\n'; l[n] = 0;
    klog_write(l);
}

/* a BAR's memory: below 4 GB it is in the direct map already; above, it gets mapped here */
static volatile uint8_t *map_bar(const pci_device_t *p, int bar, uint32_t off, uint32_t len)
{
    uint32_t lo = pci_read_config(p->bus, p->device, p->func, (uint8_t)(0x10 + bar * 4));
    if (lo & 1u) return 0;
    uint64_t phys = lo & ~0xFull;
    if ((lo & 6u) == 4u) phys |= (uint64_t)pci_read_config(p->bus, p->device, p->func, (uint8_t)(0x14 + bar * 4)) << 32;
    if (!phys) return 0;
    phys += off;
    if (phys + len > 0x100000000ull) {
        uint64_t a = phys & ~(uint64_t)(PAGE_SIZE - 1), e = (phys + len + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        for (; a < e; a += PAGE_SIZE)
            if (paging_map_in(paging_kernel_dir(), (uint64_t)P2V(a), a, PTE_WRITABLE | PTE_PCD) != 0) return 0;
    }
    return (volatile uint8_t *)P2V(phys);
}

static int queue_setup(vg_queue_t *q, int index)
{
    C16(22) = (uint16_t)index;
    uint16_t n = C16(24);
    if (!n) { sayn("virtio_gpu: queue size 0, queue ", (uint64_t)index); sayn("  common at ", (uint64_t)common); sayn("  num_queues ", C16(18)); return -1; }
    if (n > 32) n = 32;
    C16(24) = n;
    uint8_t *rv = malloc(PAGE_SIZE), *cv = malloc(PAGE_SIZE);        /* (16-byte aligned: all the 1.0 rings need) */
    if (!rv || !cv) { say("virtio_gpu: no memory for a queue\n"); return -1; }
    memset(rv, 0, PAGE_SIZE);
    memset(cv, 0, PAGE_SIZE);
    uint64_t ring = V2P(rv);
    q->cmd = cv;
    q->cmd_phys = V2P(cv);
    q->desc = rv; q->avail = rv + 512; q->used = rv + 1024;
    q->size = n; q->last_used = 0;
    C64(32) = ring;
    C64(40) = (uint64_t)ring + 512;
    C64(48) = (uint64_t)ring + 1024;
    q->notify_off = C16(30);
    C16(28) = 1;
    return 0;
}

/* a command is in q->cmd (len bytes); resp_len > 0: wait for the answer, which comes 2048 bytes in. 0 = ok */
static int submit(vg_queue_t *q, uint32_t len, uint32_t resp_len)
{
    if (dead) return -1;
    volatile uint8_t *d = q->desc;
    *(volatile uint64_t *)(d + 0) = q->cmd_phys;
    *(volatile uint32_t *)(d + 8) = len;
    *(volatile uint16_t *)(d + 12) = resp_len ? 1 : 0;
    *(volatile uint16_t *)(d + 14) = 1;
    if (resp_len) {
        *(volatile uint64_t *)(d + 16) = q->cmd_phys + 2048;
        *(volatile uint32_t *)(d + 24) = resp_len;
        *(volatile uint16_t *)(d + 28) = 2;
        *(volatile uint16_t *)(d + 30) = 0;
        memset(q->cmd + 2048, 0, resp_len);
    }
    uint16_t idx = *(volatile uint16_t *)(q->avail + 2);
    *(volatile uint16_t *)(q->avail + 4 + 2 * (idx % q->size)) = 0;
    __asm__ volatile("mfence" ::: "memory");
    *(volatile uint16_t *)(q->avail + 2) = (uint16_t)(idx + 1);
    __asm__ volatile("mfence" ::: "memory");
    *(volatile uint16_t *)(notify_base + (uint32_t)q->notify_off * notify_mult) = (uint16_t)(q == &ctlq ? 0 : 1);
    for (uint32_t spin = 0; *(volatile uint16_t *)(q->used + 2) == q->last_used; spin++) {
        if (spin > 20000000u) { dead = 1; say("virtio_gpu: the device does not answer, giving up\n"); return -1; }
        __asm__ volatile("pause");
    }
    q->last_used++;
    if (resp_len && *(uint32_t *)(q->cmd + 2048) != RESP_OK) return -1;
    return 0;
}

static void hdr(uint8_t *b, uint32_t type)
{
    memset(b, 0, sizeof(vg_hdr_t));
    ((vg_hdr_t *)b)->type = type;
}

static int cmd_create(uint32_t res, uint32_t fmt, uint32_t w, uint32_t h)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_CREATE_2D);
    c[6] = res; c[7] = fmt; c[8] = w; c[9] = h;
    return submit(&ctlq, 40, 24);
}

static int cmd_attach(uint32_t res, const void *mem, uint32_t bytes)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_ATTACH);
    c[6] = res; c[7] = 1;
    uint64_t a = V2P(mem);
    c[8] = (uint32_t)a; c[9] = (uint32_t)(a >> 32); c[10] = bytes; c[11] = 0;
    return submit(&ctlq, 48, 24);
}

static int cmd_unref(uint32_t res)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_UNREF);
    c[6] = res; c[7] = 0;
    return submit(&ctlq, 32, 24);
}

static int cmd_transfer(uint32_t res, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t stride)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_TRANSFER);
    c[6] = x; c[7] = y; c[8] = w; c[9] = h;
    uint64_t off = (uint64_t)y * stride + (uint64_t)x * 4;
    c[10] = (uint32_t)off; c[11] = (uint32_t)(off >> 32);
    c[12] = res; c[13] = 0;
    return submit(&ctlq, 56, 24);
}

static int cmd_flush(uint32_t res, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_FLUSH);
    c[6] = x; c[7] = y; c[8] = w; c[9] = h; c[10] = res; c[11] = 0;
    return submit(&ctlq, 48, 24);
}

static int cmd_scanout(uint32_t res, uint32_t w, uint32_t h)
{
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_SET_SCANOUT);
    c[6] = 0; c[7] = 0; c[8] = w; c[9] = h; c[10] = 0; c[11] = res;
    return submit(&ctlq, 48, 24);
}

int virtio_gpu_init(void)
{
    return 0;
}

void virtio_gpu_shutdown(void) {}

/* finds the transport in the device's capability list, resets it, takes the 1.0 feature and sets the two queues up */
int virtio_gpu_attach(const pci_device_t *p)
{
    if (ready) return 0;
    if (dead) return -1;
    uint32_t cmd = pci_read_config(p->bus, p->device, p->func, 0x04);
    if (!(pci_read_config(p->bus, p->device, p->func, 0x04) >> 16 & 0x10)) return -1;     /* no capability list */
    pci_write_config(p->bus, p->device, p->func, 0x04, (cmd & 0xFFFFu) | 0x406u);         /* memory space, bus master, and no INTx: answers are polled, a line nobody acknowledges would be an interrupt storm */
    uint8_t cp = (uint8_t)(pci_read_config(p->bus, p->device, p->func, 0x34) & 0xFC);
    for (int guard = 0; cp && guard < 48; guard++) {
        uint32_t w0 = pci_read_config(p->bus, p->device, p->func, cp);
        uint8_t id = w0 & 0xFF, next = (w0 >> 8) & 0xFF, type = (w0 >> 24) & 0xFF;
        if (id == 0x09 && (type == VG_CAP_COMMON || type == VG_CAP_NOTIFY)) {
            int bar = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 4)) & 0xFF;
            uint32_t off = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 8));
            uint32_t len = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 12));
            if (type == VG_CAP_COMMON) common = map_bar(p, bar, off, len);
            else {
                notify_mult = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 16));
                notify_base = map_bar(p, bar, off, len);
            }
        }
        cp = next & 0xFC;
    }
    if (!common || !notify_base) { say("virtio_gpu: no modern virtio transport\n"); return -1; }

    C8(20) = 0;                                                        /* reset */
    for (int i = 0; i < 1000 && C8(20); i++) __asm__ volatile("pause");
    C8(20) = ST_ACK;
    C8(20) = ST_ACK | ST_DRIVER;
    C32(8) = 1; C32(12) = 1;                                           /* VIRTIO_F_VERSION_1 (bit 32): the only feature */
    C32(8) = 0; C32(12) = 0;
    C8(20) = ST_ACK | ST_DRIVER | ST_FEATURES_OK;
    if (!(C8(20) & ST_FEATURES_OK)) { say("virtio_gpu: the device refused the features\n"); return -1; }
    if (queue_setup(&ctlq, 0) != 0 || queue_setup(&curq, 1) != 0) { say("virtio_gpu: queues\n"); return -1; }
    C8(20) = ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK;

    backing = malloc((size_t)MAX_PIXELS * 4);
    cur_backing = malloc((size_t)CURSOR_DIM * CURSOR_DIM * 4);
    if (!backing || !cur_backing) { say("virtio_gpu: no memory for the screen\n"); return -1; }
    memset(backing, 0, (size_t)MAX_PIXELS * 4);
    ready = 1;
    say("virtio_gpu: 2D display ready (modern virtio)\n");
    return 0;
}

uint32_t virtio_gpu_pixels(void) { return ready ? (uint32_t)V2P(backing) : 0; }

/* the screen becomes w x h: a new resource over the same memory (rows w pixels long) */
int virtio_gpu_set_mode(int w, int h)
{
    if (!ready || dead || w <= 0 || h <= 0 || (uint32_t)w * (uint32_t)h > MAX_PIXELS) return -1;
    if (scanout_set && w == cur_w && h == cur_h) return 0;
    if (scanout_set) { cmd_scanout(0, 0, 0); cmd_unref(RES_SCREEN); }
    scanout_set = 0;
    uint32_t bytes = (uint32_t)w * (uint32_t)h * 4;
    if (cmd_create(RES_SCREEN, FMT_B8G8R8X8, (uint32_t)w, (uint32_t)h) != 0) { say("virtio_gpu: create failed\n"); return -1; }
    if (cmd_attach(RES_SCREEN, backing, bytes) != 0) { say("virtio_gpu: attach failed\n"); return -1; }
    if (cmd_scanout(RES_SCREEN, (uint32_t)w, (uint32_t)h) != 0) { say("virtio_gpu: scanout failed\n"); return -1; }
    cur_w = w; cur_h = h; scanout_set = 1;
    virtio_gpu_flush(0, 0, w, h);
    return 0;
}

void virtio_gpu_flush(int x, int y, int w, int h)
{
    if (!ready || dead || !scanout_set) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > cur_w) w = cur_w - x;
    if (y + h > cur_h) h = cur_h - y;
    if (w <= 0 || h <= 0) return;
    if (cmd_transfer(RES_SCREEN, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, (uint32_t)cur_w * 4) == 0)
        cmd_flush(RES_SCREEN, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
}

static int cursor_have, cur_hx, cur_hy;

static int cur_x, cur_y;

static void cursor_cmd(uint32_t type, int x, int y)
{
    uint32_t *c = (uint32_t *)curq.cmd;
    hdr(curq.cmd, type);
    c[6] = 0; c[7] = (uint32_t)(x < 0 ? 0 : x); c[8] = (uint32_t)(y < 0 ? 0 : y); c[9] = 0;
    c[10] = RES_CURSOR; c[11] = (uint32_t)cur_hx; c[12] = (uint32_t)cur_hy; c[13] = 0;
    submit(&curq, 56, 0);
}

/* argb: premultiplied; the device wants it straight, in a 64x64 square */
int virtio_gpu_cursor_define(const uint32_t *argb, int w, int h, int hotx, int hoty)
{
    if (!ready || dead || w <= 0 || h <= 0 || w > CURSOR_DIM || h > CURSOR_DIM) return -1;
    uint32_t *px = (uint32_t *)cur_backing;
    memset(px, 0, (size_t)CURSOR_DIM * CURSOR_DIM * 4);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint32_t c = argb[j * w + i], a = c >> 24;
            if (!a) continue;
            uint32_t r = (c >> 16 & 255) * 255 / a, g = (c >> 8 & 255) * 255 / a, b = (c & 255) * 255 / a;
            px[j * CURSOR_DIM + i] = (a << 24) | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
        }
    if (!cursor_have) {
        if (cmd_create(RES_CURSOR, FMT_B8G8R8A8, CURSOR_DIM, CURSOR_DIM) != 0) return -1;
        if (cmd_attach(RES_CURSOR, cur_backing, CURSOR_DIM * CURSOR_DIM * 4) != 0) return -1;
        cursor_have = 1;
    }
    if (cmd_transfer(RES_CURSOR, 0, 0, CURSOR_DIM, CURSOR_DIM, CURSOR_DIM * 4) != 0) return -1;
    cur_hx = hotx; cur_hy = hoty;
    cursor_cmd(CMD_UPDATE_CURSOR, cur_x, cur_y);
    return 0;
}

void virtio_gpu_cursor_move(int x, int y)
{
    if (!ready || dead || !cursor_have) return;
    cur_x = x; cur_y = y;
    cursor_cmd(CMD_MOVE_CURSOR, x, y);
}
