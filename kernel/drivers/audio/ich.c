/*
 * ich.c – Intel ICH AC97 audio output driver
 *
 * Supports VirtualBox ICH AC97, QEMU -device AC97, real ICH southbridges.
 *
 * Key fix over original: GLOB_CNT bit 1 is the Cold Reset deassert bit,
 * NOT bit 0 (which is GIE). Wrong bit was causing codec to never wake up.
 */

#include "paging.h"
#include "ich.h"
#include "pcmring.h"
#include "pci.h"
#include "io.h"
#include "string.h"
#include "klog.h"

#define ICH_VENDOR  0x8086
static const uint16_t ich_devids[] = {
    0x2415, 0x2425, 0x2445, 0x2485, 0x24C5, 0x24D5,
    0x25A6, 0x266E, 0x27DE, 0x7195, 0
};

static int      g_unsupported_found = 0;
static uint16_t g_unsupported_vendor = 0;
static uint16_t g_unsupported_device = 0;

int ich_audio_get_unsupported(uint16_t *vendor_id, uint16_t *device_id)
{
    if (!g_unsupported_found) return 0;
    if (vendor_id) *vendor_id = g_unsupported_vendor;
    if (device_id) *device_id = g_unsupported_device;
    return 1;
}

/* ── I/O helpers ─────────────────────────────────────────────────────────── */
static uint8_t  bm8 (uint32_t b, uint8_t o) { return inb ((uint16_t)(b+o)); }
static void     bm8w(uint32_t b, uint8_t o, uint8_t  v){ outb((uint16_t)(b+o),v); }
static void     bm16w(uint32_t b,uint8_t o, uint16_t v){ outw((uint16_t)(b+o),v); }
static uint32_t bm32r(uint32_t b, uint8_t o){ return inl ((uint16_t)(b+o)); }
static void     bm32w(uint32_t b, uint8_t o, uint32_t v){ outl((uint16_t)(b+o),v); }

static uint16_t bm16r(uint32_t b, uint8_t o){ return inw((uint16_t)(b+o)); }
static uint16_t nam_r(uint32_t b, uint8_t r){ return inw((uint16_t)(b+r)); }
static void     nam_w(uint32_t b, uint8_t r, uint16_t v){ outw((uint16_t)(b+r),v); }

static void delay_us(int n)
{
    /* rough busy-wait: ~1 µs per iteration at ~1 GHz; n = microseconds */
    for (volatile int i = 0; i < n * 100; i++);
}

/* ── PCI bus master enable ───────────────────────────────────────────────── */
static void pci_bm_enable(uint8_t bus, uint8_t dev, uint8_t fn)
{
    uint32_t cmd = pci_read_config(bus, dev, fn, 0x04);
    cmd |= 0x05; /* I/O space + Bus Master */
    pci_write_config(bus, dev, fn, 0x04, cmd);
}

/* ── Init ────────────────────────────────────────────────────────────────── */
/* The ring of pcmring in 32 pieces, all of the list (VirtualBox and QEMU always go round 32). The card stops behind the last valid entry, so that
 * one is always moved to just behind where it is: every look at the position does. */
#define PIECE (PCM_RING_FRAMES / ICH_BDL_ENTRIES)

static uint32_t g_nabm;
static ich_bdl_entry_t bdl[ICH_BDL_ENTRIES] __attribute__((aligned(8)));

static void card_stop(void) { bm8w(g_nabm, ICH_PCO_CR, 0); }

static void card_start(void)
{
    card_stop();
    bm8w(g_nabm, ICH_PCO_CR, ICH_CR_RR);
    for (int i = 0; i < 10000 && (bm8(g_nabm, ICH_PCO_CR) & ICH_CR_RR); i++) {}
    bm8w(g_nabm, ICH_PCO_CR, 0);
    bm16w(g_nabm, ICH_PCO_SR, 0x1C);
    bm32w(g_nabm, ICH_PCO_BDBAR, (uint32_t)V2P(bdl));
    bm8w(g_nabm, ICH_PCO_LVI, ICH_BDL_ENTRIES - 1);
    bm8w(g_nabm, ICH_PCO_CR, ICH_CR_RPBM);
}

static uint32_t card_pos(void)
{
    uint32_t at, left;
    do {
        at = bm8(g_nabm, ICH_PCO_CIV) % ICH_BDL_ENTRIES;
        left = bm16r(g_nabm, ICH_PCO_PICB) / 2u;
    } while (at != bm8(g_nabm, ICH_PCO_CIV) % ICH_BDL_ENTRIES);
    bm8w(g_nabm, ICH_PCO_LVI, (uint8_t)((at + ICH_BDL_ENTRIES - 1) % ICH_BDL_ENTRIES));
    return at * PIECE + (left && left <= PIECE ? PIECE - left : 0);
}

static const pcm_card_t the_card = { "AC97", card_start, card_stop, card_pos };

