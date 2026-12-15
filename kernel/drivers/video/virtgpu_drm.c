#include "virtgpu_drm.h"
#include "virtio_gpu.h"
#include "proc.h"
#include "string.h"
#include "memory.h"
#include "paging.h"

/* /dev/dri/renderD128: the DRM render node of a virtio-gpu that the host gives 3D (virgl). It speaks the ioctls of Linux's virtio_gpu driver
 * (drm/virtgpu_drm.h), so that Mesa's virgl driver (virtio_gpu_dri.so) runs on it as on Linux: the program makes resources (the host's textures and
 * buffers, with guest pages behind them), maps them, sends command streams (EXECBUFFER) and moves pixels to and from the host (TRANSFER_*).
 * Every call is done when it returns (the host answers each command), so a wait has nothing to wait for. There are no fences, dma-bufs or blobs.
 * Each program has a context of its own on the host (made at its first resource or command, destroyed when it ends). */

#define NGEM 256
#define MAX_PAGES 8192                                /* a resource: up to 32 MB */
#define MAX_EXEC (256u * 1024u)                       /* a command stream: up to 256 KB */
#define NCTX 16
#define OFF_SHIFT 28                                  /* the mmap offset of a resource: handle << 28 */

#define VG_CMD_UNREF 0x0102
#define VG_CMD_ATTACH 0x0106
#define VG_CMD_CTX_CREATE 0x0200
#define VG_CMD_CTX_DESTROY 0x0201
#define VG_CMD_CTX_ATTACH 0x0202
#define VG_CMD_CREATE_3D 0x0204
#define VG_CMD_TO_HOST_3D 0x0205
#define VG_CMD_FROM_HOST_3D 0x0206
#define VG_CMD_SUBMIT_3D 0x0207

typedef struct { int used; uint32_t owner, res, size, npg; uint32_t *pg; uint32_t ctxmask; } gem_t;
static gem_t gem[NGEM];
static uint32_t next_res = 2;
static uint32_t ctx_pid[NCTX];                        /* the program a context belongs to (0: free); the context's id is the slot + 1 */

static int ctx_of(uint32_t pid, int make);

static void mkhdr(uint32_t *c, uint32_t type, uint32_t ctx)
{
    memset(c, 0, 24);
    c[0] = type; c[4] = ctx;
}

/* a command in kernel memory goes to the host: 0 = it was accepted */
static int host(void *cmd, uint32_t len)
{
    uint32_t resp[8];
    memset(resp, 0, sizeof(resp));
    if (virtio_gpu_command(cmd, len, resp, 24) != 0) return -1;
    return resp[0] >= 0x1100 && resp[0] < 0x1200 ? 0 : -1;
}

static int ctx_of(uint32_t pid, int make)
{
    int free_slot = -1;
    for (int i = 0; i < NCTX; i++) {
        if (ctx_pid[i] == pid) return i + 1;
        if (!ctx_pid[i] && free_slot < 0) free_slot = i;
    }
    if (!make || free_slot < 0) return 0;
    uint32_t *c = (uint32_t *)malloc(96);
    if (!c) return 0;
    memset(c, 0, 96);
    mkhdr(c, VG_CMD_CTX_CREATE, (uint32_t)free_slot + 1);
    c[6] = 4;
    memcpy((uint8_t *)&c[8], "tOS", 4);
    int r = host(c, 96);
    free(c);
    if (r != 0) return 0;
    ctx_pid[free_slot] = pid;
    return free_slot + 1;
}

static gem_t *gem_get(uint32_t handle)
{
    if (handle < 1 || handle > NGEM || !gem[handle - 1].used) return 0;
    return &gem[handle - 1];
}

