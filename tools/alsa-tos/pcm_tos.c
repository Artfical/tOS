/* An ALSA PCM plugin ("type tos") that plays through /dev/dsp: tOS has no ALSA kernel devices, but its sound card (AC97) takes
 * 16-bit stereo 48000 Hz frames written to /dev/dsp, OSS style. alsa.conf makes this the "default" PCM, so programs that use libasound
 * (Firefox's cubeb) have sound. The plugin takes mono or stereo, 8000 to 192000 Hz, 8-bit, 16-bit, 32-bit and float samples, and turns them
 * into what the card takes (nearest-neighbour-free: a linear resampler).
 *
 * The write to /dev/dsp waits until the sound card has room, which is what paces the program: the plugin says every frame it was
 * given has been played at once. With TOS_ALSA_REALPOS=1 (Wine, whose clock is the position of the sound) it says what has really been played, which
 * tOS tells since 0.9.188 (SNDCTL_DSP_GETODELAY); programs that poll the descriptor and expect room afterwards should not ask for that.
 *
 *   gcc -shared -fPIC -DPIC -O2 pcm_tos.c -o libasound_module_pcm_tos.so -lasound -lm */
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdarg.h>
#include <time.h>

typedef struct {
    snd_pcm_ioplug_t io;
    int fd;                        /* /dev/dsp */
    int nullfd;                    /* always ready to write: the descriptor a program polls */
    snd_pcm_uframes_t hw;          /* frames passed to the sound card, ever */
    double phase;                  /* resampling: where the next output frame is, in input frames after `last` */
    float last[2];                 /* the last input frame, as floats */
    int have_last;
    int real;                      /* TOS_ALSA_REALPOS, and tOS can say it */
    snd_pcm_uframes_t played;      /* it only goes forward */
} tos_t;

static FILE *dbglog;
static unsigned long n_transfer, n_pointer;
static long ms_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (long)(ts.tv_sec % 100000) * 1000 + ts.tv_nsec / 1000000; }
static int dbg_on(void) { return getenv("TOS_ALSA_DEBUG") || access("/tmp/tos-alsa-debug", F_OK) == 0; }
/* every line goes to /tmp/alsa-tos.log (a few per stream: opening, preparing, the first transfers);
 * to stderr only when debugging is on (the environment variable, or the file /tmp/tos-alsa-debug exists) */
static void dlog(const char *fmt, ...)
{
    char buf[256];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (!dbglog) dbglog = fopen("/tmp/alsa-tos.log", "a");
    if (dbglog) { fputs(buf, dbglog); fflush(dbglog); }
    if (dbg_on()) { fputs(buf, stderr); fflush(stderr); }
}
#define DBG(...) dlog(__VA_ARGS__)
static int tos_start(snd_pcm_ioplug_t *io) { (void)io; DBG("%ld start (transfers so far %lu)\n", ms_now(), n_transfer); return 0; }
static int tos_stop(snd_pcm_ioplug_t *io) { (void)io; DBG("%ld stop (transfers %lu, pointer calls %lu)\n", ms_now(), n_transfer, n_pointer); return 0; }
static int tos_prepare(snd_pcm_ioplug_t *io) { tos_t *t = io->private_data; t->hw = 0; t->played = 0; t->have_last = 0; DBG("prepare rate %u channels %u format %d period %lu buffer %lu\n", io->rate, io->channels, (int)io->format, (unsigned long)io->period_size, (unsigned long)io->buffer_size); return 0; }
static int tos_drain(snd_pcm_ioplug_t *io) { tos_t *t = io->private_data; DBG("%ld drain\n", ms_now()); ioctl(t->fd, 0x5001 /* SNDCTL_DSP_SYNC: what waits in the card's buffer is played */, 0); return 0; }

