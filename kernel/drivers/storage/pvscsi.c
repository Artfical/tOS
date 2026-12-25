/* VMware's paravirtual SCSI controller (15AD:07C0). One command at a time, looked at instead of waited for by interrupt. */
#include "scsi.h"
#include "pci.h"
#include "paging.h"
#include "memory.h"
#include "string.h"
#include "debugmon.h"
#include "scheduler.h"

#define COMMAND        0x0000
#define COMMAND_DATA   0x0004
#define INTR_STATUS    0x100C
#define INTR_MASK      0x2010
#define KICK_NON_RW    0x3014
#define KICK_RW        0x4018
#define CMD_RESET      1
#define CMD_RINGS      3

#define F_CDB_OUTSIDE  (1u << 1)
#define F_NONE         (1u << 2)
#define F_TO_HOST      (1u << 3)
#define F_TO_DEVICE    (1u << 4)

typedef struct { uint32_t req_prod, req_cons, req_log2, cmp_prod, cmp_cons, cmp_log2; } state_t;

typedef struct __attribute__((packed)) {
    uint64_t context, data, data_len, sense;
    uint32_t sense_len, flags;
    uint8_t cdb[16], cdb_len, lun[8], tag, bus, target, vcpu, unused[59];
} request_t;

typedef struct __attribute__((packed)) {
    uint64_t context, data_len;
    uint32_t sense_len;
    uint16_t host, scsi;
    uint32_t pad[2];
} completion_t;

static volatile uint8_t *mmio;
static volatile state_t *state;
static request_t *req;
static volatile completion_t *cmp;
static uint8_t *sense_page;
static uint64_t context;

static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(mmio + o) = v; }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(mmio + o); }

static int command(int target, const uint8_t *cdb, int cdb_len, void *data, uint32_t len, int dir, uint8_t *sense, uint32_t ms)
{
    uint32_t at = state->req_prod;
    request_t *r = &req[at & ((1u << state->req_log2) - 1)];
    memset(r, 0, sizeof(*r));
    memset(sense_page, 0, 32);
    r->context = ++context;
    r->data = len ? V2P(data) : 0;
    r->data_len = len;
    r->sense = V2P(sense_page);
    r->sense_len = 18;
    r->flags = dir == SCSI_READ ? F_TO_HOST : dir == SCSI_WRITE ? F_TO_DEVICE : F_NONE;
    memcpy(r->cdb, cdb, (size_t)cdb_len);
    r->cdb_len = (uint8_t)cdb_len;
    r->tag = 0x20;
    r->target = (uint8_t)target;
    asm volatile("" ::: "memory");
    state->req_prod = at + 1;
    asm volatile("mfence" ::: "memory");
    w32(dir == SCSI_NONE ? KICK_NON_RW : KICK_RW, 0);

    uint64_t since = debugmon_uptime_ms64();
    for (;;) {
        if (state->cmp_prod == state->cmp_cons) {
            uint64_t t = debugmon_uptime_ms64() - since;
            if (t > ms) return -1;
            if (t > 5 && task_current()) task_yield(); else asm volatile("pause");
            continue;
        }
        asm volatile("" ::: "memory");
        volatile completion_t *c = &cmp[state->cmp_cons & ((1u << state->cmp_log2) - 1)];
        uint64_t whose = c->context;
        int host = c->host, scsi = c->scsi;
        asm volatile("" ::: "memory");
        state->cmp_cons++;
        w32(INTR_STATUS, r32(INTR_STATUS));
        if (whose != context) continue;                      /* the answer to one that was given up */
        if (scsi) { memcpy(sense, sense_page, 18); return scsi; }
        return host == 0 || host == 0x0A || host == 0x0B || host == 0x0C ? 0 : -1;     /* (0C: less data than asked for) */
    }
}

static const scsi_hba_t hba = { "VMware Paravirtual SCSI", 16, 7, command };

const scsi_hba_t *pvscsi_init(void)
{
    pci_device_t p[8];
    int n = pci_find_devices(0x01, 0x00, p, 8), i = 0;
    while (i < n && !(p[i].vendor_id == 0x15AD && p[i].device_id == 0x07C0)) i++;
    if (i >= n) return 0;
    uint64_t base = 0;
    for (int b = 0; b < 6 && !base; b++) {
        uint32_t low = pci_get_bar(p[i].bus, p[i].device, p[i].func, b);
        int wide = !(low & 1) && (low & 6) == 4;
        if (!(low & 1)) base = low & ~15u;
        if (wide) base |= (uint64_t)pci_get_bar(p[i].bus, p[i].device, p[i].func, ++b) << 32;
    }
    if (!base) return 0;
    uint32_t cmd = pci_read_config(p[i].bus, p[i].device, p[i].func, 4) & 0xFFFFu;
    pci_write_config(p[i].bus, p[i].device, p[i].func, 4, cmd | 0x406u);
    mmio = paging_map_mmio(base, 0x8000);
    if (!mmio) return 0;

    uint64_t page[4];
    for (int k = 0; k < 4; k++) {
        page[k] = alloc_physical_page();
        if (!page[k]) return 0;
        memset((void *)P2V(page[k]), 0, 4096);
    }
    state = (volatile state_t *)P2V(page[0]);
    req = (request_t *)P2V(page[1]);
    cmp = (volatile completion_t *)P2V(page[2]);
    sense_page = (uint8_t *)P2V(page[3]);

    w32(COMMAND, CMD_RESET);
    w32(INTR_MASK, 0);
    w32(INTR_STATUS, r32(INTR_STATUS));
    static uint32_t rings[2 + 2 + 64 + 64];                  /* pages of requests and of answers, then where the state and they are (64 bits each) */
    memset(rings, 0, sizeof(rings));
    rings[0] = rings[1] = 1;
    rings[2] = (uint32_t)(page[0] >> 12); rings[3] = (uint32_t)(page[0] >> 44);
    rings[4] = (uint32_t)(page[1] >> 12); rings[5] = (uint32_t)(page[1] >> 44);
    rings[68] = (uint32_t)(page[2] >> 12); rings[69] = (uint32_t)(page[2] >> 44);
    w32(COMMAND, CMD_RINGS);
    for (uint32_t k = 0; k < sizeof(rings) / 4; k++) w32(COMMAND_DATA, rings[k]);
    if (state->req_log2 != 5 || state->cmp_log2 != 7) return 0;          /* it says how many entries a page has */
    return &hba;
}
