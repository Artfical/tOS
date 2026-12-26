#include "mouse.h"
#include "usb_mouse.h"
#include "isr.h"
#include "irq.h"
#include "io.h"
#include "terminal.h"
#include "synaptics.h"
#include "alps.h"
#include "elantech.h"
#include "trackpoint.h"
#include "debugmon.h"
#include "keyboard.h"

#define MOUSE_IRQ 12
#define MOUSE_PORT 0x60
#define STATUS_PORT 0x64

static volatile int mouse_x = 40;
static volatile int mouse_y = 12;
static volatile uint8_t mouse_buttons = 0;
static volatile int mouse_click_pending = 0;
static volatile int mouse_rclick_pending = 0;
static int rclick_x = 0;
static int rclick_y = 0;
static volatile int click_x = 0;
static volatile int click_y = 0;
int mouse_initialized = 0;

static void mouse_wait(int type)
{
    int t = 100000;
    if (type == 0) {
        while (t-- && (inb(STATUS_PORT) & 2));
    } else {
        while (t-- && !(inb(STATUS_PORT) & 1));
    }
}

static void mouse_write(uint8_t val)
{
    mouse_wait(0);
    outb(STATUS_PORT, 0xD4);
    mouse_wait(0);
    outb(MOUSE_PORT, val);
}

static uint8_t mouse_read(void)
{
    mouse_wait(1);
    return inb(MOUSE_PORT);
}

static int mouse_packet_phase = 0;
static uint8_t mouse_packet[4];
static int syn_abs;                       /* a Synaptics pad in absolute mode: 6-byte packets, where the finger is */
static int gesture_pending;               /* a three-finger swipe, for mouse_get_gesture() */
static int gest_on, gest_fired, gest_x0, gest_y0;
static uint32_t gest_t0;
static uint8_t syn_pkt[6];
static int syn_phase;
static int mouse_has_wheel = 0;
static volatile int mouse_wheel_accum = 0;

#define MOUSE_SENS_DIV 4
static int accum_dx = 0;
static int accum_dy = 0;

/* The text desktop moves the pointer in character cells (80 x 25); the graphical one in
 * pixels, with a little acceleration so a 1280-pixel screen does not need a long desk. */
static int pixel_mode;
static int max_x = 80, max_y = 25;

void mouse_set_pixel_mode(int width, int height)
{
    pixel_mode = 1;
    max_x = width;
    max_y = height;
    mouse_x = width / 2;
    mouse_y = height / 2;
    accum_dx = accum_dy = 0;
}

static void mouse_apply_delta(int dx, int dy)
{
    int cell_dx, cell_dy;
    if (pixel_mode) {
        int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        /* small moves stay exact; faster ones speed up along a line that starts where they
         * leave off, instead of jumping to double at 7 counts */
        cell_dx = ax > 6 ? (dx < 0 ? -(2 * ax - 6) : 2 * ax - 6) : dx;
        cell_dy = ay > 6 ? (dy < 0 ? -(2 * ay - 6) : 2 * ay - 6) : dy;
    } else {
        accum_dx += dx;
        accum_dy += dy;
        cell_dx = accum_dx / MOUSE_SENS_DIV;
        cell_dy = accum_dy / MOUSE_SENS_DIV;
        accum_dx -= cell_dx * MOUSE_SENS_DIV;
        accum_dy -= cell_dy * MOUSE_SENS_DIV;
    }

    int nx = mouse_x + cell_dx;
    if (nx < 0) nx = 0;
    if (nx >= max_x) nx = max_x - 1;
    mouse_x = nx;

    int ny = mouse_y + cell_dy;
    if (ny < 0) ny = 0;
    if (ny >= max_y) ny = max_y - 1;
    mouse_y = ny;
}

static void mouse_process_packet(void)
{
    int dx = (int)(int8_t)mouse_packet[1];
    int dy = -(int)(int8_t)mouse_packet[2];
    mouse_apply_delta(dx, dy);

    mouse_buttons = mouse_packet[0] & 0x07;

    if ((mouse_packet[0] & 1) && !mouse_click_pending) {
        mouse_click_pending = 1;
        click_x = mouse_x;
        click_y = mouse_y;
    }

    if ((mouse_packet[0] & 2) && !mouse_rclick_pending) {
        mouse_rclick_pending = 1;
        rclick_x = mouse_x;
        rclick_y = mouse_y;
    }

    if (mouse_has_wheel) {
        /* IntelliMouse wheel byte: low nibble is a signed -8..7 motion
         * count (the upper nibble is used by some 5-button mice for
         * extra buttons, which we don't support, so it's masked off). */
        int8_t raw = (int8_t)(mouse_packet[3] & 0x0F);
        if (raw & 0x08) raw |= 0xF0;
        if (raw != 0) mouse_wheel_accum += raw;
    }
}

