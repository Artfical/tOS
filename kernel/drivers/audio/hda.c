#include "hda.h"
#include "pcmring.h"
#include "paging.h"
#include "pci.h"
#include "io.h"
#include "string.h"
#include "klog.h"
#include "debugmon.h"

/* controller registers */
#define GCAP      0x00
#define GCTL      0x08
#define STATESTS  0x0E
#define INTCTL    0x20
#define CORBLBASE 0x40
#define CORBWP    0x48
#define CORBRP    0x4A
#define CORBCTL   0x4C
#define CORBSIZE  0x4E
#define RIRBLBASE 0x50
#define RIRBWP    0x58
#define RINTCNT   0x5A
#define RIRBCTL   0x5C
#define RIRBSTS   0x5D
#define RIRBSIZE  0x5E
#define ICOI      0x60
#define ICII      0x64
#define ICIS      0x68
/* a stream's, from 0x80 + 0x20 * number */
#define SD_CTL    0x00
#define SD_STS    0x03
#define SD_LPIB   0x04
#define SD_CBL    0x08
#define SD_LVI    0x0C
#define SD_FMT    0x12
#define SD_BDPL   0x18
#define SD_BDPU   0x1C

/* what a codec is asked */
#define GET_PARAM   0xF0000u
#define GET_CONN    0xF0200u
#define GET_CONFIG  0xF1C00u
#define SET_SELECT  0x70100u
#define SET_POWER   0x70500u
#define SET_STREAM  0x70600u
#define SET_PIN     0x70700u
#define SET_EAPD    0x70C00u
#define SET_FORMAT  0x20000u
#define SET_AMP     0x30000u
#define P_NODES     0x04
#define P_FUNCTION  0x05
#define P_WIDGET    0x09
#define P_PIN       0x0C
#define P_AMP_IN    0x0D
#define P_CONNS     0x0E
#define P_AMP_OUT   0x12

#define W_DAC       0
#define W_MIXER     2
#define W_SELECTOR  3
#define W_PIN       4
#define W_TYPE(w)   (((w) >> 20) & 15u)
#define W_AMP_IN    (1u << 1)
#define W_AMP_OUT   (1u << 2)
#define W_AMP_OWN   (1u << 3)
#define W_DIGITAL   (1u << 9)
#define W_POWER     (1u << 10)

#define FORMAT      0x0011u                 /* 48000 Hz, 16 bits, 2 channels */
#define STREAM_TAG  1u
#define PIECES      8u                      /* of the ring, one entry of the list each */

typedef struct { uint64_t addr; uint32_t len, flags; } bdl_t;

static struct {
    uint32_t corb[256];
    uint64_t rirb[256] __attribute__((aligned(2048)));
} rings __attribute__((aligned(4096)));
static bdl_t bdl[PIECES] __attribute__((aligned(128)));

static volatile uint8_t *mmio;
static uint32_t sd, corb_n, rirb_n, rirb_at;
static int use_rings;
static uint32_t codec, group;               /* the codec's address (shifted to its place) and its audio function group */