static snd_pcm_sframes_t tos_pointer(snd_pcm_ioplug_t *io)
{
    tos_t *t = io->private_data;
    n_pointer++;
    if (n_pointer <= 3 || n_pointer % 20000 == 0) DBG("%ld pointer call %lu: hw %lu\n", ms_now(), n_pointer, (unsigned long)t->hw);
    if (t->real) {
        int bytes = 0;
        const int lead = 3840 * 4;                                      /* 80 ms of what waits count as played: the program writes that much earlier, and a slow machine has no gaps */
        snd_pcm_uframes_t was = t->played;
        if (ioctl(t->fd, 0x80045017u, &bytes) == 0 && bytes >= 0) {
            bytes = bytes > lead ? bytes - lead : 0;
            snd_pcm_uframes_t wait = (snd_pcm_uframes_t)((unsigned long long)(bytes / 4) * io->rate / 48000u);
            if (t->hw > wait && t->hw - wait > t->played) t->played = t->hw - wait;
            if (t->played - was >= io->buffer_size) t->played = was + io->buffer_size - 1;      /* (a whole buffer at once looks like no movement to ALSA: the rest next time) */
        }
        return (snd_pcm_sframes_t)(t->played % io->buffer_size);
    }
    return (snd_pcm_sframes_t)(t->hw % io->buffer_size);
}

static float sample_of(const char *p, snd_pcm_format_t f)
{
    switch (f) {
    case SND_PCM_FORMAT_FLOAT_LE: { float v; memcpy(&v, p, 4); return v; }
    case SND_PCM_FORMAT_S32_LE: { int32_t v; memcpy(&v, p, 4); return (float)v / 2147483648.0f; }
    case SND_PCM_FORMAT_U8: return ((float)(unsigned char)p[0] - 128.0f) / 128.0f;
    default: { int16_t v; memcpy(&v, p, 2); return (float)v / 32768.0f; }
    }
}

static int16_t to_s16(float v)
{
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (int16_t)lrintf(v * 32767.0f);
}

static int write_all(int fd, const void *b, size_t n)
{
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, (const char *)b + done, n - done);
        if (w < 0) { if (errno == EINTR || errno == EAGAIN) continue; return -1; }
        done += (size_t)w;
    }
    return 0;
}

static snd_pcm_sframes_t tos_transfer(snd_pcm_ioplug_t *io, const snd_pcm_channel_area_t *areas, snd_pcm_uframes_t offset, snd_pcm_uframes_t size)
{
    tos_t *t = io->private_data;
    { static int first = 1; if (first) { first = 0; DBG("first transfer %lu frames (format %d rate %u ch %u)\n", (unsigned long)size, (int)io->format, io->rate, io->channels); } }
    const unsigned ch = io->channels;
    const unsigned bytes = (unsigned)snd_pcm_format_physical_width(io->format) / 8 * ch;
    const char *in = (const char *)areas->addr + (areas->first + areas->step * offset) / 8;
    const double step = (double)io->rate / 48000.0;                       /* input frames per output frame */
    int16_t out[2048 * 2];
    unsigned n = 0;
    snd_pcm_uframes_t i = 0;                                              /* the input frame after `last` that is next */
    if (!t->have_last) {
        for (unsigned c = 0; c < 2; c++) t->last[c] = sample_of(in, io->format);
        if (ch > 1) t->last[1] = sample_of(in + bytes / ch, io->format);
        t->have_last = 1; t->phase = 0;
    }
    /* output frame k sits at input position phase_k (0 = `last`, 1 = the first frame of this call...) */
    while (i < size) {
        const char *fr = in + (size_t)i * bytes;
        float cur[2];
        cur[0] = sample_of(fr, io->format);
        cur[1] = ch > 1 ? sample_of(fr + bytes / ch, io->format) : cur[0];
        while (t->phase < 1.0) {                                          /* between `last` and this frame */
            float a = (float)t->phase;
            out[n * 2] = to_s16(t->last[0] + (cur[0] - t->last[0]) * a);
            out[n * 2 + 1] = to_s16(t->last[1] + (cur[1] - t->last[1]) * a);
            if (++n == 2048) { if (write_all(t->fd, out, (size_t)n * 4) < 0) return -EIO; n = 0; }
            t->phase += step;
        }
        t->phase -= 1.0;
        t->last[0] = cur[0]; t->last[1] = cur[1];
        i++;
    }
    if (n && write_all(t->fd, out, (size_t)n * 4) < 0) { DBG("write /dev/dsp failed errno %d\n", errno); return -EIO; }
    t->hw += size;
    n_transfer++;
    if (n_transfer <= 5 || n_transfer % 2000 == 0) {                       /* (a sample of them: the time, how many, and how loud the first frame is) */
        int16_t peak = 0;
        for (unsigned k = 0; k < 64 && k < size; k++) { int16_t v = (int16_t)(sample_of(in + (size_t)k * bytes, io->format) * 32767.0f); if (v < 0) v = (int16_t)-v; if (v > peak) peak = v; }
        DBG("%ld transfer %lu: %lu frames -> hw %lu, first 64 frames peak %d\n", ms_now(), n_transfer, (unsigned long)size, (unsigned long)t->hw, (int)peak);
    }
    return (snd_pcm_sframes_t)size;
}