static void syn_abs_packet(void)
{
    syn_abs_t st;
    if (!synaptics_abs_decode(syn_pkt, &st)) return;
    if (st.fingers >= 3) {                               /* three fingers: a swipe, like on macOS; the pointer stays put */
        if (!gest_on) { gest_on = 1; gest_fired = 0; gest_x0 = st.x; gest_y0 = st.y; gest_t0 = debugmon_uptime_ms(); }
        else if (!gest_fired && debugmon_uptime_ms() - gest_t0 < 1500) {
            int dx = st.x - gest_x0, dy = st.y - gest_y0;
            int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
            if (adx > 170 && adx > ady) { gesture_pending = dx < 0 ? 1 : 2; gest_fired = 1; }
            else if (ady > 170 && ady > adx && dy < 0) { gesture_pending = 3; gest_fired = 1; }
        }
        return;
    }
    gest_on = 0;
    if (st.contact) {                                  /* the pointer is where the finger is */
        int nx = st.x * max_x / 1000, ny = st.y * max_y / 1000;
        mouse_x = nx < 0 ? 0 : nx >= max_x ? max_x - 1 : nx;
        mouse_y = ny < 0 ? 0 : ny >= max_y ? max_y - 1 : ny;
        accum_dx = accum_dy = 0;
    }
    mouse_buttons = (st.left ? 1 : 0) | (st.right ? 2 : 0);
    if (st.left && !mouse_click_pending) { mouse_click_pending = 1; click_x = mouse_x; click_y = mouse_y; }
    if (st.right && !mouse_rclick_pending) { mouse_rclick_pending = 1; rclick_x = mouse_x; rclick_y = mouse_y; }
}

/* one byte from the mouse */
static void mouse_byte(uint8_t data)
{
    if (syn_abs) {                                     /* a Synaptics absolute packet: six bytes, sync bits at 0 and 3 */
        if (!synaptics_abs_byte_ok(syn_phase, data)) {
            syn_phase = 0;
            if (!synaptics_abs_byte_ok(0, data)) return;
        }
        syn_pkt[syn_phase++] = data;
        if (syn_phase == 6) { syn_phase = 0; syn_abs_packet(); }
        return;
    }

    switch (mouse_packet_phase) {
        case 0:
            if (!(data & 0x08)) return;
            mouse_packet[0] = data;
            mouse_packet_phase = 1;
            break;
        case 1:
            mouse_packet[1] = data;
            mouse_packet_phase = 2;
            break;
        case 2:
            mouse_packet[2] = data;
            if (mouse_has_wheel) {
                mouse_packet_phase = 3;
                break;
            }
            mouse_packet_phase = 0;
            mouse_process_packet();
            break;
        case 3:
            mouse_packet[3] = data;
            mouse_packet_phase = 0;
            mouse_process_packet();
            break;
    }
}

static void mouse_callback(registers_t *regs)
{
    (void)regs;
    uint8_t status = inb(STATUS_PORT);
    if ((status & 0x21) == 0x21) mouse_byte(inb(MOUSE_PORT));
}

/* What the controller still holds: its interrupt comes when a byte arrives, and if one of them is lost no other byte (of the keyboard neither)
 * gets through until this one is read. */
static void ps2_poll(void)
{
    static int stuck;
    uint64_t f = irq_save();
    for (int i = 0; i < 64; i++) {
        uint8_t status = inb(STATUS_PORT);
        if ((status & 0x21) != 0x21) { stuck = (status & 1) ? stuck + 1 : 0; break; }
        mouse_byte(inb(MOUSE_PORT));
    }
    if (stuck > 3) { stuck = 0; keyboard_poll(); }       /* (a key's byte: normally its interrupt takes it at once) */
    irq_restore(f);
}

static void mouse_enable_irq12(void)
{
    mouse_wait(0);
    outb(STATUS_PORT, 0x20);
    mouse_wait(1);
    uint8_t config = inb(MOUSE_PORT);

    config |= 0x02;

    mouse_wait(0);
    outb(STATUS_PORT, 0x60);
    mouse_wait(0);
    outb(MOUSE_PORT, config);
}

