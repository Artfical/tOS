/* Synaptics PS/2 touchpad: detection, queries, absolute mode and packet decoding.
 *
 * The protocol (sliced commands, query numbers, mode bits, packet formats and the
 * sync-bit masks) follows Linux's psmouse Synaptics driver
 * (drivers/input/mouse/synaptics.c, synaptics.h and serio/libps2.c), which is
 * GPL-2.0-only; the logic is reimplemented here against tOS's own PS/2 helpers.
 * SPDX-License-Identifier: GPL-2.0-only */
#include "synaptics.h"
#include "io.h"
#include "klog.h"

#define AUX_DATA 0x60
#define AUX_STATUS 0x64

static void aux_wait_write(void)
{
    int t = 100000;
    while (t-- && (inb(AUX_STATUS) & 2));
}

static void aux_wait_read(void)
{
    int t = 100000;
    while (t-- && !(inb(AUX_STATUS) & 1));
}

static void aux_write(uint8_t val)
{
    aux_wait_write();
    outb(AUX_STATUS, 0xD4);
    aux_wait_write();
    outb(AUX_DATA, val);
}

static uint8_t aux_read(void)
{
    aux_wait_read();
    return inb(AUX_DATA);
}

/* "Sliced command": PS/2 mice ignore unknown commands, but Synaptics pads use this
 * Set-Scaling/Set-Resolution sequence to smuggle an extra command byte to the
 * touchpad firmware, 2 bits at a time, most significant pair first. */
static void sliced_command(uint8_t command)
{
    aux_write(0xE6); aux_read();
    for (int shift = 6; shift >= 0; shift -= 2) {
        uint8_t bits = (command >> shift) & 0x03;
        aux_write(0xE8); aux_read();
        aux_write(bits); aux_read();
    }
}

static void status_request(uint8_t out[3])
{
    aux_write(0xE9); aux_read();
    out[0] = aux_read();
    out[1] = aux_read();
    out[2] = aux_read();
}

/* one 24-bit answer (the three status bytes, first is most significant) */
static uint32_t syn_query(uint8_t cmd)
{
    uint8_t r[3];
    sliced_command(cmd);
    status_request(r);
    return ((uint32_t)r[0] << 16) | ((uint32_t)r[1] << 8) | r[2];
}

int synaptics_detect(void)
{
    sliced_command(0x00); /* SYN_QUE_IDENTIFY */
    uint8_t r[3];
    status_request(r);
    return r[1] == 0x47;
}

int synaptics_init(void)
{
    if (!synaptics_detect()) return -1;
    klog_write("synaptics: TouchPad detected, using standard PS/2 relative mode\n");
    return 0;
}

void synaptics_shutdown(void)
{
    klog_write("synaptics: shutdown\n");
}

/* ── absolute mode ──────────────────────────────────────────────────────────── */
#define SYN_QUE_IDENTIFY    0x00
#define SYN_QUE_CAPABILITIES 0x02
#define SYN_QUE_MODEL       0x03
#define SYN_QUE_EXT_CAPAB_0C 0x0c

#define SYN_BIT_ABSOLUTE_MODE 0x80
#define SYN_BIT_HIGH_RATE     0x40
#define SYN_BIT_DISABLE_GESTURE 0x04
#define SYN_BIT_W_MODE        0x01

#define SYN_PS_SET_MODE2 0x14

/* nominal ranges (valid for any sensor, per the interfacing guide) */
#define XMIN_NOMINAL 1472
#define XMAX_NOMINAL 5472
#define YMIN_NOMINAL 1408
#define YMAX_NOMINAL 4448
#define X_MAX_POSITIVE 8176
#define Y_MAX_POSITIVE 8176

static int abs_on, newabs, clickpad, multifinger, has_agm;

static void set_rate(uint8_t rate)
{
    aux_write(0xF3); aux_read();
    aux_write(rate); aux_read();
}

/* the mode byte goes in as a sliced command, then set-sample-rate with 0x14 applies it */
static void mode_cmd(uint8_t mode)
{
    sliced_command(mode);
    set_rate(SYN_PS_SET_MODE2);
}

