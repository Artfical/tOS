#ifndef ICH_H
#define ICH_H

#include <stdint.h>

/* ── Intel ICH AC97 (PCI class 04:01) ────────────────────────────────────────
   BAR0 = NAMBAR  (Native Audio Mixer, AC97 codec registers, I/O)
   BAR1 = NABMBAR (Native Audio Bus Master, DMA control, I/O)
   ─────────────────────────────────────────────────────────────────────────── */

/* NAMBAR (AC97 codec) register offsets – all 16-bit word access */
#define AC97_RESET          0x00
#define AC97_MASTER_VOL     0x02  /* 0x0000=max, bit15=mute, [14:8]=L att, [6:0]=R att */
#define AC97_HEADPHONE_VOL  0x04
#define AC97_MONO_VOL       0x06
#define AC97_PCM_OUT_VOL    0x18
#define AC97_EXT_AUDIO_ID   0x28
#define AC97_EXT_AUDIO_CTL  0x2A
#define AC97_FRONT_DAC_RATE 0x2C  /* PCM front DAC sample rate (VRA) */
#define AC97_EXT_AUDIO_VRA  0x0001

/* NABMBAR (bus master) PCM-out channel register offsets */
#define ICH_PCO_BDBAR   0x10  /* Buffer Descriptor List Base Address (32-bit) */
#define ICH_PCO_CIV     0x14  /* Current Index Value (byte, read-only) */
#define ICH_PCO_LVI     0x15  /* Last Valid Index (byte, writable) */
#define ICH_PCO_SR      0x16  /* Status Register (word) */
#define ICH_PCO_PICB    0x18  /* Position in Current Buffer (word, samples remaining) */
#define ICH_PCO_PIV     0x1A  /* Prefetched Index Value (byte) */
#define ICH_PCO_CR      0x1B  /* Control Register (byte) */

/* CR bits */
#define ICH_CR_RPBM     0x01  /* Run/Pause Bus Master */
#define ICH_CR_RR       0x02  /* Reset Registers (self-clearing) */
#define ICH_CR_LVBIE    0x04  /* Last Valid Buffer Interrupt Enable */
#define ICH_CR_FEIE     0x08  /* FIFO Error Interrupt Enable */
#define ICH_CR_IOCE     0x10  /* Interrupt On Completion Enable */

/* SR bits */
#define ICH_SR_DCH      0x01  /* DMA Controller Halted (done) */
#define ICH_SR_CELV     0x02  /* Current Equals Last Valid */
#define ICH_SR_LVBCI    0x04  /* Last Valid Buffer Completion Interrupt */
#define ICH_SR_BCIS     0x08  /* Buffer Completion Interrupt Status */
#define ICH_SR_FIFOE    0x10  /* FIFO Error */

/* Global registers (NABMBAR offsets) */
#define ICH_GLOB_CNT    0x2C  /* Global Control (32-bit) */
#define ICH_GLOB_STA    0x30  /* Global Status  (32-bit) */

/* GLOB_CNT bits (ICH4 / 82801 spec) */
#define ICH_GLOB_CNT_GIE     0x00000001  /* Global Interrupt Enable */
#define ICH_GLOB_CNT_COLD    0x00000002  /* Cold Reset: 0=assert, 1=deassert */
#define ICH_GLOB_CNT_WARM    0x00000004  /* Warm Reset (self-clearing) */
#define ICH_GLOB_CNT_ACLOFF  0x00000008  /* AC Link Off (0=active) */

/* GLOB_STA bits */
#define ICH_GLOB_STA_PCR     0x00000100  /* Primary Codec Ready (bit 8) */

/* BDL entry flags */
#define ICH_BDL_IOC     0x8000  /* Interrupt on Completion */
#define ICH_BDL_BUP     0x4000  /* Buffer Underrun Policy (play silence) */

/* Buffer Descriptor List entry – 8 bytes, packed */
typedef struct __attribute__((packed)) {
    uint32_t addr;      /* physical address of PCM buffer */
    uint16_t samples;   /* 16-bit samples in this buffer, two to a frame */
    uint16_t flags;     /* ICH_BDL_IOC | ICH_BDL_BUP */
} ich_bdl_entry_t;

#define ICH_BDL_ENTRIES   32

/* finds the card and gives it to pcmring; 0 = found */
int  ich_audio_init(void);

/* Returns 1 and fills vendor_id/device_id with the first class 04:01
 * PCI audio device found that wasn't a recognized Intel AC97 ID (e.g.
 * an Ensoniq ES1371, which some hypervisors including VMware default
 * to), or 0 if ich_audio_init() hasn't run yet or every class 04:01
 * device it saw was already a match. Lets `soundinfo` report which
 * chip is actually present without needing to grep the kernel log. */
int ich_audio_get_unsupported(uint16_t *vendor_id, uint16_t *device_id);

#endif