static void gem_free(gem_t *g)
{
    uint32_t *c = (uint32_t *)malloc(32);
    if (c) {
        memset(c, 0, 32);
        mkhdr(c, VG_CMD_UNREF, 0);
        c[6] = g->res;
        host(c, 32);                                  /* the host lets go of the pages with the resource */
        free(c);
    }
    for (uint32_t i = 0; i < g->npg; i++) free_physical_page(g->pg[i]);
    free(g->pg);
    memset(g, 0, sizeof(*g));
}

static int attach_to_ctx(gem_t *g, int ctx)
{
    if (!ctx || (g->ctxmask & (1u << (ctx - 1)))) return 0;
    uint32_t c[8];
    memset(c, 0, sizeof(c));
    mkhdr(c, VG_CMD_CTX_ATTACH, (uint32_t)ctx);
    c[6] = g->res;
    if (host(c, 32) != 0) return -1;
    g->ctxmask |= 1u << (ctx - 1);
    return 0;
}

/* every resource of a program, and its context, when it ends */
void virtgpu_drm_release(uint32_t pid)
{
    if (!virtio_gpu_3d()) return;
    for (int i = 0; i < NGEM; i++) if (gem[i].used && gem[i].owner == pid) gem_free(&gem[i]);
    for (int i = 0; i < NCTX; i++)
        if (ctx_pid[i] == pid) {
            uint32_t c[8];
            memset(c, 0, sizeof(c));
            mkhdr(c, VG_CMD_CTX_DESTROY, (uint32_t)i + 1);
            host(c, 24);
            ctx_pid[i] = 0;
            for (int j = 0; j < NGEM; j++) gem[j].ctxmask &= ~(1u << i);
        }
}

/* the page at an mmap offset of the render node (handle << 28, plus the offset in the resource): its address, or 0 */
uint32_t virtgpu_drm_page(uint64_t off)
{
    gem_t *g = gem_get((uint32_t)(off >> OFF_SHIFT));
    uint64_t in = off & ((1ull << OFF_SHIFT) - 1);
    if (!g || in / PAGE_SIZE >= g->npg) return 0;
    return g->pg[in / PAGE_SIZE];
}

static void put_u32(uint64_t p, uint32_t v) { memcpy((void *)(uintptr_t)p, &v, 4); }
static uint32_t get_u32(uint64_t p) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)p, 4); return v; }
static uint64_t get_u64(uint64_t p) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)p, 8); return v; }

static int do_version(uint64_t arg)
{
    static const char name[] = "virtio_gpu", date[] = "0", desc[] = "virtio GPU";
    const char *s[3] = { name, date, desc };
    memset((void *)(uintptr_t)arg, 0, 12);                                      /* version 0.0.0: no fence file descriptors */
    for (int i = 0; i < 3; i++) {
        uint64_t lenp = arg + 16 + 16 * (uint64_t)i, bufp = lenp + 8;
        uint64_t cap = get_u64(lenp), buf = get_u64(bufp), n = strlen(s[i]);
        if (buf && cap) memcpy((void *)(uintptr_t)buf, s[i], n < cap ? n : cap);
        memcpy((void *)(uintptr_t)lenp, &n, 8);
    }
    return 0;
}