int synaptics_try_absolute(void)
{
    if (abs_on) return 1;
    aux_write(0xF5); aux_read();                              /* reporting off while we talk */

    uint32_t identity = syn_query(SYN_QUE_IDENTIFY);
    if ((identity & 0xFF00) != 0x4700) return 0;              /* not a Synaptics pad */
    uint32_t model = syn_query(SYN_QUE_MODEL);
    uint32_t caps = syn_query(SYN_QUE_CAPABILITIES);
    newabs = !!(model & 0x80);                                /* SYN_MODEL_NEWABS */

    int extended = !!(caps & (1u << 23));                     /* SYN_CAP_EXTENDED */
    uint32_t ext0c = 0;
    if (extended && ((caps >> 20) & 7) >= 4)
        ext0c = syn_query(SYN_QUE_EXT_CAPAB_0C);
    clickpad = !!(ext0c & (1u << 20));                        /* SYN_CAP_CLICKPAD */
    multifinger = !!(caps & (1u << 1));                       /* SYN_CAP_MULTIFINGER */
    has_agm = !!(ext0c & ((1u << 19) | (1u << 11)));          /* SYN_CAP_ADV_GESTURE / IMAGE_SENSOR */

    set_rate(80);                                             /* high-rate packets */
    uint8_t mode = SYN_BIT_ABSOLUTE_MODE | SYN_BIT_HIGH_RATE | (extended ? SYN_BIT_W_MODE : 0);
    if ((identity & 0x0F) >= 4) mode |= SYN_BIT_DISABLE_GESTURE;   /* SYN_ID_MAJOR >= 4 (as Linux) */
    mode_cmd(mode);

    if (has_agm) {
        sliced_command(SYN_QUE_MODEL);
        set_rate(0xC8);
    }
    abs_on = 1;
    return 1;
}

int synaptics_abs_active(void) { return abs_on; }

/* sync bits each packet byte must carry (Linux synaptics_validate_byte) */
int synaptics_abs_byte_ok(int idx, uint8_t b)
{
    if (newabs) {
        if (idx == 0) return (b & 0xC8) == 0x80;
        if (idx == 3) return (b & 0xC8) == 0xC0;
        return 1;
    }
    if (idx == 0) return (b & 0xC0) == 0xC0;
    if (idx == 1) return (b & 0x60) == 0x00;
    if (idx == 3) return (b & 0xC0) == 0x80;
    if (idx == 4) return (b & 0x60) == 0x00;
    return 1;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int synaptics_abs_decode(const uint8_t buf[6], syn_abs_t *out)
{
    for (int i = 0; i < 6; i++) if (!synaptics_abs_byte_ok(i, buf[i])) return 0;
    int x, y, z, w, left, right;
    if (newabs) {
        w = (((buf[0] & 0x30) >> 2) | ((buf[0] & 0x04) >> 1) | ((buf[3] & 0x04) >> 2));
        if (has_agm && w == 2) return 0;                      /* an advanced-gesture packet (a second contact): not the primary position */
        x = (((buf[3] & 0x10) << 8) | ((buf[1] & 0x0f) << 8) | buf[4]);
        y = (((buf[3] & 0x20) << 7) | ((buf[1] & 0xf0) << 4) | buf[5]);
        z = buf[2];
        left = (buf[0] & 0x01) != 0;
        right = (buf[0] & 0x02) != 0;
        if (clickpad) left = ((buf[0] ^ buf[3]) & 0x01) != 0;   /* a clickpad's top-switch */
    } else {
        x = (((buf[1] & 0x1f) << 8) | buf[2]);
        y = (((buf[4] & 0x1f) << 8) | buf[5]);
        z = (((buf[0] & 0x30) << 2) | (buf[3] & 0x3F));
        w = (((buf[1] & 0x80) >> 4) | ((buf[0] & 0x04) >> 1));
        left = (buf[0] & 0x01) != 0;
        right = (buf[0] & 0x02) != 0;
    }
    if (x > X_MAX_POSITIVE) x -= 8192;                        /* wrapped edge values */
    else if (x == X_MAX_POSITIVE) x = XMAX_NOMINAL;
    if (y > Y_MAX_POSITIVE) y -= 8192;
    else if (y == Y_MAX_POSITIVE) y = YMAX_NOMINAL;
    y = (YMAX_NOMINAL + YMIN_NOMINAL) - y;                    /* the pad reports y from the bottom */
    out->x = (clampi(x, XMIN_NOMINAL, XMAX_NOMINAL) - XMIN_NOMINAL) * 1000 / (XMAX_NOMINAL - XMIN_NOMINAL);
    out->y = (clampi(y, YMIN_NOMINAL, YMAX_NOMINAL) - YMIN_NOMINAL) * 1000 / (YMAX_NOMINAL - YMIN_NOMINAL);
    out->contact = z > 0 && x > 1;
    out->fingers = !out->contact ? 0 : (multifinger && w <= 1) ? w + 2 : 1;
    out->left = left;
    out->right = right;
    return 1;
}
