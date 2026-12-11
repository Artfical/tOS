#include "keyboard.h"
#include "usb_keyboard.h"
#include "isr.h"
#include "irq.h"
#include "io.h"
#include "terminal.h"
#include "gui.h"
#include "wm.h"
#include "net.h"
#include "scheduler.h"

static volatile char key_buffer[256];
static volatile uint8_t key_mods_buffer[256];   /* Shift (1), Ctrl (2), Alt (4) as they were when the key at that place was pressed */
static int last_pop_mods;                       /* the ones of the key keyboard_try_getchar gave last (0 after an arrow) */
static volatile int key_buffer_head = 0;
static volatile int key_buffer_tail = 0;
static volatile int special_buf[16];
static volatile int special_head = 0;
static volatile int special_tail = 0;

/* Raw press/release event queue: everything above (key_buffer,
 * special_buf) only ever tracks key *presses* -- fine for line-
 * editing/menus, but games (DOOM's platform layer wants both a press
 * and a matching release per key, e.g. to know when to stop moving)
 * need real key-up events too, which nothing here previously
 * recorded at all (`if (scancode & 0x80) return;` silently dropped
 * every break code). This queue is populated for every event
 * regardless of what else consumes it, so it doesn't disturb any
 * existing caller. */
typedef struct { uint8_t key; uint8_t pressed; } kbd_raw_event_t;
static volatile kbd_raw_event_t raw_queue[64];
static volatile int raw_head = 0;
static volatile int raw_tail = 0;

static void push_raw_event(uint8_t key, int pressed)
{
    int next = (raw_head + 1) % 64;
    if (next != raw_tail) {
        raw_queue[raw_head].key = key;
        raw_queue[raw_head].pressed = (uint8_t)pressed;
        raw_head = next;
    }
}

int keyboard_get_raw_event(uint8_t *key, int *pressed)
{
    /* Same focus gate every other input accessor here uses (see
     * keyboard_get_special()) -- without it, a windowed app using
     * this queue (e.g. DOOM opened as a desktop window rather than
     * the CLI `doom` command's fullscreen takeover) would keep
     * draining key events even while some other window has focus. */
    if (!wm_current_task_has_focus()) return 0;
    if (raw_head == raw_tail) return 0;
    *key = raw_queue[raw_tail].key;
    *pressed = raw_queue[raw_tail].pressed;
    raw_tail = (raw_tail + 1) % 64;
    return 1;
}

volatile int keyboard_hotkey, keyboard_hotkey_esc;

static int caps_lock = 0;
static int shift_pressed = 0;
static int shift_seen = 0;             /* Shift went down at some point since the start (held while booting: Recovery) */
static int ctrl_pressed = 0;
static int alt_pressed = 0;
static int extended = 0;
static int xterm_keys = 0;             /* a Linux program owns the terminal: keys come as xterm sequences */
volatile int interrupt_char = -1;
void (*interrupt_callback)(void) = NULL;
static int keyboard_layout = KBD_LAYOUT_US;