/* Probes for known PS/2 touchpad/pointing-stick vendor extensions. Whatever
   is found (or not), we always fall through to standard PS/2 relative
   reporting below -- vendor absolute/extended packet formats are never
   enabled, since they can't be validated without real hardware. */
static void detect_touchpad(void)
{
    if (synaptics_detect() && synaptics_try_absolute()) {
        syn_abs = 1;
        terminal_writestring("mouse: Synaptics TouchPad (absolute mode)\n");
    } else if (alps_detect()) {
        terminal_writestring("mouse: ALPS TouchPad detected\n");
    } else if (elantech_detect()) {
        terminal_writestring("mouse: Elantech TouchPad detected\n");
    } else if (trackpoint_detect()) {
        terminal_writestring("mouse: TrackPoint detected\n");
    } else {
        terminal_writestring("mouse: standard PS/2 mouse\n");
    }
}

/* Standard "Microsoft IntelliMouse" wheel-enable handshake: setting the
 * sample rate to 200, then 100, then 80 in succession (without any other
 * command in between) is the documented magic sequence real PS/2 mice
 * and every common emulator (QEMU, VirtualBox, Bochs) recognize as a
 * request to start sending a 4th wheel-motion byte per packet. Querying
 * the device ID (0xF2) afterwards confirms it: 0x03 means the mouse
 * switched into wheel mode, 0x00 means it ignored the sequence (a plain
 * 3-byte mouse) and we keep using the original packet format. */
static int mouse_detect_wheel(void)
{
    mouse_write(0xF3); mouse_read();
    mouse_write(200);  mouse_read();
    mouse_write(0xF3); mouse_read();
    mouse_write(100);  mouse_read();
    mouse_write(0xF3); mouse_read();
    mouse_write(80);   mouse_read();

    mouse_write(0xF2);
    mouse_read();
    uint8_t id = mouse_read();
    return id == 3;
}

void mouse_init(void)
{
    asm volatile("cli");
    mouse_wait(0);
    outb(STATUS_PORT, 0xA8);
    mouse_wait(0);

    mouse_write(0xF6);
    mouse_read();

    mouse_enable_irq12();

    detect_touchpad();

    if (!syn_abs) {
        mouse_has_wheel = mouse_detect_wheel();
        if (mouse_has_wheel) terminal_writestring("mouse: scroll wheel detected\n");
    }

    mouse_write(0xF4);
    mouse_read();
    asm volatile("sti");

    isr_register_handler(32 + MOUSE_IRQ, mouse_callback);
    irq_ack(MOUSE_IRQ);

    mouse_initialized = 1;
    usb_mouse_init();
}

void mouse_poll(void)
{
    int dx, dy;
    uint8_t btns;
    if (mouse_initialized) ps2_poll();
    if (usb_mouse_read(&dx, &dy, &btns)) {
        mouse_apply_delta(dx, dy);          /* USB reports y growing downwards, like the screen */

        mouse_buttons = btns & 0x07;

        if ((btns & 1) && !mouse_click_pending) {
            mouse_click_pending = 1;
            click_x = mouse_x;
            click_y = mouse_y;
        }

        if ((btns & 2) && !mouse_rclick_pending) {
            mouse_rclick_pending = 1;
            rclick_x = mouse_x;
            rclick_y = mouse_y;
        }
    }
}

void mouse_get_state(int *x, int *y, uint8_t *buttons)
{
    if (x) *x = mouse_x;
    if (y) *y = mouse_y;
    if (buttons) *buttons = mouse_buttons;
}

int mouse_clicked(void)
{
    return mouse_click_pending;
}

int mouse_get_click(int *x, int *y)
{
    if (!mouse_click_pending) return 0;
    if (x) *x = click_x;
    if (y) *y = click_y;
    mouse_click_pending = 0;
    return 1;
}

int mouse_get_rclick(int *x, int *y)
{
    if (!mouse_rclick_pending) return 0;
    if (x) *x = rclick_x;
    if (y) *y = rclick_y;
    mouse_rclick_pending = 0;
    return 1;
}

int mouse_get_gesture(void)
{
    int g = gesture_pending;
    gesture_pending = 0;
    return g;
}

int mouse_get_wheel_delta(void)
{
    int d = mouse_wheel_accum;
    mouse_wheel_accum = 0;
    return d;
}
