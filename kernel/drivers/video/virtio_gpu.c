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
#define VG_CAP_DEVICE 4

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
    uint16_t avail_idx;                         /* what has been given to the device */
    uint8_t busy;                               /* bit n: asynchronous slot n (1..7) has a command the device has not finished */
    uint8_t sync_done;                          /* the command of slot 0 has been answered */
} vg_queue_t;

/* Commands that need no answer from us (the transfer and the flush of a frame) go to asynchronous slots: the desktop goes on drawing while
 * the host copies the rectangle. A slot is 256 bytes of the queue's page (the command, its answer 128 bytes in); slot 0 is the old
 * synchronous one (command at 0, answer at 2048). */
#define SLOT_BYTES 256
#define SLOT_RESP 128
#define NSLOTS 8
static uint32_t flushes_async, slot_waits, cmd_errors;
static uint64_t fence_next, fence_done;

static volatile uint8_t *common, *notify_base, *device_cfg;
static int virgl_ok;                            /* the device offers 3D (virgl) and it was accepted */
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
    if (phys + len > 0x100000000ull) return (volatile uint8_t *)paging_map_mmio(phys, len);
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
    q->size = n; q->last_used = 0; q->avail_idx = 0; q->busy = 0; q->sync_done = 0;
    C64(32) = ring;
    C64(40) = (uint64_t)ring + 512;
    C64(48) = (uint64_t)ring + 1024;
    q->notify_off = C16(30);
    C16(28) = 1;
    return 0;
}

/* takes in what the device has finished: slot 0 is the synchronous command, the others are asynchronous ones (whose answers are only counted) */
static void reap(vg_queue_t *q)
{
    while (*(volatile uint16_t *)(q->used + 2) != q->last_used) {
        uint32_t id = *(volatile uint32_t *)(q->used + 4 + 8 * (q->last_used % q->size));
        q->last_used++;
        if (id == 0) { q->sync_done = 1; continue; }
        uint32_t s = id / 2;
        if (s < NSLOTS) {
            volatile uint32_t *r = (volatile uint32_t *)(q->cmd + s * SLOT_BYTES + SLOT_RESP);
            if (r[0] != RESP_OK) { if (!cmd_errors) sayn("virtio_gpu: a frame command was refused, answer ", r[0]); cmd_errors++; }
            if ((r[1] & 1) && *(volatile uint64_t *)(r + 2) > fence_done) fence_done = *(volatile uint64_t *)(r + 2);
            q->busy &= (uint8_t)~(1u << s);
        }
    }
}

static void push(vg_queue_t *q, uint16_t head)
{
    *(volatile uint16_t *)(q->avail + 4 + 2 * (q->avail_idx % q->size)) = head;
    q->avail_idx++;
}

static void kick(vg_queue_t *q)
{
    __asm__ volatile("mfence" ::: "memory");
    *(volatile uint16_t *)(q->avail + 2) = q->avail_idx;
    __asm__ volatile("mfence" ::: "memory");
    *(volatile uint16_t *)(notify_base + (uint32_t)q->notify_off * notify_mult) = (uint16_t)(q == &ctlq ? 0 : 1);
}

/* a command is at cmd_phys (len bytes; the queue's own page, or a buffer of the caller's); resp_len > 0: wait for the answer, which comes 2048 bytes
 * into the queue's page. 0 = ok */
static int submit_at(vg_queue_t *q, uint64_t cmd_phys, uint32_t len, uint32_t resp_len)
{
    if (dead) return -1;
    volatile uint8_t *d = q->desc;
    *(volatile uint64_t *)(d + 0) = cmd_phys;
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
    q->sync_done = 0;
    push(q, 0);
    kick(q);
    for (uint32_t spin = 0; !q->sync_done; spin++) {
        reap(q);
        if (q->sync_done) break;
        if (spin > 20000000u) { dead = 1; say("virtio_gpu: the device does not answer, giving up\n"); return -1; }
        __asm__ volatile("pause");
    }
    if (resp_len) { uint32_t rt = *(uint32_t *)(q->cmd + 2048); if (rt < RESP_OK || rt >= 0x1200u) return -1; }      /* 0x11xx: an answer (with data or without), 0x12xx: an error */
    return 0;
}

