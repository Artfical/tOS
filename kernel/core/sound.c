#include "sound.h"
#include "pcspkr.h"
#include "audio.h"

/* UI cues play as short synthesized PCM tones through whatever audio
 * backend Media Player uses (SB16/AC97) when one is available — the PC
 * speaker (port 0x61 + PIT channel 2) is only *emulated* by most
 * hypervisors and frequently isn't wired to the host's real speakers at
 * all (VirtualBox/VMware in particular), even though the emulation
 * itself works fine. Falls back to pcspkr_beep() when no sound card is
 * present, since that's still better than silence on real hardware
 * without SB16/AC97. */

static int enabled = 0;       /* the UI beeps are off unless `beep on` */
static int audio_ready = 0;

static uint8_t snd_buf[AUDIO_DMA_SIZE];

static void ensure_audio(void)
{
    if (audio_ready) return;
    audio_ready = 1;
    if (!audio_available()) audio_init();
}

static int fill_tone(uint8_t *buf, int off, int cap, uint32_t freq, uint32_t ms)
{
    int n = (int)((AUDIO_OUT_RATE * ms) / 1000U);
    if (off + n > cap) n = cap - off;
    if (n <= 0) return off;
    if (freq == 0) {
        for (int i = 0; i < n; i++) buf[off + i] = 128;
        return off + n;
    }
    int half_period = (int)(AUDIO_OUT_RATE / (freq * 2U));
    if (half_period < 1) half_period = 1;
    int toggle = 0, cnt = 0;
    for (int i = 0; i < n; i++) {
        buf[off + i] = toggle ? 176 : 80; /* moderate square-wave amplitude around center 128 */
        if (++cnt >= half_period) { cnt = 0; toggle = !toggle; }
    }
    return off + n;
}

/* Plays up to two tones back-to-back as a single PCM buffer (avoids
 * needing to block on audio_busy() between them), or a two-beep
 * pcspkr fallback if no sound card was found. */
static void play2(uint32_t f1, uint32_t ms1, uint32_t f2, uint32_t ms2)
{
    if (!enabled) return;
    ensure_audio();
    if (audio_available()) {
        int off = fill_tone(snd_buf, 0, AUDIO_DMA_SIZE, f1, ms1);
        off = fill_tone(snd_buf, off, AUDIO_DMA_SIZE, f2, ms2);
        audio_submit(snd_buf, (uint32_t)off);
    } else {
        pcspkr_beep(f1, ms1);
        if (f2) pcspkr_beep(f2, ms2);
    }
}

void sound_set_enabled(int on) { enabled = on ? 1 : 0; }
int  sound_get_enabled(void)   { return enabled; }

void sound_click(void) { play2(1800, 15, 0, 0); }
void sound_open(void)  { play2(660, 30, 990, 40); }
void sound_close(void) { play2(880, 30, 550, 40); }
void sound_error(void) { play2(220, 60, 220, 60); }
void sound_notify(void) { play2(1320, 40, 1760, 70); }

/* ---- sounds made from noise (tOS's own: nothing recorded, nothing borrowed) ----
 * 8-bit, 22050 Hz, up to what one buffer holds (about 185 ms). Only with a sound card: a speaker cannot play noise. */
static uint32_t rng = 0x2545F491u;
static int noise(void) { rng = rng * 1664525u + 1013904223u; return (int)(rng >> 24) - 128; }     /* -128 .. 127 */
static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* poof: a puff of air: noise whose top fades away (a low-pass that closes) under a quick swell and a long decay */
void sound_poof(void)
{
    if (!enabled) return;
    ensure_audio();
    if (!audio_available()) return;
    const int n = 3600;
    int lp = 0;
    for (int i = 0; i < n; i++) {
        int k = 150 - 130 * i / n;                                   /* the filter closes: 150/256 .. 20/256 */
        lp += (noise() - lp) * k >> 8;
        int env = i < 220 ? i * 255 / 220 : (n - i) * (n - i) / (n / 255 + 1) / (n / 255 + 1) * 255 / 65025;
        if (env > 255) env = 255;
        snd_buf[i] = clamp8(128 + (lp * env >> 8) * 2);
    }
    audio_submit(snd_buf, (uint32_t)n);
}

/* crumple: a soft thud, then paper: many short crackles of different sizes over a faint rustle */
void sound_trash(void)
{
    if (!enabled) return;
    ensure_audio();
    if (!audio_available()) return;
    const int n = 4000;
    int ph = 0, next = 700, click = 0, rustle = 0;
    for (int i = 0; i < n; i++) {
        int v = 0;
        if (i < 900) {                                               /* the thud: a low triangle, falling away */
            ph += 4 + (900 - i) / 300;
            int tri = (ph & 255) < 128 ? (ph & 255) * 2 - 128 : 383 - (ph & 255) * 2;
            v += tri * (900 - i) / 900 / 2;
        }
        if (i >= 700) {
            if (i >= next) {                                         /* a crackle: its size and the wait for the next are random */
                click = 40 + ((noise() + 128) * 90 >> 8);
                next = i + 25 + ((noise() + 128) * 110 >> 8);
            }
            int c = click > 0 ? noise() * click >> 7 : 0;
            if (click > 0) click -= 7;
            rustle += (noise() - rustle) * 60 >> 8;
            v += c + (rustle >> 3);
            int fade = (n - i) * 255 / (n - 700);
            v = v * fade >> 8;
        }
        snd_buf[i] = clamp8(128 + v);
    }
    audio_submit(snd_buf, (uint32_t)n);
}