static uint8_t  r8 (uint32_t o) { return *(volatile uint8_t  *)(mmio + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(mmio + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(mmio + o); }
static void w8 (uint32_t o, uint8_t v)  { *(volatile uint8_t  *)(mmio + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(mmio + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(mmio + o) = v; }

static void wait_ms(uint32_t ms) { uint64_t t = debugmon_uptime_ms64(); while (debugmon_uptime_ms64() - t <= ms) asm volatile("pause"); }

#define UNTIL(cond, ms) ({ uint64_t t_ = debugmon_uptime_ms64(); int ok_; while (!(ok_ = !!(cond)) && debugmon_uptime_ms64() - t_ <= (ms)) asm volatile("pause"); ok_; })

static uint32_t ring_size(uint32_t reg)
{
    uint8_t can = r8(reg);
    uint32_t code = (can & 0x40) ? 2 : (can & 0x20) ? 1 : 0;
    w8(reg, (uint8_t)code);
    return code == 2 ? 256 : code == 1 ? 16 : 2;
}

static void rings_on(void)
{
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    UNTIL(!(r8(CORBCTL) & 2) && !(r8(RIRBCTL) & 2), 20);
    memset(&rings, 0, sizeof(rings));
    uint64_t c = V2P(rings.corb), r = V2P(rings.rirb);
    w32(CORBLBASE, (uint32_t)c); w32(CORBLBASE + 4, (uint32_t)(c >> 32));
    w32(RIRBLBASE, (uint32_t)r); w32(RIRBLBASE + 4, (uint32_t)(r >> 32));
    corb_n = ring_size(CORBSIZE);
    rirb_n = ring_size(RIRBSIZE);
    w16(CORBWP, 0);
    w16(CORBRP, 0x8000);
    UNTIL(r16(CORBRP) & 0x8000, 5);         /* (some never show it) */
    w16(CORBRP, 0);
    UNTIL(!(r16(CORBRP) & 0x8000), 5);
    w16(RIRBWP, 0x8000);
    w16(RINTCNT, 1);
    rirb_at = 0;
    w8(RIRBCTL, 3);                         /* (with its interrupt, which INTCTL holds back: QEMU's stops after the first answer without it) */
    w8(CORBCTL, 2);
    use_rings = 1;
}

static int ask_ring(uint32_t cmd, uint32_t *answer)
{
    uint32_t at = (r8(CORBWP) + 1u) % corb_n;
    rings.corb[at] = cmd;
    asm volatile("" ::: "memory");
    w16(CORBWP, (uint16_t)at);
    for (;;) {
        if (!UNTIL(r8(RIRBWP) % rirb_n != rirb_at, 50)) return -1;
        rirb_at = (rirb_at + 1u) % rirb_n;
        uint64_t a = *(volatile uint64_t *)&rings.rirb[rirb_at];
        w8(RIRBSTS, 5);                     /* (a virtual controller waits for this before it answers again) */
        if (a >> 36 & 1) continue;          /* something the codec says by itself */
        *answer = (uint32_t)a;
        return 0;
    }
}

static int ask_direct(uint32_t cmd, uint32_t *answer)
{
    if (!UNTIL(!(r16(ICIS) & 1), 20)) return -1;
    w16(ICIS, 2);
    w32(ICOI, cmd);
    w16(ICIS, 1);
    if (!UNTIL(r16(ICIS) & 2, 20)) return -1;
    *answer = r32(ICII);
    w16(ICIS, 2);
    return 0;
}

static uint32_t ask(uint32_t nid, uint32_t verb)
{
    uint32_t cmd = codec | nid << 20 | verb, a = 0;
    if (use_rings) {
        if (ask_ring(cmd, &a) == 0) return a;
        w8(CORBCTL, 0);
        w8(RIRBCTL, 0);
        use_rings = 0;
        klog_write("hda: no answer through the rings, asking directly\n");
    }
    return ask_direct(cmd, &a) == 0 ? a : 0;
}

static uint32_t param(uint32_t nid, uint32_t p) { return ask(nid, GET_PARAM | p); }

/* the nodes this one can take its sound from */
static uint32_t sources(uint32_t nid, uint16_t *list, uint32_t max)
{
    uint32_t len = param(nid, P_CONNS), wide = len & 0x80, n = 0, prev = 0;
    len &= 0x7F;
    uint32_t per = wide ? 2 : 4, bits = wide ? 16 : 8, range = 1u << (bits - 1);
    for (uint32_t i = 0; i < len; i += per) {
        uint32_t a = ask(nid, GET_CONN | i);
        for (uint32_t k = 0; k < per && i + k < len; k++, a >>= bits) {
            uint32_t v = a & (range - 1);
            if (a & range) while (++prev < v && n < max) list[n++] = (uint16_t)prev;
            if (n < max) list[n++] = (uint16_t)v;
            prev = v;
        }
    }
    return n;
}

/* not muted, neither louder nor quieter (0 dB) */
static void amp(uint32_t nid, uint32_t widget, int in, uint32_t index)
{
    if (!(widget & (in ? W_AMP_IN : W_AMP_OUT))) return;
    uint32_t caps = param(widget & W_AMP_OWN ? nid : group, in ? P_AMP_IN : P_AMP_OUT);
    ask(nid, SET_AMP | (in ? 0x4000u : 0x8000u) | 0x3000u | index << 8 | (caps & 0x7F));
}

/* finds the way from a pin (or what feeds it) back to a converter and opens it */
static int open_way(uint32_t nid, int depth)
{
    uint32_t w = param(nid, P_WIDGET), type = W_TYPE(w);
    if (w & W_DIGITAL) return 0;
    if (type != W_DAC) {
        if (depth > 6 || (type != W_PIN && type != W_MIXER && type != W_SELECTOR) || (type == W_PIN && depth)) return 0;
        uint16_t from[32];
        uint32_t n = sources(nid, from, 32), i = 0;
        while (i < n && !open_way(from[i], depth + 1)) i++;
        if (i == n) return 0;
        if (n > 1 && type != W_MIXER) ask(nid, SET_SELECT | i);
        amp(nid, w, 1, type == W_MIXER || type == W_SELECTOR ? i : 0);
    }
    if (w & W_POWER) ask(nid, SET_POWER);
    amp(nid, w, 0, 0);
    if (type == W_DAC) {
        ask(nid, SET_FORMAT | FORMAT);
        ask(nid, SET_STREAM | STREAM_TAG << 4);
    }
    return 1;
}

/* 1 = the codec has an output that people can hear, and it is open */
static int codec_open(uint32_t address)
{
    codec = address << 28;
    uint32_t nodes = param(0, P_NODES), opened = 0;
    for (uint32_t g = nodes >> 16 & 0xFF, ge = g + (nodes & 0xFF); g < ge && !opened; g++) {
        if ((param(g, P_FUNCTION) & 0xFF) != 1) continue;            /* 1 = audio */
        group = g;
        ask(g, SET_POWER);
        wait_ms(10);
        uint32_t sub = param(g, P_NODES), first = sub >> 16 & 0xFF, end = first + (sub & 0xFF);
        for (int any = 0; any < 2 && !opened; any++)                 /* the second time: also what is not said to be an output */
            for (uint32_t n = first; n < end; n++) {
                uint32_t w = param(n, P_WIDGET);
                if (W_TYPE(w) != W_PIN || (w & W_DIGITAL)) continue;
                uint32_t can = param(n, P_PIN), cfg = ask(n, GET_CONFIG), what = cfg >> 20 & 15;     /* 0 line out, 1 speaker, 2 headphones */
                if (!(can & 1u << 4) || (!any && (what > 2 || cfg >> 30 == 1))) continue;
                if (!open_way(n, 0)) continue;
                ask(n, SET_PIN | 0x40u | ((can & 1u << 3) ? 0x80u : 0));
                if (can & 1u << 16) ask(n, SET_EAPD | 2u);           /* the amplifier outside */
                opened++;
            }
    }
    return opened != 0;
}

static void card_stop(void)
{
    w8(sd + SD_CTL, r8(sd + SD_CTL) & (uint8_t)~2u);
}

static void card_start(void)
{
    card_stop();
    for (int i = 0; i < 10000 && (r8(sd + SD_CTL) & 2); i++) {}
    w8(sd + SD_CTL, 1);                     /* reset */
    for (int i = 0; i < 10000 && !(r8(sd + SD_CTL) & 1); i++) {}
    w8(sd + SD_CTL, 0);
    for (int i = 0; i < 10000 && (r8(sd + SD_CTL) & 1); i++) {}
    uint64_t b = V2P(bdl);
    w32(sd + SD_BDPL, (uint32_t)b);
    w32(sd + SD_BDPU, (uint32_t)(b >> 32));
    w32(sd + SD_CBL, PCM_RING_BYTES);
    w16(sd + SD_LVI, PIECES - 1);
    w16(sd + SD_FMT, FORMAT);
    w8(sd + SD_STS, 0x1C);
    w8(sd + SD_CTL + 2, STREAM_TAG << 4);
    w8(sd + SD_CTL, 2);
}

static uint32_t card_pos(void) { return r32(sd + SD_LPIB) / 4u; }

static const pcm_card_t the_card = { "HD Audio", card_start, card_stop, card_pos };

static int controller_open(const pci_device_t *p)
{
    uint32_t low = pci_get_bar(p->bus, p->device, p->func, 0);
    uint64_t base = low & ~15u;
    if ((low & 6) == 4) base |= (uint64_t)pci_get_bar(p->bus, p->device, p->func, 1) << 32;
    if (!base || (low & 1)) return -1;
    uint32_t cmd = pci_read_config(p->bus, p->device, p->func, 4) & 0xFFFFu;
    pci_write_config(p->bus, p->device, p->func, 4, cmd | 0x406u);   /* memory, bus master, no interrupts */
    mmio = paging_map_mmio(base, 0x4000);
    if (!mmio) return -1;

    w32(GCTL, r32(GCTL) & ~1u);
    UNTIL(!(r32(GCTL) & 1), 100);
    wait_ms(1);
    w32(GCTL, r32(GCTL) | 1u);
    if (!UNTIL(r32(GCTL) & 1, 100)) return -1;
    wait_ms(2);                             /* the codecs say that they are there */
    w32(INTCTL, 0);
    uint16_t gcap = r16(GCAP), there = r16(STATESTS) & 0x7FFF;
    if (!(gcap >> 12)) return -1;           /* no stream that goes out */
    sd = 0x80u + 0x20u * (gcap >> 8 & 15u);
    rings_on();

    for (uint32_t i = 0; i < PIECES; i++) {
        bdl[i].addr = V2P(pcm_ring) + i * (PCM_RING_BYTES / PIECES);
        bdl[i].len = PCM_RING_BYTES / PIECES;
        bdl[i].flags = 0;
    }
    for (uint32_t a = 0; a < 15; a++) if ((there >> a & 1) && codec_open(a)) return 0;
    w32(GCTL, r32(GCTL) & ~1u);
    return -1;
}

int hda_init(void)
{
    pci_device_t p[4];
    int n = pci_find_devices(0x04, 0x03, p, 4);
    if (n > 4) n = 4;
    for (int i = 0; i < n; i++) {           /* a graphics card has one too, for the sound of its HDMI */
        if (controller_open(&p[i]) != 0) continue;
        pcm_attach(&the_card);
        klog_write("hda: init OK\n");
        return 0;
    }
    if (n) klog_write("hda: no analog output found\n");
    return -1;
}