/* a command is in q->cmd (len bytes); resp_len > 0: wait for the answer, which comes 2048 bytes in. 0 = ok */
static int submit(vg_queue_t *q, uint32_t len, uint32_t resp_len) { return submit_at(q, q->cmd_phys, len, resp_len); }

/* a free asynchronous slot of the control queue (waits for one when all seven are with the device) */
static int slot_get(void)
{
    for (uint32_t spin = 0; ; spin++) {
        reap(&ctlq);
        for (int s = 1; s < NSLOTS; s++) if (!(ctlq.busy & (1u << s))) return s;
        if (spin == 0) slot_waits++;
        if (spin > 20000000u) { dead = 1; say("virtio_gpu: the device does not answer, giving up\n"); return -1; }
        __asm__ volatile("pause");
    }
}

/* the command in slot s (len bytes, its answer wanted: 24 bytes) goes to the device; not waited for. kick: tell the device now */
static void slot_push(int s, uint32_t len, int do_kick)
{
    volatile uint8_t *d = ctlq.desc + 32 * s;                         /* two descriptors of 16 bytes: the command, its answer */
    uint64_t base = ctlq.cmd_phys + (uint64_t)s * SLOT_BYTES;
    *(volatile uint64_t *)(d + 0) = base;
    *(volatile uint32_t *)(d + 8) = len;
    *(volatile uint16_t *)(d + 12) = 1;
    *(volatile uint16_t *)(d + 14) = (uint16_t)(2 * s + 1);
    *(volatile uint64_t *)(d + 16) = base + SLOT_RESP;
    *(volatile uint32_t *)(d + 24) = 24;
    *(volatile uint16_t *)(d + 28) = 2;
    *(volatile uint16_t *)(d + 30) = 0;
    memset(ctlq.cmd + s * SLOT_BYTES + SLOT_RESP, 0, 24);
    ctlq.busy |= (uint8_t)(1u << s);
    push(&ctlq, (uint16_t)(2 * s));
    if (do_kick) kick(&ctlq);
}

