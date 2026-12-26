#ifndef PCMRING_H
#define PCMRING_H

#include <stdint.h>

/* The sound of a card that plays one buffer round and round (HDA, ES1370/ES1371): 16-bit stereo frames at 48000 Hz. The card only starts, stops and says
 * where it is; what is queued, mixed, silent or over is decided here. */
#define PCM_RING_FRAMES 16384u              /* 341 ms, 64 KB */
#define PCM_RING_BYTES  (PCM_RING_FRAMES * 4u)

typedef struct {
    const char *name;
    void     (*start)(void);                /* from the ring's first frame */
    void     (*stop)(void);
    uint32_t (*pos)(void);                  /* the frame it plays now, 0 .. PCM_RING_FRAMES - 1 */
} pcm_card_t;

extern int16_t pcm_ring[PCM_RING_FRAMES * 2];

void pcm_attach(const pcm_card_t *card);
int  pcm_write(const int16_t *frames, uint32_t n);          /* a program's sound: waits for room */
void pcm_flush(void);
uint32_t pcm_queued(uint32_t *room);                        /* frames written and not played yet; room: how many pcm_write takes without waiting */
int  pcm_submit(const uint8_t *pcm8, uint32_t n);           /* 8-bit mono 22050 Hz: after what is queued, or mixed into it when much is */
int  pcm_busy(void);
void pcm_stop(void);
void pcm_volume(uint8_t vol_0_100);
void pcm_tick(void);                                        /* from the timer: starts a short sound, stops the card when all has been played */

#endif
