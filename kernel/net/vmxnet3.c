#include "vmxnet3.h"
#include "pci.h"
#include "net.h"
#include "memory.h"
#include "paging.h"
#include "string.h"
#include "debugmon.h"

/* the first piece of device memory */
#define INTR_MASK   0x000
#define TX_PROD     0x600
#define RX_PROD     0x800
#define RX_PROD2    0xA00
/* the second */
#define REVISION    0x00
#define UPT_VERSION 0x08
#define SHARED_LOW  0x10
#define SHARED_HIGH 0x18
#define COMMAND     0x20
#define MAC_LOW     0x28
#define MAC_HIGH    0x30

#define CMD_ACTIVATE 0xCAFE0000u
#define CMD_RESET    0xCAFE0002u
#define CMD_RX_MODE  0xCAFE0003u

#define TX_N   64u
#define RX2_N  32u                          /* the second ring, for the rest of long frames: not used, but it has to be there */
#define RX_MAX 1024u
#define BUF    2048u
#define GEN(d) ((d) >> 31)

typedef struct { uint64_t addr; uint32_t a, b; } desc_t;
typedef struct { uint32_t d[4]; } comp_t;

typedef struct {
    uint32_t magic, size;
    struct {
        uint32_t version, guest, revision, upt;
        uint64_t features, driver, queues;
        uint32_t driver_len, queues_len, mtu;
        uint16_t max_pieces;
        uint8_t tx_queues, rx_queues;
        uint32_t reserved[4];
    } misc;
    struct { uint8_t automask, count, event, level[25]; uint32_t ctrl, reserved[2]; } intr;
    struct { uint32_t mode; uint16_t mc_len, pad; uint64_t mc; uint32_t vlan[128]; } filter;
    struct { uint32_t version, len; uint64_t at; } rss, pm, plugin;
    uint32_t events, reserved, command[4];
    uint32_t more[32];
} shared_t;

typedef struct {
    struct { uint32_t deferred, threshold; uint64_t reserved; } ctrl;
    uint64_t ring, data, comp, driver, reserved;
    uint32_t ring_n, data_n, comp_n, driver_len;
    uint8_t intr, pad; uint16_t data_size; uint32_t pad2;
    uint8_t status_and_stats[176];
} txq_t;

typedef struct {
    struct { uint8_t update, pad[7]; uint64_t reserved; } ctrl;
    uint64_t ring[2], comp, driver, data;
    uint32_t ring_n[2], comp_n, driver_len;
    uint8_t intr, pad; uint16_t data_size; uint32_t pad2;
    uint8_t status_and_stats[176];
} rxq_t;

_Static_assert(sizeof(txq_t) == 256 && sizeof(rxq_t) == 256, "queue descriptors");

static volatile uint8_t *pt, *vd;
static shared_t *sh;
static txq_t *txq;
static volatile rxq_t *rxq;
static volatile desc_t *tx, *rx, *rx2;
static volatile comp_t *txc, *rxc;
static uint8_t *tx_buf, *rx_buf;
static uint32_t rx_n, rxc_n, tx_at, tx_done, rx_fill, txc_at, rxc_at;
static uint32_t tx_gen = 1, rx_gen = 1, txc_gen = 1, rxc_gen = 1;
static int up;

static void put(volatile uint8_t *base, uint32_t reg, uint32_t v) { *(volatile uint32_t *)(base + reg) = v; }
static uint32_t get(volatile uint8_t *base, uint32_t reg) { return *(volatile uint32_t *)(base + reg); }

static void *zeroed(size_t n)
{
    uint8_t *p = malloc(n + 512);
    if (!p) return 0;
    p = (uint8_t *)(((uintptr_t)p + 511) & ~(uintptr_t)511);
    memset(p, 0, n);
    return p;
}

static uint64_t bar(const pci_device_t *p, int *b)
{
    uint32_t low = pci_get_bar(p->bus, p->device, p->func, *b);
    uint64_t v = low & ~15u;
    if (low & 1) return 0;
    if ((low & 6) == 4) v |= (uint64_t)pci_get_bar(p->bus, p->device, p->func, ++*b) << 32;
    ++*b;
    return v;
}