/* the same, for a command in a buffer of the caller's (kept until the device has answered): the answer is read in the slot */
static void slot_push_ext(int s, uint64_t cmd_phys, uint32_t len, int do_kick)
{
    volatile uint8_t *d = ctlq.desc + 32 * s;
    uint64_t resp = ctlq.cmd_phys + (uint64_t)s * SLOT_BYTES + SLOT_RESP;
    *(volatile uint64_t *)(d + 0) = cmd_phys;
    *(volatile uint32_t *)(d + 8) = len;
    *(volatile uint16_t *)(d + 12) = 1;
    *(volatile uint16_t *)(d + 14) = (uint16_t)(2 * s + 1);
    *(volatile uint64_t *)(d + 16) = resp;
    *(volatile uint32_t *)(d + 24) = 24;
    *(volatile uint16_t *)(d + 28) = 2;
    *(volatile uint16_t *)(d + 30) = 0;
    memset(ctlq.cmd + s * SLOT_BYTES + SLOT_RESP, 0, 24);
    ctlq.busy |= (uint8_t)(1u << s);
    push(&ctlq, (uint16_t)(2 * s));
    if (do_kick) kick(&ctlq);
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

/* ---- 3D (virgl): what the host's renderer offers, and the entry points the DRM render node (virtgpu_drm.c) uses ---- */
#define CMD_GET_CAPSET_INFO 0x0108
#define CMD_GET_CAPSET 0x0109

#define MAX_CAPSETS 4
static uint32_t ncapsets, capset_id[MAX_CAPSETS], capset_ver[MAX_CAPSETS], capset_size[MAX_CAPSETS];

static void caps_list(void)
{
    uint32_t n = *(volatile uint32_t *)(device_cfg + 12);
    uint32_t *c = (uint32_t *)ctlq.cmd, *r = (uint32_t *)(ctlq.cmd + 2048);
    sayn("virtio_gpu: 3D offered by the host, capsets ", n);
    for (uint32_t i = 0; i < n && ncapsets < MAX_CAPSETS; i++) {
        hdr(ctlq.cmd, CMD_GET_CAPSET_INFO);
        c[6] = i; c[7] = 0;
        if (submit(&ctlq, 32, 40) != 0) { say("virtio_gpu: a capset's info was refused\n"); break; }
        capset_id[ncapsets] = r[6]; capset_ver[ncapsets] = r[7]; capset_size[ncapsets] = r[8];
        sayn("  capset ", r[6]); sayn("    max size ", r[8]);
        ncapsets++;
    }
}

int virtio_gpu_3d(void) { return ready && !dead && virgl_ok && ncapsets > 0; }

/* the ids of the host's capability sets as a bit mask (bit n: id n), 0 = none */
uint32_t virtio_gpu_capset_mask(void)
{
    uint32_t m = 0;
    for (uint32_t i = 0; i < ncapsets; i++) if (capset_id[i] < 32) m |= 1u << capset_id[i];
    return m;
}

/* a capability set (what the host's renderer can do) into out: the bytes copied, or a negative error (-1: no such set) */
int virtio_gpu_capset(uint32_t id, void *out, uint32_t max)
{
    uint32_t i;
    for (i = 0; i < ncapsets; i++) if (capset_id[i] == id) break;
    if (i == ncapsets || !virtio_gpu_3d()) return -1;
    uint32_t *c = (uint32_t *)ctlq.cmd;
    hdr(ctlq.cmd, CMD_GET_CAPSET);
    c[6] = id; c[7] = capset_ver[i];
    if (submit(&ctlq, 32, 24 + capset_size[i] > 2040 ? 2040 : 24 + capset_size[i]) != 0) return -1;
    uint32_t n = capset_size[i];
    if (n > max) n = max;
    if (n > 2040 - 24) n = 2040 - 24;
    memcpy(out, ctlq.cmd + 2048 + 24, n);
    return (int)n;
}

/* a command the caller has made in memory of its own (cmd: contiguous kernel memory, len bytes) goes to the device, and its answer (resp_len bytes,
 * at most 2000) comes back in resp. 0 = the host accepted it */
/* Commands that are not waited for (the drawing of a frame and its flush: the desktop goes on while the host works): a slot is taken (1..7, or -1), the caller
 * fills a buffer of its own for that slot and sends it; the buffer stays good until the next command that waits (those wait for all of these first). */
int virtio_gpu_async_slot(void)
{
    if (!virtio_gpu_3d()) return -1;
    return slot_get();
}
void virtio_gpu_async_send(int slot, const void *cmd, uint32_t len) { if (slot >= 1 && slot < NSLOTS && !dead) slot_push_ext(slot, V2P(cmd), len, 0); }
void virtio_gpu_flush_resource(uint32_t res, int x, int y, int w, int h)      /* a resource of 3D (the render target a program or the kernel draws on and shows) */
{
    if (!virtio_gpu_3d()) return;
    int s = slot_get();
    if (s < 0) return;
    uint32_t *c = (uint32_t *)(ctlq.cmd + s * SLOT_BYTES);
    hdr((uint8_t *)c, CMD_FLUSH);
    ((vg_hdr_t *)c)->flags = 1;
    ((vg_hdr_t *)c)->fence = ++fence_next;
    c[6] = (uint32_t)x; c[7] = (uint32_t)y; c[8] = (uint32_t)w; c[9] = (uint32_t)h; c[10] = res; c[11] = 0;
    slot_push(s, 48, 1);
    flushes_async++;
}

int virtio_gpu_command(const void *cmd, uint32_t len, void *resp, uint32_t resp_len)
{
    if (!virtio_gpu_3d() || resp_len > 2000) return -1;
    virtio_gpu_wait_idle();
    int r = submit_at(&ctlq, V2P(cmd), len, resp_len ? resp_len : 24);
    if (resp && resp_len) memcpy(resp, ctlq.cmd + 2048, resp_len);
    return r;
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
        if (id == 0x09 && (type == VG_CAP_COMMON || type == VG_CAP_NOTIFY || type == VG_CAP_DEVICE)) {
            int bar = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 4)) & 0xFF;
            uint32_t off = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 8));
            uint32_t len = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 12));
            if (type == VG_CAP_COMMON) common = map_bar(p, bar, off, len);
            else if (type == VG_CAP_DEVICE) device_cfg = map_bar(p, bar, off, len);
            else {
                notify_mult = pci_read_config(p->bus, p->device, p->func, (uint8_t)(cp + 16));
                notify_base = map_bar(p, bar, off, len);
            }
        }
        cp = next & 0xFC;
    }
    if (!common || !notify_base) { say("virtio_gpu: no modern virtio transport\n"); sayn("  common ", (uint64_t)(uintptr_t)common); sayn("  notify ", (uint64_t)(uintptr_t)notify_base); return -1; }

    C8(20) = 0;                                                        /* reset */
    for (int i = 0; i < 1000 && C8(20); i++) __asm__ volatile("pause");
    C8(20) = ST_ACK;
    C8(20) = ST_ACK | ST_DRIVER;
    C32(8) = 1; C32(12) = 1;                                           /* VIRTIO_F_VERSION_1 (bit 32) */
    C32(0) = 0;
    virgl_ok = (C32(4) & 1u) != 0 && device_cfg != 0;                  /* VIRTIO_GPU_F_VIRGL (bit 0): 3D, when the host has it */
    C32(8) = 0; C32(12) = virgl_ok ? 1u : 0;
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
    if (virgl_ok) caps_list();
    return 0;
}