static const char scancode_lower_us[] = {
    0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

static const char scancode_upper_us[] = {
    0, 0, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

static const char scancode_lower_trq[] = {
    0, 0, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '*', '-', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 0xFD, 'o', 'p', 0xF0, 0xFC, '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', 0xFE, 'i', ',',
    0, ';', 'z', 'x', 'c', 'v', 'b', 'n', 'm', 0xF6, 0xE7, '.', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

static const char scancode_upper_trq[] = {
    0, 0, '!', '"', '^', '+', '%', '&', '/', '(', ')', '=', '?', '_', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xD0, 0xDC, '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xDE, 0xDD, ';',
    0, ':', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', 0xD6, 0xC7, '.', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.'
};

static const char *scancode_lower;
static const char *scancode_upper;

void keyboard_set_layout(int layout)
{
    keyboard_layout = layout;
    if (layout == KBD_LAYOUT_TRQ) {
        scancode_lower = scancode_lower_trq;
        scancode_upper = scancode_upper_trq;
    } else {
        scancode_lower = scancode_lower_us;
        scancode_upper = scancode_upper_us;
    }
}

int keyboard_get_layout(void)
{
    return keyboard_layout;
}

void keyboard_push_char(char c)
{
    int next = (key_buffer_head + 1) % 256;
    if (next != key_buffer_tail) {
        key_buffer[key_buffer_head] = c;
        key_mods_buffer[key_buffer_head] = (uint8_t)((shift_pressed ? 1 : 0) | (ctrl_pressed ? 2 : 0) | (alt_pressed ? 4 : 0));
        key_buffer_head = next;
    }
}

void keyboard_set_xterm(int on) { xterm_keys = on; }

static void push_xkey(uint8_t code)
{
    uint8_t mod = (uint8_t)((shift_pressed ? 1 : 0) | (alt_pressed ? 2 : 0) | (ctrl_pressed ? 4 : 0));
    keyboard_push_char((char)0xFF);
    keyboard_push_char((char)code);
    keyboard_push_char((char)mod);
}

static void push_special(uint8_t scancode)
{
    int next = (special_head + 1) % 16;
    if (next != special_tail) {
        if (scancode == 0x4B) special_buf[special_head] = 1;
        else if (scancode == 0x4D) special_buf[special_head] = 2;
        else if (scancode == 0x48) special_buf[special_head] = 3;
        else if (scancode == 0x50) special_buf[special_head] = 4;
        special_head = next;
    }
}

/* Raw-event key codes for non-ASCII keys (arrows), matching
 * push_special()'s existing 1=left/2=right/3=up/4=down convention so
 * both queues agree on what these numbers mean. */
#define RAWKEY_LEFT  1
#define RAWKEY_RIGHT 2
#define RAWKEY_UP    3
#define RAWKEY_DOWN  4

static void process_scancode(uint8_t scancode)
{
    if (scancode == 0xE0) { extended = 1; return; }

    if (extended) {
        extended = 0;
        if (scancode == 0x38) { alt_pressed = 1; return; }       /* right Alt / Option */
        if (scancode == 0xB8) { alt_pressed = 0; return; }
        uint8_t base = scancode & 0x7F;
        int is_release = (scancode & 0x80) != 0;
        if (scancode == 0x1D) { ctrl_pressed = 1; return; }       /* right Ctrl */
        if (scancode == 0x9D) { ctrl_pressed = 0; return; }
        if (!is_release && ctrl_pressed && (alt_pressed || !xterm_keys) &&
            (base == 0x4B || base == 0x4D || base == 0x48 || base == 0x50)) {
            keyboard_hotkey = base == 0x4B ? 1 : base == 0x4D ? 2 : base == 0x48 ? 3 : 4;
            return;
        }
        if (xterm_keys && !is_release) {
            uint8_t xk = 0;
            switch (base) {
                case 0x48: xk = XKEY_UP; break;    case 0x50: xk = XKEY_DOWN; break;
                case 0x4D: xk = XKEY_RIGHT; break; case 0x4B: xk = XKEY_LEFT; break;
                case 0x47: xk = XKEY_HOME; break;  case 0x4F: xk = XKEY_END; break;
                case 0x49: xk = XKEY_PGUP; break;  case 0x51: xk = XKEY_PGDN; break;
                case 0x52: xk = XKEY_INS; break;   case 0x53: xk = XKEY_DEL; break;
                default: break;
            }
            if (xk) { push_xkey(xk); return; }
        }
        if (scancode == 0x53) { keyboard_push_char(127); return; }
        int rawkey = 0;
        if (base == 0x4B) rawkey = RAWKEY_LEFT;
        else if (base == 0x4D) rawkey = RAWKEY_RIGHT;
        else if (base == 0x48) rawkey = RAWKEY_UP;
        else if (base == 0x50) rawkey = RAWKEY_DOWN;
        if (rawkey) push_raw_event((uint8_t)rawkey, !is_release);
        if (!is_release && (base == 0x48 || base == 0x50 || base == 0x4B || base == 0x4D)) {
            push_special(base);
        }
        return;
    }

    if (scancode == 0x2A || scancode == 0x36) { shift_pressed = 1; shift_seen = 1; return; }
    if (scancode == 0xAA || scancode == 0xB6) { shift_pressed = 0; return; }
    if (scancode == 0x1D) { ctrl_pressed = 1; return; }
    if (scancode == 0x9D) { ctrl_pressed = 0; return; }
    if (scancode == 0x38) { alt_pressed = 1; return; }
    if (scancode == 0xB8) { alt_pressed = 0; return; }
    if (scancode == 0x3A) { caps_lock = !caps_lock; return; }

    /* Raw press/release for every plain key, independent of the
     * shift/caps/ctrl-aware ASCII translation below -- a game wants
     * to know "the physical key bound to move-forward went up", not
     * "an uppercase W was typed". Uses the unshifted lowercase table
     * purely as a stable per-scancode identifier. */
    {
        uint8_t base = scancode & 0x7F;
        int is_release = (scancode & 0x80) != 0;
        uint8_t rawkey = 0;
        if (base == 0x01) rawkey = 27; /* Escape isn't in scancode_lower */
        else if (base < 0x53) rawkey = (uint8_t)scancode_lower[base];
        if (rawkey) push_raw_event(rawkey, !is_release);
    }

    if (scancode & 0x80) return;

    if (ctrl_pressed && shift_pressed && (alt_pressed || !xterm_keys)) {                                    /* Ctrl+Shift+3 / 4: a screenshot of all, of an area */
        if (scancode == 0x04) { keyboard_hotkey = 9; return; }
        if (scancode == 0x05) { keyboard_hotkey = 10; return; }
    }
    if (scancode == 0x3D && (alt_pressed || !xterm_keys)) { keyboard_hotkey = 5; return; }              /* F3 */
    if (scancode == 0x39 && ctrl_pressed && (alt_pressed || !xterm_keys)) { keyboard_hotkey = 7; return; }   /* Ctrl+Space */
    if (scancode == 0x0F && alt_pressed) { keyboard_hotkey = 8; return; }                                /* Alt+Tab */
    if (scancode == 0x01 && keyboard_hotkey_esc) { keyboard_hotkey = 6; return; }

    if (xterm_keys) {
        if (scancode == 0x01) { keyboard_push_char(27); return; }                    /* Escape */
        uint8_t xk = 0;
        if (scancode >= 0x3B && scancode <= 0x44) xk = (uint8_t)(XKEY_F1 + scancode - 0x3B);   /* F1..F10 */
        else if (scancode == 0x57) xk = XKEY_F1 + 10;
        else if (scancode == 0x58) xk = XKEY_F1 + 11;
        if (xk) { push_xkey(xk); return; }
    }

    if (scancode == 0x48 || scancode == 0x50 || scancode == 0x4B || scancode == 0x4D) {
        push_special(scancode);
        return;
    }

    char key = 0;
    if (scancode < 0x53) {
        if (shift_pressed)
            key = scancode_upper[scancode];
        else
            key = scancode_lower[scancode];

        if (key >= 'a' && key <= 'z' && caps_lock && !ctrl_pressed) key -= 32;
        else if (key >= 'A' && key <= 'Z' && caps_lock && !ctrl_pressed) key += 32;
        if (ctrl_pressed && key >= 'a' && key <= 'z') key -= 0x60;
        else if (ctrl_pressed && key >= 'A' && key <= 'Z') key -= 0x40;
    }
    if (key) {
        if (xterm_keys && alt_pressed) keyboard_push_char(27);                        /* Alt+key is ESC key */
        keyboard_push_char(key);
        if (interrupt_char >= 0 && key == (char)interrupt_char && interrupt_callback)
            interrupt_callback();
    }
}

/* Both of these used to unconditionally `sti` at the end -- fine for
 * keyboard_callback() (only ever reached with interrupts already on,
 * since it's an IRQ handler), but keyboard_poll() is also called from
 * keyboard_getchar(), which is reachable from a ring3 .t program's
 * blocking tos_read() (SYS_READ, entered via the int $0x80 interrupt
 * gate -- which auto-clears IF for the whole syscall so it can't be
 * preempted mid-handling). An unconditional `sti` here silently turned
 * interrupts back on in the middle of that syscall, letting the 100Hz
 * PIT timer (int $32) preempt right there -- a genuine nested hardware
 * interrupt, no explicit task_yield() call needed to trigger it. That
 * caused a real, reproducible GPF (corrupted ring3 register/stack state
 * on return) the moment a user typed into ssh.t's blocking hostname
 * prompt. Save/restore the actual incoming IF bit with pushfl/popfl
 * instead, so a caller that entered with interrupts already off (a
 * syscall handler) leaves with them off too. */
static void keyboard_callback(registers_t *regs)
{
    (void)regs;
    uint32_t flags;
    flags = irq_save();
    uint8_t status;
    while (((status = inb(0x64)) & 1) && !(status & 0x20))
        process_scancode(inb(0x60));
    if (flags & 0x200) asm volatile("sti");
}

static void keyboard_poll(void)
{
    uint32_t flags;
    flags = irq_save();
    uint8_t status = inb(0x64);
    if ((status & 1) && !(status & 0x20)) process_scancode(inb(0x60));
    if (flags & 0x200) asm volatile("sti");
}

int keyboard_data_available(void)
{
    return key_buffer_head != key_buffer_tail;
}

/* Non-blocking: polls the hardware once, and if a key is already
 * buffered, pops and returns it without waiting. Returns 1 and fills
 * *out on success, 0 if nothing is available right now -- for a
 * caller (like a video playback loop) that can't afford to block a
 * whole frame's timing budget waiting on keyboard_getchar(). */
int keyboard_try_getchar(char *out)
{
    keyboard_poll();
    if (key_buffer_head != key_buffer_tail) {
        *out = key_buffer[key_buffer_tail];
        last_pop_mods = key_mods_buffer[key_buffer_tail];
        key_buffer_tail = (key_buffer_tail + 1) % 256;
        return 1;
    }
    return 0;
}

/* the modifiers that were held when the key keyboard_try_getchar returned last was pressed: an app that gets a character can
 * tell Ctrl+T (the character 0x14) from the right arrow (also 0x14) with it, even if Ctrl is let go before the app looks */
int keyboard_last_mods(void) { return last_pop_mods; }

char keyboard_getchar(void)
{
    for (;;) {
        if (wm_current_task_has_focus() && key_buffer_head != key_buffer_tail) {
            char c = key_buffer[key_buffer_tail];
            key_buffer_tail = (key_buffer_tail + 1) % 256;
            return c;
        }
        if (!wm_current_task_has_focus()) {
            /* Used to call task_yield() (int $32) here -- but this
             * function is reachable from a ring3 .t program's
             * blocking tos_read() (SYS_READ, entered via int $0x80),
             * and firing a second software interrupt while already
             * inside that trap gate's handler is the same nested-
             * interrupt reentrancy class of bug previously suspected
             * (never confirmed) in tcp_connect()/arp_resolve()'s own
             * yielding retry loops -- confirmed here via a reproducible
             * GPF: a .t program's ring3 write right after tos_read()
             * returned faulted with a corrupted pointer, consistent
             * with clobbered register/stack state from a task switch
             * nested inside the syscall handler. Poll directly instead
             * of yielding -- still lets an unfocused window's task
             * back off from actually consuming input it won't get,
             * without re-entering the scheduler mid-syscall. */
            keyboard_poll();
            continue;
        }
        keyboard_poll();
        char usb_c;
        if (usb_keyboard_read(&usb_c)) {
            keyboard_push_char(usb_c);
        } else {
            /* Used to also call net_poll() here (and in the unfocused
             * branch above) to keep the network stack serviced while
             * idle at a keyboard prompt -- but this whole loop runs
             * from inside a ring3 syscall's int $0x80 handler (IF off
             * for the entire wait), and net_poll() -> nic_poll() ->
             * driver-specific rx handling adds real nested stack depth
             * on every single spin, on top of everything else already
             * live in that call chain. Not worth it just to avoid a
             * few hundred ms of DHCP/ARP staleness while a human is
             * mid-keystroke; dropped to keep this loop's stack
             * footprint as small as possible. */
            /* Used to `hlt` here to save power while waiting -- but hlt
             * only wakes up on an interrupt, and this function is
             * reachable from a ring3 .t program's blocking tos_read()
             * (SYS_READ, entered via the int $0x80 interrupt gate,
             * which keeps IF off for the whole syscall on purpose now
             * -- see keyboard_poll()'s own comment). Hitting this hlt
             * with interrupts genuinely off froze the entire VM on the
             * very first blocking read, before a key was ever pressed.
             * `pause` is a safe busy-wait hint that doesn't depend on
             * interrupts at all. */
            asm volatile("pause");
        }
    }
}

/* Blocking keyboard read for a ring3 .t program's SYS_READ (see
 * syscall.c) -- NOT the same wait as plain keyboard_getchar() above.
 *
 * The pure-polling design above (keyboard_poll() reading ports 0x60/
 * 0x64 directly, CPU interrupts held off for the whole syscall) was
 * built to dodge a real, confirmed bug: a hardware timer tick (int
 * $32) landing while the CPU was already inside int $0x80's own
 * trap-gate handler corrupted ring3 register/stack state on return.
 * It worked in every QEMU test. It also, on at least one real machine
 * (VMware), simply never saw a keystroke at all -- the serial log
 * shows tos_readline() printing its prompt and then nothing forever,
 * confirmed by a total VM freeze (even the guest's own clock/mouse
 * stopped), meaning this specific PS/2 controller's byte only ever
 * becomes visible through the real IRQ1 path, not through polling
 * ports 0x60/0x64 directly the way QEMU's controller allows.
 *
 * The actual danger was never "any interrupt at all" -- it was
 * specifically the *timer* (int $32) triggering a scheduler task
 * switch mid-syscall. IRQ1 (keyboard) just pushes a byte into
 * key_buffer and returns; it doesn't touch the scheduler and was
 * never the reentrancy risk. So: mask IRQ0 at the PIC itself (not the
 * CPU's IF flag), leave the CPU's interrupts genuinely enabled, and
 * `hlt`-wait for the real, hardware-delivered keyboard interrupt --
 * the same mechanism the kernel's own shell readline has always used
 * successfully, just with the one specific interrupt that caused
 * trouble kept out of the picture instead of all of them. */
int keyboard_tty_poll(uint8_t *out)
{
    if (!wm_current_task_has_focus()) return 0;
    if (key_buffer_head == key_buffer_tail) {
        char usb_c;
        if (usb_keyboard_read(&usb_c)) keyboard_push_char(usb_c);
    }
    if (key_buffer_head == key_buffer_tail) return 0;
    *out = (uint8_t)key_buffer[key_buffer_tail];
    key_buffer_tail = (key_buffer_tail + 1) % 256;
    return 1;
}

/* ^C or ^Z waiting in the keyboard queue (taken out of it): lets a program that never reads the terminal be interrupted or stopped */
int keyboard_tty_take_signal(uint8_t *out)
{
    if (!wm_current_task_has_focus()) return 0;
    if (key_buffer_head == key_buffer_tail) {
        char usb_c;
        if (usb_keyboard_read(&usb_c)) keyboard_push_char(usb_c);
    }
    int n = (key_buffer_head - key_buffer_tail + 256) % 256;
    for (int k = 0; k < n; k++) {
        int i = (key_buffer_tail + k) % 256;
        uint8_t c = (uint8_t)key_buffer[i];
        if (c == 0xFF) { k += 2; continue; }                 /* a key sequence: 0xFF, the key, the modifiers */
        if (c != 3 && c != 26) continue;
        for (int j = i; j != (key_buffer_head + 255) % 256; j = (j + 1) % 256) { key_buffer[j] = key_buffer[(j + 1) % 256]; key_mods_buffer[j] = key_mods_buffer[(j + 1) % 256]; }
        key_buffer_head = (key_buffer_head + 255) % 256;
        *out = c;
        return 1;
    }
    return 0;
}

char keyboard_getchar_ring3(void)
{
    if (wm_current_task_has_focus() && key_buffer_head != key_buffer_tail) {
        char c = key_buffer[key_buffer_tail];
        key_buffer_tail = (key_buffer_tail + 1) % 256;
        return c;
    }

    /* Masking IRQ0 at the PIC cannot cancel a timer interrupt already
     * in flight when the mask is applied, so the scheduler could still
     * preempt this task mid-wait -- and since the task never reaches
     * the code that restores the mask, IRQ0 would stay masked forever
     * and freeze the whole system. task_preempt_disable() instead makes
     * the guarantee at the one place that actually enforces it: the
     * scheduler itself skips switching away from this task, no matter
     * how many timer ticks land while we wait. */
    task_preempt_disable();
    asm volatile("sti");

    char c;
    for (;;) {
        if (wm_current_task_has_focus() && key_buffer_head != key_buffer_tail) {
            c = key_buffer[key_buffer_tail];
            key_buffer_tail = (key_buffer_tail + 1) % 256;
            break;
        }
        if (!wm_current_task_has_focus()) {
            asm volatile("pause");
            continue;
        }
        char usb_c;
        if (usb_keyboard_read(&usb_c)) {
            keyboard_push_char(usb_c);
            continue;
        }
        asm volatile("hlt");
    }

    task_preempt_enable();
    return c;
}

void keyboard_readline(char *buf, int max)
{
    int i = 0;
    for (;;) {
        gui_poll();
        char c = keyboard_getchar();
        if (c == '\n') {
            terminal_putchar('\n');
            buf[i] = '\0';
            return;
        } else if (c == '\b') {
            if (i > 0) {
                i--;
                terminal_putchar('\b');
                terminal_putchar(' ');
                terminal_putchar('\b');
            }
        } else if (c == 127) {
            if (i > 0) {
                i--;
                terminal_putchar('\b');
                terminal_putchar(' ');
                terminal_putchar('\b');
            }
        } else if (c == 3) {
            terminal_putchar('^');
            terminal_putchar('C');
            terminal_putchar('\n');
            buf[0] = '\0';
            return;
        } else if ((unsigned char)c >= ' ' && i < max - 1) {
            buf[i++] = c;
            terminal_putchar(c);
        }
    }
}

int keyboard_get_special(void)
{
    if (wm_current_task_has_focus() && special_head != special_tail) {
        int k = special_buf[special_tail];
        special_tail = (special_tail + 1) % 16;
        last_pop_mods = 0;
        return k;
    }
    return 0;
}

int keyboard_shift_held(void) { return shift_pressed; }
int keyboard_shift_seen(void) { return shift_seen; }
int keyboard_ctrl_held(void) { return ctrl_pressed; }
int keyboard_alt_held(void) { return alt_pressed; }

int keyboard_yesno(void)
{
    for (;;) {
        gui_poll();
        keyboard_poll();
        if (special_head != special_tail) {
            int k = special_buf[special_tail];
            special_tail = (special_tail + 1) % 16;
            if (k == 1) return 0;
            if (k == 2) return 1;
        }
        if (key_buffer_head != key_buffer_tail) {
            char c = key_buffer[key_buffer_tail];
            key_buffer_tail = (key_buffer_tail + 1) % 256;
            if (c == 'y' || c == 'Y') return 1;
            if (c == 'n' || c == 'N') return 0;
            if (c == '\n') return 2;
        }
        char usb_c;
        if (usb_keyboard_read(&usb_c)) {
            keyboard_push_char(usb_c);
        } else {
            net_poll();
            asm volatile("hlt");
        }
    }
}

void keyboard_init(void)
{
    keyboard_set_layout(KBD_LAYOUT_US);
    isr_register_handler(33, keyboard_callback);
    irq_ack(1);
    usb_keyboard_init();
}