int vmxnet3_init(void)
{
    pci_device_t p[4];
    int n = pci_find_devices(0x02, 0x00, p, 4), i = 0;
    while (i < n && !(p[i].vendor_id == 0x15AD && p[i].device_id == 0x07B0)) i++;
    if (i >= n || up) return -1;
    int b = 0;
    uint64_t first = bar(&p[i], &b), second = bar(&p[i], &b);
    if (!first || !second) return -1;
    uint32_t cmd = pci_read_config(p[i].bus, p[i].device, p[i].func, 4) & 0xFFFFu;
    pci_write_config(p[i].bus, p[i].device, p[i].func, 4, cmd | 0x406u);
    pt = paging_map_mmio(first, 0x1000);
    vd = paging_map_mmio(second, 0x1000);
    if (!pt || !vd) return -1;

    put(vd, COMMAND, CMD_RESET);
    if (!(get(vd, REVISION) & 1)) return -1;
    put(vd, REVISION, 1);
    if (!(get(vd, UPT_VERSION) & 1)) return -1;
    put(vd, UPT_VERSION, 1);
    uint32_t lo = get(vd, MAC_LOW), hi = get(vd, MAC_HIGH);
    for (int k = 0; k < 4; k++) net_mac[k] = (uint8_t)(lo >> (8 * k));
    net_mac[4] = (uint8_t)hi; net_mac[5] = (uint8_t)(hi >> 8);

    rx_n = (uint32_t)(((uint64_t)get_total_pages() * 4096u / 64u) / BUF) & ~31u;       /* a 64th of memory at most */
    if (rx_n > RX_MAX) rx_n = RX_MAX;
    if (rx_n < 64) rx_n = 64;
    rxc_n = rx_n + RX2_N;
    sh = zeroed(sizeof(*sh));
    uint8_t *q = zeroed(512);
    tx = zeroed(TX_N * 16); txc = zeroed(TX_N * 16); rx = zeroed(rx_n * 16); rx2 = zeroed(RX2_N * 16); rxc = zeroed(rxc_n * 16);
    uint8_t *tx_data = zeroed(TX_N * 128), *rest = zeroed(RX2_N * BUF);
    tx_buf = zeroed(TX_N * BUF); rx_buf = zeroed((size_t)rx_n * BUF);
    if (!sh || !q || !tx || !txc || !rx || !rx2 || !rxc || !tx_data || !rest || !tx_buf || !rx_buf) return -1;
    txq = (txq_t *)q; rxq = (volatile rxq_t *)(q + 256);

    /* a descriptor is the card's when its generation bit is the one of the round the card is in; one is always left out, so it never meets itself */
    for (uint32_t k = 0; k < rx_n; k++) { rx[k].addr = V2P(rx_buf + (size_t)k * BUF); rx[k].a = BUF | (k < rx_n - 1 ? 1u << 31 : 0); }
    for (uint32_t k = 0; k < RX2_N; k++) { rx2[k].addr = V2P(rest + (size_t)k * BUF); rx2[k].a = BUF | 1u << 14 | (k < RX2_N - 1 ? 1u << 31 : 0); }
    rx_fill = rx_n - 1;

    txq->ring = V2P((void *)(uintptr_t)tx); txq->data = V2P(tx_data); txq->comp = V2P((void *)(uintptr_t)txc);
    txq->ring_n = txq->data_n = txq->comp_n = TX_N;
    txq->data_size = 128;
    rxq->ring[0] = V2P((void *)(uintptr_t)rx); rxq->ring[1] = V2P((void *)(uintptr_t)rx2); rxq->comp = V2P((void *)(uintptr_t)rxc);
    rxq->ring_n[0] = rx_n; rxq->ring_n[1] = RX2_N; rxq->comp_n = rxc_n;

    sh->magic = 3133079265u;
    sh->size = sizeof(*sh);
    sh->misc.version = 0x01050000;
    sh->misc.guest = 2u | 1u << 2;                           /* 64 bits, and as Linux does it */
    sh->misc.revision = sh->misc.upt = 1;
    sh->misc.queues = V2P(q); sh->misc.queues_len = 512;
    sh->misc.mtu = 1500;
    sh->misc.tx_queues = sh->misc.rx_queues = 1;
    sh->intr.automask = 1; sh->intr.count = 1;
    sh->intr.ctrl = 1;                                       /* none, please */
    sh->filter.mode = 1u | 2u | 4u | 8u;                     /* what is for us, for groups, for all */
    sh->filter.vlan[0] = 1;
    asm volatile("mfence" ::: "memory");

    uint64_t at = V2P(sh);
    put(vd, SHARED_LOW, (uint32_t)at);
    put(vd, SHARED_HIGH, (uint32_t)(at >> 32));
    put(vd, COMMAND, CMD_ACTIVATE);
    if (get(vd, COMMAND) != 0) return -1;
    put(pt, INTR_MASK, 1);
    put(pt, RX_PROD, rx_fill);
    put(pt, RX_PROD2, RX2_N - 1);
    put(vd, COMMAND, CMD_RX_MODE);
    put(vd, MAC_LOW, lo);
    put(vd, MAC_HIGH, hi);
    up = 1;
    return 0;
}