static int do_resource_create(uint64_t arg, uint32_t pid)
{
    uint32_t size = get_u32(arg + 48), npg = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!size || npg > MAX_PAGES) return -22;
    int ctx = ctx_of(pid, 1);
    if (!ctx) return -12;
    int gi;
    for (gi = 0; gi < NGEM && gem[gi].used; gi++) ;
    if (gi == NGEM) return -12;
    gem_t *g = &gem[gi];
    memset(g, 0, sizeof(*g));
    g->pg = (uint32_t *)malloc(npg * sizeof(uint32_t));
    if (!g->pg) return -12;
    for (uint32_t i = 0; i < npg; i++) {
        uint32_t ph = alloc_physical_page();
        if (!ph) { for (uint32_t k = 0; k < i; k++) free_physical_page(g->pg[k]); free(g->pg); memset(g, 0, sizeof(*g)); return -12; }
        memset(P2V(ph), 0, PAGE_SIZE);
        g->pg[i] = ph;
    }
    g->used = 1; g->owner = pid; g->size = size; g->npg = npg; g->res = next_res++;

    uint32_t *c = (uint32_t *)malloc(80);
    if (!c) { gem_free(g); return -12; }
    memset(c, 0, 80);
    mkhdr(c, VG_CMD_CREATE_3D, (uint32_t)ctx);
    c[6] = g->res;
    for (int i = 0; i < 10; i++) c[7 + i] = get_u32(arg + 4 * (uint64_t)i);     /* target, format, bind, width, height, depth, array size, last level, samples, flags */
    int r = host(c, 72);
    free(c);
    if (r != 0) {                                                                 /* the host refused it: only our pages are there to free */
        for (uint32_t i = 0; i < g->npg; i++) free_physical_page(g->pg[i]);
        free(g->pg); memset(g, 0, sizeof(*g));
        return -22;
    }

    /* the pages behind it: runs of pages that follow each other are one entry */
    uint32_t nent = 0;
    for (uint32_t i = 0; i < npg; i++) if (!i || g->pg[i] != g->pg[i - 1] + PAGE_SIZE) nent++;
    uint32_t len = 32 + 16 * nent;
    uint32_t *a = (uint32_t *)malloc(len);
    if (!a) { gem_free(g); return -12; }
    memset(a, 0, len);
    mkhdr(a, VG_CMD_ATTACH, 0);
    a[6] = g->res; a[7] = nent;
    uint32_t e = 0;
    for (uint32_t i = 0; i < npg; ) {
        uint32_t j = i + 1;
        while (j < npg && g->pg[j] == g->pg[j - 1] + PAGE_SIZE) j++;
        uint64_t addr = g->pg[i];
        memcpy(&a[8 + 4 * e], &addr, 8);
        a[8 + 4 * e + 2] = (j - i) * PAGE_SIZE;
        e++; i = j;
    }
    r = host(a, len);
    free(a);
    if (r != 0) { gem_free(g); return -22; }
    attach_to_ctx(g, ctx);
    put_u32(arg + 40, (uint32_t)gi + 1);                                        /* bo_handle */
    put_u32(arg + 44, g->res);                                                  /* res_handle */
    return 0;
}

static int do_transfer(uint64_t arg, uint32_t pid, int from_host)
{
    gem_t *g = gem_get(get_u32(arg));
    int ctx = ctx_of(pid, 1);
    if (!g || !ctx) return -2;
    uint32_t c[20];
    memset(c, 0, sizeof(c));
    mkhdr(c, from_host ? VG_CMD_FROM_HOST_3D : VG_CMD_TO_HOST_3D, (uint32_t)ctx);
    for (int i = 0; i < 6; i++) c[6 + i] = get_u32(arg + 4 + 4 * (uint64_t)i);   /* the box */
    uint64_t off = get_u32(arg + 32);
    memcpy(&c[12], &off, 8);
    c[14] = g->res; c[15] = get_u32(arg + 28); c[16] = get_u32(arg + 36); c[17] = get_u32(arg + 40);   /* resource, level, stride, layer stride */
    return host(c, 72) == 0 ? 0 : -22;
}

static int do_execbuffer(uint64_t arg, uint32_t pid)
{
    uint32_t flags = get_u32(arg), size = get_u32(arg + 4), nbo = get_u32(arg + 24);
    uint64_t cmd = get_u64(arg + 8), bos = get_u64(arg + 16);
    if (flags || !size || size > MAX_EXEC || (size & 3) || nbo > 4096) return -22;
    int ctx = ctx_of(pid, 1);
    if (!ctx) return -12;
    for (uint32_t i = 0; i < nbo; i++) {
        gem_t *g = gem_get(get_u32(bos + 4 * (uint64_t)i));
        if (!g) return -2;
        if (attach_to_ctx(g, ctx) != 0) return -22;
    }
    uint32_t *c = (uint32_t *)malloc(32 + size);
    if (!c) return -12;
    memset(c, 0, 32);
    mkhdr(c, VG_CMD_SUBMIT_3D, (uint32_t)ctx);
    c[6] = size;
    memcpy((uint8_t *)c + 32, (const void *)(uintptr_t)cmd, size);
    int r = host(c, 32 + size);
    free(c);
    return r == 0 ? 0 : -22;
}

