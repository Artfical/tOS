#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

#define AUDIO_OUT_RATE  22050
#define AUDIO_OUT_BITS  8
#define AUDIO_OUT_CH    1
#define AUDIO_DMA_SIZE  4096

void  audio_init(void);
int   audio_available(void);
void  audio_set_volume(uint8_t vol);
int   audio_submit(const uint8_t *pcm, uint32_t len);
int   audio_busy(void);
void  audio_stop(void);
/* A program's sound (/dev/dsp): 16-bit stereo 48000 Hz frames, waiting for room; not on an SB16. 0 = taken, -1 = no such sound card */
int   audio_stream_write(const int16_t *frames, uint32_t n);
void  audio_stream_flush(void);
uint32_t audio_stream_queued(uint32_t *room);      /* frames written and not played yet; room: how many go in without waiting */
int   audio_stream_available(void);        /* 1 when a program's sound can be played (any card but an SB16) */

/* Returns a short string describing the active backend: "SB16", "AC97", "HD Audio", "Ensoniq AudioPCI" or "None" */
const char *audio_backend_name(void);

/* Macro for compile-time use is not possible (runtime); use the function above.
   This empty define silences the toolbar label at compile time if needed. */
#define AUDIO_BACKEND_NAME "Audio OK"

#endif