static int tos_close(snd_pcm_ioplug_t *io)
{
    DBG("%ld close (transfers %lu)\n", ms_now(), n_transfer);
    tos_t *t = io->private_data;
    if (t->fd >= 0) close(t->fd);
    if (t->nullfd >= 0) close(t->nullfd);
    free(t);
    return 0;
}

static const snd_pcm_ioplug_callback_t tos_cb = {
    .start = tos_start,
    .stop = tos_stop,
    .prepare = tos_prepare,
    .drain = tos_drain,
    .pointer = tos_pointer,
    .transfer = tos_transfer,
    .close = tos_close,
};

static void dbg(const char *what, int v) { DBG("%s %d\n", what, v); }

SND_PCM_PLUGIN_DEFINE_FUNC(tos)
{
    dbg("open, stream", (int)stream);
    snd_config_iterator_t i, next;
    (void)root;
    snd_config_for_each(i, next, conf) {
        snd_config_t *n = snd_config_iterator_entry(i);
        const char *id;
        if (snd_config_get_id(n, &id) < 0) continue;
        if (!strcmp(id, "comment") || !strcmp(id, "type") || !strcmp(id, "hint")) continue;
        SNDERR("Unknown field %s", id);
        return -EINVAL;
    }
    if (stream != SND_PCM_STREAM_PLAYBACK) return -ENODEV;            /* no recording */
    tos_t *t = calloc(1, sizeof(*t));
    if (!t) return -ENOMEM;
    t->fd = open("/dev/dsp", O_WRONLY);
    if (t->fd < 0) { int e = -errno; dbg("open /dev/dsp failed", e); free(t); return e; }
    dbg("opened /dev/dsp fd", t->fd);
    { const char *rp = getenv("TOS_ALSA_REALPOS"); int b; t->real = rp && *rp == '1' && ioctl(t->fd, 0x80045017u, &b) == 0; }
    t->nullfd = open("/dev/null", O_WRONLY);
    t->io.version = SND_PCM_IOPLUG_VERSION;
    t->io.name = "tOS sound";
    t->io.callback = &tos_cb;
    t->io.private_data = t;
    t->io.poll_fd = t->nullfd;
    t->io.poll_events = POLLOUT;
    t->io.mmap_rw = 0;
    int err = snd_pcm_ioplug_create(&t->io, name, stream, mode);
    if (err < 0) { close(t->fd); if (t->nullfd >= 0) close(t->nullfd); free(t); return err; }
    static const unsigned int access[] = { SND_PCM_ACCESS_RW_INTERLEAVED, SND_PCM_ACCESS_MMAP_INTERLEAVED };
    static const unsigned int format[] = { SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_U8 };
    snd_pcm_ioplug_set_param_list(&t->io, SND_PCM_IOPLUG_HW_ACCESS, 2, access);
    snd_pcm_ioplug_set_param_list(&t->io, SND_PCM_IOPLUG_HW_FORMAT, 4, format);
    snd_pcm_ioplug_set_param_minmax(&t->io, SND_PCM_IOPLUG_HW_CHANNELS, 1, 2);
    snd_pcm_ioplug_set_param_minmax(&t->io, SND_PCM_IOPLUG_HW_RATE, 8000, 192000);
    snd_pcm_ioplug_set_param_minmax(&t->io, SND_PCM_IOPLUG_HW_PERIOD_BYTES, 64, 131072);
    snd_pcm_ioplug_set_param_minmax(&t->io, SND_PCM_IOPLUG_HW_PERIODS, 2, 1024);
    snd_pcm_ioplug_set_param_minmax(&t->io, SND_PCM_IOPLUG_HW_BUFFER_BYTES, 128, 1048576);
    *pcmp = t->io.pcm;
    return 0;
}

SND_PCM_PLUGIN_SYMBOL(tos);