static void reap(void)
{
    while (GEN(txc[txc_at].d[3]) == txc_gen) {
        asm volatile("" ::: "memory");
        tx_done = ((txc[txc_at].d[0] & 0xFFF) + 1) % TX_N;
        if (++txc_at == TX_N) { txc_at = 0; txc_gen ^= 1; }
    }
}

void vmxnet3_send(void *data, int len)
{
    if (!up || len <= 0) return;
    if (len > (int)BUF) len = BUF;
    uint64_t since = debugmon_uptime_ms64();
    for (reap(); (tx_at + 1) % TX_N == tx_done; reap())
        if (debugmon_uptime_ms64() - since > 20) return;     /* it takes nothing: lost, as on a cable */
    memcpy(tx_buf + (size_t)tx_at * BUF, data, (size_t)len);
    tx[tx_at].addr = V2P(tx_buf + (size_t)tx_at * BUF);
    tx[tx_at].b = 1u << 12 | 1u << 13;                       /* the end of the frame; tell when it is sent */
    asm volatile("" ::: "memory");
    tx[tx_at].a = (uint32_t)len | tx_gen << 14;
    if (++tx_at == TX_N) { tx_at = 0; tx_gen ^= 1; }
    asm volatile("mfence" ::: "memory");
    put(pt, TX_PROD, tx_at);
}

int vmxnet3_poll(uint8_t *buf, int max_len)
{
    if (!up) return 0;
    while (GEN(rxc[rxc_at].d[3]) == rxc_gen) {
        asm volatile("" ::: "memory");
        uint32_t d0 = rxc[rxc_at].d[0], d2 = rxc[rxc_at].d[2];
        if (++rxc_at == rxc_n) { rxc_at = 0; rxc_gen ^= 1; }
        uint32_t idx = d0 & 0xFFF, queue = d0 >> 16 & 0x3FF;
        int len = (int)(d2 & 0x3FFF), whole = (d0 >> 14 & 3) == 3, got = 0;
        if (queue || idx >= rx_n) continue;                  /* (the second ring) */
        if (whole && !(d2 & 1u << 14) && len >= 14 && len <= (int)BUF) {
            got = len > max_len ? max_len : len;
            memcpy(buf, rx_buf + (size_t)idx * BUF, (size_t)got);
        }
        while (rx_fill != idx) {                             /* the ones up to it are the card's again */
            rx[rx_fill].a = BUF | rx_gen << 31;
            if (++rx_fill == rx_n) { rx_fill = 0; rx_gen ^= 1; }
        }
        asm volatile("mfence" ::: "memory");
        if (rxq->ctrl.update) put(pt, RX_PROD, rx_fill);
        if (got) return got;
    }
    return 0;
}
