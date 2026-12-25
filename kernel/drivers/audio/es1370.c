#include "es1370.h"
#include "pcmring.h"
#include "paging.h"
#include "pci.h"
#include "io.h"
#include "klog.h"
#include "debugmon.h"

#define CONTROL    0x00
#define STATUS     0x04
#define MEM_PAGE   0x0C
#define SRC        0x10                     /* ES1371: the sample rate converter's memory */
#define CODEC_1370 0x10
#define CODEC      0x14                     /* ES1371: AC97 */
#define LEGACY     0x18
#define SERIAL     0x20
#define DAC2_COUNT 0x28
#define DAC2_FRAME 0x38                     /* on page 12 */
#define DAC2_SIZE  0x3C

#define DAC2_EN    (1u << 5)
#define SYNC_RESET (1u << 14)
#define SRC_WRITE  (1u << 24)
#define SRC_BUSY   (1u << 23)
#define SRC_OFF    (1u << 22)
#define SRC_KEEP   (15u << 19)              /* off, and the three channels held */
#define SRC_DAC1   0x70
#define SRC_DAC2   0x74
#define CODEC_WIP  (1u << 30)

static uint16_t io;
static uint32_t ctrl;

static uint32_t in(uint16_t r) { return inl((uint16_t)(io + r)); }
static void out(uint16_t r, uint32_t v) { outl((uint16_t)(io + r), v); }

static void wait_ms(uint32_t ms) { uint64_t t = debugmon_uptime_ms64(); while (debugmon_uptime_ms64() - t <= ms) asm volatile("pause"); }

static uint32_t src_ready(void)
{
    uint32_t v = 0;
    for (int i = 0; i < 50000; i++) if (!((v = in(SRC)) & SRC_BUSY)) break;
    return v;
}

static void src_write(uint32_t reg, uint32_t v)
{
    out(SRC, (src_ready() & SRC_KEEP) | reg << 25 | (v & 0xFFFF) | SRC_WRITE);
}

static void ac97_write(uint32_t reg, uint32_t v)
{
    for (int i = 0; i < 50000 && (in(CODEC) & CODEC_WIP); i++) {}
    src_ready();
    out(CODEC, reg << 16 | v);
}

static void ak4531_write(uint32_t reg, uint32_t v)
{
    for (int i = 0; i < 50000 && (in(STATUS) & (1u << 8)); i++) {}
    outw((uint16_t)(io + CODEC_1370), (uint16_t)(reg << 8 | v));
}

static void open_1371(const pci_device_t *p)
{
    out(LEGACY, 0);
    if (p->device_id == 0x5880 || p->rev_id == 4 || (p->rev_id >= 6 && p->rev_id <= 9)) {
        out(STATUS, 1u << 29);              /* these hold their AC97 chip until told */
        wait_ms(20);
    }
    out(CONTROL, SYNC_RESET);
    in(CONTROL);
    wait_ms(1);
    out(CONTROL, 0);

    src_ready();
    out(SRC, SRC_OFF);
    for (uint32_t i = 0; i < 128; i++) src_write(i, 0);
    for (uint32_t c = SRC_DAC1; c <= SRC_DAC2; c += SRC_DAC2 - SRC_DAC1) {
        src_write(c, 16u << 4);
        src_write(c + 1, 16u << 10);        /* 48000 Hz: in and out are the same */
        src_write(c + 3, 0);
    }
    static const uint8_t volume[] = { 0x6C, 0x6D, 0x7C, 0x7D, 0x7E, 0x7F };
    for (uint32_t i = 0; i < sizeof(volume); i++) src_write(volume[i], 1u << 12);
    src_ready();
    out(SRC, 0);
    out(CODEC, 0);                          /* the AC97 chip starts afresh */
    wait_ms(50);
    ac97_write(0x26, 0);                    /* power */
    ac97_write(0x02, 0);                    /* master, headphones, what is played: 0 dB, not muted */
    ac97_write(0x04, 0);
    ac97_write(0x18, 0x0808);
    ctrl = 0;
}

static void open_1370(void)
{
    ak4531_write(0x16, 3); wait_ms(1);      /* not reset, powered */
    ak4531_write(0x17, 0);
    ak4531_write(0x00, 0); ak4531_write(0x01, 0);
    ak4531_write(0x02, 6); ak4531_write(0x03, 6);
    ak4531_write(0x10, 0x1F & ~0x01); ak4531_write(0x11, 0x3C);
    ctrl = 1u << 1 | (1411200u / 48000u - 2u) << 16;                 /* the codec is on; as near to 48000 Hz as it divides */
}

static void card_stop(void) { out(CONTROL, ctrl); }

static void card_start(void)
{
    card_stop();
    out(SERIAL, 2u << 19 | 3u << 2);        /* 16 bits, two channels, round and round */
    out(MEM_PAGE, 12);
    out(DAC2_FRAME, (uint32_t)V2P(pcm_ring));
    out(DAC2_SIZE, PCM_RING_FRAMES - 1);
    out(DAC2_COUNT, PCM_RING_FRAMES - 1);
    out(CONTROL, ctrl | DAC2_EN);
}

static uint32_t card_pos(void)
{
    out(MEM_PAGE, 12);
    return in(DAC2_SIZE) >> 16;
}

static const pcm_card_t the_card = { "Ensoniq AudioPCI", card_start, card_stop, card_pos };

int es1370_init(void)
{
    pci_device_t p[8];
    int n = pci_find_devices(0x04, 0x01, p, 8);
    for (int i = 0; i < n && i < 8; i++) {
        int old = p[i].vendor_id == 0x1274 && p[i].device_id == 0x5000;
        if (!old && !(p[i].vendor_id == 0x1274 && (p[i].device_id == 0x1371 || p[i].device_id == 0x5880))) continue;
        uint32_t bar = pci_get_bar(p[i].bus, p[i].device, p[i].func, 0);
        if (!(bar & 1) || !(bar & 0xFFC0u)) continue;
        io = (uint16_t)(bar & 0xFFC0u);
        uint32_t cmd = pci_read_config(p[i].bus, p[i].device, p[i].func, 4) & 0xFFFFu;
        pci_write_config(p[i].bus, p[i].device, p[i].func, 4, cmd | 0x405u);
        out(CONTROL, 0);
        out(SERIAL, 0);
        if (old) open_1370(); else open_1371(&p[i]);
        card_stop();
        pcm_attach(&the_card);
        klog_write(old ? "es1370: init OK\n" : "es1371: init OK\n");
        return 0;
    }
    return -1;
}