int ich_audio_init(void)
{

    /* Find ICH AC97 on PCI */
    pci_device_t pdevs[4];
    int n = pci_find_devices(0x04, 0x01, pdevs, 4);
    if (!n) { klog_write("ich_ac97: no class 04:01 device\n"); return -1; }

    pci_device_t *pd = NULL;
    for (int i = 0; i < n && !pd; i++) {
        if (pdevs[i].vendor_id != ICH_VENDOR) continue;
        for (int j = 0; ich_devids[j] && !pd; j++)
            if (pdevs[i].device_id == ich_devids[j]) pd = &pdevs[i];
    }
    if (!pd) {
        /* Only Intel ICH's AC97 register layout (NAM/NABM at BAR0/1) is
         * supported here -- other class 04:01 audio controllers (e.g.
         * the Ensoniq ES1371 some hypervisors, including VMware,
         * default to) use a completely different programming interface
         * and would need their own driver. Log every non-matching
         * card's actual vendor/device ID so a future driver can target
         * the right chip instead of guessing. */
        for (int i = 0; i < n; i++) {
            if (!g_unsupported_found) {
                g_unsupported_found = 1;
                g_unsupported_vendor = pdevs[i].vendor_id;
                g_unsupported_device = pdevs[i].device_id;
            }
            char line[64]; int lp = 0;
            const char *p = "ich_ac97: unsupported audio dev vendor=0x";
            while (*p) line[lp++] = *p++;
            for (int k = 12; k >= 0; k -= 4) line[lp++] = "0123456789ABCDEF"[(pdevs[i].vendor_id >> k) & 0xF];
            p = " device=0x";
            while (*p) line[lp++] = *p++;
            for (int k = 12; k >= 0; k -= 4) line[lp++] = "0123456789ABCDEF"[(pdevs[i].device_id >> k) & 0xF];
            line[lp++] = '\n';
            line[lp] = '\0';
            klog_write(line);
        }
        klog_write("ich_ac97: no Intel AC97 device ID match\n");
        return -1;
    }

    pci_bm_enable(pd->bus, pd->device, pd->func);

    uint32_t nambar  = pci_get_bar(pd->bus, pd->device, pd->func, 0) & ~3U;
    uint32_t nabmbar = pci_get_bar(pd->bus, pd->device, pd->func, 1) & ~3U;
    if (!nambar || !nabmbar) { klog_write("ich_ac97: bad BARs\n"); return -1; }

    /* ── AC link cold reset ──────────────────────────────────────────────── *
     * GLOB_CNT bit 1 = Cold Reset deassert (0=assert/reset, 1=normal).
     * Step 1: assert reset (bit1=0), Step 2: deassert (bit1=1), wait ready. */
    uint32_t gcnt = bm32r(nabmbar, ICH_GLOB_CNT);
    gcnt &= ~(ICH_GLOB_CNT_COLD | ICH_GLOB_CNT_WARM | ICH_GLOB_CNT_ACLOFF);
    gcnt &= ~ICH_GLOB_CNT_GIE;          /* no interrupts */
    bm32w(nabmbar, ICH_GLOB_CNT, gcnt); /* assert cold reset */
    delay_us(10000);                     /* 10 ms */

    gcnt |= ICH_GLOB_CNT_COLD;          /* deassert cold reset → normal */
    bm32w(nabmbar, ICH_GLOB_CNT, gcnt);
    delay_us(50000);                     /* 50 ms: codec needs time to wake */

    /* Poll GLOB_STA bit 8 (Primary Codec Ready) up to ~500 ms */
    int ready = 0;
    for (int i = 0; i < 500 && !ready; i++) {
        if (bm32r(nabmbar, ICH_GLOB_STA) & ICH_GLOB_STA_PCR) ready = 1;
        else delay_us(1000);
    }
    if (!ready) {
        /* Some implementations don't set bit 8; try probing codec anyway */
        klog_write("ich_ac97: codec PCR timeout, continuing anyway\n");
    }

    /* ── Codec (AC97 mixer) reset and volume ────────────────────────────── */
    nam_w(nambar, AC97_RESET, 0);        /* reset AC97 codec */
    delay_us(10000);

    /* check codec responds (if all 0xFFFF → not ready) */
    uint16_t master = nam_r(nambar, AC97_MASTER_VOL);
    if (master == 0xFFFF) {
        klog_write("ich_ac97: codec not responding (0xFFFF)\n");
        return -1;
    }

    nam_w(nambar, AC97_MASTER_VOL,    0x0000); /* max volume, no mute */
    nam_w(nambar, AC97_HEADPHONE_VOL, 0x0000);
    nam_w(nambar, AC97_PCM_OUT_VOL,   0x0808); /* 0 dB (0 is 12 dB more) */

    /* ── VRA (Variable Rate Audio) ──────────────────────────────────────── */
    uint16_t ext_id = nam_r(nambar, AC97_EXT_AUDIO_ID);
    if (ext_id & AC97_EXT_AUDIO_VRA) {
        uint16_t ctl = nam_r(nambar, AC97_EXT_AUDIO_CTL);
        nam_w(nambar, AC97_EXT_AUDIO_CTL, ctl | AC97_EXT_AUDIO_VRA);
        nam_w(nambar, AC97_FRONT_DAC_RATE, 48000);
    }

    /* ── Reset PCM-out DMA channel ──────────────────────────────────────── */
    bm8w(nabmbar, ICH_PCO_CR, 0);
    bm8w(nabmbar, ICH_PCO_CR, ICH_CR_RR);
    delay_us(10000);
    bm8w(nabmbar, ICH_PCO_CR, 0);
    bm16w(nabmbar, ICH_PCO_SR, 0x1C);   /* clear status bits */

    for (uint32_t i = 0; i < ICH_BDL_ENTRIES; i++) {
        bdl[i].addr    = (uint32_t)V2P(pcm_ring) + i * PIECE * 4u;
        bdl[i].samples = PIECE * 2u;
        bdl[i].flags   = 0;
    }
    g_nabm = nabmbar;
    pcm_attach(&the_card);

    klog_write("ich_ac97: init OK\n");
    return 0;
}