/* 0 ok, a negative error, 1 not a DRM ioctl */
int virtgpu_drm_ioctl(uint32_t req, uint64_t arg, int (*wr_ok)(uint64_t, uint64_t))
{
    if (((req >> 8) & 0xff) != 'd') return 1;
    uint32_t nr = req & 0xff;
        if (!arg || !wr_ok(arg, 8)) return -14;
    proc_t *p = proc_current();
    uint32_t pid = p ? p->pid : 0;
    switch (nr) {
    case 0x00: return wr_ok(arg, 72) ? do_version(arg) : -14;
    case 0x0c: put_u32(arg + 8, 0); put_u32(arg + 12, 0); return 0;                                   /* GET_CAP: none of them (no dumb buffers, no prime) */
    case 0x0d: return 0;                                                                              /* SET_CLIENT_CAP */
    case 0x09: {                                                                                      /* GEM_CLOSE */
        gem_t *g = gem_get(get_u32(arg));
        if (!g) return -22;
        gem_free(g);
        return 0;
    }
    default: break;
    }
    if (!virtio_gpu_3d()) return -19;
    switch (nr) {
    case 0x41: {                                                                                      /* MAP */
        if (!wr_ok(arg, 16) || !gem_get(get_u32(arg + 8))) return -2;
        uint64_t off = (uint64_t)get_u32(arg + 8) << OFF_SHIFT;
        memcpy((void *)(uintptr_t)arg, &off, 8);
        return 0;
    }
    case 0x42: return wr_ok(arg, 40) ? do_execbuffer(arg, pid) : -14;
    case 0x43: {                                                                                      /* GETPARAM */
        uint64_t param = get_u64(arg), vp = get_u64(arg + 8), v = 0;
        if (!vp || !wr_ok(vp, 8)) return -14;
        if (param == 1 || param == 2) v = 1;                                                          /* 3D features, the capset query fix */
        else if (param == 7) v = virtio_gpu_capset_mask();                                            /* the capability sets */
                memcpy((void *)(uintptr_t)vp, &v, 8);
        return 0;
    }
    case 0x44: return wr_ok(arg, 56) ? do_resource_create(arg, pid) : -14;
    case 0x45: {                                                                                      /* RESOURCE_INFO */
        gem_t *g = gem_get(get_u32(arg));
        if (!g || !wr_ok(arg, 16)) return -2;
        put_u32(arg + 4, g->res); put_u32(arg + 8, g->size); put_u32(arg + 12, 0);
        return 0;
    }
    case 0x46: case 0x47: return wr_ok(arg, 44) ? do_transfer(arg, pid, nr == 0x46) : -14;
    case 0x48: return gem_get(get_u32(arg)) ? 0 : -2;                                                  /* WAIT: everything is done already */
    case 0x49: {                                                                                      /* GET_CAPS */
        uint32_t id = get_u32(arg), size = get_u32(arg + 16);
        uint64_t addr = get_u64(arg + 8);
        if (!addr || !size || size > 4096 || !wr_ok(addr, size)) return -14;
        uint8_t *k = (uint8_t *)malloc(size);
        if (!k) return -12;
        memset(k, 0, size);
        int n = virtio_gpu_capset(id, k, size);
                if (n < 0) { free(k); return -22; }
        memcpy((void *)(uintptr_t)addr, k, size);
        free(k);
        return 0;
    }
    case 0x4b: return 0;                                                                              /* CONTEXT_INIT: the program's context is made when it first needs it */
    default: return -25;
    }
}