uint32_t virtio_gpu_pixels(void) { return ready ? (uint32_t)V2P(backing) : 0; }

/* the screen becomes w x h: a new resource over the same memory (rows w pixels long) */
int virtio_gpu_set_mode(int w, int h)
{
    if (!ready || dead || w <= 0 || h <= 0 || (uint32_t)w * (uint32_t)h > MAX_PIXELS) return -1;
    if (scanout_set && w == cur_w && h == cur_h) return 0;
    virtio_gpu_wait_idle();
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
    if (ctlq.size < 16) {                                              /* a device with a short queue: the synchronous way */
        if (cmd_transfer(RES_SCREEN, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, (uint32_t)cur_w * 4) == 0)
            cmd_flush(RES_SCREEN, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h);
        return;
    }
    int s1 = slot_get();
    if (s1 < 0) return;
    uint32_t *c = (uint32_t *)(ctlq.cmd + s1 * SLOT_BYTES);
    hdr((uint8_t *)c, CMD_TRANSFER);
    c[6] = (uint32_t)x; c[7] = (uint32_t)y; c[8] = (uint32_t)w; c[9] = (uint32_t)h;
    uint64_t off = (uint64_t)y * (uint32_t)cur_w * 4 + (uint64_t)x * 4;
    c[10] = (uint32_t)off; c[11] = (uint32_t)(off >> 32);
    c[12] = RES_SCREEN; c[13] = 0;
    slot_push(s1, 56, 0);
    int s2 = slot_get();
    if (s2 < 0) { kick(&ctlq); return; }
    c = (uint32_t *)(ctlq.cmd + s2 * SLOT_BYTES);
    hdr((uint8_t *)c, CMD_FLUSH);
    ((vg_hdr_t *)c)->flags = 1;                                        /* VIRTIO_GPU_FLAG_FENCE: its answer says the frame is on the host */
    ((vg_hdr_t *)c)->fence = ++fence_next;
    c[6] = (uint32_t)x; c[7] = (uint32_t)y; c[8] = (uint32_t)w; c[9] = (uint32_t)h; c[10] = RES_SCREEN; c[11] = 0;
    slot_push(s2, 48, 1);
    flushes_async++;
}

/* the newest frame the host has finished showing (a flush's fence), and the newest one sent: a program that wants to know when its frame is
 * on the screen (a page flip) compares them */
uint64_t virtio_gpu_fence_sent(void) { return fence_next; }
uint64_t virtio_gpu_fence_done(void) { if (ready) reap(&ctlq); return fence_done; }

/* waits for everything sent to the device (before the memory behind a resource is freed, or a mode changes) */
void virtio_gpu_wait_idle(void)
{
    for (uint32_t spin = 0; ready && !dead && ctlq.busy; spin++) {
        reap(&ctlq);
        if (spin > 20000000u) { dead = 1; say("virtio_gpu: the device does not answer, giving up\n"); return; }
        __asm__ volatile("pause");
    }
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
