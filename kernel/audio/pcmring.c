#include "pcmring.h"
#include "debugmon.h"
#include "scheduler.h"
#include "io.h"
#include "string.h"

#define MASK      (PCM_RING_FRAMES - 1u)
#define QUEUE     6144u                     /* a program is at most this far ahead of the sound (128 ms) */
#define PREFILL   3072u                     /* the card starts when this much is there, or after 80 ms */
#define NEARLY    2400u                     /* less than this is queued: the next piece of a song may come */
#define SPARE     4800u                     /* a short sound leaves this much of the ring free */
#define GUARD     256u                      /* just behind the card: it may still be reading there */
#define TAIL      960u
#define LATE      960u                      /* where a program goes on that came too late */
#define STOP      24000u                    /* the card plays silence for half a second before it is stopped: a program that is a little late finds it running */

int16_t pcm_ring[PCM_RING_FRAMES * 2] __attribute__((aligned(4096)));

static const pcm_card_t *card;
static enum { IDLE, FILLING, RUNNING } state;
static uint64_t rd, wr;                     /* frames played and written since the card's start */
static uint64_t quiet;                      /* the ring is silent from wr up to here: all that has been played is, so a card stopped late repeats nothing */
static uint64_t since;                      /* ms: the first frame came (FILLING), the card started (RUNNING) */
static uint32_t last_pos;
static int by_clock;                        /* the card does not say where it is */
static uint32_t gain = 65536;

/* (all of these with interrupts off) */
static void advance(void)
{
    if (state != RUNNING) return;
    uint32_t p = card->pos() & MASK, d = (p - last_pos) & MASK;
    if (d < PCM_RING_FRAMES / 4 * 3) { rd += d; last_pos = p; }      /* (more: it went back by a little) */
    if (!rd || by_clock) {
        uint64_t ms = debugmon_uptime_ms64() - since;
        if (p) { if (by_clock) { by_clock = 0; last_pos = p; } }
        else if (ms > 1000) { by_clock = 1; last_pos = 0; if (ms * 48u > rd) rd = ms * 48u; }
    }
    if (rd >= wr + STOP) { card->stop(); state = IDLE; }
}

static void begin(void)
{
    rd = wr = quiet = 0;
    last_pos = 0;
    by_clock = 0;
    since = debugmon_uptime_ms64();
    state = FILLING;
}

static void go(void)
{
    card->start();
    since = debugmon_uptime_ms64();
    state = RUNNING;
}

static void hush(void)
{
    if (quiet < wr) quiet = wr;
    for (uint64_t end = rd + PCM_RING_FRAMES - GUARD; quiet < end;) {
        uint32_t at = (uint32_t)quiet & MASK, n = (uint32_t)(end - quiet);
        if (n > PCM_RING_FRAMES - at) n = PCM_RING_FRAMES - at;
        memset(pcm_ring + at * 2, 0, (size_t)n * 4);
        quiet += n;
    }
}

static inline int16_t scaled(int32_t s) { return (int16_t)(((int64_t)s * gain) >> 16); }

static inline int16_t both(int32_t a, int32_t b)
{
    a += b;
    return (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
}

void pcm_attach(const pcm_card_t *c) { card = c; }

int pcm_write(const int16_t *src, uint32_t n)
{
    if (!card) return -1;
    while (n) {
        uint64_t f = irq_save();
        advance();
        if (state == IDLE) begin();
        if (state == RUNNING && wr < rd) wr = rd + LATE;              /* it came late */
        uint32_t queued = (uint32_t)(wr - rd), take = queued < QUEUE ? QUEUE - queued : 0;
        if (!take) {
            if (state == FILLING) go();
            irq_restore(f);
            task_yield();
            continue;
        }
        if (take > n) take = n;
        if (take > 1024) take = 1024;
        hush();
        for (uint32_t i = 0; i < take; i++, wr++) {
            int16_t *o = pcm_ring + ((uint32_t)wr & MASK) * 2;
            o[0] = scaled(src[i * 2]);
            o[1] = scaled(src[i * 2 + 1]);
        }
        hush();
        if (state == FILLING && wr >= PREFILL) go();
        irq_restore(f);
        src += take * 2; n -= take;
    }
    return 0;
}

uint32_t pcm_queued(uint32_t *room)
{
    uint64_t f = irq_save();
    advance();
    uint32_t q = state != IDLE && wr > rd ? (uint32_t)(wr - rd) : 0;
    irq_restore(f);
    if (room) *room = q < QUEUE ? QUEUE - q : 0;
    return q;
}

void pcm_flush(void)
{
    uint64_t f = irq_save();
    if (state == FILLING) go();
    irq_restore(f);
}

int pcm_submit(const uint8_t *pcm8, uint32_t n)
{
    if (!card || !n) return -1;
    const uint32_t step = (uint32_t)(22050ull * 65536u / 48000u);
    uint64_t f = irq_save();
    advance();
    if (state == IDLE) begin();
    if (state == RUNNING && wr < rd) wr = rd + LATE;
    hush();
    uint64_t at = wr - rd > NEARLY ? rd + TAIL : wr, end = rd + PCM_RING_FRAMES - SPARE;
    for (uint32_t i = 0, frac = 0; i < n && at < end; at++) {
        int32_t a = ((int32_t)pcm8[i] - 128) * 256, b = i + 1 < n ? ((int32_t)pcm8[i + 1] - 128) * 256 : a;
        int16_t s = scaled(a + (int32_t)(((int64_t)(b - a) * frac) >> 16));
        int16_t *o = pcm_ring + ((uint32_t)at & MASK) * 2;
        if (at < wr) { o[0] = both(o[0], s); o[1] = both(o[1], s); }
        else { o[0] = o[1] = s; wr = at + 1; }
        frac += step;
        if (frac >= 65536u) { frac -= 65536u; i++; }
    }
    hush();
    if (state == FILLING) go();
    irq_restore(f);
    return 0;
}

int pcm_busy(void)
{
    uint64_t f = irq_save();
    advance();
    int busy = state != IDLE && wr > rd + NEARLY;
    irq_restore(f);
    return busy;
}

void pcm_stop(void)
{
    uint64_t f = irq_save();
    if (state == RUNNING) card->stop();
    state = IDLE;
    irq_restore(f);
}

void pcm_volume(uint8_t vol)
{
    if (vol > 100) vol = 100;
    gain = (uint32_t)vol * vol * 65536u / 10000u;                    /* (loudness is heard in steps, not in volts) */
}

void pcm_tick(void)
{
    static uint64_t last;
    if (state == IDLE) return;
    uint64_t now = debugmon_uptime_ms64();
    if (now - last < 5) return;             /* a task giving way comes through the timer's code too */
    last = now;
    uint64_t f = irq_save();
    if (state == FILLING && now - since > 80) go();
    else { advance(); if (state == RUNNING) hush(); }
    irq_restore(f);
}
