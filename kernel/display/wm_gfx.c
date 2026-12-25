#include "acpi_pm.h"
#include "wm.h"
#include "vgl.h"
#include "virtio_gpu.h"
#include "wm_internal.h"
#include "gfx.h"
#include "bochs.h"
#include "mouse.h"
#include "scheduler.h"
#include "string.h"
#include "memory.h"
#include "paging.h"
#include "cmos.h"
#include "net.h"
#include "sound.h"
#include "audio.h"
#include "fsbridge.h"
#include "debugmon.h"
#include "io.h"
#include "uiapp.h"
#include "keyboard.h"
#include "uihost.h"
#include "proc.h"
#include "imgload.h"
#include "auth.h"
#include "wm_notify.h"
#include "volumes.h"
#include "ramfs.h"
#include "bootsplash.h"
#include "update.h"
#include "ds.h"
#include "ds_press.h"
#include "klog.h"
#include "fbwin.h"
#include "tsc.h"
#include "ds_glass.h"

/*
 * The graphical desktop.
 *
 * A pixel framebuffer (Bochs/QEMU/VirtualBox VBE) at 1280x720 by default, composed in a back
 * buffer and copied out whole: wallpaper, windows with soft shadows and rounded corners, a
 * frosted top bar and dock, menus, an app launcher, and built-in Settings and About panels.
 *
 * Every existing app keeps working unchanged: they draw into an 80x23 character surface
 * (terminal.h), and a window here shows that surface with an anti-aliased monospace font.
 * Only the frame around it -- and the panels -- are drawn in pixels.
 *
 * The window list, focus, app start-up and the app-facing calls stay in wm.c; this file only
 * draws and turns the mouse into those same actions.
 */

#define TOPBAR_H    28
#define TITLE_H     34
#define RADIUS      10
#define DOCK_ICON   48
#define DOCK_PAD    10
#define DOCK_GAP    10
#define DOCK_H      (DOCK_ICON + 2 * DOCK_PAD)
#define DOCK_MARGIN 8
#define CW          UI_CELL_W
#define CH          UI_CELL_H
#define CPAD_X      10      /* space between the frame and the character grid */
#define CPAD_Y      6

/* colours */
#define C_TEXT       (ui_theme.text)
#define C_TEXT_DIM   (ui_theme.dim)
#define C_ACCENT     (ui_accent)
#define C_TITLE_ON   (ui_theme.title_on)
#define C_TITLE_OFF  (ui_theme.title_off)
#define C_MENU_BG    (ui_theme.menu)

/* the 16 VGA colours of the character surfaces, redrawn as a modern palette */
static const uint32_t pal[16] = {
    0x1A1B21, 0x3B82F6, 0x22C55E, 0x06B6D4, 0xEF4444, 0xD946EF, 0xF59E0B, 0xD4D4D8,
    0x71717A, 0x60A5FA, 0x4ADE80, 0x22D3EE, 0xF87171, 0xF0ABFC, 0xFDE047, 0xFAFAFA,
};

static bochs_device_t vdev;
static int SW, SH;
static uint32_t *lfb;
static uint32_t *back, *wall, *wall_blur, *scratch;
static gfx_surface_t bs;

static int mx, my;                    /* pointer, pixels */
static uint8_t prev_btn;
static int cur_x = -100, cur_y = -100;    /* where the cursor is drawn on screen */
static int hw_cursor;                     /* the display has its own pointer: it is moved, not drawn */
static int dirty = 1;
static int drag_dirty;          /* the window in the hand moved and nothing else changed */
static int chrome_dirty;        /* only the Dock or the bars changed (hover, the Dock swelling, a bounce): the windows under them are as they were */
static uint32_t win_dirty;     /* the windows (a bit per windows[] slot) whose contents changed, when that alone changed: only the top one is redrawn on its own */
static int session;     /* 0 the desktop, 1 tOS Recovery (no dock, no apps but its own), 2 the login window */
static int clock_x = -1000, clock_w;
static uint32_t last_frame_ms;
static int last_minute = -1;
static int ext_graphics;              /* another program owned the display last frame */

static window_t *drag_win, *resize_win;
static int drag_dx, drag_dy;
static uint32_t last_title_click_ms;
static window_t *last_title_click_win;

static int launcher_open;
#define MAX_SPACES 4
static int cur_space, nspaces = 1;    /* the Space being shown, and how many there are (Mission Control adds them) */
static int auto_dark;                 /* dark from 19:00 to 07:00 */
static int space_wall[MAX_SPACES] = { -1, -1, -1, -1 };   /* a wallpaper (0 to 2) of a Space of its own, or -1: the common one */
static void draw_overlays(void);
static int cc_is_open(void);
static void cc_toggle(void);
static void space_switch(int to);
static void fix_focus(void);
static int hover_dock = -1, hover_launch = -1, hover_menu = -1, hover_lights;
static int dock_magnify = 1;
static int dock_indicators = 1;       /* a dot under the apps that are open */
static int window_shadows = 1;
static int accent_choice;
static int wallpaper_choice;          /* 0 dusk (picture), 1 ocean, 2 graphite */
static int mouse_speed = 1;
static int eth_icon_x = -100;          /* where the Ethernet icon is in the top bar: a click opens Network */

/* ------------------------------------------------------------------ apps */

typedef struct {
    const char *id, *title, *icon;
    int kind, dock, panel;
    const char *pkg, *cmd;       /* dock 3 apps: the package folder (/system/pkg/<pkg>, default the id) and the command that starts it (default the id) */
} app_t;

enum { PANEL_SETTINGS = 1, PANEL_ABOUT = 2 };

static const app_t apps[] = {
    { "files",       "Files",         "files",      WIN_KIND_FILEMGR,     1, 0, 0, 0 },
    { "terminal",    "Terminal",      "terminal",   WIN_KIND_TERMINAL,    1, 0, 0, 0 },
    { "tfire",       "tFire",         "tfire",      WIN_KIND_NATIVE,      1, 0, 0, 0 },
    { "appstore",    "App Store",     "appstore",   WIN_KIND_NATIVE,      1, 0, 0, 0 },
    { "notepad",     "Notepad",       "notepad",    WIN_KIND_NOTEPAD,     1, 0, 0, 0 },
    { "calculator",  "Calculator",    "calculator", WIN_KIND_CALCULATOR,  1, 0, 0, 0 },
    { "paint",       "Paint",         "paint",      WIN_KIND_PAINT,       1, 0, 0, 0 },
    { "mediaplayer", "Music",         "media",      WIN_KIND_MEDIAPLAYER, 1, 0, 0, 0 },
    { "netmon",      "Network",       "netmon",     WIN_KIND_NETMON,      1, 0, 0, 0 },
    { "taskmgr",     "Activity",      "taskmgr",    WIN_KIND_TASKMGR,     1, 0, 0, 0 },
    { "settings",    "System Settings", "settings", WIN_KIND_NATIVE,      1, 0, 0, 0 },
    { "viewer",      "Image Viewer",  "viewer",     WIN_KIND_VIEWER,      1, 0, 0, 0 },
    { "pdf",         "PDF Viewer",    "pdf",        WIN_KIND_PDFVIEWER,   0, 0, 0, 0 },
    { "notes",       "Sticky Notes",  "sticky",     WIN_KIND_STICKYNOTES, 0, 0, 0, 0 },
    { "clock",       "Clock",         "clock",      WIN_KIND_CLOCK,       0, 0, 0, 0 },
    { "matlab",      "Material Lab",  "paint",      WIN_KIND_NATIVE,      0, 0, 0, 0 },
    { "diskutil",    "Disk Utility",  "diskmgr",    WIN_KIND_DISKMGR,     0, 0, 0, 0 },
    { "snake",       "Snake",         "snake",      WIN_KIND_SNAKE,       0, 0, 0, 0 },
    { "2048",        "2048",          "2048",       WIN_KIND_2048,        0, 0, 0, 0 },
    { "doom",        "DOOM",          "doom",       WIN_KIND_DOOM,        0, 0, 0, 0 },
    { "firefox",     "Firefox",       "firefox",    WIN_KIND_NATIVE,      3, 0, 0, 0 },      /* (dock 3: in the Dock while it is open or installed; a Linux program window the window manager named so) */
    /* the LibreOffice package's programs: each has its own window class, so its own Dock icon (tools/tos-wm.c) */
    { "libreoffice-writer",  "Writer",  "libreoffice-writer",  WIN_KIND_NATIVE, 3, 0, "libreoffice", "lowriter" },
    { "libreoffice-calc",    "Calc",    "libreoffice-calc",    WIN_KIND_NATIVE, 3, 0, "libreoffice", "localc" },
    { "libreoffice-impress", "Impress", "libreoffice-impress", WIN_KIND_NATIVE, 3, 0, "libreoffice", "loimpress" },
    { "libreoffice-draw",    "Draw",    "libreoffice-draw",    WIN_KIND_NATIVE, 3, 0, "libreoffice", "lodraw" },
    { "libreoffice-math",    "Math",    "libreoffice-math",    WIN_KIND_NATIVE, 3, 0, "libreoffice", "lomath" },
    { "vlc",         "VLC",           "vlc",        WIN_KIND_NATIVE,      3, 0, 0, 0 },
    { "geany",       "Geany",         "geany",      WIN_KIND_NATIVE,      3, 0, 0, 0 },
    { "@about",      "About tOS",     "about",      WIN_KIND_PANEL,       0, PANEL_ABOUT, 0, 0 },
};
#define NAPPS ((int)(sizeof(apps) / sizeof(apps[0])))

/* the Dock: what is being done to it (all of it described with the Dock's code below) */
static const app_t *bounce_app;                       /* an icon that jumps while its app starts */
static uint32_t bounce_ms;

static const char *app_pkg(const app_t *a) { return a->pkg ? a->pkg : a->id; }
static const char *app_cmd(const app_t *a) { return a->cmd ? a->cmd : a->id; }

/* does this command (or package) open a window of its own? Then the Terminal it starts in need not be seen */
int wm_gfx_cmd_has_window(const char *command)
{
    for (int i = 0; i < NAPPS; i++) if (apps[i].dock == 3 && (!strcmp(app_cmd(&apps[i]), command) || !strcmp(app_pkg(&apps[i]), command))) return 1;
    return 0;
}

static const app_t *app_for_window(const window_t *w)
{
    if (w->kind == WIN_KIND_NATIVE) {
        const uiapp_t *ap = w->native;
        if (ap && ap->icon[0])                         /* a Linux program the window manager knows by name: that app's icon and Dock place */
            for (int i = 0; i < NAPPS; i++) if (!strcmp(apps[i].id, ap->icon)) return &apps[i];
        for (int i = 0; i < NAPPS; i++) if (ap && !strcmp(apps[i].id, ap->cls->id)) return &apps[i];
        return 0;
    }
    for (int i = 0; i < NAPPS; i++) {
        if (apps[i].kind != w->kind) continue;
        if (w->kind == WIN_KIND_PANEL && apps[i].panel != w->panel) continue;
        return &apps[i];
    }
    return 0;
}

static const gfx_image_t *icon(const char *key, int big)
{
    char name[32] = "icon48_";
    if (!big) { name[4] = '2'; name[5] = '0'; }
    strcpy(name + 7, key);
    return gfx_image(name);
}

static void open_panel(int panel, const char *title)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].open && windows[i].kind == WIN_KIND_PANEL && windows[i].panel == panel) {
            wm_focus_window(&windows[i]);
            return;
        }
    int slot = wm_find_free_slot();
    if (slot < 0) return;
    window_t *w = &windows[slot];
    terminal_surface_init(&w->surface);
    w->open = 1; w->minimized = 0; w->maximized = 0;
    w->kind = WIN_KIND_PANEL;
    w->panel = panel;
    w->pid = -1;
    w->initial_cmd[0] = 0;
    strncpy(w->title, title, sizeof(w->title) - 1);
    w->title[sizeof(w->title) - 1] = 0;
    wm_gfx_window_opened(w);
    wm_focus_window(w);
    sound_open();
}

/* ---- native apps (uiapp.h) ---- */

static void genie(window_t *w, int restore);
static int ease(int t);
static void login_transition(const uint32_t *from);
static window_t *native_grab;          /* the native window a press started in, until release */

int wm_gfx_show_native(const char *id, const char *arg)
{
    if (!wm_gfx_mode) return -1;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        uiapp_t *ap = (uiapp_t *)w->native;
        if (!w->open || w->kind != WIN_KIND_NATIVE || !ap || !ap->cls || strcmp(ap->cls->id, id) || !ap->cls->show) continue;
        w->minimized = 0;
        if (w->space != cur_space) w->space = cur_space;                   /* it comes to the Space you are in */
        ap->cls->show(ap, arg);
        wm_focus_window(w);
        dirty = 1;
        return 0;
    }
    return wm_gfx_open_native(id, arg);
}

int wm_gfx_open_native(const char *id, const char *arg)
{
    if (!wm_gfx_mode) return -1;
    const uiapp_class_t *cls = uiapp_find(id);
    if (!cls) return -1;
    /* tOS Recovery exists only in the Recovery session: from a running system it can't be
     * opened, whatever asks for it */
    if (!strcmp(cls->id, "recovery") && session != 1) return -1;
    int slot = wm_find_free_slot();
    if (slot < 0) return -1;
    uiapp_t *ap = malloc(sizeof(uiapp_t));
    void *st = malloc((size_t)cls->state_size + 1);
    if (!ap || !st) { if (ap) free(ap); if (st) free(st); return -1; }
    memset(ap, 0, sizeof(*ap));
    memset(st, 0, (size_t)cls->state_size + 1);
    ap->cls = cls; ap->st = st; ap->w = cls->w; ap->h = cls->h; ap->dirty = 1;
    strncpy(ap->title, cls->title, sizeof(ap->title) - 1);
    window_t *w = &windows[slot];
    terminal_surface_init(&w->surface);
    w->open = 1; w->minimized = 0; w->maximized = 0;
    w->kind = WIN_KIND_NATIVE;
    w->native = ap;
    w->pid = -1;
    w->panel = 0;
    w->initial_cmd[0] = 0;
    strncpy(w->title, cls->title, sizeof(w->title) - 1);
    w->title[sizeof(w->title) - 1] = 0;
    wm_gfx_window_opened(w);
    if (cls->init) cls->init(ap, arg);
    wm_focus_window(w);
    sound_open();
    dirty = 1;
    return 0;
}

void wm_gfx_native_closed(window_t *w)
{
    uiapp_t *ap = w->native;
    if (native_grab == w) native_grab = 0;
    if (!ap) return;
    if (ap->cls->close) ap->cls->close(ap);
    free(ap->st);
    free(ap);
    w->native = 0;
}

/* the person closes a window: a Linux program is asked first (it may have text to save) */
static void close_asked(window_t *w)
{
    uiapp_t *ap = w->kind == WIN_KIND_NATIVE ? w->native : 0;
    if (ap && ap->cls->ask_close && ap->cls->ask_close(ap)) return;
    wm_close_window(w);
}

static void launch(const app_t *a)
{
    sound_click();
    if (a->dock == 3) {                                      /* a package's program: started by its command; not installed: its page in the App Store */
        char pk[64] = "/system/pkg/";
        strcat(pk, app_pkg(a));
        if (uihost_exists(pk) == 2 || !strcmp(a->id, "firefox")) wm_open_terminal_hidden(app_cmd(a));
        else wm_gfx_open_native("appstore", app_pkg(a));
    }
    else if (a->kind == WIN_KIND_PANEL) open_panel(a->panel, a->title);
    else if (wm_gfx_open_native(a->id, 0) == 0) { }
    else wm_open_app(a->id);
    dirty = 1;
}

/* dock click: bring an open window of that app forward, or start one */
static void dock_activate(const app_t *a)
{
    window_t *best = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open || app_for_window(w) != a) continue;
        if (!best || w->z > best->z) best = w;
    }
    if (!best) { bounce_app = a; bounce_ms = debugmon_uptime_ms(); launch(a); return; }
    sound_click();
    if (best->space != cur_space) { space_switch(best->space); wm_focus_window(best); dirty = 1; return; }
    if (best == wm_focused && !best->minimized) genie(best, 0);
    else if (best->minimized) genie(best, 1);
    else wm_focus_window(best);
    dirty = 1;
}

/* ------------------------------------------------------------------ geometry */

static int dock_limit(void);

/* a terminal window's character grid is as big as the window; the apps that draw to a fixed 80x23 stay that size */
static void set_cells(window_t *w, int cols, int rows)
{
    int term = w->kind == WIN_KIND_TERMINAL;
    int maxc = term ? TERM_MAXW : TERM_SURFACE_W, maxr = term ? TERM_MAXH : TERM_SURFACE_H;
    if (cols < 20) cols = 20;
    if (cols > maxc) cols = maxc;
    if (rows < 5) rows = 5;
    if (rows > maxr) rows = maxr;
    if (term && (w->surface.cols != cols || w->surface.rows != rows)) {
        terminal_surface_resize(&w->surface, cols, rows);
        proc_signal_surface(&w->surface, 28);                 /* SIGWINCH: the program redraws for the new size */
    }
    w->w0 = cols;
    w->h0 = rows + 1;
    w->gw = cols * CW + 2 * CPAD_X;
    w->gh = TITLE_H + rows * CH + 2 * CPAD_Y;
}

static void panel_size(int panel, int *pw, int *ph)
{
    if (panel == PANEL_SETTINGS) { *pw = 640; *ph = 470; }
    else { *pw = 440; *ph = 380; }
}

static int dock_limit(void) { return SH - DOCK_MARGIN - DOCK_H; }

static void clamp_window(window_t *w)
{
    if (w->gx < -w->gw + 80) w->gx = -w->gw + 80;
    if (w->gx > SW - 80) w->gx = SW - 80;
    if (w->gy < TOPBAR_H) w->gy = TOPBAR_H;
    if (w->gy > SH - TITLE_H - DOCK_MARGIN) w->gy = SH - TITLE_H - DOCK_MARGIN;
    /* a window stays above the Dock: it can be dragged up to it, never under it; one too tall for the room between the top bar and the Dock gets shorter */
    if (session == 0 && w->kind == WIN_KIND_NATIVE) {
        int avail = dock_limit() - TOPBAR_H;
        if (w->gh > avail) w->gh = avail;
    }
    if (session == 0) {
        int floor = SH - DOCK_MARGIN - DOCK_H - w->gh;
        if (w->gy > floor) w->gy = floor;
        if (w->gy < TOPBAR_H) w->gy = TOPBAR_H;
    }
}

void wm_gfx_window_opened(window_t *w)
{
    w->space = cur_space;
    if (w->kind == WIN_KIND_PANEL) {
        panel_size(w->panel, &w->gw, &w->gh);
        w->w0 = 1; w->h0 = 1;
    } else if (w->kind == WIN_KIND_NATIVE) {
        uiapp_t *ap = w->native;
        w->gw = ap->w;
        w->gh = TITLE_H + ap->h;
        w->w0 = 1; w->h0 = 1;
    } else {
        int big = w->kind == WIN_KIND_TERMINAL || w->kind == WIN_KIND_NOTEPAD || w->kind == WIN_KIND_FILEMGR ||
                  w->kind == WIN_KIND_TASKMGR || w->kind == WIN_KIND_NETMON || w->kind == WIN_KIND_MEDIAPLAYER ||
                  w->kind == WIN_KIND_PAINT || w->kind == WIN_KIND_VIEWER || w->kind == WIN_KIND_PDFVIEWER ||
                  w->kind == WIN_KIND_SCRIPT;
        if (w->maximized) set_cells(w, TERM_SURFACE_W, TERM_SURFACE_H);
        else if (w->kind == WIN_KIND_TERMINAL) set_cells(w, 80, 22);
        else if (big) set_cells(w, 80, 22);
        else set_cells(w, 60, 20);
    }
    int open_count = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].open && &windows[i] != w) open_count++;
    w->gx = (SW - w->gw) / 2 - 70 + open_count * 30;
    w->gy = TOPBAR_H + (SH - TOPBAR_H - DOCK_H - DOCK_MARGIN - w->gh) / 2 - 30 + open_count * 28;
    clamp_window(w);
    w->g_rest_x = w->gx; w->g_rest_y = w->gy; w->g_rest_w = w->w0; w->g_rest_h = w->h0;
    w->g_sum = 0xFFFFFFFF;
    w->anim = 0;                     /* the fade-in is off: it left windows half-drawn */
    dirty = 1;
}

static void zoom_window(window_t *w)
{
    if (w->kind == WIN_KIND_PANEL) return;
    if (!w->maximized) {
        w->g_rest_x = w->gx; w->g_rest_y = w->gy; w->g_rest_w = w->w0; w->g_rest_h = w->h0;
        if (w->kind == WIN_KIND_TERMINAL) {                  /* as many cells as fit between the bar and the Dock */
            int avail = (session == 0 ? dock_limit() : SH) - (TOPBAR_H + 10);
            set_cells(w, (SW - 2 * CPAD_X) / CW, (avail - TITLE_H - 2 * CPAD_Y) / CH);
        } else set_cells(w, TERM_SURFACE_W, TERM_SURFACE_H);
        w->gx = (SW - w->gw) / 2;
        w->gy = TOPBAR_H + 10;
        if (w->gy + w->gh > SH - DOCK_H - DOCK_MARGIN) w->gy = TOPBAR_H;
        w->maximized = 1;
    } else {
        set_cells(w, w->g_rest_w, w->g_rest_h - 1);
        w->gx = w->g_rest_x; w->gy = w->g_rest_y;
        w->maximized = 0;
    }
    clamp_window(w);
    dirty = 1;
}

/* ---- the mouse for programs that ask for it (vim, tmux, htop...): escape sequences into the program's input ---- */
static window_t *term_mouse_win;               /* the terminal a pressed button belongs to, until it is let go */

/* b: 0 left, 1 middle, 2 right, 3 none, 64/65 wheel; +32 for motion. release: the button comes up */
static void term_mouse_report(window_t *w, int b, int release)
{
    term_surface_t *s = &w->surface;
    int col = (mx - w->gx - CPAD_X) / CW + 1, row = (my - (w->gy + TITLE_H + CPAD_Y)) / CH + 1;
    if (mx - w->gx - CPAD_X < 0) col = 1;
    if (my - (w->gy + TITLE_H + CPAD_Y) < 0) row = 1;
    if (col > s->cols) col = s->cols;
    if (row > s->rows) row = s->rows;
    char seq[24]; int n = 0;
    if (s->mouse_sgr) {
        seq[n++] = 0x1B; seq[n++] = '['; seq[n++] = '<';          /* ESC [ < b ; x ; y M (or m when released) */
        int vals[3] = { b, col, row };
        for (int k = 0; k < 3; k++) {
            char t[8]; int tl = 0, v = vals[k];
            if (!v) t[tl++] = '0';
            while (v) { t[tl++] = (char)('0' + v % 10); v /= 10; }
            while (tl) seq[n++] = t[--tl];
            if (k < 2) seq[n++] = ';';
        }
        seq[n++] = release ? 'm' : 'M';
    } else {
        if (col > 223) col = 223;
        if (row > 223) row = 223;
        seq[n++] = 0x1B; seq[n++] = '['; seq[n++] = 'M';
        seq[n++] = (char)(32 + (release ? 3 : b));
        seq[n++] = (char)(32 + col); seq[n++] = (char)(32 + row);
    }
    if (s->reply_len + n > (int)sizeof(s->reply)) return;        /* the program has not read the last ones yet */
    for (int i = 0; i < n; i++) s->reply[s->reply_len++] = (uint8_t)seq[i];
}

int wm_gfx_content_mouse(window_t *w, int *x, int *y)
{
    int lx = mx - w->gx - CPAD_X, ly = my - (w->gy + TITLE_H + CPAD_Y);
    if (x) *x = lx >= 0 ? lx / CW : -1 - (-lx - 1) / CW;
    if (y) *y = ly >= 0 ? ly / CH : -1 - (-ly - 1) / CH;
    return 1;
}

/* ------------------------------------------------------------------ menus */

enum {
    A_NONE, A_ABOUT, A_SETTINGS, A_TERMINAL, A_ACTIVITY, A_LAUNCHER, A_SHUTDOWN,
    A_NEW_TERM, A_NEW, A_OPEN, A_SAVE, A_CLOSE, A_MINIMIZE, A_ZOOM, A_FOCUS0,
    A_NEW_FOLDER = 40, A_NEW_FILE, A_FILES, A_WALLPAPER, A_PIN,
};

typedef struct { const char *label; int action; int sep_after; int disabled; } menu_item_t;

static menu_item_t menu_items[16];
static uint32_t menu_open_ms;          /* menus fade in and drop a few pixels, like the Mac's */
static int menu_count, menu_x, menu_y, menu_w, menu_which;   /* 0 = closed */
enum { MENU_SYS = 1, MENU_FILE_, MENU_WINDOW, MENU_CTX, MENU_EJECT, MENU_APP0 = 10 };
#define BAR_MENUS 10
static int menu_label_x[BAR_MENUS], menu_label_w[BAR_MENUS], bar_kind[BAR_MENUS], bar_n;
static int search_x = -1000, eject_x = -1000, vol_icon_x = -1000;
#define A_EJECT0 80
#define A_APP0   100      /* + menu * 16 + item: an app's own menus */
static char eject_labels[VOLUMES_MAX][48];
static uihost_volume_t eject_vols[VOLUMES_MAX];
static int eject_n;

static void menu_add(const char *label, int action, int sep)
{
    if (menu_count >= 16) return;
    menu_items[menu_count].label = label;
    menu_items[menu_count].action = action;
    menu_items[menu_count].sep_after = sep;
    menu_items[menu_count].disabled = 0;
    menu_count++;
}

#define ITEM_H 26

static int menu_height(void)
{
    int h = 8;
    for (int i = 0; i < menu_count; i++) h += ITEM_H + (menu_items[i].sep_after ? 9 : 0);
    return h;
}

static void open_menu(int which, int x, int y)
{
    menu_count = 0;
    if (menu_which != which) menu_open_ms = debugmon_uptime_ms();
    menu_which = which;
    if (which == MENU_SYS) {
        menu_add("About tOS", A_ABOUT, 0);
        menu_add("Settings...", A_SETTINGS, 1);
        menu_add("Applications", A_LAUNCHER, 0);
        menu_add("Terminal", A_TERMINAL, 0);
        menu_add("Activity Monitor", A_ACTIVITY, 1);
        menu_add("Shut Down...", A_SHUTDOWN, 0);
    } else if (which == MENU_FILE_) {
        if (wm_focused && wm_focused->kind == WIN_KIND_NOTEPAD) {
            menu_add("New", A_NEW, 0);
            menu_add("Open...", A_OPEN, 0);
            menu_add("Save", A_SAVE, 1);
        }
        menu_add("New Terminal Window", A_NEW_TERM, 1);
        menu_add("Close Window", A_CLOSE, 0);
    } else if (which == MENU_EJECT) {
        /* removable disks, one line each */
        volume_info_t v[VOLUMES_MAX];
        int n = volumes_list(v, VOLUMES_MAX);
        eject_n = 0;
        for (int i = 0; i < n; i++) {
            if (!v[i].removable) continue;
            strcpy(eject_vols[eject_n].name, v[i].name);
            strcpy(eject_vols[eject_n].path, v[i].path);
            strcpy(eject_labels[eject_n], "Eject \xE2\x80\x9C");
            strcat(eject_labels[eject_n], v[i].name);
            strcat(eject_labels[eject_n], "\xE2\x80\x9D");
            menu_add(eject_labels[eject_n], A_EJECT0 + eject_n, 0);
            eject_n++;
        }
        if (eject_n > 1) { menu_items[menu_count - 1].sep_after = 1; menu_add("Eject All", A_EJECT0 + VOLUMES_MAX, 0); }
    } else if (which >= MENU_APP0) {
        /* the focused app's own menu */
        uiapp_t *ap = wm_focused && wm_focused->kind == WIN_KIND_NATIVE ? wm_focused->native : 0;
        static const char *labels[16];
        static int enabled[16];
        int n = ap && ap->cls->menu_items ? ap->cls->menu_items(ap, which - MENU_APP0, labels, enabled, 16) : 0;
        for (int i = 0; i < n; i++) {
            if (labels[i][0] == '-') { if (menu_count) menu_items[menu_count - 1].sep_after = 1; continue; }
            menu_add(labels[i], A_APP0 + (which - MENU_APP0) * 16 + i, 0);
            menu_items[menu_count - 1].disabled = !enabled[i];
        }
    } else if (which == MENU_WINDOW) {
        menu_add("Minimize", A_MINIMIZE, 0);
        menu_add("Zoom", A_ZOOM, 0);
        if (wm_focused) { menu_add(wm_focused->pinned ? "Unpin (not always on top)" : "Pin (always on top)", A_PIN, 0); }
        menu_add("Close Window", A_CLOSE, 1);
        for (int i = 0; i < MAX_WINDOWS; i++)
            if (windows[i].open) menu_add(windows[i].title, A_FOCUS0 + i, 0);
    } else {
        menu_add("New Folder", A_NEW_FOLDER, 0);
        menu_add("New File", A_NEW_FILE, 1);
        menu_add("Open Files", A_FILES, 0);
        menu_add("Open Terminal", A_TERMINAL, 1);
        menu_add("Change Wallpaper", A_WALLPAPER, 0);
        menu_add("Settings...", A_SETTINGS, 0);
    }
    menu_w = 180;
    for (int i = 0; i < menu_count; i++) {
        int tw = gfx_text_width(&ui_font_regular, menu_items[i].label) + 40;
        if (tw > menu_w) menu_w = tw;
    }
    menu_x = x; menu_y = y;
    if (menu_x + menu_w > SW - 6) menu_x = SW - 6 - menu_w;
    if (menu_y + menu_height() > SH - 6) menu_y = SH - 6 - menu_height();
    if (menu_x < 4) menu_x = 4;
    hover_menu = -1;
    dirty = 1;
}

static int menu_hit(int x, int y)
{
    if (!menu_which || x < menu_x || x >= menu_x + menu_w) return -1;
    int iy = menu_y + 4;
    for (int i = 0; i < menu_count; i++) {
        if (y >= iy && y < iy + ITEM_H) return i;
        iy += ITEM_H + (menu_items[i].sep_after ? 9 : 0);
    }
    return -1;
}

static void shutdown_screen(void);
static void set_wallpaper(int choice);

static void eject_one(int i)
{
    int rc = volumes_eject(eject_vols[i].path);
    if (rc == 0) return;
    /* what the Finder says when a disk can't go */
    char body[160] = "The disk \xE2\x80\x9C";
    strcat(body, eject_vols[i].name);
    strcat(body, rc == -2 ? "\xE2\x80\x9D is being used by Disk Utility. Wait for it to finish, then try again."
                          : "\xE2\x80\x9D wasn\xE2\x80\x99t ejected because one or more programs may be using it.");
    notify_post("System", "doc48_disk", "Disk in use", body, 0, 0);
}

static void do_action(int a)
{
    window_t *f = wm_focused;
    if (a >= A_APP0) {
        uiapp_t *ap = f && f->kind == WIN_KIND_NATIVE ? f->native : 0;
        if (ap && ap->cls->menu_pick) { ap->cls->menu_pick(ap, (a - A_APP0) / 16, (a - A_APP0) % 16); ap->dirty = 1; }
        dirty = 1;
        return;
    }
    if (a >= A_EJECT0 && a < A_APP0) {
        if (a - A_EJECT0 == VOLUMES_MAX) { for (int i = 0; i < eject_n; i++) eject_one(i); }
        else if (a - A_EJECT0 < eject_n) eject_one(a - A_EJECT0);
        dirty = 1;
        return;
    }
    switch (a) {
    case A_ABOUT:     open_panel(PANEL_ABOUT, "About tOS"); break;
    case A_SETTINGS:  wm_gfx_open_native("settings", 0); break;
    case A_TERMINAL:
    case A_NEW_TERM:  wm_open_app("terminal"); break;
    case A_ACTIVITY:  wm_open_app("taskmgr"); break;
    case A_LAUNCHER:  launcher_open = 1; break;
    case A_SHUTDOWN:  shutdown_screen(); break;
    case A_NEW:       if (f) { action_target = f; pending_action = WM_ACTION_NEW; } break;
    case A_OPEN:      if (f) { action_target = f; pending_action = WM_ACTION_OPEN; } break;
    case A_SAVE:      if (f) { action_target = f; pending_action = WM_ACTION_SAVE; } break;
    case A_CLOSE:     if (f) close_asked(f); break;
    case A_MINIMIZE:  if (f) genie(f, 0); break;
    case A_ZOOM:      if (f) zoom_window(f); break;
    case A_PIN:       if (f) { f->pinned = !f->pinned; dirty = 1; } break;
    case A_NEW_FOLDER: wm_desktop_new_folder(); break;
    case A_NEW_FILE:  wm_desktop_new_file(); break;
    case A_FILES:     wm_open_app("files"); break;
    case A_WALLPAPER: set_wallpaper((wallpaper_choice + 1) % 3); break;
    default:
        if (a >= A_FOCUS0 && a < A_FOCUS0 + MAX_WINDOWS && windows[a - A_FOCUS0].open)
            wm_focus_window(&windows[a - A_FOCUS0]);
        break;
    }
    dirty = 1;
}

/* ------------------------------------------------------------------ drawing */

/* The one glass of the desktop (ds_glass, the Clear look chosen in the Material Lab): what is behind (the wallpaper and the windows) blurred, its bright parts
 * darkened, a lens and a specular rim at the edge. The shape reaches past the screen on the sides where the edge should not show. */
static void glass(int x, int y, int w, int h, int r, uint32_t tint, int tint_alpha)
{
    (void)tint; (void)tint_alpha;
    ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
    g.elevation = DS_E_FLAT;
    ds_glass_shape_t sh = ds_glass_rect(x - 80, y - 80, w + 160, h + 160, r);
    gfx_surface_t gs = bs;
    gfx_clip(&gs, x, y, w, h);
    ds_glass_draw(&gs, &sh, &g);
}

/* Text on glass: the Clear look darkens what is behind it, so everything written on a glass panel is light, in both themes. */
#define P_TEXT 0xF5F5F7
#define P_DIM  0xC8CAD2

/* A panel of Clear glass anywhere on the desktop (a menu, Spotlight, the window switcher, a sheet, a tooltip). p: how far it has come in, 0..1024:
 * while it comes in it is mixed with what was there before. */
static void glass_panel(int x, int y, int w, int h, int r, int p)
{
    ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
    g.elevation = DS_E_FLAT;
    ds_glass_shape_t sh = ds_glass_rect(x, y, w, h, r);
    if (p >= 1024) { ds_glass_draw(&bs, &sh, &g); return; }
    if (p <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y, x1 = x + w > SW ? SW : x + w, y1 = y + h > SH ? SH : y + h;
    for (int j = y0; j < y1; j++) memcpy(scratch + j * SW + x0, back + j * SW + x0, (size_t)(x1 - x0) * 4);
    ds_glass_draw(&bs, &sh, &g);
    int a = p * 255 >> 10;
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) back[j * SW + i] = gfx_mix(scratch[j * SW + i], back[j * SW + i], a);
}

void uihost_wallpaper(gfx_surface_t *s, int x, int y, int w, int h)
{
    if (!wall) return;
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= SH || py >= s->h) continue;
        int x0 = x < 0 ? 0 : x, x1 = x + w > SW ? SW : x + w;
        if (x1 > s->w) x1 = s->w;
        if (x1 > x0) memcpy(s->px + (size_t)py * s->w + x0, wall + (size_t)py * SW + x0, (size_t)(x1 - x0) * 4);
    }
}

static void draw_wallpaper(void)
{
    memcpy(back, wall, (size_t)SW * SH * 4);
}

static uint32_t surface_sum(window_t *w)
{
    uint32_t s = (uint32_t)w->surface.view_offset * 2654435761u ^ (uint32_t)w->surface.cur_row;
    const uint16_t *c = w->surface.cells;
    for (int y = 0; y < w->surface.rows; y++)
        for (int x = 0; x < w->surface.cols; x++) s = (s << 5) + s + c[y * TERM_MAXW + x];
    return s;
}

/* What each row of a terminal window showed when it was last drawn (a hash of its cells): when only some rows differ, only those are drawn again. */
static uint32_t term_rs[MAX_WINDOWS][TERM_MAXH + 2];
static struct { int ok, cols, rows; uint8_t bg0; } term_rsm[MAX_WINDOWS];

static const uint16_t *cell_line(window_t *w, int row)
{
    int rows = w->h0 - 1;
    int vo = w->surface.view_offset;
    int newest = w->surface.cur_row;
    if (newest >= w->surface.rows) newest = w->surface.rows - 1;
    int overflow = newest - (rows - 1);
    if (overflow < 0) overflow = 0;
    int idx = overflow + row - vo;
    if (idx >= 0 && idx < w->surface.rows) return &w->surface.cells[idx * TERM_MAXW];
    if (idx < 0) return terminal_scrollback_row(&w->surface, -idx);
    return 0;
}

static uint32_t row_sum(window_t *w, int row, int cols)
{
    const uint16_t *line = cell_line(w, row);
    uint32_t h = 2166136261u;
    for (int col = 0; col < cols; col++) {
        uint16_t cell = line ? line[col] : (uint16_t)(' ' | (VGA_LIGHT_GREY << 8));
        h = (h ^ cell) * 16777619u;
    }
    return h;
}

static void draw_cell_rows(window_t *w, int x0, int y0, int r0, int r1)
{
    int cols = w->w0;
    for (int row = r0; row < r1; row++) {
        const uint16_t *line = cell_line(w, row);
        for (int col = 0; col < cols; col++) {
            uint16_t cell = line ? line[col] : (uint16_t)(' ' | (VGA_LIGHT_GREY << 8));
            uint8_t attr = (uint8_t)(cell >> 8);
            gfx_cell(&bs, x0 + col * CW, y0 + row * CH, (uint8_t)cell, pal[attr & 15], pal[(attr >> 4) & 15]);
        }
    }
}

static void draw_cells(window_t *w, int x0, int y0)
{
    int cols = w->w0, rows = w->h0 - 1;
    draw_cell_rows(w, x0, y0, 0, rows);
    int wi = (int)(w - windows);
    if (wi >= 0 && wi < MAX_WINDOWS && rows >= 0 && rows <= TERM_MAXH) {
        for (int r = 0; r < rows; r++) term_rs[wi][r] = row_sum(w, r, cols);
        term_rsm[wi].ok = 1; term_rsm[wi].cols = cols; term_rsm[wi].rows = rows; term_rsm[wi].bg0 = (uint8_t)(w->surface.cells[0] >> 8);
    }
}

static void traffic_lights(int x, int y, int active, int hover)
{
    static const uint32_t col[3] = { 0xFF5F57, 0xFEBC2E, 0x28C840 };
    for (int i = 0; i < 3; i++) {
        int cx = x + 18 + i * 20, cy = y + TITLE_H / 2;
        gfx_circle(&bs, cx, cy, 6, active || hover ? col[i] : (ui_theme.dark ? 0x4B4D57 : 0xD0D0D5), 255);
        if (hover) {
            static const char *g[3] = { "glyph_x", "glyph_minus", "glyph_maximize-2" };
            const gfx_image_t *im = gfx_image(g[i]);
            if (im) {
                /* the 16 px glyph shrunk into the 12 px light, in a dark tint */
                for (int j = 0; j < 10; j++)
                    for (int k = 0; k < 10; k++) {
                        int sx = k * 16 / 10, sy = j * 16 / 10;
                        int a = im->rgba[(sy * 16 + sx) * 4 + 3];
                        int px = cx - 5 + k, py = cy - 5 + j;
                        if (a > 60 && px >= 0 && px < SW && py >= 0 && py < SH)
                            back[py * SW + px] = gfx_mix(back[py * SW + px], 0x4A1010, a * 3 / 4);
                    }
            }
        }
    }
}

static void draw_panel(window_t *w, int x, int y, int pw, int ph);

/* rounded bottom corners: pixels outside the arc go back to what was under the window */
static uint32_t corner_save[2][RADIUS * RADIUS];

static void save_corners(window_t *w)
{
    for (int j = 0; j < RADIUS; j++)
        for (int i = 0; i < RADIUS; i++) {
            int y = w->gy + w->gh - RADIUS + j;
            int xl = w->gx + i, xr = w->gx + w->gw - RADIUS + i;
            corner_save[0][j * RADIUS + i] = (y >= 0 && y < SH && xl >= 0 && xl < SW) ? back[y * SW + xl] : 0;
            corner_save[1][j * RADIUS + i] = (y >= 0 && y < SH && xr >= 0 && xr < SW) ? back[y * SW + xr] : 0;
        }
}

static void cut_corners(window_t *w)
{
    for (int j = 0; j < RADIUS; j++)
        for (int i = 0; i < RADIUS; i++) {
            /* coverage of pixel (i,j) in the bottom-left corner of radius RADIUS */
            int dx = RADIUS - i, dy = j + 1;
            int inside = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int fx = dx * 8 - sx * 2 - 1, fy = dy * 8 - sy * 2 - 1;
                    if (fx * fx + fy * fy <= RADIUS * RADIUS * 64) inside++;
                }
            int cov = inside * 255 / 16;
            if (cov >= 255) continue;
            int y = w->gy + w->gh - RADIUS + j;
            if (y < 0 || y >= SH) continue;
            int xl = w->gx + i, xr = w->gx + w->gw - 1 - i;
            if (xl >= 0 && xl < SW) back[y * SW + xl] = gfx_mix(corner_save[0][j * RADIUS + i], back[y * SW + xl], cov);
            if (xr >= 0 && xr < SW) back[y * SW + xr] = gfx_mix(corner_save[1][j * RADIUS + RADIUS - 1 - i], back[y * SW + xr], cov);
        }
}

/* the thin scroll bar of a terminal with history: 0 = none; else where its thumb is (the rows it covers are drawn again when it moves) */
static int term_thumb[MAX_WINDOWS][2];
static int scroll_thumb(window_t *w, int *ty, int *th)
{
    if (!(w->kind == WIN_KIND_TERMINAL && (w->surface.scrollback_count > 0 || w->surface.view_offset > 0))) return 0;
    int maxo = wm_term_max_view_offset(w);
    if (maxo <= 0) return 0;
    int track = w->gh - TITLE_H - 12;
    *th = track / 4 < 24 ? 24 : track / 4;
    *ty = w->gy + TITLE_H + 6 + (track - *th) - (track - *th) * w->surface.view_offset / maxo;
    return 1;
}

static void draw_window_g(window_t *w)
{
    int x = w->gx, y = w->gy, ww = w->gw, hh = w->gh;
    int active = (w == wm_focused);
    int hover = mx >= x + 8 && mx < x + 72 && my >= y && my < y + TITLE_H;

    gfx_surface_t sc;
    gfx_surface_init(&sc, scratch, SW, SH);
    if (w->anim > 0) gfx_copy_rect(&sc, &bs, x - 40, y - 40, ww + 80, hh + 80);

    if (window_shadows) gfx_shadow(&bs, x, y, ww, hh, active ? 230 : 130);
    save_corners(w);

    /* tOS Recovery's panel has no title bar: the content colour runs to the top, like the Mac's */
    int bare = w->kind == WIN_KIND_NATIVE && w->native && !strcmp(((uiapp_t *)w->native)->cls->id, "recovery");
    if (bare) {
        gfx_rrect(&bs, x, y, ww, hh, 12, UI_BG, 255);
        gfx_rrect_outline(&bs, x, y, ww, hh, 12, 0x000000, ui_theme.dark ? 90 : 30);
        uiapp_t *ap = w->native;
        ap->w = ww; ap->h = hh - TITLE_H;
        gfx_clip(&bs, x, y + TITLE_H, ww, hh - TITLE_H);
        ap->cls->draw(ap, &bs, x, y + TITLE_H, ww, hh - TITLE_H);
        gfx_unclip(&bs);
        return;
    }
    /* title bar */
    {                                                                         /* the title bar is Clear glass over what is behind the window */
        ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
        g.elevation = DS_E_FLAT;
        ds_glass_shape_t sh = ds_glass_rect(x, y, ww, TITLE_H + RADIUS, RADIUS);
        ds_glass_draw(&bs, &sh, &g);
    }
    traffic_lights(x, y, active, hover);
    const app_t *a = app_for_window(w);
    int tw = gfx_text_width(&ui_font_medium, w->title);
    int tx = x + (ww - tw) / 2;
    if (tx < x + 80) tx = x + 80;
    if (a) gfx_blit(&bs, icon(a->icon, 0), tx - 26, y + (TITLE_H - 20) / 2, 255);
    ui_text_fit(&bs, &ui_font_medium, tx, y + 8, x + ww - 12 - tx, w->title, active ? P_TEXT : P_DIM);

    /* content */
    gfx_clip(&bs, x, y + TITLE_H, ww, hh - TITLE_H);
    if (w->kind == WIN_KIND_PANEL) draw_panel(w, x, y + TITLE_H, ww, hh - TITLE_H);
    else if (w->kind == WIN_KIND_NATIVE && w->native) {
        uiapp_t *ap = w->native;
        ap->w = ww; ap->h = hh - TITLE_H;
        gfx_fill(&bs, x, y + TITLE_H, ww, hh - TITLE_H, UI_BG);
        ap->cls->draw(ap, &bs, x, y + TITLE_H, ww, hh - TITLE_H);
        if (strcmp(w->title, ap->title)) { strncpy(w->title, ap->title, sizeof(w->title) - 1); dirty = 1; }   /* the bar was drawn with the old one */
    } else {
        /* the grid's background colour, taken from its first cell, fills the padding too */
        uint8_t attr = (uint8_t)(w->surface.cells[0] >> 8);
        gfx_fill(&bs, x, y + TITLE_H, ww, hh - TITLE_H, pal[(attr >> 4) & 15]);
        draw_cells(w, x + CPAD_X, y + TITLE_H + CPAD_Y);
    }
    gfx_unclip(&bs);
    gfx_hline(&bs, x, y + TITLE_H, ww, 0x000000, ui_theme.dark ? 90 : 30);

    /* a thin scroll indicator for terminals with history */
    int wti = (int)(w - windows);
    if (wti >= 0 && wti < MAX_WINDOWS) term_thumb[wti][0] = term_thumb[wti][1] = 0;
    {
        int ty, th;
        if (scroll_thumb(w, &ty, &th)) {
            gfx_rrect(&bs, x + ww - 9, ty, 5, th, 2, 0xFFFFFF, w->surface.view_offset ? 150 : 60);
            if (wti >= 0 && wti < MAX_WINDOWS) { term_thumb[wti][0] = ty; term_thumb[wti][1] = ty + th; }
        }
    }

    cut_corners(w);
    gfx_rrect_outline(&bs, x, y, ww, hh, RADIUS, ui_theme.dark ? 0xFFFFFF : 0x000000, ui_theme.dark ? 30 : 40);

    if (w->anim > 0) {
        /* fade in over the first frames */
        int alpha = 255 - w->anim * 40;
        for (int j = y - 40; j < y + hh + 40; j++) {
            if (j < 0 || j >= SH) continue;
            for (int i = x - 40; i < x + ww + 40; i++) {
                if (i < 0 || i >= SW) continue;
                back[j * SW + i] = gfx_mix(scratch[j * SW + i], back[j * SW + i], alpha);
            }
        }
        w->anim--;
        dirty = 1;
    }
}

static const char *const wdays[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const wdays_long[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const months_long[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };

static int weekday(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

static void put2(char *p, int v) { p[0] = (char)('0' + v / 10 % 10); p[1] = (char)('0' + v % 10); }

static void draw_topbar(void)
{
    glass(0, 0, SW, TOPBAR_H, 0, ui_theme.bar_tint, ui_theme.bar_alpha);
    gfx_hline(&bs, 0, TOPBAR_H - 1, SW, 0x000000, 70);

    int x = 14;
    const gfx_image_t *logo = gfx_image("logo");
    if (menu_which == MENU_SYS) gfx_rrect(&bs, x - 6, 3, 30, TOPBAR_H - 6, 6, ui_theme.dark ? 0xFFFFFF : 0x000000, 30);
    gfx_blit_tinted(&bs, logo, x, (TOPBAR_H - 18) / 2, ui_theme.bar_text, 255);
    menu_label_x[0] = x - 6; menu_label_w[0] = 30;
    x += 34;

    if (session == 1) {
        gfx_text(&bs, &ui_font_medium, x, 6, "tOS Recovery", ui_theme.bar_text, 255);
        bar_n = 1; bar_kind[0] = MENU_SYS;
        char clk[8];
        cmos_time_t tt;
        cmos_get_time(&tt);
        put2(clk, tt.hour); clk[2] = ':'; put2(clk + 3, tt.minute); clk[5] = 0;
        int cw2 = gfx_text_width(&ui_font_medium, clk);
        gfx_text(&bs, &ui_font_medium, SW - 14 - cw2, 6, clk, ui_theme.bar_text, 255);
        gfx_blit_tinted(&bs, gfx_image("glyph_ethernet-port"), SW - 14 - cw2 - 30, 6, ui_theme.bar_text, net_ip ? 230 : 90);
        clock_x = -1000; search_x = -1000; eject_x = -1000; vol_icon_x = -1000;
        eth_icon_x = SW - 14 - cw2 - 30;
        return;
    }
    const app_t *a = wm_focused && wm_focused->open ? app_for_window(wm_focused) : 0;
    const char *app = a ? a->title : "Desktop";
    gfx_text(&bs, &ui_font_medium, x, 6, app, ui_theme.bar_text, 255);
    x += gfx_text_width(&ui_font_medium, app) + 22;

    /* the menus: the focused app's own, or File; then Window */
    bar_kind[0] = MENU_SYS;
    bar_n = 1;
    const char *labels[BAR_MENUS];
    uiapp_t *nap = wm_focused && wm_focused->open && wm_focused->kind == WIN_KIND_NATIVE ? wm_focused->native : 0;
    if (nap && nap->cls->menus) {
        for (int i = 0; nap->cls->menus[i] && bar_n < BAR_MENUS - 1; i++) { labels[bar_n] = nap->cls->menus[i]; bar_kind[bar_n++] = MENU_APP0 + i; }
    } else { labels[bar_n] = "File"; bar_kind[bar_n++] = MENU_FILE_; }
    labels[bar_n] = "Window"; bar_kind[bar_n++] = MENU_WINDOW;
    for (int i = 1; i < bar_n; i++) {
        int tw = gfx_text_width(&ui_font_regular, labels[i]);
        menu_label_x[i] = x - 8; menu_label_w[i] = tw + 16;
        if (menu_which == bar_kind[i]) gfx_rrect(&bs, x - 8, 3, tw + 16, TOPBAR_H - 6, 6, ui_theme.dark ? 0xFFFFFF : 0x000000, 30);
        gfx_text(&bs, &ui_font_regular, x, 6, labels[i], ui_theme.bar_text, 230);
        x += tw + 22;
    }

    /* right side: clock, then status icons */
    cmos_time_t t;
    cmos_get_time(&t);
    char clk[32];
    int o = 0;
    int wd = weekday(t.year, t.month, t.day);
    const char *s = wdays[wd % 7];
    while (*s) clk[o++] = *s++;
    clk[o++] = ' ';
    if (t.day >= 10) clk[o++] = (char)('0' + t.day / 10);
    clk[o++] = (char)('0' + t.day % 10);
    clk[o++] = ' ';
    s = months[(t.month - 1 + 12) % 12];
    while (*s) clk[o++] = *s++;
    clk[o++] = ' '; clk[o++] = ' ';
    put2(clk + o, t.hour); o += 2;
    clk[o++] = ':';
    put2(clk + o, t.minute); o += 2;
    clk[o] = 0;
    int cw = gfx_text_width(&ui_font_medium, clk);
    int rx = SW - 14 - cw;
    if (notify_center_is_open()) gfx_rrect(&bs, rx - 8, 3, cw + 16, TOPBAR_H - 6, 6, ui_theme.dark ? 0xFFFFFF : 0x000000, 30);
    gfx_text(&bs, &ui_font_medium, rx, 6, clk, ui_theme.bar_text, 255);
    clock_x = rx - 8; clock_w = cw + 16;
    rx -= 30;
    if (notify_dnd()) {   /* Do Not Disturb is on: a moon beside the clock */
        gfx_blit_tinted(&bs, gfx_image("glyph_moon"), rx, 6, ui_theme.bar_text, 230);
        rx -= 28;
    }
    gfx_blit_tinted(&bs, gfx_image("glyph_search"), rx, 6, ui_theme.bar_text, 230);
    search_x = rx;
    rx -= 28;
    /* a removable disk is mounted: the eject menu */
    volume_info_t vl[VOLUMES_MAX];
    int nv = volumes_list(vl, VOLUMES_MAX), any_removable = 0;
    for (int i = 0; i < nv; i++) if (vl[i].removable) any_removable = 1;
    eject_x = -1000;
    if (any_removable) {
        if (menu_which == MENU_EJECT) gfx_rrect(&bs, rx - 6, 3, 28, TOPBAR_H - 6, 6, ui_theme.dark ? 0xFFFFFF : 0x000000, 30);
        gfx_blit_tinted(&bs, gfx_image("glyph_eject"), rx, 6, ui_theme.bar_text, 230);
        eject_x = rx;
        rx -= 28;
    }
    if (cc_is_open()) gfx_rrect(&bs, rx - 4, 3, 28, TOPBAR_H - 6, 6, ui_theme.dark ? 0xFFFFFF : 0x000000, 30);
    {                                                                  /* the Control Center: two switches, one over the other */
        uint32_t ic = ui_theme.bar_text;
        gfx_rrect_outline(&bs, rx + 3, 7, 17, 8, 4, ic, 230);  gfx_circle(&bs, rx + 15, 11, 2, ic, 255);
        gfx_rrect_outline(&bs, rx + 3, 16, 17, 8, 4, ic, 230); gfx_circle(&bs, rx + 8, 20, 2, ic, 255);
    }
    vol_icon_x = rx;
    rx -= 28;
    gfx_blit_tinted(&bs, gfx_image("glyph_ethernet-port"), rx, 6, ui_theme.bar_text, net_ip ? 230 : 90);
    eth_icon_x = rx;   /* wired: tOS has no Wi-Fi */
}

static int trash_full = -1;             /* the Trash has something in it (its Dock icon shows it), looked at every 2 s */
static uint32_t trash_ms;

/* dock layout: index 0 is the launcher, then the dock apps, then the trash */
typedef struct { int x, y, size; const app_t *app; int special; } dock_slot_t;
static dock_slot_t dock[24];
static int dock_n, dock_x, dock_w, dock_y;

static int app_running(const app_t *a);

/* ---- what the user can do to the Dock: put its icons in another order, take one out, drop one in the Trash ---- */
static int dock_rank[NAPPS];                          /* smaller = further left */
static int dock_rank_ready;
static uint32_t dock_hidden;                          /* bit i: apps[i] was taken out of the Dock */
static void dock_rank_init(void) { if (!dock_rank_ready) { for (int i = 0; i < NAPPS; i++) dock_rank[i] = i; dock_rank_ready = 1; } }

static struct { int state; const app_t *app; int px, py, x, y, insert; } ddrag;          /* 1: pressed on an icon, 2: dragging it */
static struct { const app_t *app; int x, y; uint32_t t0; } dret;                           /* an icon let go over the Trash flies back */
static struct { int x, y; uint32_t t0; } poofs[4];                                         /* puffs of smoke where an icon was taken out */
static struct { const app_t *app; int x, y; uint32_t t0; } dfly;                           /* an app that goes into the Trash */
static struct { const app_t *app; int state; } drm;                                        /* an app being deleted: 1 asking for the password, 2 removing */
static uint32_t trash_pulse_ms;
static ds_anim_t dock_mag, slot_off[NAPPS + 2];       /* how magnified the Dock is (0..1); what keeps an icon from jumping when the order changes */
static int slot_last[NAPPS + 2], slot_seen[NAPPS + 2], dock_mag_init;
static uint32_t dock_step_ms;

static int app_index(const app_t *a) { return (int)(a - apps); }

static int dock_visible(int i)
{
    if (dock_hidden & (1u << i)) return 0;
    if (apps[i].dock == 1) return 1;
    if (apps[i].dock == 3) {                           /* an installed package's app (/system/pkg/<id>), or one that is open */
        if (drm.app == &apps[i] && drm.state == 2) return 0;
        char pk[64] = "/system/pkg/";
        strcat(pk, app_pkg(&apps[i]));
        return uihost_exists(pk) == 2 || app_running(&apps[i]);
    }
    return 0;
}

/* once a frame: the springs of the Dock */
static int dock_freeze;                               /* a check draws the Dock again without letting it move on */
static void dock_step(void)
{
    if (dock_freeze) return;
    uint32_t now = debugmon_uptime_ms();
    int dt = dock_step_ms ? (int)(now - dock_step_ms) : 16;
    dock_step_ms = now;
    if (dt > 100) dt = 100;
    if (!dock_mag_init) { ds_anim_set(&dock_mag, 0); for (int k = 0; k < NAPPS + 2; k++) ds_anim_set(&slot_off[k], 0); dock_mag_init = 1; }
    int want = hover_dock >= 0 && dock_magnify && ddrag.state != 2;
    ds_anim_to(&dock_mag, want ? DS_Q : 0);
    ds_spring_cfg_t sn = ds_spring_preset(DS_SPRING_SNAPPY);
    if (ds_prefs.reduce_motion) ds_anim_set(&dock_mag, want ? DS_Q : 0); else ds_anim_step(&dock_mag, sn, dt);
    int busy = !ds_anim_done(&dock_mag);
    for (int k = 0; k < NAPPS + 2; k++) {
        ds_anim_to(&slot_off[k], 0);
        if (ds_prefs.reduce_motion) ds_anim_set(&slot_off[k], 0); else ds_anim_step(&slot_off[k], sn, dt);
        if (!ds_anim_done(&slot_off[k])) busy = 1;
    }
    if (busy) chrome_dirty = 1;
}

static void layout_dock(void)
{
    dock_rank_init();
    int ord[NAPPS], no = 0;
    for (int i = 0; i < NAPPS; i++) if (dock_visible(i) && !(ddrag.state == 2 && ddrag.app == &apps[i])) ord[no++] = i;
    for (int i = 1; i < no; i++) {                                         /* by rank (insertion sort: a handful of icons) */
        int v = ord[i], j = i - 1;
        while (j >= 0 && dock_rank[ord[j]] > dock_rank[v]) { ord[j + 1] = ord[j]; j--; }
        ord[j + 1] = v;
    }
    /* the slots: the launcher, the apps (a gap where a dragged icon would land), the Trash */
    int key[24], gap = -1, n = 0;                                          /* key: apps index, NAPPS = launcher, NAPPS + 1 = Trash, -1 = the gap */
    key[n++] = NAPPS;
    int ins = 0;
    if (ddrag.state == 2) {                                                /* where the dragged icon would go: by the middle of the icons without it */
        int bw = DOCK_PAD * 2 + 14 + (no + 3) * DOCK_ICON + (no + 2) * DOCK_GAP;
        int x0 = (SW - bw) / 2 + DOCK_PAD + DOCK_ICON + DOCK_GAP;
        for (int i = 0; i < no; i++) if (ddrag.x > x0 + i * (DOCK_ICON + DOCK_GAP) + DOCK_ICON / 2) ins = i + 1;
        ddrag.insert = ins;
    }
    for (int i = 0; i < no; i++) {
        if (ddrag.state == 2 && i == ins) { gap = n; key[n++] = -1; }
        key[n++] = ord[i];
    }
    if (ddrag.state == 2 && ins == no) { gap = n; key[n++] = -1; }
    key[n++] = NAPPS + 1;
    dock_n = 0;
    /* the size of each: continuous, by how far its middle is from the pointer (the Dock grows under it like the Mac's) */
    int sizes[24], base_cx[24];
    int bx = 0;
    for (int i = 0; i < n; i++) { if (key[i] == NAPPS + 1) bx += 14; base_cx[i] = bx + DOCK_ICON / 2; bx += DOCK_ICON + DOCK_GAP; }
    int basew = DOCK_PAD * 2 + bx - DOCK_GAP + 14 * 0;
    int bx0 = (SW - basew) / 2 + DOCK_PAD;
    int mag = dock_magnify && ddrag.state != 2 ? dock_mag.x : 0;
    for (int i = 0; i < n; i++) {
        sizes[i] = DOCK_ICON;
        if (mag > 0 && key[i] != -1) {
            int d = mx - (bx0 + base_cx[i]);
            if (d < 0) d = -d;
            const int R = 120, EXTRA = 28;
            if (d < R) {
                int bump = (4096 + gfx_cos(d * 180 / R)) / 2;               /* 4096 under the pointer, falling to 0 at R */
                sizes[i] = DOCK_ICON + EXTRA * bump / 4096 * mag / DS_Q;
            }
        }
    }
    int total = DOCK_PAD * 2;
    for (int i = 0; i < n; i++) { total += sizes[i] + (i ? DOCK_GAP : 0); if (key[i] == NAPPS + 1) total += 14; }
    dock_w = total;
    dock_x = (SW - total) / 2;
    dock_y = SH - DOCK_MARGIN - DOCK_H;
    int x = dock_x + DOCK_PAD;
    uint32_t now = debugmon_uptime_ms();
    for (int i = 0; i < n; i++) {
        if (key[i] == NAPPS + 1) x += 14;
        int k = key[i];
        if (k >= 0) {
            if (slot_seen[k] && (slot_last[k] - x > 24 || x - slot_last[k] > 24)) slot_off[k].x += (slot_last[k] - x) * DS_Q;   /* the order changed: slide, do not jump */
            slot_last[k] = x; slot_seen[k] = 1;
            int xx = x + (slot_off[k].x + (slot_off[k].x < 0 ? -DS_Q / 2 : DS_Q / 2)) / DS_Q;
            int sz = sizes[i];
            int yy = dock_y + DOCK_H - DOCK_PAD - sz;
            if (k < NAPPS && bounce_app == &apps[k]) {                      /* a jump while the app starts: two, each lower than the last */
                uint32_t t = now - bounce_ms;
                if (t < 1500) { int hgt = (int)(30 * gfx_sin((int)(t * 180 / 420) % 180) / 4096) * (1500 - (int)t) / 1500; yy -= hgt < 0 ? -hgt : hgt; chrome_dirty = 1; }
                else bounce_app = 0;
            }
            if (k == NAPPS + 1 && trash_pulse_ms && now - trash_pulse_ms < 320) {   /* the Trash swells when something goes in */
                int pp = (int)(now - trash_pulse_ms);
                int grow = 12 * gfx_sin(pp * 180 / 320) / 4096;
                sz += grow; xx -= grow / 2; yy -= grow; chrome_dirty = 1;
            }
            dock[dock_n++] = (dock_slot_t){ xx, yy, sz, k < NAPPS ? &apps[k] : 0, k == NAPPS ? 1 : k == NAPPS + 1 ? 2 : 0 };
        }
        x += sizes[i] + DOCK_GAP;
    }
    (void)gap;
}

static int dock_hit(int x, int y)
{
    if (session != 0) return -1;            /* Recovery and the login window have no Dock */
    if (y < dock_y - 14 || y >= dock_y + DOCK_H) return -1;
    for (int i = 0; i < dock_n; i++)
        if (x >= dock[i].x - DOCK_GAP / 2 && x < dock[i].x + dock[i].size + DOCK_GAP / 2) return i;
    return -1;
}

static int app_running(const app_t *a)
{
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].open && app_for_window(&windows[i]) == a) return 1;
    return 0;
}

static void prefs_save(void);

static void dock_poof(int x, int y)
{
    int k = 0;
    for (int i = 0; i < 4; i++) if (!poofs[i].t0 || debugmon_uptime_ms() - poofs[i].t0 > 450) { k = i; break; }
    poofs[k].x = x; poofs[k].y = y; poofs[k].t0 = debugmon_uptime_ms();
    sound_poof();
    dirty = 1;
}

static void dock_reorder(const app_t *a, int ins)
{
    layout_dock();
    int ord[NAPPS], no = 0;
    for (int i = 0; i < NAPPS; i++) if (dock_visible(i) && &apps[i] != a) ord[no++] = i;
    for (int i = 1; i < no; i++) { int v = ord[i], j = i - 1; while (j >= 0 && dock_rank[ord[j]] > dock_rank[v]) { ord[j + 1] = ord[j]; j--; } ord[j + 1] = v; }
    if (ins > no) ins = no;
    int r = 0;
    for (int i = 0; i < no; i++) { if (i == ins) dock_rank[app_index(a)] = r++; dock_rank[ord[i]] = r++; }
    if (ins >= no) dock_rank[app_index(a)] = r++;
    for (int i = 0; i < NAPPS; i++) if (!dock_visible(i) && &apps[i] != a) dock_rank[i] = 100 + i;
    prefs_save();
    dirty = 1;
}

static void dock_remove(const app_t *a, int x, int y)
{
    dock_hidden |= 1u << app_index(a);
    dock_poof(x, y);
    prefs_save();
}

/* an icon let go over the Trash: an app that came from the store is deleted (after the password); one that came with tOS only leaves the Dock */
static void dock_trash(const app_t *a, int x, int y)
{
    if (a->dock == 3) {
        drm.app = a; drm.state = 1;
        dret.app = a; dret.x = x; dret.y = y; dret.t0 = debugmon_uptime_ms();
        char why[96] = "delete ";
        strcat(why, a->title);
        uihost_authorize(why);
    } else {
        dock_remove(a, x, y);
        trash_pulse_ms = debugmon_uptime_ms();
    }
    dirty = 1;
}

/* once a frame: the password for deleting an app, and the deleting */
static void dock_poll(void)
{
    if (drm.state == 1) {
        int r = uihost_authorized();
        if (r > 0) {
            if (uihost_store_start(3, app_pkg(drm.app)) == 0) {              /* TPKG_OP_REMOVE */
                drm.state = 2;
                dfly.app = drm.app; dfly.x = dret.x; dfly.y = dret.y; dfly.t0 = debugmon_uptime_ms();
                dret.app = 0;
                trash_pulse_ms = debugmon_uptime_ms() + 230;
                sound_trash();
            } else drm.state = 0;
            dirty = 1;
        } else if (r < 0) { drm.state = 0; dirty = 1; }
    } else if (drm.state == 2) {
        char pk[64] = "/system/pkg/";
        strcat(pk, app_pkg(drm.app));
        if (uihost_exists(pk) != 2) { drm.state = 0; dirty = 1; }
    }
}

/* once a frame while the pointer is held on an icon */
static void dock_drag_step(int btn)
{
    if (ddrag.state == 1) {
        if (!(btn & 1)) { ddrag.state = 0; dock_activate(ddrag.app); dirty = 1; return; }
        int dx = mx - ddrag.px, dy = my - ddrag.py;
        if (dx * dx + dy * dy <= 64) return;
        ddrag.state = 2;
    }
    ddrag.x = mx; ddrag.y = my;
    dirty = 1;
    if (btn & 1) return;
    const app_t *a = ddrag.app;
    int ins = ddrag.insert;
    ddrag.state = 0;
    layout_dock();
    int d = dock_hit(mx, my);
    int over_trash = d >= 0 && dock[d].special == 2;
    int in_dock = my >= dock_y - 24 && mx >= dock_x - 24 && mx < dock_x + dock_w + 24;
    if (over_trash) dock_trash(a, mx, my);
    else if (in_dock) dock_reorder(a, ins);
    else dock_remove(a, mx, my);
}

static void draw_dock(void)
{
    dock_step();
    layout_dock();
    {                                                      /* the Dock's own glass: nearly clear, so what is behind shows, and the edge (lens and rim) is what you see */
        ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
        g.elevation = DS_E_POPOVER;
        g.dim = 0; g.tint_scale = 30; g.adapt = 0; g.blur = 5; g.lens_px = 16; g.lens_str = 256; g.rim = 255; g.glow = 120;
        ds_glass_shape_t sh = ds_glass_rect(dock_x, dock_y, dock_w, DOCK_H, 24);
        ds_glass_draw(&bs, &sh, &g);
    }
    for (int i = 0; i < dock_n; i++) {
        if (dock[i].special == 2 && (trash_full < 0 || debugmon_uptime_ms() - trash_ms > 2000)) { trash_full = ui_trash_items() > 0; trash_ms = debugmon_uptime_ms(); }
        const char *key = dock[i].special == 1 ? "launcher" : dock[i].special == 2 ? (trash_full > 0 ? "trash_full" : "trash") : dock[i].app->icon;
        gfx_blit_scaled(&bs, icon(key, 1), dock[i].x, dock[i].y, dock[i].size, dock[i].size, 255);
        if (dock[i].special == 2) gfx_fill_alpha(&bs, dock[i].x - 12, dock_y + 12, 1, DOCK_H - 24, 0xFFFFFF, 70);
        if (dock_indicators && dock[i].app && app_running(dock[i].app))
            gfx_circle(&bs, dock[i].x + dock[i].size / 2, dock_y + DOCK_H - 4, 2, 0xFFFFFF, 220);
    }
    if (hover_dock >= 0 && hover_dock < dock_n && !menu_which && ddrag.state != 2) {
        const char *label = dock[hover_dock].special == 1 ? "Applications" :
                            dock[hover_dock].special == 2 ? "Trash" : dock[hover_dock].app->title;
        int tw = gfx_text_width(&ui_font_regular, label);
        int lx = dock[hover_dock].x + dock[hover_dock].size / 2 - (tw + 20) / 2;
        int ly = dock_y - 40 - (dock[hover_dock].size - DOCK_ICON);
        gfx_shadow(&bs, lx, ly, tw + 20, 26, 120);
        glass_panel(lx, ly, tw + 20, 26, 8, 1024);
        gfx_text(&bs, &ui_font_regular, lx + 10, ly + 5, label, P_TEXT, 255);
    }
    uint32_t now = debugmon_uptime_ms();
    if (ddrag.state == 2) {                                 /* the icon in the hand: a little larger, with a shadow; above the Dock it says Remove */
        const char *k2 = ddrag.app->icon;
        int sz = 60, gx = ddrag.x - sz / 2, gy = ddrag.y - sz / 2;
        gfx_shadow(&bs, gx + 4, gy + 6, sz - 8, sz - 8, 120);
        gfx_blit_scaled(&bs, icon(k2, 1), gx, gy, sz, sz, 240);
        int in_dock = ddrag.y >= dock_y - 24;
        int d = dock_hit(ddrag.x, ddrag.y);
        int over_trash = d >= 0 && dock[d].special == 2;
        if (!in_dock || over_trash) {
            const char *t = over_trash && ddrag.app->dock == 3 ? "Delete" : "Remove";
            int tw = gfx_text_width(&ui_font_regular, t);
            int lx = ddrag.x - (tw + 24) / 2, ly = gy - 34;
            gfx_shadow(&bs, lx, ly, tw + 24, 26, 120);
            glass_panel(lx, ly, tw + 24, 26, 13, 1024);
            gfx_text(&bs, &ui_font_regular, lx + 12, ly + 5, t, P_TEXT, 255);
        }
    }
    if (dret.app) {                                         /* an icon let go over the Trash while the password is asked: it flies back to its place */
        int p = (int)((now - dret.t0) * 1024 / 240);
        if (p >= 1024 || drm.state != 1) { if (drm.state != 1) dret.app = 0; else if (p >= 1024) dret.app = 0; }
        else {
            int e = ease(p), tx = 0, ty = dock_y + 10;
            for (int i = 0; i < dock_n; i++) if (dock[i].app == dret.app) { tx = dock[i].x; ty = dock[i].y; }
            if (!tx) tx = dret.x;
            int xx = dret.x - 30 + ((tx - (dret.x - 30)) * e >> 10), yy = dret.y - 30 + ((ty - (dret.y - 30)) * e >> 10);
            gfx_blit_scaled(&bs, icon(dret.app->icon, 1), xx, yy, 60 - (12 * e >> 10), 60 - (12 * e >> 10), 240);
            dirty = 1;
        }
    }
    if (dfly.app) {                                         /* an app going into the Trash: it shrinks and fades towards it */
        int p = (int)((now - dfly.t0) * 1024 / 260);
        int tx = SW / 2, ty = dock_y + 20;
        for (int i = 0; i < dock_n; i++) if (dock[i].special == 2) { tx = dock[i].x + dock[i].size / 2; ty = dock[i].y + dock[i].size / 2; }
        if (p >= 1024) dfly.app = 0;
        else {
            int e = ease(p), sz = 60 - (46 * e >> 10);
            int cx = dfly.x + ((tx - dfly.x) * e >> 10), cy = dfly.y + ((ty - dfly.y) * e >> 10);
            gfx_blit_scaled(&bs, icon(dfly.app->icon, 1), cx - sz / 2, cy - sz / 2, sz, sz, 255 - (200 * e >> 10));
            dirty = 1;
        }
    }
    for (int i = 0; i < 4; i++) {                           /* poof: a puff of smoke that opens and thins out */
        if (!poofs[i].t0) continue;
        int p = (int)((now - poofs[i].t0) * 1024 / 420);
        if (p >= 1024) { poofs[i].t0 = 0; continue; }
        int e = ease(p), rr = 12 + (26 * e >> 10), off = 6 + (24 * e >> 10), al = 210 * (1024 - p) >> 10;
        for (int k = 0; k < 7; k++) gfx_circle(&bs, poofs[i].x + gfx_sin(k * 51) * off / 4096, poofs[i].y - gfx_cos(k * 51) * off / 4096, rr * 7 / 10, 0xE8E8EE, al);
        gfx_circle(&bs, poofs[i].x, poofs[i].y, rr, 0xF4F4F8, al / 2);
        dirty = 1;
    }
}

static void draw_menu(void)
{
    if (!menu_which) return;
    int h = menu_height();
    uint32_t el = debugmon_uptime_ms() - menu_open_ms;
    int fading = el < 180;
    int e = fading ? ease((int)(el * 1024 / 180)) : 1024;
    int my0 = menu_y;
    int rx = menu_x - 24, ry = menu_y - 24, rw = menu_w + 48, rh = h + 56;
    if (fading) {
        /* what was under it, to blend the menu over while it appears */
        for (int j = ry; j < ry + rh; j++) {
            if (j < 0 || j >= SH) continue;
            int x0 = rx < 0 ? 0 : rx, x1 = rx + rw > SW ? SW : rx + rw;
            if (x1 > x0) memcpy(scratch + j * SW + x0, back + j * SW + x0, (size_t)(x1 - x0) * 4);
        }
        menu_y -= 6 * (1024 - e) >> 10;
    }
    gfx_shadow(&bs, menu_x, menu_y, menu_w, h, 200);
    glass_panel(menu_x, menu_y, menu_w, h, 9, 1024);
    int iy = menu_y + 4;
    for (int i = 0; i < menu_count; i++) {
        int hot = i == hover_menu && !menu_items[i].disabled;
        if (hot) gfx_rrect(&bs, menu_x + 5, iy, menu_w - 10, ITEM_H, 6, C_ACCENT, 255);
        gfx_clip(&bs, menu_x, iy, menu_w - 12, ITEM_H);
        gfx_text(&bs, &ui_font_regular, menu_x + 16, iy + 5, menu_items[i].label, hot ? 0xFFFFFF : P_TEXT, menu_items[i].disabled ? 100 : 255);
        gfx_unclip(&bs);
        iy += ITEM_H;
        if (menu_items[i].sep_after) {
            gfx_hline(&bs, menu_x + 12, iy + 4, menu_w - 24, 0xFFFFFF, 30);
            iy += 9;
        }
    }
    if (fading) {
        int a = e * 255 >> 10;
        for (int j = ry; j < ry + rh; j++) {
            if (j < 0 || j >= SH) continue;
            for (int i = rx < 0 ? 0 : rx; i < rx + rw && i < SW; i++)
                back[j * SW + i] = gfx_mix(scratch[j * SW + i], back[j * SW + i], a);
        }
        menu_y = my0;
        dirty = 1;                          /* the next frame carries on */
    }
}

/* the launcher: every app in a grid over the frosted wallpaper */
#define L_COLS 6
#define L_CELL_W 130
#define L_CELL_H 112

static int launcher_origin(int *ox, int *oy)
{
    int rows = (NAPPS + L_COLS - 1) / L_COLS;
    *ox = (SW - L_COLS * L_CELL_W) / 2;
    *oy = (SH - rows * L_CELL_H) / 2 + 10;
    return rows;
}

static int launcher_hit(int x, int y)
{
    int ox, oy;
    launcher_origin(&ox, &oy);
    if (x < ox || y < oy) return -1;
    int c = (x - ox) / L_CELL_W, r = (y - oy) / L_CELL_H;
    if (c >= L_COLS) return -1;
    int i = r * L_COLS + c;
    return i < NAPPS ? i : -1;
}

static void draw_launcher(void)
{
    memcpy(back, wall_blur, (size_t)SW * SH * 4);
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 56);
    int ox, oy;
    int rows = launcher_origin(&ox, &oy);
    /* the apps lie on one sheet of Clear glass (the wallpaper behind it is already blurred) */
    glass_panel(ox - 28, oy - 104, L_COLS * L_CELL_W + 56, rows * L_CELL_H + 124, 28, 1024);
    gfx_text_center(&bs, &ui_font_title, 0, oy - 74, SW, "Applications", P_TEXT, 255);
    for (int i = 0; i < NAPPS; i++) {
        int cx = ox + (i % L_COLS) * L_CELL_W, cy = oy + (i / L_COLS) * L_CELL_H;
        if (i == hover_launch) glass_panel(cx + 10, cy, L_CELL_W - 20, L_CELL_H - 10, 14, 1024);
        gfx_blit_scaled(&bs, icon(apps[i].icon, 1), cx + (L_CELL_W - 64) / 2, cy + 10, 64, 64, 255);
        gfx_text_center(&bs, &ui_font_regular, cx, cy + 80, L_CELL_W, apps[i].title, P_TEXT, 255);
    }
    gfx_text_center(&bs, &ui_font_small, 0, SH - 40, SW, "Click an app to open it, anywhere else to close", P_DIM, 255);
}

/* ------------------------------------------------------------------ panels */

static const int res_w[5] = { 1024, 1280, 1366, 1600, 1920 };
static const int res_h[5] = { 768, 720, 768, 900, 1080 };

static int set_resolution(int w, int h);

static void button(int x, int y, int w, int h, const char *label, int on)
{
    int sqx, sqy;
    ds_press_scale(x, y, w, h, &sqx, &sqy);                    /* Squish */
    if (sqx != 65536 || sqy != 65536) {
        int nw = (int)((int64_t)w * sqx / 65536), nh = (int)((int64_t)h * sqy / 65536);
        x += (w - nw) / 2; y += (h - nh) / 2; w = nw; h = nh;
    }
    gfx_rrect(&bs, x, y, w, h, 7, on ? C_ACCENT : 0x3A3C46, 255);
    gfx_text_center(&bs, &ui_font_regular, x, y + (h - 17) / 2, w, label, C_TEXT, 255);
}

static void section(int x, int y, const char *t)
{
    gfx_text(&bs, &ui_font_small, x, y, t, C_TEXT_DIM, 255);
}

static void draw_settings(int x, int y, int w, int h)
{
    gfx_fill(&bs, x, y, w, h, UI_BG);
    int px = x + 24, py = y + 18;
    gfx_text(&bs, &ui_font_title, px, py, "Settings", C_TEXT, 255);
    py += 44;

    section(px, py, "DISPLAY RESOLUTION"); py += 22;
    for (int i = 0; i < 5; i++) {
        char lbl[16];
        int o = 0, v = res_w[i];
        char tmp[8]; int n = 0;
        while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) lbl[o++] = tmp[--n];
        lbl[o++] = 'x';
        v = res_h[i];
        while (v) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) lbl[o++] = tmp[--n];
        lbl[o] = 0;
        button(px + i * 112, py, 104, 32, lbl, SW == res_w[i] && SH == res_h[i]);
    }
    py += 54;

    section(px, py, "WALLPAPER"); py += 22;
    static const char *wn[3] = { "Dusk", "Ocean", "Graphite" };
    static const uint32_t wa[3][2] = { { 0x302468, 0xE07A6E }, { 0x0B3A66, 0x2BB3C9 }, { 0x2A2C33, 0x5A5F6B } };
    for (int i = 0; i < 3; i++) {
        int bx = px + i * 150;
        gfx_rrect(&bs, bx - 3, py - 3, 136, 82, 10, wallpaper_choice == i ? C_ACCENT : 0x1E1F25, 255);
        gfx_surface_t tmp = bs;
        gfx_clip(&tmp, bx, py, 130, 76);
        gfx_gradient_v(&tmp, bx, py, 130, 76, wa[i][0], wa[i][1]);
        gfx_text_center(&bs, &ui_font_regular, bx, py + 84, 130, wn[i], C_TEXT, 255);
    }
    {
        int bx = px + 3 * 150;
        gfx_rrect(&bs, bx - 3, py - 3, 136, 82, 10, wallpaper_choice == 3 ? C_ACCENT : 0x1E1F25, 255);
        gfx_rrect(&bs, bx, py, 130, 76, 8, 0x2A2B33, 255);
        gfx_blit(&bs, icon("viewer", 0), bx + 55, py + 18, 255);
        gfx_text_center(&bs, &ui_font_small, bx, py + 46, 130, "PNG or JPEG", C_TEXT_DIM, 255);
        gfx_text_center(&bs, &ui_font_regular, bx, py + 84, 130, "Picture...", C_TEXT, 255);
    }
    py += 118;

    section(px, py, "DOCK"); py += 22;
    button(px, py, 220, 32, dock_magnify ? "Magnification: On" : "Magnification: Off", dock_magnify);
    py += 54;

    section(px, py, "POINTER SPEED"); py += 22;
    static const char *sp[3] = { "Slow", "Normal", "Fast" };
    for (int i = 0; i < 3; i++) button(px + i * 112, py, 104, 32, sp[i], mouse_speed == i);
    (void)h;
}

static void click_settings(int lx, int ly)
{
    int px = 24, py = 18 + 44 + 22;
    for (int i = 0; i < 5; i++)
        if (lx >= px + i * 112 && lx < px + i * 112 + 104 && ly >= py && ly < py + 32) { set_resolution(res_w[i], res_h[i]); return; }
    py += 54 + 22;
    for (int i = 0; i < 3; i++)
        if (lx >= px + i * 150 && lx < px + i * 150 + 130 && ly >= py && ly < py + 76) { set_wallpaper(i); return; }
    if (lx >= px + 450 && lx < px + 580 && ly >= py && ly < py + 76) { wm_gfx_open_native("files", 0); return; }
    py += 118 + 22;
    if (lx >= px && lx < px + 220 && ly >= py && ly < py + 32) { dock_magnify = !dock_magnify; return; }
    py += 54 + 22;
    for (int i = 0; i < 3; i++)
        if (lx >= px + i * 112 && lx < px + i * 112 + 104 && ly >= py && ly < py + 32) { mouse_speed = i; return; }
}

static void fmt_num(char *out, uint32_t v)
{
    char t[12]; int n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    int o = 0;
    while (n) out[o++] = t[--n];
    out[o] = 0;
}

static void draw_about(int x, int y, int w, int h)
{
    gfx_fill(&bs, x, y, w, h, UI_BG);
    const gfx_image_t *lg = icon("launcher", 1);
    gfx_blit_scaled(&bs, lg, x + (w - 72) / 2, y + 24, 72, 72, 255);
    gfx_text_center(&bs, &ui_font_huge, x, y + 100, w, "tOS", C_TEXT, 255);
    gfx_text_center(&bs, &ui_font_regular, x, y + 162, w, "A hobby operating system, from boot sector to desktop", C_TEXT_DIM, 255);

    char line[64], num[16];
    uint32_t total = 0, used = 0;
    memory_get_usage(&total, &used);
    int ly = y + 200;
    strcpy(line, "Display   ");
    fmt_num(num, (uint32_t)SW); strcat(line, num); strcat(line, " x ");
    fmt_num(num, (uint32_t)SH); strcat(line, num);
    gfx_text_center(&bs, &ui_font_regular, x, ly, w, line, C_TEXT, 255); ly += 24;
    strcpy(line, "Memory    ");
    fmt_num(num, used / 1024); strcat(line, num); strcat(line, " MB used of ");
    fmt_num(num, total / 1024); strcat(line, num); strcat(line, " MB");
    gfx_text_center(&bs, &ui_font_regular, x, ly, w, line, C_TEXT, 255); ly += 24;
    uint32_t up = debugmon_uptime_ms() / 1000;
    strcpy(line, "Uptime    ");
    fmt_num(num, up / 60); strcat(line, num); strcat(line, " min ");
    fmt_num(num, up % 60); strcat(line, num); strcat(line, " s");
    gfx_text_center(&bs, &ui_font_regular, x, ly, w, line, C_TEXT, 255); ly += 24;
    strcpy(line, "Tasks     ");
    fmt_num(num, task_count()); strcat(line, num);
    gfx_text_center(&bs, &ui_font_regular, x, ly, w, line, C_TEXT, 255);
    gfx_text_center(&bs, &ui_font_small, x, y + h - 30, w, "Inter & JetBrains Mono (SIL OFL)  ·  Lucide icons (ISC)", C_TEXT_DIM, 255);
    dirty = 1;               /* the uptime keeps moving */
}

static void draw_panel(window_t *w, int x, int y, int pw, int ph)
{
    if (w->panel == PANEL_SETTINGS) draw_settings(x, y, pw, ph);
    else draw_about(x, y, pw, ph);
}

/* ------------------------------------------------------------------ the password sheet
 * Every password prompt a window's task makes while the desktop is up (sudo, su, privileged
 * file operations) comes here instead of the terminal: a macOS-style dialog over everything,
 * with the asking app named, the user's name filled in and the password shown as dots. */

static struct {
    volatile int active, done;
    int async;                      /* opened by a native app: checked here, not by a task */
    int result;
    char app[48], user[32], icon[24];
    char pw[64];
    int len;
    int attempt;
    uint32_t shake_ms, last_req_ms;
} sheet;

int wm_gfx_password_sheet(const char *prompt, char *out, int max)
{
    if (!wm_gfx_mode) return -2;
    while (sheet.active) task_yield();             /* one at a time */
    window_t *w = (window_t *)task_get_userdata();
    memset((void *)&sheet.pw, 0, sizeof(sheet.pw));
    sheet.len = 0;
    strcpy(sheet.app, w && w->open ? (w->kind == WIN_KIND_TERMINAL ? "Terminal" : w->title) : "tOS");
    {
        const app_t *ap = w && w->open ? app_for_window(w) : 0;
        strcpy(sheet.icon, ap ? ap->icon : "terminal");
    }
    /* "[sudo] password for alice: " -> alice */
    sheet.user[0] = 0;
    const char *f = prompt;
    for (const char *q = prompt; *q; q++) if (q[0] == 'f' && q[1] == 'o' && q[2] == 'r' && q[3] == ' ') f = q + 4;
    int o = 0;
    while (f != prompt && *f && *f != ':' && *f != ' ' && o < 31) sheet.user[o++] = *f++;
    sheet.user[o] = 0;
    uint32_t now = debugmon_uptime_ms();
    /* asked again straight after an answer: that answer was wrong, so shake */
    if (now - sheet.last_req_ms < 3000) { sheet.attempt++; sheet.shake_ms = now; } else sheet.attempt = 0;
    sheet.done = 0;
    sheet.active = 1;
    dirty = 1;
    while (!sheet.done) task_yield();
    int r = sheet.result;
    if (r >= 0) {
        int n = sheet.len < max - 1 ? sheet.len : max - 1;
        memcpy(out, sheet.pw, (size_t)n);
        out[n] = 0;
        r = n;
    }
    memset((void *)&sheet.pw, 0, sizeof(sheet.pw));
    sheet.last_req_ms = debugmon_uptime_ms();
    sheet.active = 0;
    dirty = 1;
    return r;
}

#define SHEET_W 500
#define SHEET_H 214

static void sheet_rect(int *x, int *y)
{
    int shake = 0;
    uint32_t dt = debugmon_uptime_ms() - sheet.shake_ms;
    if (sheet.attempt && dt < 400) {
        static const int off[8] = { -12, 12, -9, 9, -5, 5, -2, 0 };
        shake = off[(dt / 50) % 8];
        dirty = 1;
    }
    *x = (SW - SHEET_W) / 2 + shake;
    *y = (SH - SHEET_H) / 2 - 60;
}

/* the dialog's layout, shared by drawing and clicking */
#define SH_FIELD_X 206
#define SH_FIELD_W (SHEET_W - SH_FIELD_X - 26)
#define SH_USER_Y  92
#define SH_PASS_Y  124
#define SH_BTN_Y   (SHEET_H - 46)
#define SH_OK_X    (SHEET_W - 26 - 76)
#define SH_CANCEL_X (SH_OK_X - 12 - 76)

/* The classic macOS authorisation dialog: a light window, a golden padlock with the asking
 * app's own icon on it, bold text, labelled fields, Cancel and a blue OK. */
static void draw_sheet(void)
{
    if (!sheet.active) return;
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 70);
    int x, y;
    sheet_rect(&x, &y);
    gfx_shadow(&bs, x, y, SHEET_W, SHEET_H, 255);
    glass_panel(x, y, SHEET_W, SHEET_H, 12, 1024);
    /* padlock, with the app's icon in its lower right corner */
    gfx_blit(&bs, gfx_image("padlock"), x + 26, y + 40, 255);
    char key[32] = "icon48_";
    strcat(key, sheet.icon[0] ? sheet.icon : "terminal");
    gfx_blit_scaled(&bs, gfx_image(key), x + 74, y + 88, 34, 34, 255);
    /* the message, wrapped in two lines at most */
    char t[128];
    strcpy(t, sheet.app);
    strcat(t, " wants to make changes. Type your password to allow this.");
    int tx = x + 132, ty = y + 40, maxw = SHEET_W - 132 - 26;
    char line[128];
    int lo = 0;
    for (const char *p2 = t; *p2; ) {
        const char *wend = p2;
        while (*wend && *wend != ' ') wend++;
        char word[48];
        int wl = (int)(wend - p2) < 47 ? (int)(wend - p2) : 47;
        memcpy(word, p2, (size_t)wl); word[wl] = 0;
        char trial[128];
        memcpy(trial, line, (size_t)lo); trial[lo] = 0;
        if (lo) strcat(trial, " ");
        strcat(trial, word);
        if (lo && gfx_text_width(&ui_font_medium, trial) > maxw) {
            line[lo] = 0;
            gfx_text(&bs, &ui_font_medium, tx, ty, line, P_TEXT, 255);
            ty += 20;
            lo = 0;
            strcpy(line, word); lo = wl;
        } else { strcpy(line, trial); lo = (int)strlen(trial); }
        p2 = *wend ? wend + 1 : wend;
    }
    line[lo] = 0;
    gfx_text(&bs, &ui_font_medium, tx, ty, line, P_TEXT, 255);
    /* fields */
    gfx_text(&bs, &ui_font_regular, x + SH_FIELD_X - 8 - gfx_text_width(&ui_font_regular, "Username:"), y + SH_USER_Y + 4, "Username:", P_TEXT, 255);
    gfx_text(&bs, &ui_font_regular, x + SH_FIELD_X - 8 - gfx_text_width(&ui_font_regular, "Password:"), y + SH_PASS_Y + 4, "Password:", P_TEXT, 255);
    gfx_fill(&bs, x + SH_FIELD_X, y + SH_USER_Y, SH_FIELD_W, 24, 0xFFFFFF);
    gfx_rrect_outline(&bs, x + SH_FIELD_X, y + SH_USER_Y, SH_FIELD_W, 24, 0, 0xB8B8B8, 255);
    gfx_text(&bs, &ui_font_regular, x + SH_FIELD_X + 6, y + SH_USER_Y + 4, sheet.user, 0x1D1D1F, 255);
    gfx_rrect(&bs, x + SH_FIELD_X - 3, y + SH_PASS_Y - 3, SH_FIELD_W + 6, 30, 5, 0x7FB2F0, 255);   /* focus ring */
    gfx_fill(&bs, x + SH_FIELD_X, y + SH_PASS_Y, SH_FIELD_W, 24, 0xFFFFFF);
    for (int i = 0; i < sheet.len && i < 30; i++) gfx_circle(&bs, x + SH_FIELD_X + 10 + i * 10, y + SH_PASS_Y + 12, 3, 0x1D1D1F, 255);
    if ((debugmon_uptime_ms() / 500) % 2 == 0) gfx_fill(&bs, x + SH_FIELD_X + 6 + sheet.len * 10, y + SH_PASS_Y + 4, 1, 16, 0x1D1D1F);
    dirty = 1;
    /* buttons */
    gfx_rrect(&bs, x + SH_CANCEL_X, y + SH_BTN_Y, 76, 24, 6, 0xFFFFFF, 255);
    gfx_rrect_outline(&bs, x + SH_CANCEL_X, y + SH_BTN_Y, 76, 24, 6, 0xBDBDBD, 255);
    gfx_text_center(&bs, &ui_font_regular, x + SH_CANCEL_X, y + SH_BTN_Y + 3, 76, "Cancel", 0x1D1D1F, 255);
    gfx_gradient_v(&bs, x + SH_OK_X + 2, y + SH_BTN_Y, 72, 24, 0x6CB3FA, 0x2A84F2);
    gfx_rrect(&bs, x + SH_OK_X, y + SH_BTN_Y, 76, 24, 6, 0x3C8EF5, 255);
    gfx_text_center(&bs, &ui_font_regular, x + SH_OK_X, y + SH_BTN_Y + 3, 76, "OK", 0xFFFFFF, 255);
}

static int authz_state;              /* 0 asking, 1 granted, -1 refused (uihost_authorize) */
static int authz_grant;              /* one privileged call may use it */

void uihost_authorize(const char *reason)
{
    (void)reason;
    if (sheet.active) return;
    uint32_t uid, gid;
    auth_session(&uid, &gid);
    memset((void *)&sheet.pw, 0, sizeof(sheet.pw));
    sheet.len = 0;
    /* the app asking is the one in front: its name in the message, its icon on the padlock */
    strcpy(sheet.app, "System Settings");
    strcpy(sheet.icon, "settings");
    if (wm_focused && wm_focused->open && wm_focused->kind == WIN_KIND_NATIVE && wm_focused->native) {
        const uiapp_class_t *c = ((uiapp_t *)wm_focused->native)->cls;
        strncpy(sheet.app, c->title, sizeof(sheet.app) - 1);
        strncpy(sheet.icon, c->icon, sizeof(sheet.icon) - 1);
    }
    strncpy(sheet.user, auth_name_of(uid), sizeof(sheet.user) - 1);
    sheet.attempt = 0;
    sheet.async = 1;
    sheet.done = 0;
    sheet.active = 1;
    authz_state = 0;
    dirty = 1;
}

int uihost_authorized(void) { return authz_state; }

int wm_gfx_take_authorization(void)
{
    if (!authz_grant) return 0;
    authz_grant = 0;
    authz_state = 0;
    return 1;
}

static void sheet_finish(int ok)
{
    if (sheet.async) {
        /* checked here: the right password grants, a wrong one shakes and asks again */
        if (ok && auth_check_password(sheet.user, sheet.pw) == 0) { authz_state = 1; authz_grant = 1; }
        else if (ok && ++sheet.attempt < 3) {
            sheet.shake_ms = debugmon_uptime_ms();
            memset((void *)&sheet.pw, 0, sizeof(sheet.pw));
            sheet.len = 0;
            dirty = 1;
            return;
        } else authz_state = -1;
        memset((void *)&sheet.pw, 0, sizeof(sheet.pw));
        sheet.async = 0;
        sheet.active = 0;
        dirty = 1;
        return;
    }
    sheet.result = ok ? 0 : -1;
    sheet.done = 1;
    dirty = 1;
}

static void sheet_input(int pressed_btn)
{
    char ch;
    while (keyboard_try_getchar(&ch)) {
        if (ch == '\n') { sheet_finish(1); return; }
        if (ch == 0x1B) { sheet_finish(0); return; }
        if (ch == '\b') { if (sheet.len) sheet.pw[--sheet.len] = 0; }
        else if ((unsigned char)ch >= 32 && sheet.len < (int)sizeof(sheet.pw) - 1) sheet.pw[sheet.len++] = ch;
        dirty = 1;
    }
    while (keyboard_get_special()) { }
    if (pressed_btn) {
        int x, y;
        sheet_rect(&x, &y);
        if (mx >= x + SH_CANCEL_X && mx < x + SH_CANCEL_X + 76 && my >= y + SH_BTN_Y && my < y + SH_BTN_Y + 24) sheet_finish(0);
        else if (mx >= x + SH_OK_X && mx < x + SH_OK_X + 76 && my >= y + SH_BTN_Y && my < y + SH_BTN_Y + 24) sheet_finish(1);
    }
}

/* ------------------------------------------------------------------ frames */

/* ------------------------------------------------------------------ sessions */

int wm_gfx_session(void) { return session; }
void wm_gfx_shutdown(void) { shutdown_screen(); }

/* Recovery's backdrop: light brushed metal, soft rings of light over it */
static void recovery_backdrop(void)
{
    for (int y = 0; y < SH; y++) {
        int base = 236 - 36 * y / SH;                                   /* lighter at the top */
        uint32_t h = (uint32_t)y * 2654435761u;
        int streak = (int)((h >> 28) & 3) - 1;                          /* brushed: each row a little off */
        for (int x = 0; x < SW; x++) {
            int dx1 = x - SW / 5, dy1 = y - SH / 3, dx2 = x - SW * 4 / 5, dy2 = y - SH * 4 / 5;
            int d1 = 0, d2 = 0;
            /* integer square roots are too slow per pixel; the squared distance makes rings that
             * tighten outwards, which reads like the Mac's wave pattern */
            d1 = (dx1 * dx1 + dy1 * dy1) / 900;
            d2 = (dx2 * dx2 + dy2 * dy2) / 1100;
            int r1 = d1 % 40, r2 = d2 % 46;
            int w1 = r1 < 20 ? r1 : 40 - r1, w2 = r2 < 23 ? r2 : 46 - r2;  /* triangle waves */
            int l = base + streak + (w1 - 10) / 4 + (w2 - 11) / 5;
            if (l > 250) l = 250;
            if (l < 150) l = 150;
            uint32_t c = (uint32_t)l;
            wall[y * SW + x] = (c << 16) | (c << 8) | (c + 3 > 255 ? 255 : c + 3);
        }
    }
    memcpy(wall_blur, wall, (size_t)SW * SH * 4);
}

static void login_reset(void);
static void load_user_desktop(void);

static void close_all_windows(void)
{
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].open) wm_close_window(&windows[i]);
}

void serial_write(const char *s);
void wm_gfx_set_session(int s)
{
    int was = session;
    serial_write(s == 1 ? "session: recovery\n" : s == 2 ? "session: login\n" : "session: desktop\n");
    if (s != 1) update_session_ok();
    session = s;
    menu_which = 0; launcher_open = 0;
    if (s == 1) {
        close_all_windows();
        ui_set_dark(0);                 /* Recovery is light, like the Mac's */
        recovery_backdrop();
        if (wm_gfx_open_native("recovery", 0) == 0 && wm_focused) {
            wm_focused->gx = (SW - wm_focused->gw) / 2;
            wm_focused->gy = TOPBAR_H + (SH - TOPBAR_H - wm_focused->gh) / 2;
        }
    } else if (s == 2) {
        close_all_windows();
        set_wallpaper(0);
        login_reset();
    } else {
        if (was == 1) close_all_windows();
        load_user_desktop();
    }
    dirty = 1;
}

/* ---- the login window ---- */

static struct {
    int n, sel, len, busy;
    uihost_user_t u[8];
    int pic[8];
    char pw[64];
    uint32_t shake_ms;
} lg;

static int picture_of(const char *name)
{
    auth_user_t u;
    if (auth_lookup(name, &u) == 0) {
        char p[96];
        strcpy(p, u.home);
        strcat(p, "/.picture");
        uint8_t *d; uint32_t n;
        if (uihost_read(p, &d, &n) == 0) {
            int v = 0;
            for (uint32_t i = 0; i < n && d[i] >= '0' && d[i] <= '9'; i++) v = v * 10 + (d[i] - '0');
            free(d);
            if (v >= 0 && v < 29) return v;
        }
    }
    int h = 0;
    for (const char *c = name; *c; c++) h += *c;
    return h % 29;
}

static void login_reset(void)
{
    memset(&lg, 0, sizeof(lg));
    lg.n = uihost_users(lg.u, 8);
    /* root is not a person: it is offered only when there is nobody else */
    int k = 0;
    for (int i = 0; i < lg.n; i++) if (lg.u[i].uid != 0) lg.u[k++] = lg.u[i];
    if (k) lg.n = k;
    for (int i = 0; i < lg.n; i++) lg.pic[i] = picture_of(lg.u[i].name);
}

static int login_avatar_x(int i) { return SW / 2 - (lg.n * 150) / 2 + i * 150 + 75; }
#define LOGIN_AV_Y (SH - 300)

static void login_submit(void)
{
    if (lg.sel < 0 || lg.sel >= lg.n) return;
    int bad = auth_check_password(lg.u[lg.sel].name, lg.pw) != 0;
    memset(lg.pw, 0, sizeof(lg.pw));
    lg.len = 0;
    auth_user_t u;
    if (bad || auth_lookup(lg.u[lg.sel].name, &u) != 0) {
        lg.shake_ms = debugmon_uptime_ms();
        sound_error();
        dirty = 1;
        return;
    }
    auth_set_session(u.uid, u.gid);
    if (!fsbridge_exists(u.home) || ramfs_chdir(u.home) != 0) ramfs_chdir("/");
    uint32_t *lock = malloc((uint32_t)SW * SH * 4);
    if (lock) memcpy(lock, back, (size_t)SW * SH * 4);        /* the lock screen as it was last shown */
    wm_gfx_set_session(0);
    if (lock) { login_transition(lock); free(lock); }
}

static void draw_login(void)
{
    memcpy(back, wall_blur, (size_t)SW * SH * 4);
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 50);
    /* the date and a large clock, like the lock screen */
    cmos_time_t t;
    cmos_get_time(&t);
    char date[40] = "";
    strcat(date, wdays_long[weekday(t.year, t.month, t.day) % 7]);
    strcat(date, ", ");
    char d2[4] = { 0 };
    if (t.day >= 10) { d2[0] = (char)('0' + t.day / 10); d2[1] = (char)('0' + t.day % 10); } else d2[0] = (char)('0' + t.day);
    strcat(date, d2); strcat(date, " "); strcat(date, months_long[(t.month + 11) % 12]);
    gfx_text_center(&bs, &ui_font_medium, 0, 70, SW, date, 0xFFFFFF, 230);
    char clk[8];
    put2(clk, t.hour); clk[2] = ':'; put2(clk + 3, t.minute); clk[5] = 0;
    gfx_text_center(&bs, &ui_font_huge, 0, 92, SW, clk, 0xFFFFFF, 245);

    int shake = 0;
    uint32_t dt = debugmon_uptime_ms() - lg.shake_ms;
    if (lg.shake_ms && dt < 400) shake = (int)((dt / 40) % 2 ? 10 : -10) * (int)(400 - dt) / 400;
    for (int i = 0; i < lg.n; i++) {
        int cx = login_avatar_x(i) + (i == lg.sel ? shake : 0);
        char key[16] = "avatar_";
        key[7] = (char)('0' + lg.pic[i] / 10); key[8] = (char)('0' + lg.pic[i] % 10); key[9] = 0;
        int sz = i == lg.sel ? 96 : 72;
        if (i == lg.sel) gfx_circle(&bs, cx, LOGIN_AV_Y + 48, 52, 0xFFFFFF, 60);
        gfx_blit_scaled(&bs, gfx_image(key), cx - sz / 2, LOGIN_AV_Y + 48 - sz / 2, sz, sz, i == lg.sel ? 255 : 200);
        gfx_text_center(&bs, &ui_font_medium, cx - 75, LOGIN_AV_Y + 108, 150, lg.u[i].full, 0xFFFFFF, i == lg.sel ? 255 : 190);
    }
    if (!lg.n) gfx_text_center(&bs, &ui_font_medium, 0, LOGIN_AV_Y + 40, SW, "No accounts", 0xFFFFFF, 220);
    if (lg.sel >= 0 && lg.sel < lg.n) {
        int fw = 230, fx = login_avatar_x(lg.sel) - fw / 2 + shake, fy = LOGIN_AV_Y + 140;
        ds_glass_t gl = ds_glass_look(DS_GLASS_CLEAR);
        gl.elevation = DS_E_FLAT;
        ds_glass_shape_t fsh = ds_glass_rect(fx, fy, fw, 32, 16);
        ds_glass_draw(&bs, &fsh, &gl);
        if (lg.len) {
            for (int k = 0; k < lg.len && k < 18; k++) gfx_circle(&bs, fx + 18 + k * 11, fy + 16, 4, 0xFFFFFF, 255);
        } else gfx_text(&bs, &ui_font_regular, fx + 16, fy + 7, "Enter Password", 0xFFFFFF, 170);
        int sq1, sq2;
        ds_press_scale(fx + fw - 32, fy, 32, 32, &sq1, &sq2);                  /* the arrow button: Squish */
        gfx_circle(&bs, fx + fw - 17, fy + 16, 12 * (sq1 + sq2) / 131072, 0xFFFFFF, lg.len ? 230 : 90);
        gfx_blit_tinted(&bs, gfx_image("glyph_arrow-right"), fx + fw - 25, fy + 8, 0x333333, 255);
    }
    /* restart and shut down, at the bottom */
    static const char *const lbl[2] = { "Restart", "Shut Down" };
    static const char *const gl[2] = { "glyph_refresh-ccw", "glyph_power" };
    for (int i = 0; i < 2; i++) {
        int bx = SW / 2 - 90 + i * 180 - 30;
        int sq1, sq2;
        ds_press_scale(bx + 12, SH - 92, 36, 36, &sq1, &sq2);                  /* Restart, Shut Down: Squish */
        gfx_circle(&bs, bx + 30, SH - 74, 18 * (sq1 + sq2) / 131072, 0xFFFFFF, 50);
        gfx_blit_tinted(&bs, gfx_image(gl[i]), bx + 22, SH - 82, 0xFFFFFF, 255);
        gfx_text_center(&bs, &ui_font_small, bx - 20, SH - 48, 100, lbl[i], 0xFFFFFF, 220);
    }
}

static void login_press(int x, int y)
{
    for (int i = 0; i < lg.n; i++) {
        int cx = login_avatar_x(i);
        if (x >= cx - 60 && x < cx + 60 && y >= LOGIN_AV_Y && y < LOGIN_AV_Y + 128) { lg.sel = i; lg.len = 0; lg.pw[0] = 0; dirty = 1; return; }
    }
    if (lg.sel >= 0 && lg.sel < lg.n) {
        int fw = 230, fx = login_avatar_x(lg.sel) - fw / 2, fy = LOGIN_AV_Y + 140;
        if (x >= fx + fw - 32 && x < fx + fw && y >= fy && y < fy + 32) { login_submit(); return; }
    }
    for (int i = 0; i < 2; i++) {
        int bx = SW / 2 - 90 + i * 180;
        if ((x - bx) * (x - bx) + (y - (SH - 74)) * (y - (SH - 74)) < 22 * 22) {
            if (i == 0) uihost_restart(); else shutdown_screen();
        }
    }
}

static void login_key(char ch)
{
    if (ch == '\n') { login_submit(); return; }
    if (ch == 0x1B) { lg.len = 0; lg.pw[0] = 0; }
    else if (ch == '\b') { if (lg.len) lg.pw[--lg.len] = 0; }
    else if ((unsigned char)ch >= 32 && lg.len < (int)sizeof(lg.pw) - 1) { lg.pw[lg.len++] = ch; lg.pw[lg.len] = 0; }
    dirty = 1;
}

/* ------------------------------------------------------------------ disks and files on the desktop */

/* Mounted removable disks sit at the top right of the desktop, like on a Mac, and what is in ~/Desktop
 * after them, in columns from the right. A double click opens one; one can be dragged (to the Trash, to a
 * folder, to an app). */
static uihost_volume_t desk_vols[VOLUMES_MAX];
static int desk_nvol, desk_sel = -1, desk_last_click = -1;
static uint32_t desk_click_ms;
#define DESK_FILES 48
static uihost_entry_t desk_files[DESK_FILES];
static int desk_nfiles;
static uint32_t desk_files_ms, desk_files_gen;
static int desk_arm = -1, desk_arm_x, desk_arm_y;      /* pressed on a file: a drag starts when the pointer moves */
static unsigned files_gen = 1;                           /* bumped when files moved: Files and the desktop look again */
unsigned uihost_files_gen(void) { return files_gen; }
void uihost_files_touch(void) { files_gen++; desk_files_ms = 0; trash_ms = 0; dirty = 1; }

static void desk_dir(char *out)
{
    ui_path_join(out, uihost_home(), "Desktop");
    if (uihost_exists(out) != 2) uihost_mkdir(out);
}

static void desk_files_load(void)
{
    if (desk_files_ms && debugmon_uptime_ms() - desk_files_ms < 1000 && desk_files_gen == files_gen) return;
    desk_files_ms = debugmon_uptime_ms();
    desk_files_gen = files_gen;
    char d[160];
    desk_dir(d);
    uihost_entry_t all[DESK_FILES];
    int n = uihost_list(d, all, DESK_FILES);
    desk_nfiles = 0;
    for (int i = 0; i < n; i++) if (all[i].name[0] != '.') desk_files[desk_nfiles++] = all[i];
    /* folders first, then by name, as the Finder lays them out */
    for (int i = 1; i < desk_nfiles; i++) {
        uihost_entry_t t = desk_files[i];
        int j = i - 1;
        while (j >= 0 && (desk_files[j].is_dir < t.is_dir || (desk_files[j].is_dir == t.is_dir && strcmp(desk_files[j].name, t.name) > 0))) { desk_files[j + 1] = desk_files[j]; j--; }
        desk_files[j + 1] = t;
    }
}

/* slot i of the desktop's grid: disks first, then files; columns of icons from the right */
static void desk_slot(int i, int *x, int *y)
{
    int per = (SH - TOPBAR_H - DOCK_H - DOCK_MARGIN - 30) / 104;
    if (per < 1) per = 1;
    *x = SW - 112 - (i / per) * 108;
    *y = TOPBAR_H + 18 + (i % per) * 104;
}

static void desk_icon(int i, const gfx_image_t *im, const char *name, int sel)
{
    int x, y;
    desk_slot(i, &x, &y);
    if (sel) gfx_rrect(&bs, x + 18, y - 4, 72, 72, 8, 0x000000, 70);
    gfx_blit(&bs, im, x + 22, y, 255);
    char nm[40];
    strncpy(nm, name, 39); nm[39] = 0;
    while (gfx_text_width(&ui_font_medium, nm) > 104 && strlen(nm) > 5) { int L = (int)strlen(nm); nm[L - 4] = '.'; nm[L - 3] = '.'; nm[L - 2] = 0; }
    int tw = gfx_text_width(&ui_font_medium, nm);
    int tx = x + 54 - tw / 2;
    if (sel) gfx_rrect(&bs, tx - 6, y + 68, tw + 12, 20, 5, UI_ACCENT, 255);
    else gfx_text(&bs, &ui_font_medium, tx + 1, y + 71, nm, 0x000000, 140);
    gfx_text(&bs, &ui_font_medium, tx, y + 70, nm, 0xFFFFFF, 255);
}

static void draw_desktop_disks(void)
{
    desk_nvol = uihost_volumes(desk_vols, VOLUMES_MAX);
    desk_files_load();
    if (desk_sel >= desk_nvol + desk_nfiles) desk_sel = -1;
    for (int i = 0; i < desk_nvol; i++) desk_icon(i, gfx_image("doc64_disk"), desk_vols[i].name, i == desk_sel);
    for (int i = 0; i < desk_nfiles; i++)
        desk_icon(desk_nvol + i, ui_file_icon(desk_files[i].name, desk_files[i].is_dir, 1), desk_files[i].name, desk_nvol + i == desk_sel);
}

static void desk_file_path(int f, char *out)
{
    char d[160];
    desk_dir(d);
    ui_path_join(out, d, desk_files[f].name);
}

static int desktop_disk_press(int x, int y)
{
    desk_arm = -1;
    for (int i = 0; i < desk_nvol + desk_nfiles; i++) {
        int dx, dy;
        desk_slot(i, &dx, &dy);
        if (x < dx + 10 || x >= dx + 100 || y < dy - 4 || y >= dy + 90) continue;
        uint32_t now = debugmon_uptime_ms();
        if (desk_last_click == i && now - desk_click_ms < 450) {   /* a double click opens it */
            if (i < desk_nvol) wm_gfx_open_native("files", desk_vols[i].path);
            else { char p[224]; desk_file_path(i - desk_nvol, p); ui_file_open(p, desk_files[i - desk_nvol].is_dir); }
            desk_last_click = -1;
        } else {
            desk_last_click = i; desk_click_ms = now;
            if (i >= desk_nvol) { desk_arm = i - desk_nvol; desk_arm_x = x; desk_arm_y = y; }
        }
        desk_sel = i;
        dirty = 1;
        return 1;
    }
    if (desk_sel >= 0) { desk_sel = -1; dirty = 1; }
    return 0;
}

/* ------------------------------------------------------------------ dragging files */

/* Files dragged out of an app (uihost_drag_files) or off the desktop: drawn under the pointer, and
 * dropped where the button comes up -- the Trash, an app in the Dock, a window that takes files, or the
 * desktop (into ~/Desktop). Alt/Option held copies instead of moving. */
static window_t *window_at(int x, int y);
enum { FD_NONE, FD_DESK, FD_TRASH, FD_DOCK, FD_WIN };
static struct {
    int active, n, from_desktop, first_dir;
    char *paths;
    char first[64];
    int target, dock_i;
    window_t *win;
} fdrag;

void uihost_drag_files(const char *paths)
{
    if (!paths || !*paths) return;
    char *copy = malloc(strlen(paths) + 1);
    if (!copy) return;
    strcpy(copy, paths);
    free(fdrag.paths);
    memset(&fdrag, 0, sizeof(fdrag));
    fdrag.paths = copy;
    for (const char *p = fdrag.paths; *p; p++) if (*p == '\n' && p[1]) fdrag.n++;
    fdrag.n++;
    char one[224];
    int l = 0;
    while (paths[l] && paths[l] != '\n' && l < 223) { one[l] = paths[l]; l++; }
    one[l] = 0;
    strncpy(fdrag.first, ui_basename(one), sizeof(fdrag.first) - 1);
    fdrag.first_dir = uihost_exists(one) == 2;
    fdrag.active = 1;
    dirty = 1;
}

/* the apps in the Dock that open a dropped file */
static int dock_takes(const app_t *a, const char *paths)
{
    if (!a || !paths || !*paths) return 0;
    for (const char *p = paths; *p; ) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        int len = (int)(e - p);
        if (len <= 0 || len >= 224) return 0;
        char one[224];
        memcpy(one, p, (size_t)len); one[len] = 0;
        int is_dir = uihost_exists(one) == 2;
        const char *kind = ui_file_kind(ui_basename(one), is_dir);
        int ok = !strcmp(a->id, "files") ||
                 (!strcmp(a->id, "notepad") && !is_dir &&
                    (!strcmp(kind, "text") || !strcmp(kind, "web"))) ||
                 ((!strcmp(a->id, "viewer") || !strcmp(a->id, "paint")) &&
                    !is_dir && !strcmp(kind, "image")) ||
                 (!strcmp(a->id, "tfire") && !is_dir && !strcmp(kind, "web"));
        if (!ok) return 0;
        p = *e ? e + 1 : e;
    }
    return 1;
}

static void fdrag_leave_window(void)
{
    if (fdrag.win && fdrag.win->open && fdrag.win->native) {
        uiapp_t *ap = fdrag.win->native;
        if (ap->cls->drop) ap->cls->drop(ap, -1, -1, fdrag.paths, -1, 0);
    }
    fdrag.win = 0;
}

static void fdrag_target(int x, int y)
{
    int copy = (uihost_keys_held() & 4) != 0;
    window_t *was = fdrag.win;
    fdrag.target = FD_NONE;
    int d = dock_hit(x, y);
    window_t *w = d < 0 && y >= TOPBAR_H ? window_at(x, y) : 0;
    if (d >= 0) {
        if (dock[d].special == 2) fdrag.target = FD_TRASH;
        else if (dock[d].special == 0 && dock_takes(dock[d].app, fdrag.paths)) { fdrag.target = FD_DOCK; fdrag.dock_i = d; }
    } else if (w && w->kind == WIN_KIND_NATIVE && w->native && y >= w->gy + TITLE_H) {
        uiapp_t *ap = w->native;
        if (was && was != w) fdrag_leave_window();
        if (ap->cls->drop && ap->cls->drop(ap, x - w->gx, y - w->gy - TITLE_H, fdrag.paths, 0, copy)) { fdrag.target = FD_WIN; fdrag.win = w; ap->dirty = 1; return; }
    } else if (!w && y >= TOPBAR_H && !fdrag.from_desktop) fdrag.target = FD_DESK;
    if (was) fdrag_leave_window();
}

static void fdrag_drop(void)
{
    int copy = (uihost_keys_held() & 4) != 0;
    char one[224];
    const char *p = fdrag.paths;
    int ok = 0, bad = 0;
    char into[160] = "";
    if (fdrag.target == FD_DESK) desk_dir(into);
    if (fdrag.target == FD_WIN && fdrag.win && fdrag.win->open && fdrag.win->native) {
        uiapp_t *ap = fdrag.win->native;
        if (ap->cls->drop) ap->cls->drop(ap, mx - fdrag.win->gx, my - fdrag.win->gy - TITLE_H, fdrag.paths, 1, copy);
        ap->dirty = 1;
        fdrag.win = 0;
        uihost_files_touch();
        return;
    }
    while (*p) {
        int l = 0;
        while (p[l] && p[l] != '\n' && l < 223) { one[l] = p[l]; l++; }
        one[l] = 0;
        p += l;
        if (*p == '\n') p++;
        if (!one[0]) continue;
        int r = -1;
        if (fdrag.target == FD_TRASH) r = ui_file_trash(one);
        else if (fdrag.target == FD_DESK) r = ui_file_move(one, into, copy, 0, 0);
        else if (fdrag.target == FD_DOCK) {
            const app_t *a = dock[fdrag.dock_i].app;
            int dir = uihost_exists(one) == 2;
            if (!strcmp(a->id, "files")) {
                if (ok) break;                              /* one Files window opens the first item's folder */
                char par[224];
                strcpy(par, one);
                if (!dir) {
                    char *sl = 0;
                    for (char *q = par; *q; q++) if (*q == '/') sl = q;
                    if (sl == par) sl[1] = 0;
                    else if (sl) *sl = 0;
                }
                wm_gfx_open_native("files", par);
            } else if (!dir) uihost_open(a->id, one);
            r = 0;
        }
        if (r == 0) ok++; else bad++;
    }
    if (fdrag.target == FD_TRASH && ok) sound_click();
    if (bad) {
        char body[160] = "";
        ui_num(body, bad);
        strcat(body, bad == 1 ? " item could not be " : " items could not be ");
        strcat(body, fdrag.target == FD_TRASH ? "moved to the Trash." : copy ? "copied." : "moved.");
        uihost_notify("files", "doc48_disk", "Files", body, 0, 0);
    }
    uihost_files_touch();
}

/* what is being dragged, under the pointer, and where it would go */
static void draw_fdrag(void)
{
    if (!fdrag.active) return;
    if (fdrag.target == FD_TRASH || fdrag.target == FD_DOCK) {
        int i = fdrag.target == FD_TRASH ? dock_n - 1 : fdrag.dock_i;
        gfx_rrect(&bs, dock[i].x - 5, dock[i].y - 5, dock[i].size + 10, dock[i].size + 10, 12, 0xFFFFFF, 90);
    } else if (fdrag.target == FD_DESK) {
        int bottom = dock_y - 8;
        if (bottom > TOPBAR_H + 12)
            gfx_rrect_outline(&bs, 5, TOPBAR_H + 5, SW - 10, bottom - TOPBAR_H - 5, 10, UI_ACCENT, 180);
    } else if (fdrag.target == FD_WIN && fdrag.win) {
        gfx_rrect_outline(&bs, fdrag.win->gx - 2, fdrag.win->gy - 2,
                          fdrag.win->gw + 4, fdrag.win->gh + 4, RADIUS + 2, UI_ACCENT, 230);
    }
    const gfx_image_t *im = ui_file_icon(fdrag.first, fdrag.first_dir, 1);
    int x = mx - 32, y = my - 40;
    gfx_blit(&bs, im, x, y, 190);
    char nm[40];
    strncpy(nm, fdrag.first, 39); nm[39] = 0;
    while (gfx_text_width(&ui_font_small, nm) > 140 && strlen(nm) > 5) { int L = (int)strlen(nm); nm[L - 4] = '.'; nm[L - 3] = '.'; nm[L - 2] = 0; }
    int tw = gfx_text_width(&ui_font_small, nm);
    gfx_rrect(&bs, mx - tw / 2 - 6, y + 64, tw + 12, 18, 5, UI_ACCENT, 200);
    gfx_text(&bs, &ui_font_small, mx - tw / 2, y + 66, nm, 0xFFFFFF, 255);
    if (fdrag.n > 1) {                                       /* how many, in a red badge */
        char c[8] = "";
        ui_num(c, fdrag.n);
        int cw = gfx_text_width(&ui_font_small, c);
        int bw = cw + 12 < 20 ? 20 : cw + 12;
        gfx_rrect(&bs, x + 56 - bw / 2, y - 4, bw, 20, 10, UI_RED, 255);
        gfx_text(&bs, &ui_font_small, x + 56 - cw / 2, y - 1, c, 0xFFFFFF, 255);
    }
    if ((uihost_keys_held() & 4) && fdrag.target != FD_TRASH && fdrag.target != FD_NONE) {   /* Option-copy: a green plus */
        gfx_circle(&bs, x + 8, y + 52, 9, UI_GREEN, 255);
        gfx_fill(&bs, x + 4, y + 51, 9, 2, 0xFFFFFF);
        gfx_fill(&bs, x + 7, y + 48, 2, 9, 0xFFFFFF);
    }
}

/* Software Update looks once, a little after the desktop is up, and says so when there is
 * something new; with a far-behind computer it insists a little more */
static void update_watch(void)
{
    static int phase, nid;
    static uint32_t t0;
    if (session != 0) return;
    uint32_t now = debugmon_uptime_ms();
    const update_info_t *u = update_info();
    if (phase == 0) { t0 = now; phase = 1; return; }
    if (phase == 1) { if (now - t0 > 15000) { update_check_async(); phase = 2; } return; }
    if (phase == 2) {
        if (u->state == UPD_CHECKING || u->state == UPD_IDLE) return;
        if (u->state == UPD_AVAILABLE) {
            char body[160] = "";
            if (u->far) {
                strcat(body, "tOS is ");
                char n[12]; n[0] = 0; fmt_num(n, (uint32_t)u->behind);
                strcat(body, n);
                strcat(body, " updates behind. Update to get the latest fixes.");
            } else {
                strcat(body, u->title[0] ? u->title : "A new version of tOS is ready to download.");
            }
            /* the app name is not an app id, so a click opens Settings here, at Software Update,
             * rather than the window manager opening it a second time at its first page */
            nid = notify_post("Software Update", "settings", u->far ? "Your tOS is out of date" : "Software Update", body, "Update", "Later");
        }
        phase = 3;
        return;
    }
    if (phase == 3 && nid > 0) {
        int r = notify_result(nid);
        if (r == 1 || r == 3) wm_gfx_open_native("settings", "update");
        if (r != 0) nid = 0;
    }
}

static void poll_volumes(void)
{
    static uint32_t last;
    uint32_t now = debugmon_uptime_ms();
    if (now - last < 500) return;
    last = now;
    int ev = volumes_poll();
    if (ev == VOLUMES_NONE) return;
    dirty = 1;
    if (ev == VOLUMES_UNSAFE) {
        /* pulled out while mounted: what macOS says, word for word */
        char body[128] = "Eject \xE2\x80\x9C";
        strcat(body, volumes_last_name());
        strcat(body, "\xE2\x80\x9D before disconnecting or turning it off.");
        notify_post("System", "doc48_disk", "Disk Not Ejected Properly", body, 0, 0);
    }
}

/* the wallpaper, the desktop's icons and the windows of one Space: all but the Dock and the top bar */
/* The top window's place as it was before the top window was drawn (what is under it): when only the contents of that window change, the place is put
 * back and the window drawn again, and the rest of the picture (the wallpaper, the windows under it, the bars) stays as it is. */
#define SNAP_M 44                                    /* the shadow reaches 40 px beyond a window */
static struct { uint32_t *px; size_t cap; int ok, armed, win, x0, y0, x1, y1, session, space, gx, gy, gw, gh; uint32_t token; } snap;
static uint32_t present_token;                       /* counts every picture sent to the screen: a snapshot is good only if nothing else was shown since */

static void snap_take(int wi)
{
    window_t *w = &windows[wi];
    int x0 = w->gx - SNAP_M, y0 = w->gy - SNAP_M, x1 = w->gx + w->gw + SNAP_M, y1 = w->gy + w->gh + SNAP_M;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SW) x1 = SW;
    if (y1 > SH) y1 = SH;
    if (x1 <= x0 || y1 <= y0) return;
    size_t need = (size_t)(x1 - x0) * (size_t)(y1 - y0) * 4;
    if (need > snap.cap) {
        free(snap.px);
        snap.px = malloc(need);
        snap.cap = snap.px ? need : 0;
        if (!snap.px) return;
    }
    for (int y = y0; y < y1; y++) memcpy(snap.px + (size_t)(y - y0) * (x1 - x0), back + (size_t)y * SW + x0, (size_t)(x1 - x0) * 4);
    snap.ok = 1; snap.win = wi; snap.x0 = x0; snap.y0 = y0; snap.x1 = x1; snap.y1 = y1;
    snap.session = session; snap.space = cur_space; snap.gx = w->gx; snap.gy = w->gy; snap.gw = w->gw; snap.gh = w->gh;
}

/* While a window is dragged: the whole screen as it is under that window (the wallpaper, the windows below it). With it the picture can be put together
 * on the host's graphics card from layers: this screen, the window, and the bars. */
static struct { uint32_t *px; size_t cap; int ok, win, session, space, x0, y0, x1, y1; uint32_t token; } fsnap;

static void fsnap_take(int wi)
{
    size_t need = (size_t)SW * SH * 4;
    if (need > fsnap.cap) {
        free(fsnap.px);
        fsnap.px = malloc(need);
        fsnap.cap = fsnap.px ? need : 0;
        if (!fsnap.px) return;
    }
    memcpy(fsnap.px, back, need);
    fsnap.ok = 1; fsnap.win = wi; fsnap.session = session; fsnap.space = cur_space;
    fsnap.x0 = snap.x0; fsnap.y0 = snap.y0; fsnap.x1 = snap.x1; fsnap.y1 = snap.y1;      /* where the window is (with its shadow) */
}

static void compose_desk_windows(int sp)
{
    int order[MAX_WINDOWS], n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].open && !windows[i].minimized && windows[i].space == sp) order[n++] = i;
    for (int i = 1; i < n; i++) {
        int k = order[i], j = i - 1;
        while (j >= 0 && windows[order[j]].z > windows[k].z) { order[j + 1] = order[j]; j--; }
        order[j + 1] = k;
    }
    int seq[MAX_WINDOWS], m = 0;                     /* the order they are drawn in: the others, then the pinned */
    for (int i = 0; i < n; i++) if (!windows[order[i]].pinned) seq[m++] = order[i];
    for (int i = 0; i < n; i++) if (windows[order[i]].pinned) seq[m++] = order[i];
    for (int i = 0; i < m; i++) {
        if (i == m - 1 && snap.armed) { snap_take(seq[i]); if (snap.ok && drag_win == &windows[seq[i]]) fsnap_take(seq[i]); }
        draw_window_g(&windows[seq[i]]);
    }
}

static void compose_desk(int sp)
{
    draw_wallpaper();
    if (session == 0) draw_desktop_disks();
    compose_desk_windows(sp);
}

uint64_t prof_wall, prof_wins, prof_chrome;                             /* what compose spends on the wallpaper copy, the windows, and the dock, bars and overlays */

/* The Dock and the bars, and what is drawn over everything (menus, panels). When none of the latter is there, the Dock and the top bar draw in two bands of
 * the screen only, and the bands as they were before are kept, so that a picture of only these can be made without the windows. */
static struct { uint32_t *px; size_t cap; int ok, session, y_top, y_dock; uint32_t token; } csnap;
#define DOCK_BAND 170                                       /* how far above the Dock its icons swell, bounce and show their labels */

static void chrome_snap_take(void)
{
    csnap.ok = 0;
    int ytop = TOPBAR_H, ydock = session == 0 ? SH - DOCK_MARGIN - DOCK_H - DOCK_BAND : SH;
    if (ydock < ytop) ydock = ytop;
    size_t need = (size_t)(ytop + (SH - ydock)) * SW * 4;
    if (need > csnap.cap) {
        free(csnap.px);
        csnap.px = malloc(need);
        csnap.cap = csnap.px ? need : 0;
        if (!csnap.px) return;
    }
    memcpy(csnap.px, back, (size_t)ytop * SW * 4);
    if (ydock < SH) memcpy(csnap.px + (size_t)ytop * SW, back + (size_t)ydock * SW, (size_t)(SH - ydock) * SW * 4);
    csnap.ok = 1; csnap.session = session; csnap.y_top = ytop; csnap.y_dock = ydock;
}

static void draw_chrome(void)
{
    if (session == 0) draw_dock();
    draw_topbar();
    draw_menu();
    if (session == 0) notify_draw(&bs, SW, SH, TOPBAR_H);
    draw_sheet();
    draw_fdrag();
    draw_overlays();
}

static void compose(void)
{
    snap.ok = 0; csnap.ok = 0; fsnap.ok = 0;
    if (session == 2) { draw_login(); return; }
    if (launcher_open) { draw_launcher(); return; }
    uint64_t t0 = tsc_read();
    draw_wallpaper();
    if (session == 0) draw_desktop_disks();
    uint64_t t1 = tsc_read();
    snap.armed = 1;
    compose_desk_windows(cur_space);
    snap.armed = 0;
    uint64_t t2 = tsc_read();
    chrome_snap_take();
    draw_chrome();
    uint64_t t3 = tsc_read();
    prof_wall += t1 - t0; prof_wins += t2 - t1; prof_chrome += t3 - t2;
}

static void cursor_erase(void)
{
    if (hw_cursor || cur_x < -50) return;
    for (int j = 0; j < 26; j++) {
        int y = cur_y + j;
        if (y < 0 || y >= SH) continue;
        int x0 = cur_x < 0 ? 0 : cur_x, x1 = cur_x + 24 > SW ? SW : cur_x + 24;
        if (x1 > x0) memcpy(lfb + y * SW + x0, back + y * SW + x0, (size_t)(x1 - x0) * 4);
    }
}

static void cursor_draw(void)
{
    if (hw_cursor) { bochs_cursor_move(&vdev, mx, my); cur_x = -100; return; }     /* the hotspot's place: the picture is drawn one pixel up and left of it */
    const gfx_image_t *c = gfx_image("cursor");
    if (!c) return;
    int ox = mx - 1, oy = my - 1;          /* the arrow's tip sits one pixel in */
    for (int j = 0; j < c->h; j++) {
        int y = oy + j;
        if (y < 0 || y >= SH) continue;
        for (int i = 0; i < c->w; i++) {
            int x = ox + i;
            if (x < 0 || x >= SW) continue;
            const uint8_t *p = c->rgba + (j * c->w + i) * 4;
            if (p[3]) lfb[y * SW + x] = gfx_mix(back[y * SW + x], gfx_rgb(p[0], p[1], p[2]), p[3]);
        }
    }
    cur_x = ox; cur_y = oy;
}

/* What the screen shows now, to send only what changed: most frames of an animation change a small part of the picture, and writing the whole
 * of it (3.5 MB) to the display memory is what costs most on a display that is not fast. */
static uint32_t *shown;
static uint64_t prof_compose, prof_present;
static uint32_t prof_frames, prof_t0;
static int shown_w, shown_h;
static void present_invalidate(void) { shown_w = 0; }

static int present_r[2][2], present_nr;                                   /* rows a short way changed (up to two bands), or none: all */
static void present_hint(int y0, int y1) { if (present_nr < 2) { present_r[present_nr][0] = y0; present_r[present_nr][1] = y1; present_nr++; } }

static void present(void)
{
    present_token++;
    int nr = present_nr, r[2][2] = { { present_r[0][0], present_r[0][1] }, { present_r[1][0], present_r[1][1] } };
    present_nr = 0;
    if (!shown || shown_w != SW || shown_h != SH) {                       /* the first frame, or another size: all of it */
        free(shown);
        shown = malloc((size_t)SW * SH * 4);
        shown_w = SW; shown_h = SH;
        if (shown) memcpy(shown, back, (size_t)SW * SH * 4);
        memcpy(lfb, back, (size_t)SW * SH * 4);
        cur_x = -100;
        cursor_draw();
        bochs_update_rect(&vdev, 0, 0, SW, SH);
        return;
    }
    cursor_erase();                                                       /* the pointer's old place gets the picture back */
    if (!nr) { r[0][0] = 0; r[0][1] = SH; nr = 1; }
    int ry0[4], ry1[4], nrun = 0;                                         /* the changed rows, as up to four bands (bands less than 8 rows apart are one) */
    for (int k = 0; k < nr; k++) {
        int a0 = r[k][0] < 0 ? 0 : r[k][0], a1 = r[k][1] > SH ? SH : r[k][1];
        for (int y = a0; y < a1; y++) {
            uint32_t *sp = shown + (size_t)y * SW;
            const uint32_t *bp = back + (size_t)y * SW;
            if (memcmp(sp, bp, (size_t)SW * 4) == 0) continue;
            memcpy(lfb + (size_t)y * SW, bp, (size_t)SW * 4);
            memcpy(sp, bp, (size_t)SW * 4);
            if (nrun && y - ry1[nrun - 1] <= 8) ry1[nrun - 1] = y;
            else if (nrun < 4) { ry0[nrun] = y; ry1[nrun] = y; nrun++; }
            else ry1[nrun - 1] = y;
        }
    }
    int ox = cur_x, oy = cur_y;
    cursor_draw();
    for (int k = 0; k < nrun; k++) bochs_update_rect(&vdev, 0, ry0[k], SW, ry1[k] - ry0[k] + 1);
    if (ox > -50) bochs_update_rect(&vdev, ox, oy, 26, 28);
    bochs_update_rect(&vdev, cur_x, cur_y, 26, 28);
}

/* ------------------------------------------------------------------ animations */

/* recordings of the animations are made with this raised (slow motion), then sped up */
#ifndef ANIM_SLOW
#define ANIM_SLOW 1
#endif

/* In a slow-motion build the frames are spaced out, so that QEMU has the time to hand each one to the recorder
 * (a loop that presents as fast as it can leaves the monitor starving). */
#if ANIM_SLOW > 1
static void anim_pace(void)
{
    static uint32_t last;
    while (debugmon_uptime_ms() - last < 250) {
        uint64_t fl;
        __asm__ volatile("pushfq; pop %0" : "=r"(fl));
        if (fl & 0x200) __asm__ volatile("hlt"); else __asm__ volatile("pause");
    }
    last = debugmon_uptime_ms();
}
#else
#define anim_pace() ((void)0)
#endif

/* 0..1024 in, eased 0..1024 out: slow start, slow end */
static int ease(int t)
{
    if (t <= 0) return 0;
    if (t >= 1024) return 1024;
    if (t < 512) return (int)(4LL * t * t * t >> 20);
    int u = 2048 - 2 * t;
    return 1024 - (int)((long long)u * u * u >> 21);
}

static int clamp1024(int v) { return v < 0 ? 0 : v > 1024 ? 1024 : v; }

/* where a window goes when it is minimised: its app's icon in the Dock (or the middle of it) */
static void dock_target(window_t *w, int *tx, int *ty, int *ts)
{
    layout_dock();
    const app_t *a = app_for_window(w);
    *tx = dock_x + dock_w / 2 - DOCK_ICON / 2; *ty = dock_y + DOCK_PAD; *ts = DOCK_ICON;
    for (int i = 0; i < dock_n; i++)
        if (a && dock[i].app == a) { *tx = dock[i].x; *ty = dock[i].y; *ts = dock[i].size; }
}

/* The Mac's genie: the window's lower edge funnels into the Dock icon and the rest pours after
 * it (minimising), or rises back out of it (restoring). The desktop without the window and a
 * picture of the window are taken once; every frame bends the picture row by row. */
static void genie(window_t *w, int restore)
{
    if (session != 0 || launcher_open) { w->minimized = !restore; if (restore) wm_focus_window(w); return; }
    int x = w->gx, y = w->gy, ww = w->gw, hh = w->gh;
    if (ww < 8 || hh < 8) { w->minimized = !restore; return; }
    uint32_t *base = malloc((uint32_t)SW * SH * 4), *pic = malloc((uint32_t)ww * hh * 4);
    if (!base || !pic) { free(base); free(pic); w->minimized = !restore; if (restore) wm_focus_window(w); return; }

    if (restore) wm_focus_window(w); else w->minimized = 0;
    compose();
    for (int j = 0; j < hh; j++)
        for (int i = 0; i < ww; i++) {
            int sx = x + i, sy = y + j;
            uint32_t c = (sx >= 0 && sx < SW && sy >= 0 && sy < SH) ? back[sy * SW + sx] & 0xFFFFFF : 0;
            /* the rounded corners stay see-through */
            int cx = i < RADIUS ? RADIUS - i : i >= ww - RADIUS ? i - (ww - RADIUS - 1) : 0;
            int cy = j < RADIUS ? RADIUS - j : j >= hh - RADIUS ? j - (hh - RADIUS - 1) : 0;
            pic[j * ww + i] = (cx && cy && cx * cx + cy * cy > RADIUS * RADIUS) ? 0 : (c | 0xFF000000u);
        }
    w->minimized = 1;
    compose();
    memcpy(base, back, (size_t)SW * SH * 4);

    int tx, ty, ts;
    dock_target(w, &tx, &ty, &ts);
    int span = ty - y > 1 ? ty - y : 1;
    uint32_t start = debugmon_uptime_ms(), dur = 460 * ANIM_SLOW;
    for (;;) {
        uint32_t el = debugmon_uptime_ms() - start;
        int t = el >= dur ? 1024 : (int)(el * 1024 / dur);
        int p = restore ? 1024 - t : t;
        memcpy(back, base, (size_t)SW * SH * 4);
        int k = ease(clamp1024(p * 1024 / 460));                       /* how far the sides have bent */
        int ybot = y + hh + (int)((long long)(ty + ts - (y + hh)) * ease(clamp1024(p * 1024 / 700)) >> 10);
        int ytop = y + (int)((long long)(ty - y) * ease(clamp1024((p - 300) * 1024 / 724)) >> 10);
        int rows = ybot - ytop;
        if (rows > 0) {
            for (int dy = ytop < 0 ? 0 : ytop; dy < ybot && dy < SH; dy++) {
                int sr = (int)((long long)(dy - ytop) * hh / rows);
                if (sr >= hh) sr = hh - 1;
                /* the funnel: a smooth S from the window's width down to the icon's */
                int f = clamp1024((dy - y) * 1024 / span);
                int sm = (int)((long long)f * f * (3072 - 2 * f) >> 20);
                int b = (int)((long long)k * sm >> 10);
                int L = x + (int)((long long)(tx - x) * b >> 10);
                int R = x + ww + (int)((long long)(tx + ts - (x + ww)) * b >> 10);
                int width = R - L;
                if (width <= 0) continue;
                const uint32_t *src = pic + sr * ww;
                uint32_t *dst = back + dy * SW;
                int step = (ww << 16) / width, acc = 0;
                for (int dx = L; dx < R; dx++, acc += step) {
                    if (dx < 0 || dx >= SW) continue;
                    uint32_t c = src[acc >> 16];
                    if (c >> 24) dst[dx] = c & 0xFFFFFF;
                }
            }
        }
        anim_pace();
        present();
        if (t >= 1024) break;
    }
    free(base);
    free(pic);
    w->minimized = !restore;
    if (restore) wm_focus_window(w);
    dirty = 1;
}

/* ------------------------------------------------------------------ Spaces and Mission Control */

/* the window on top of a Space gets the keyboard when one is shown */
static void fix_focus(void)
{
    window_t *best = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open || w->minimized || w->space != cur_space) continue;
        if (!best || w->z > best->z) best = w;
    }
    wm_focused = best;
}

/* Another Space: the desktop slides sideways, the way the Mac's does, while the Dock and the top
 * bar stay. Both Spaces are drawn once; every frame only moves rows of them. */
/* a Space with a wallpaper of its own */
static void space_apply_wall(int sp)
{
    int w = space_wall[sp];
    if (w >= 0 && w < 3 && wallpaper_choice != 3 && w != wallpaper_choice) set_wallpaper(w);
}

static void space_switch(int to)
{
    if (to < 0 || to >= nspaces || to == cur_space) return;
    int from = cur_space;
    size_t n = (size_t)SW * SH * 4;
    uint32_t *a = 0, *b = 0;
    if (session == 0 && !launcher_open) { a = malloc(n); b = malloc(n); }
    if (!a || !b) { free(a); free(b); cur_space = to; space_apply_wall(to); fix_focus(); dirty = 1; return; }
    compose_desk(from);
    memcpy(a, back, n);
    cur_space = to;
    space_apply_wall(to);
    fix_focus();
    compose_desk(to);
    memcpy(b, back, n);
    uint32_t start = debugmon_uptime_ms(), dur = 420 * ANIM_SLOW;
    for (;;) {
        uint32_t el = debugmon_uptime_ms() - start;
        int t = el >= dur ? 1024 : (int)(el * 1024 / dur);
        int off = (int)((long long)SW * ease(t) >> 10);
        for (int y = 0; y < SH; y++) {
            uint32_t *d = back + (size_t)y * SW, *fa = a + (size_t)y * SW, *fb = b + (size_t)y * SW;
            if (to > from) { memcpy(d, fa + off, (size_t)(SW - off) * 4); memcpy(d + SW - off, fb, (size_t)off * 4); }
            else { memcpy(d, fb + SW - off, (size_t)off * 4); memcpy(d + off, fa, (size_t)(SW - off) * 4); }
        }
        draw_dock();
        draw_topbar();
        anim_pace();
        present();
        if (t >= 1024) break;
    }
    free(a);
    free(b);
    dirty = 1;
}

void wm_gfx_focus_space(window_t *w)
{
    if (session == 0 && w->open && w->space != cur_space) space_switch(w->space);
}

/* Mission Control: every window of this Space flies out to a grid, the Spaces show along the top.
 * A click on a window brings it forward, a click on a Space goes there, a drag moves a window to
 * a Space, "+" makes a new one. Windows are drawn from pictures taken when it opens, scaled with
 * a smoothing filter; every move is an exponential approach, so it looks the same at any speed. */
typedef struct { uint32_t *px; int w, h; } mip_t;
typedef struct {
    window_t *win;
    mip_t m[3];                       /* the picture, half and a quarter of its size */
    int rx, ry, rw, rh;               /* where the window really is */
    int tx, ty, tw, th;               /* where the grid puts it */
    int cx, cy, cw, ch;               /* where it is now, in 1/256 pixels */
} mc_item_t;

static struct {
    int phase;                        /* 0 off, 1 open (flying out, or shown), 2 flying back */
    uint32_t last_ms, t0;
    uint32_t *base;                   /* the wallpaper alone */
    mc_item_t it[MAX_WINDOWS];        /* the windows of this Space, sharing their pictures with tp */
    mc_item_t tp[MAX_WINDOWS];        /* a picture of every window, of every Space: what the Spaces along the top show */
    int ntp;
    int n;
    int mcp;                          /* 0..1024: how far the Spaces and the dimming have come */
    int hot, hot_chip, hot_close;
    int drag, drag_moved, grab_x, grab_y, press_x, press_y;
    int pick, then_space;
    int redraw;
} mc;

static void mip_half(const mip_t *s, mip_t *d)
{
    d->w = s->w > 1 ? s->w / 2 : 1; d->h = s->h > 1 ? s->h / 2 : 1;
    d->px = malloc((size_t)d->w * d->h * 4);
    if (!d->px) return;
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++) {
            int x1 = 2 * x + 1 < s->w ? 2 * x + 1 : 2 * x, y1 = 2 * y + 1 < s->h ? 2 * y + 1 : 2 * y;
            uint32_t p[4] = { s->px[(2 * y) * s->w + 2 * x], s->px[(2 * y) * s->w + x1], s->px[y1 * s->w + 2 * x], s->px[y1 * s->w + x1] };
            uint32_t o = 0;
            for (int sh = 0; sh < 32; sh += 8) o |= (((p[0] >> sh & 255) + (p[1] >> sh & 255) + (p[2] >> sh & 255) + (p[3] >> sh & 255)) >> 2) << sh;
            d->px[y * d->w + x] = o;
        }
}

static void mc_free_item(mc_item_t *it) { for (int k = 0; k < 3; k++) { free(it->m[k].px); it->m[k].px = 0; } }

/* a picture of one window alone on the wallpaper, its corners see-through */
static int mc_capture(mc_item_t *it, window_t *w)
{
    int ww = w->gw, hh = w->gh;
    if (ww < 8 || hh < 8) return -1;
    uint32_t *pic = malloc((size_t)ww * hh * 4);
    if (!pic) return -1;
    draw_wallpaper();
    draw_window_g(w);
    for (int j = 0; j < hh; j++)
        for (int i = 0; i < ww; i++) {
            int sx = w->gx + i, sy = w->gy + j;
            uint32_t c = (sx >= 0 && sx < SW && sy >= 0 && sy < SH) ? (back[sy * SW + sx] & 0xFFFFFF) | 0xFF000000u : 0;
            int cx = i < RADIUS ? RADIUS - i : i >= ww - RADIUS ? i - (ww - RADIUS - 1) : 0;
            int cy = j < RADIUS ? RADIUS - j : j >= hh - RADIUS ? j - (hh - RADIUS - 1) : 0;
            pic[j * ww + i] = (cx && cy && cx * cx + cy * cy > RADIUS * RADIUS) ? 0 : c;
        }
    memset(it, 0, sizeof(*it));
    it->win = w;
    it->m[0].px = pic; it->m[0].w = ww; it->m[0].h = hh;
    mip_half(&it->m[0], &it->m[1]);
    if (it->m[1].px) mip_half(&it->m[1], &it->m[2]);
    it->rx = w->gx; it->ry = w->gy; it->rw = ww; it->rh = hh;
    it->cx = it->rx << 8; it->cy = it->ry << 8; it->cw = it->rw << 8; it->ch = it->rh << 8;
    return 0;
}

static void mc_chip_rect(int i, int *x, int *y, int *w, int *h)
{
    int cw = SW / 7, ch = cw * SH / SW, gap = 16;
    int count = nspaces + (nspaces < MAX_SPACES ? 1 : 0);
    int total = count * cw + (count - 1) * gap;
    *w = cw; *h = ch;
    *x = (SW - total) / 2 + i * (cw + gap);
    *y = TOPBAR_H + 14 - (int)((long long)(1024 - mc.mcp) * (ch + 60) >> 10);
}

static int mc_strip_h(void) { int cw = SW / 7; return TOPBAR_H + 14 + cw * SH / SW + 34; }

/* the grid: as many columns as give the windows the biggest size */
static void mc_layout(void)
{
    if (!mc.n) return;
    int ax = 60, ay = mc_strip_h() + 16, aw = SW - 120, ah = SH - DOCK_H - DOCK_MARGIN - 36 - ay;
    int best_cols = 1, best_scale = -1;
    for (int cols = 1; cols <= mc.n; cols++) {
        int rows = (mc.n + cols - 1) / cols, cw = aw / cols, chh = ah / rows, low = 1 << 20;
        for (int k = 0; k < mc.n; k++) {
            int s1 = (cw - 24) * 1000 / mc.it[k].rw, s2 = (chh - 52) * 1000 / mc.it[k].rh, s = s1 < s2 ? s1 : s2;
            if (s > 1000) s = 1000;
            if (s < low) low = s;
        }
        if (low > best_scale) { best_scale = low; best_cols = cols; }
    }
    int cols = best_cols, rows = (mc.n + cols - 1) / cols, cw = aw / cols, chh = ah / rows;
    for (int k = 0; k < mc.n; k++) {
        mc_item_t *it = &mc.it[k];
        int row = k / cols, col = k % cols, inrow = mc.n - row * cols < cols ? mc.n - row * cols : cols;
        int s1 = (cw - 24) * 1000 / it->rw, s2 = (chh - 52) * 1000 / it->rh, s = s1 < s2 ? s1 : s2;
        if (s > 1000) s = 1000;
        if (s < 60) s = 60;
        it->tw = it->rw * s / 1000; it->th = it->rh * s / 1000;
        int cellx = ax + (aw - inrow * cw) / 2 + col * cw, celly = ay + row * chh;
        it->tx = cellx + (cw - it->tw) / 2;
        it->ty = celly + (chh - 28 - it->th) / 2;
    }
}

static void mc_rebuild(void)
{
    for (int k = 0; k < mc.ntp; k++) mc_free_item(&mc.tp[k]);
    mc.ntp = 0; mc.n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].open && !windows[i].minimized && mc_capture(&mc.tp[mc.ntp], &windows[i]) == 0) mc.ntp++;
    mc_item_t *ws[MAX_WINDOWS];
    int n = 0;
    for (int i = 0; i < mc.ntp; i++) if (mc.tp[i].win->space == cur_space) ws[n++] = &mc.tp[i];
    for (int i = 1; i < n; i++) { mc_item_t *k = ws[i]; int j = i - 1; while (j >= 0 && ws[j]->win->gx > k->win->gx) { ws[j + 1] = ws[j]; j--; } ws[j + 1] = k; }
    for (int i = 0; i < n; i++) mc.it[mc.n++] = *ws[i];
    draw_wallpaper();
    memcpy(mc.base, back, (size_t)SW * SH * 4);
    mc_layout();
}

static void mc_open(void)
{
    if (session != 0 || launcher_open || mc.phase) return;
    memset(&mc, 0, sizeof(mc));
    mc.base = malloc((size_t)SW * SH * 4);
    if (!mc.base) return;
    mc.phase = 1; mc.drag = -1; mc.hot = -1; mc.hot_chip = -1; mc.hot_close = -1; mc.pick = -1; mc.then_space = -1;
    mc.last_ms = mc.t0 = debugmon_uptime_ms();
    mc_rebuild();
    mc.redraw = 1;
}

static void mc_leave(int pick, int then_space)
{
    if (mc.phase != 1) return;
    mc.phase = 2; mc.drag = -1; mc.pick = pick; mc.then_space = then_space; mc.t0 = debugmon_uptime_ms();
    if (pick >= 0 && pick < mc.n) wm_focus_window(mc.it[pick].win);
    for (int k = 0; k < mc.n; k++) { mc.it[k].tx = mc.it[k].rx; mc.it[k].ty = mc.it[k].ry; mc.it[k].tw = mc.it[k].rw; mc.it[k].th = mc.it[k].rh; }
    mc.redraw = 1;
}

/* one picture scaled into a rectangle, smoothed (bilinear, from the half or quarter size when it shrinks a lot) */
static void mc_blit(const mc_item_t *it, int x, int y, int w, int h)
{
    if (w < 2 || h < 2) return;
    int l = 0;
    while (l < 2 && it->m[l + 1].px && it->m[l + 1].w >= w) l++;
    const mip_t *m = &it->m[l];
    int sxs = (m->w << 16) / w, sys = (m->h << 16) / h;
    for (int j = 0; j < h; j++) {
        int dy = y + j;
        if (dy < 0 || dy >= SH) continue;
        int fy = j * sys + (sys >> 1) - 32768;
        if (fy < 0) fy = 0;
        int y0 = fy >> 16, wy = (fy >> 8) & 255, y1 = y0 + 1 < m->h ? y0 + 1 : y0;
        if (y0 >= m->h) y0 = y1 = m->h - 1;
        const uint32_t *r0 = m->px + (size_t)y0 * m->w, *r1 = m->px + (size_t)y1 * m->w;
        uint32_t *dst = back + (size_t)dy * SW;
        for (int i = 0; i < w; i++) {
            int dx = x + i;
            if (dx < 0 || dx >= SW) continue;
            int fx = i * sxs + (sxs >> 1) - 32768;
            if (fx < 0) fx = 0;
            int x0 = fx >> 16, wx = (fx >> 8) & 255, x1 = x0 + 1 < m->w ? x0 + 1 : x0;
            if (x0 >= m->w) x0 = x1 = m->w - 1;
            uint32_t p00 = r0[x0], p10 = r0[x1], p01 = r1[x0], p11 = r1[x1];
            uint32_t o = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                int top = (int)(p00 >> sh & 255) * (256 - wx) + (int)(p10 >> sh & 255) * wx;
                int bot = (int)(p01 >> sh & 255) * (256 - wx) + (int)(p11 >> sh & 255) * wx;
                o |= (uint32_t)((top * (256 - wy) + bot * wy) >> 16) << sh;
            }
            uint32_t a = o >> 24;
            if (!a) continue;
            dst[dx] = a >= 250 ? (o & 0xFFFFFF) : gfx_mix(dst[dx], o & 0xFFFFFF, (int)a);
        }
    }
}

static inline uint32_t mc_dark(uint32_t c, int k) { return (((c & 0xFF00FF) * k >> 8) & 0xFF00FF) | (((c & 0xFF00) * k >> 8) & 0xFF00); }

static void mc_frame(void)
{
    int k = 256 - (mc.mcp * 70 >> 10);
    for (int i = 0; i < SW * SH; i++) back[i] = mc_dark(mc.base[i], k);
    /* the Spaces */
    int chips = nspaces + (nspaces < MAX_SPACES ? 1 : 0);
    if (chips) {                                                          /* a sheet of Clear glass under the row of Spaces, which comes down with them */
        int x0, y0, w0, h0, x1, y1, w1, h1;
        mc_chip_rect(0, &x0, &y0, &w0, &h0);
        mc_chip_rect(chips - 1, &x1, &y1, &w1, &h1);
        glass_panel(x0 - 20, y0 - 14, x1 + w1 - x0 + 40, h0 + 14 + 14 + 30, 22, mc.mcp);
    }
    for (int i = 0; i < chips; i++) {
        int x, y, w, h;
        mc_chip_rect(i, &x, &y, &w, &h);
        if (i < nspaces) {
            for (int j = 0; j < h; j++)
                for (int q = 0; q < w; q++) {
                    int dy = y + j, dx = x + q;
                    if (dy >= 0 && dy < SH) back[dy * SW + dx] = wall[(j * SH / h) * SW + q * SW / w];
                }
            /* the real windows, lowest first */
            const mc_item_t *ord[MAX_WINDOWS];
            int no = 0;
            for (int z = 0; z < mc.ntp; z++) if (mc.tp[z].win->space == i) ord[no++] = &mc.tp[z];
            for (int a = 1; a < no; a++) { const mc_item_t *k = ord[a]; int b = a - 1; while (b >= 0 && ord[b]->win->z > k->win->z) { ord[b + 1] = ord[b]; b--; } ord[b + 1] = k; }
            for (int z = 0; z < no; z++) {
                const window_t *w2 = ord[z]->win;
                int wx = x + w2->gx * w / SW, wy = y + w2->gy * h / SH, ww = w2->gw * w / SW, wh = w2->gh * h / SH;
                if (ww < 2 || wh < 2) continue;
                gfx_rrect(&bs, wx, wy + 1, ww, wh, 2, 0x000000, 60);
                mc_blit(ord[z], wx, wy, ww, wh);
            }
            gfx_rrect_outline(&bs, x - 2, y - 2, w + 4, h + 4, 5, i == cur_space ? UI_ACCENT : 0xFFFFFF, i == cur_space ? 255 : mc.hot_chip == i ? 230 : 70);
            char lab[12] = "Desktop 0";
            lab[8] = (char)('1' + i);
            gfx_text_center(&bs, &ui_font_small, x - 20, y + h + 6, w + 40, lab, 0xFFFFFF, 230);
            if (nspaces > 1 && mc.hot_chip == i) {
                glass_panel(x + 2, y + 2, 16, 16, 8, mc.mcp);
                gfx_fill_alpha(&bs, x + 6, y + 9, 8, 2, 0xFFFFFF, 255);
            }
        } else {                                                          /* a new Space: a pane of glass with a plus */
            glass_panel(x, y, w, h, 8, mc.mcp);
            if (mc.hot_chip == i) gfx_rrect(&bs, x, y, w, h, 8, 0xFFFFFF, 34);
            gfx_fill_alpha(&bs, x + w / 2 - 12, y + h / 2 - 1, 24, 3, 0xFFFFFF, 230);
            gfx_fill_alpha(&bs, x + w / 2 - 1, y + h / 2 - 12, 3, 24, 0xFFFFFF, 230);
        }
    }
    /* the windows, the one being picked or dragged last */
    int last = mc.drag >= 0 && mc.drag_moved ? mc.drag : mc.pick;
    for (int pass = 0; pass < 2; pass++)
        for (int q = 0; q < mc.n; q++) {
            if ((q == last) != (pass == 1)) continue;
            mc_item_t *it = &mc.it[q];
            int x = it->cx >> 8, y = it->cy >> 8, w = it->cw >> 8, h = it->ch >> 8;
            gfx_rrect(&bs, x, y + 5, w, h, 10, 0x000000, 70);
            mc_blit(it, x, y, w, h);
            if (mc.hot == q && mc.phase == 1) gfx_rrect_outline(&bs, x - 3, y - 3, w + 6, h + 6, 12, 0xFFFFFF, 230);
            if (mc.phase == 1 && mc.mcp > 700) {                              /* the title of a window: on a capsule of glass */
                int tw = gfx_text_width(&ui_font_regular, it->win->title);
                if (tw > w + 40) tw = w + 40;
                glass_panel(x + (w - tw) / 2 - 12, y + h + 6, tw + 24, 26, 13, (mc.mcp - 700) * 1024 / 324);
                gfx_text_center(&bs, &ui_font_regular, x - 30, y + h + 9, w + 60, it->win->title, P_TEXT, 255);
            }
        }
    draw_dock();
    draw_topbar();
}

static int mc_item_at(int x, int y)
{
    for (int q = mc.n - 1; q >= 0; q--) {
        const mc_item_t *it = &mc.it[q];
        int ix = it->cx >> 8, iy = it->cy >> 8;
        if (x >= ix && x < ix + (it->cw >> 8) && y >= iy && y < iy + (it->ch >> 8)) return q;
    }
    return -1;
}

static int mc_chip_at(int x, int y)
{
    int chips = nspaces + (nspaces < MAX_SPACES ? 1 : 0);
    for (int i = 0; i < chips; i++) {
        int cx, cy, cw, ch;
        mc_chip_rect(i, &cx, &cy, &cw, &ch);
        if (x >= cx - 4 && x < cx + cw + 4 && y >= cy - 4 && y < cy + ch + 4) return i;
    }
    return -1;
}

/* a Space closes: its windows go to the one before it */
static void mc_close_space(int s)
{
    if (nspaces <= 1) return;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open) continue;
        if (w->space == s) w->space = s > 0 ? s - 1 : 0;
        else if (w->space > s) w->space--;
    }
    nspaces--;
    cur_space = cur_space == s ? (s > 0 ? s - 1 : 0) : cur_space > s ? cur_space - 1 : cur_space;
    fix_focus();
    mc_rebuild();
}

static void mc_move_window(int q, int space)
{
    if (space == cur_space || q < 0 || q >= mc.n) return;
    if (space >= nspaces) { if (nspaces >= MAX_SPACES) return; nspaces++; space = nspaces - 1; }
    mc.it[q].win->space = space;
    for (int i = q; i < mc.n - 1; i++) mc.it[i] = mc.it[i + 1];
    mc.n--;
    fix_focus();
    mc_layout();
}

/* called every tick while Mission Control is up */
static void mc_step(int pressed, int released, int moved, int btn)
{
    uint32_t now = debugmon_uptime_ms();
    int dt = (int)(now - mc.last_ms);
    if (dt < 1) dt = 1;
    if (dt > 100) dt = 100;
    mc.last_ms = now;
    int tau = 60 * ANIM_SLOW, kk = dt * 1024 / (dt + tau);

    if (mc.phase == 1) {
        int hot = mc.drag >= 0 ? mc.drag : mc_item_at(mx, my), chip = mc_chip_at(mx, my);
        if (hot != mc.hot || chip != mc.hot_chip) { mc.hot = hot; mc.hot_chip = chip; mc.redraw = 1; }
        if (pressed) {
            if (mc.hot >= 0) { mc.drag = mc.hot; mc.drag_moved = 0; mc.press_x = mx; mc.press_y = my; mc.grab_x = mx - (mc.it[mc.hot].cx >> 8); mc.grab_y = my - (mc.it[mc.hot].cy >> 8); }
            else if (chip >= 0) {
                int cx, cy, cw, chh;
                mc_chip_rect(chip, &cx, &cy, &cw, &chh);
                if (chip == nspaces) { nspaces++; mc.redraw = 1; }
                else if (nspaces > 1 && mx < cx + 22 && my < cy + 22) { mc_close_space(chip); mc.redraw = 1; }
                else mc_leave(-1, chip == cur_space ? -1 : chip);
            } else mc_leave(-1, -1);
        }
        if (mc.drag >= 0 && mc.phase == 1) {
            int dx = mx - mc.press_x, dy = my - mc.press_y;
            if (!mc.drag_moved && (dx * dx + dy * dy > 36)) mc.drag_moved = 1;
            if (mc.drag_moved && (btn & 1)) {
                /* the window shrinks to a small picture held by the pointer */
                mc_item_t *it = &mc.it[mc.drag];
                int tw = it->tw * 3 / 5 < 200 ? it->tw * 3 / 5 : 200;
                int th = it->th * tw / (it->tw ? it->tw : 1);
                it->cw += ((tw << 8) - it->cw) / 3; it->ch += ((th << 8) - it->ch) / 3;
                it->cx = (mx << 8) - it->cw / 2; it->cy = (my << 8) - it->ch / 2;
                mc.redraw = 1;
            }
            if (released || !(btn & 1)) {
                int q = mc.drag;
                mc.drag = -1;
                if (!mc.drag_moved) mc_leave(q, -1);
                else if (chip >= 0) { mc_move_window(q, chip); mc.hot = -1; }
                mc.redraw = 1;
            }
        }
    }

    /* everything approaches where it is going */
    int moving = 0;
    int goal = mc.phase == 1 ? 1024 : 0;
    if (mc.mcp != goal) {
        mc.mcp += (goal - mc.mcp) * kk / 1024;
        if (goal - mc.mcp < 6 && mc.mcp - goal > -6) mc.mcp = goal;
        moving = 1;
    }
    for (int q = 0; q < mc.n; q++) {
        mc_item_t *it = &mc.it[q];
        if (q == mc.drag && mc.drag_moved) continue;
        int tg[4] = { mc.it[q].tx << 8, mc.it[q].ty << 8, mc.it[q].tw << 8, mc.it[q].th << 8 };
        int *cu[4] = { &it->cx, &it->cy, &it->cw, &it->ch };
        for (int a = 0; a < 4; a++) {
            int d = tg[a] - *cu[a];
            if (d > -512 && d < 512) { if (d) { *cu[a] = tg[a]; moving = 1; } continue; }
            int st = (int)((long long)d * kk >> 10);
            *cu[a] += st ? st : d > 0 ? 1 : -1;
            moving = 1;
        }
    }
    if (moving) mc.redraw = 1;

    if (mc.phase == 2 && (!moving || now - mc.t0 > 1500u * ANIM_SLOW)) {
        for (int q = 0; q < mc.ntp; q++) mc_free_item(&mc.tp[q]);
        free(mc.base);
        int then = mc.then_space;
        memset(&mc, 0, sizeof(mc));
        mc.phase = 0;
        dirty = 1;
        if (then >= 0) space_switch(then);
        return;
    }

    if (mc.redraw) { mc.redraw = 0; anim_pace(); mc_frame(); present(); }
    else if (moved) {
        int ox = cur_x, oy = cur_y;
        cursor_erase();
        cursor_draw();
        if (ox > -50) bochs_update_rect(&vdev, ox, oy, 26, 28);
        bochs_update_rect(&vdev, cur_x, cur_y, 26, 28);
    }
}

/* ------------------------------------------------------------------ search, the window switcher, snapping, hot corners */

static int ci_find(const char *h, const char *n)
{
    if (!*n) return 1;
    for (; *h; h++) {
        const char *a = h, *b = n;
        while (*a && *b && ((*a | 32) == (*b | 32))) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}

static struct {
    int active, len, sel, n;
    uint32_t t0;
    char q[48];
    window_t *prev;
    struct { int kind; char title[48]; char sub[24]; const app_t *app; char path[160]; } r[8];
} spot;
static struct { char name[40]; char path[160]; int is_dir; } sfiles[160];
static int nsfiles;

static void spot_scan(void)
{
    static uihost_entry_t e[64];
    static const char *const sub[4] = { "", "/Desktop", "/Documents", "/Downloads" };
    nsfiles = 0;
    for (int k = 0; k < 4; k++) {
        char dir[120];
        strcpy(dir, uihost_home());
        if (strcmp(dir, "/") || sub[k][0]) strcat(dir, sub[k]);
        int n = uihost_list(dir, e, 64);
        for (int i = 0; i < n && nsfiles < 160; i++) {
            if (e[i].name[0] == '.' || strlen(e[i].name) > 39) continue;
            if (!strcmp(e[i].name, "Desktop") || !strcmp(e[i].name, "Documents") || !strcmp(e[i].name, "Downloads")) { if (k == 0 && !e[i].is_dir) continue; }
            strcpy(sfiles[nsfiles].name, e[i].name);
            strcpy(sfiles[nsfiles].path, dir);
            if (strcmp(dir, "/")) strcat(sfiles[nsfiles].path, "/");
            strcat(sfiles[nsfiles].path, e[i].name);
            sfiles[nsfiles].is_dir = e[i].is_dir;
            nsfiles++;
        }
    }
}

static void spot_search(void)
{
    static const char *const sets[] = { "Network", "Appearance", "Desktop & Dock", "Displays", "Mouse", "Users & Groups", "General", "Software Update" };
    spot.n = 0;
    for (int i = 0; i < NAPPS && spot.n < 8; i++) {
        if (spot.len ? !ci_find(apps[i].title, spot.q) : !apps[i].dock) continue;
        spot.r[spot.n].kind = 0; spot.r[spot.n].app = &apps[i];
        strcpy(spot.r[spot.n].title, apps[i].title); strcpy(spot.r[spot.n].sub, "Application");
        spot.n++;
    }
    if (!spot.len) { spot.sel = 0; return; }
    for (int i = 0; i < 8 && spot.n < 8; i++) {
        if (!ci_find(sets[i], spot.q)) continue;
        spot.r[spot.n].kind = 2; spot.r[spot.n].app = 0;
        strcpy(spot.r[spot.n].title, sets[i]); strcpy(spot.r[spot.n].sub, "Settings");
        strcpy(spot.r[spot.n].path, i == 0 ? "network" : i == 7 ? "update" : "");
        spot.n++;
    }
    for (int i = 0; i < nsfiles && spot.n < 8; i++) {
        if (!ci_find(sfiles[i].name, spot.q)) continue;
        spot.r[spot.n].kind = 1; spot.r[spot.n].app = 0;
        strcpy(spot.r[spot.n].title, sfiles[i].name); strcpy(spot.r[spot.n].sub, sfiles[i].is_dir ? "Folder" : "File");
        strcpy(spot.r[spot.n].path, sfiles[i].path);
        spot.n++;
    }
    if (spot.sel >= spot.n) spot.sel = spot.n ? spot.n - 1 : 0;
}

static void spot_open(void)
{
    if (spot.active || session != 0 || launcher_open || mc.phase) return;
    memset(&spot, 0, sizeof(spot));
    spot.active = 1;
    spot.t0 = debugmon_uptime_ms();
    spot.prev = wm_focused;
    wm_focused = 0;                      /* no window gets the typing */
    spot_scan();
    spot_search();
    dirty = 1;
}

static void spot_close(int refocus)
{
    spot.active = 0;
    if (refocus && spot.prev && spot.prev->open) wm_focused = spot.prev;
    dirty = 1;
}

static void spot_choose(int i)
{
    if (i < 0 || i >= spot.n) return;
    int kind = spot.r[i].kind;
    const app_t *a = spot.r[i].app;
    char path[160];
    strcpy(path, spot.r[i].path);
    spot_close(0);
    if (kind == 0) dock_activate(a);
    else if (kind == 2) wm_gfx_open_native("settings", path[0] ? path : 0);
    else uihost_open("files", path);
    dirty = 1;
}

static void spot_keys(void)
{
    char c;
    while (keyboard_try_getchar(&c)) {
        unsigned char u = (unsigned char)c;
        if (u == 8 || u == 127) { if (spot.len) { spot.q[--spot.len] = 0; spot.sel = 0; spot_search(); } }
        else if (u == '\n' || u == '\r') { spot_choose(spot.sel); return; }
        else if (u >= 32 && u < 127 && spot.len < 44) { spot.q[spot.len++] = c; spot.q[spot.len] = 0; spot.sel = 0; spot_search(); }
        dirty = 1;
    }
    int sp;
    while ((sp = keyboard_get_special()) != 0) {
        if (sp == 3 && spot.sel > 0) spot.sel--;
        else if (sp == 4 && spot.sel < spot.n - 1) spot.sel++;
        dirty = 1;
    }
}

#define SPOT_W 640
static int spot_height(void) { return 64 + (spot.n ? spot.n * 46 + 8 : 0); }

static void spot_click(void)
{
    int x = (SW - SPOT_W) / 2, y = 130;
    if (!ui_hit(mx, my, x, y, SPOT_W, spot_height())) { spot_close(1); return; }
    for (int i = 0; i < spot.n; i++) if (ui_hit(mx, my, x + 8, y + 64 + i * 46, SPOT_W - 16, 42)) { spot_choose(i); return; }
}

static void draw_spot(void)
{
    int p = clamp1024((int)((debugmon_uptime_ms() - spot.t0) * 1024 / (180 * ANIM_SLOW)));
    p = ease(p);
    if (p < 1024) dirty = 1;
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 80 * p >> 10);
    int w = SPOT_W, h = spot_height(), x = (SW - w) / 2, y = 130 - ((1024 - p) * 14 >> 10);
    gfx_shadow(&bs, x, y, w, h, 170 * p >> 10);
    glass_panel(x, y, w, h, 16, p);
    gfx_blit_tinted(&bs, gfx_image("glyph_search"), x + 22, y + 20, P_DIM, 230);
    if (spot.len) gfx_text(&bs, &ui_font_title, x + 58, y + 14, spot.q, P_TEXT, 255);
    else gfx_text(&bs, &ui_font_title, x + 58, y + 14, "Search apps, files and settings", P_DIM, 200);
    if ((debugmon_uptime_ms() / 500) % 2 == 0) gfx_fill_alpha(&bs, x + 58 + gfx_text_width(&ui_font_title, spot.q) + 2, y + 18, 2, 24, C_ACCENT, 255);
    if (!spot.n) return;
    gfx_fill_alpha(&bs, x + 14, y + 61, w - 28, 1, 0x808080, 70);
    for (int i = 0; i < spot.n; i++) {
        int ry = y + 64 + i * 46;
        int sel = i == spot.sel;
        if (sel) gfx_rrect(&bs, x + 8, ry, w - 16, 42, 10, C_ACCENT, 255);
        const gfx_image_t *ic = spot.r[i].kind == 0 ? icon(spot.r[i].app->icon, 1) : gfx_image(spot.r[i].kind == 2 ? "icon48_settings" : spot.r[i].sub[0] == 'F' && spot.r[i].sub[1] == 'o' ? "doc64_folder" : "doc64_generic");
        gfx_blit_scaled(&bs, ic, x + 20, ry + 7, 28, 28, 255);
        gfx_text(&bs, &ui_font_regular, x + 62, ry + 10, spot.r[i].title, sel ? 0xFFFFFF : P_TEXT, 255);
        int sw_ = gfx_text_width(&ui_font_small, spot.r[i].sub);
        gfx_text(&bs, &ui_font_small, x + w - 28 - sw_, ry + 14, spot.r[i].sub, sel ? 0xFFFFFF : P_DIM, 220);
    }
}

/* ---- the window switcher (Alt+Tab) ---- */

static struct { int active, n, idx; uint32_t t0; mc_item_t it[MAX_WINDOWS]; } at;

static void at_close(int commit)
{
    window_t *t = commit && at.n ? at.it[at.idx].win : 0;
    for (int i = 0; i < at.n; i++) mc_free_item(&at.it[i]);
    at.active = 0; at.n = 0;
    if (t && t->open) wm_focus_window(t);
    dirty = 1;
}

static void at_open(void)
{
    if (at.active || session != 0 || launcher_open || mc.phase || spot.active) return;
    memset(&at, 0, sizeof(at));
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].open && !windows[i].minimized && mc_capture(&at.it[at.n], &windows[i]) == 0) at.n++;
    for (int i = 1; i < at.n; i++) { mc_item_t k = at.it[i]; int j = i - 1; while (j >= 0 && at.it[j].win->z < k.win->z) { at.it[j + 1] = at.it[j]; j--; } at.it[j + 1] = k; }
    if (at.n < 2) { at.active = 1; at_close(0); return; }
    at.active = 1; at.idx = 1; at.t0 = debugmon_uptime_ms();
    dirty = 1;
}

static void draw_at(void)
{
    int p = ease(clamp1024((int)((debugmon_uptime_ms() - at.t0) * 1024 / (140 * ANIM_SLOW))));
    if (p < 1024) dirty = 1;
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 50 * p >> 10);
    int n = at.n, cw = (SW - 120) / n - 14;
    if (cw > 190) cw = 190;
    int ch = cw * 62 / 100 + 54, pw = n * (cw + 14) + 14, x0 = (SW - pw) / 2, y0 = (SH - ch) / 2 - 20 + ((1024 - p) * 10 >> 10);
    gfx_shadow(&bs, x0, y0, pw, ch + 28, 170 * p >> 10);
    glass_panel(x0, y0, pw, ch + 28, 20, p);
    for (int i = 0; i < n; i++) {
        mc_item_t *it = &at.it[i];
        int x = x0 + 14 + i * (cw + 14), y = y0 + 14;
        if (i == at.idx) { gfx_rrect(&bs, x - 6, y - 6, cw + 12, ch + 12, 14, C_ACCENT, 70); gfx_rrect_outline(&bs, x - 6, y - 6, cw + 12, ch + 12, 14, C_ACCENT, 255); }
        int aw = cw - 16, ah = ch - 54;
        int s = aw * 1000 / it->rw < ah * 1000 / it->rh ? aw * 1000 / it->rw : ah * 1000 / it->rh;
        if (s > 1000) s = 1000;
        int tw = it->rw * s / 1000, th = it->rh * s / 1000;
        gfx_rrect(&bs, x + (cw - tw) / 2, y + 8 + (ah - th) / 2 + 3, tw, th, 6, 0x000000, 60);
        mc_blit(it, x + (cw - tw) / 2, y + 8 + (ah - th) / 2, tw, th);
        const app_t *a = app_for_window(it->win);
        if (a) gfx_blit_scaled(&bs, icon(a->icon, 1), x + 6, y + ch - 36, 24, 24, 255);
        ui_text_fit(&bs, &ui_font_small, x + 36, y + ch - 33, cw - 42, it->win->title, P_TEXT);
    }
}

/* ---- snapping a window to a half of the screen or all of it, by dragging it to an edge ---- */

static int snap_zone;

static void snap_rect(int z, int *x, int *y, int *w, int *h)
{
    *y = TOPBAR_H; *h = dock_limit() - TOPBAR_H;
    *x = z == 2 ? SW / 2 : 0;
    *w = z == 3 ? SW : z == 1 ? SW / 2 : SW - SW / 2;
}

static void snap_apply(window_t *w, int z)
{
    if (!w || !z || !w->open || w->kind == WIN_KIND_PANEL) return;
    int x, y, ww, hh;
    snap_rect(z, &x, &y, &ww, &hh);
    int fx = w->gx, fy = w->gy, fw = w->gw, fh = w->gh;
    int resizes = w->kind == WIN_KIND_NATIVE;
    uint32_t start = debugmon_uptime_ms(), dur = 220 * ANIM_SLOW;
    for (;;) {
        uint32_t el = debugmon_uptime_ms() - start;
        int t = el >= dur ? 1024 : (int)(el * 1024 / dur), k = ease(t);
        w->gx = fx + (int)((long long)(x - fx) * k >> 10);
        w->gy = fy + (int)((long long)(y - fy) * k >> 10);
        if (resizes) { w->gw = fw + (int)((long long)(ww - fw) * k >> 10); w->gh = fh + (int)((long long)(hh - fh) * k >> 10); }
        compose();
        anim_pace();
        present();
        if (t >= 1024) break;
    }
    if (!resizes) {
        int cols = (ww - 2 * CPAD_X + CW / 2) / CW, rows = (hh - TITLE_H - 2 * CPAD_Y + CH / 2) / CH;
        set_cells(w, cols, rows);
    }
    w->gx = x; w->gy = y;
    if (resizes) { w->gw = ww; w->gh = hh; }
    wm_focus_window(w);
    dirty = 1;
}


/* ------------------------------------------------------------------ screenshots */

/* Ctrl+Shift+3: all of the screen; Ctrl+Shift+4: drag over the part you want (Esc leaves). The picture goes to ~/Desktop as "Screenshot <date> at <time>.png". */
static struct { int active, drag, x0, y0, x1, y1; uint32_t *snap; } shot;
static uint32_t shot_at_ms;                /* a screenshot of all, to be taken then (the Control Center has closed by then) */

static void shot_two(char *o, int v) { o[0] = (char)('0' + v / 10 % 10); o[1] = (char)('0' + v % 10); }

static void shot_save(const uint32_t *px, int sx, int sy, int w, int h)
{
    if (w < 1 || h < 1) return;
    uint8_t *rgba = malloc((size_t)w * h * 4);
    if (!rgba) { notify_post("Screenshot", 0, "Screenshot failed", "There is no room for it.", 0, 0); return; }
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint32_t c = px[(size_t)(sy + j) * SW + sx + i];
            uint8_t *o = rgba + ((size_t)j * w + i) * 4;
            o[0] = (uint8_t)(c >> 16); o[1] = (uint8_t)(c >> 8); o[2] = (uint8_t)c; o[3] = 255;
        }
    cmos_time_t t;
    cmos_get_time(&t);
    int year = t.year < 100 ? 2000 + t.year : t.year;
    char name[48] = "Screenshot ";
    int n = 11;
    name[n++] = (char)('0' + year / 1000 % 10); name[n++] = (char)('0' + year / 100 % 10); shot_two(name + n, year % 100); n += 2;
    name[n++] = '-'; shot_two(name + n, t.month); n += 2; name[n++] = '-'; shot_two(name + n, t.day); n += 2;
    strcpy(name + n, " at "); n += 4;
    shot_two(name + n, t.hour); n += 2; name[n++] = '.'; shot_two(name + n, t.minute); n += 2; name[n++] = '.'; shot_two(name + n, t.second); n += 2;
    strcpy(name + n, ".png");
    char dir[224], path[320];
    desk_dir(dir);
    ui_path_join(path, dir, name);
    int ok = img_save_png(path, rgba, (uint32_t)w, (uint32_t)h) == 0;
    free(rgba);
    sound_click();
    notify_post("Screenshot", 0, ok ? "Screenshot saved" : "Screenshot failed", ok ? name : "There is no room for it.", 0, 0);
    uihost_files_touch();
}

static void shot_stop(void)
{
    free(shot.snap);
    memset(&shot, 0, sizeof(shot));
    dirty = 1;
}

static void shot_area_begin(void)
{
    shot_stop();
    shot.snap = malloc((size_t)SW * SH * 4);
    if (!shot.snap) return;
    memcpy(shot.snap, back, (size_t)SW * SH * 4);
    shot.active = 1;
    dirty = 1;
}

/* called every tick while an area is being picked: the pointer decides */
static void shot_area_step(int pressed, int released)
{
    if (pressed) { shot.drag = 1; shot.x0 = shot.x1 = mx; shot.y0 = shot.y1 = my; }
    if (shot.drag) { shot.x1 = mx; shot.y1 = my; }
    if (released && shot.drag) {
        int x0 = shot.x0 < shot.x1 ? shot.x0 : shot.x1, x1 = shot.x0 < shot.x1 ? shot.x1 : shot.x0;
        int y0 = shot.y0 < shot.y1 ? shot.y0 : shot.y1, y1 = shot.y0 < shot.y1 ? shot.y1 : shot.y0;
        uint32_t *snap = shot.snap;
        shot.snap = 0;
        if (x1 - x0 >= 4 && y1 - y0 >= 4) shot_save(snap, x0, y0, x1 - x0, y1 - y0);
        free(snap);
        shot_stop();
    }
    dirty = 1;
}

static void draw_shot_area(void)
{
    if (!shot.active || !shot.snap) return;
    gfx_fill_alpha(&bs, 0, 0, SW, SH, 0x000000, 90);
    if (!shot.drag) return;
    int x0 = shot.x0 < shot.x1 ? shot.x0 : shot.x1, x1 = shot.x0 < shot.x1 ? shot.x1 : shot.x0;
    int y0 = shot.y0 < shot.y1 ? shot.y0 : shot.y1, y1 = shot.y0 < shot.y1 ? shot.y1 : shot.y0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SW) x1 = SW;
    if (y1 > SH) y1 = SH;
    for (int y = y0; y < y1; y++) memcpy(back + (size_t)y * SW + x0, shot.snap + (size_t)y * SW + x0, (size_t)(x1 - x0) * 4);
    gfx_rrect_outline(&bs, x0, y0, x1 - x0, y1 - y0, 0, 0xFFFFFF, 220);
    char lab[24];
    int o = 0;
    ui_num(lab, x1 - x0); o = (int)strlen(lab); lab[o++] = ' '; lab[o++] = 'x'; lab[o++] = ' '; ui_num(lab + o, y1 - y0);
    int tw = gfx_text_width(&ui_font_small, lab);
    glass_panel(x0, y0 - 28 < 0 ? y0 + 6 : y0 - 28, tw + 20, 22, 11, 1024);
    gfx_text(&bs, &ui_font_small, x0 + 10, (y0 - 28 < 0 ? y0 + 6 : y0 - 28) + 3, lab, P_TEXT, 255);
}

/* ------------------------------------------------------------------ the Control Center */

/* A panel of Clear glass under the top bar: the network, dark mode, Do Not Disturb, the interface sounds, the volume, a screenshot and Settings. */
#define CC_W 320
#define CC_H 292
static struct { int open, closing, drag; uint32_t t0; } cc;
static int cc_volume = 80;

static int cc_is_open(void) { return cc.open; }
static int cc_x(void) { return SW - CC_W - 10; }

static void cc_toggle(void)
{
    if (cc.open && !cc.closing) { cc.closing = 1; cc.t0 = debugmon_uptime_ms(); }
    else if (!cc.open) { cc.open = 1; cc.closing = 0; cc.drag = 0; cc.t0 = debugmon_uptime_ms(); menu_which = 0; }
    dirty = 1;
}

static int cc_p(void)                                   /* how far it has come in: 0..1024 (in 200 ms, out in 120) */
{
    uint32_t el = debugmon_uptime_ms() - cc.t0;
    if (ds_prefs.reduce_motion) return cc.closing ? 0 : 1024;
    if (cc.closing) { if (el >= 120) return 0; return 1024 - (int)(el * 1024 / 120); }
    if (el >= 200) return 1024;
    return ds_bezier_at(ds_easing(DS_EASE_OUT), (int)(el * 65536 / 200)) >> 6;
}

static void cc_tile_rect(int i, int *x, int *y, int *w, int *h)
{
    int cx = cc_x() + 16, cy = TOPBAR_H + 6 + 16, tw = (CC_W - 32 - 12) / 2;
    *x = cx + (i & 1) * (tw + 12); *y = cy + (i >> 1) * (64 + 12); *w = tw; *h = 64;
}
static void cc_slider_rect(int *x, int *y, int *w, int *h) { *x = cc_x() + 16; *y = TOPBAR_H + 6 + 16 + 2 * (64 + 12) + 24; *w = CC_W - 32; *h = 26; }
static void cc_button_rect(int i, int *x, int *y, int *w, int *h)
{
    int cx = cc_x() + 16, tw = (CC_W - 32 - 12) / 2;
    *x = cx + i * (tw + 12); *y = TOPBAR_H + 6 + CC_H - 16 - 40; *w = tw; *h = 40;
}

static void cc_squish(int *x, int *y, int *w, int *h)
{
    int sqx, sqy;
    ds_press_scale(*x, *y, *w, *h, &sqx, &sqy);
    if (sqx != 65536 || sqy != 65536) {
        int nw = (int)((int64_t)*w * sqx / 65536), nh = (int)((int64_t)*h * sqy / 65536);
        *x += (*w - nw) / 2; *y += (*h - nh) / 2; *w = nw; *h = nh;
    }
}

static void draw_cc(void)
{
    if (!cc.open) return;
    int p = cc_p();
    if (cc.closing && p <= 0) { cc.open = 0; cc.closing = 0; dirty = 1; return; }
    if (p < 1024) dirty = 1;
    int px = cc_x(), py = TOPBAR_H + 6;
    glass_panel(px, py, CC_W, CC_H, 20, p);
    if (p < 700) return;                                                  /* the contents come in as the glass settles */
    static const char *const names[4] = { "Network", "Dark Mode", "Do Not Disturb", "UI Sounds" };
    int on[4] = { net_ip != 0, ui_theme.dark, notify_dnd(), sound_get_enabled() };
    const char *sub[4] = { net_ip ? "Connected" : "Not connected", ui_theme.dark ? "On" : "Off", on[2] ? "On" : "Off", on[3] ? "On" : "Off" };
    for (int i = 0; i < 4; i++) {
        int x, y, w, h;
        cc_tile_rect(i, &x, &y, &w, &h);
        cc_squish(&x, &y, &w, &h);
        gfx_rrect(&bs, x, y, w, h, 14, on[i] ? C_ACCENT : 0xFFFFFF, on[i] ? 255 : 34);
        gfx_text(&bs, &ui_font_medium, x + 14, y + 12, names[i], on[i] ? 0xFFFFFF : P_TEXT, 255);
        gfx_text(&bs, &ui_font_small, x + 14, y + 36, sub[i], on[i] ? 0xE8F0FF : P_DIM, 255);
    }
    int sx, sy, sw, sh;
    cc_slider_rect(&sx, &sy, &sw, &sh);
    gfx_text(&bs, &ui_font_small, sx + 2, sy - 20, "Volume", P_DIM, 255);
    gfx_rrect(&bs, sx, sy, sw, sh, sh / 2, 0xFFFFFF, 34);
    int fw = sh + (sw - sh) * cc_volume / 100;
    gfx_rrect(&bs, sx, sy, fw, sh, sh / 2, 0xFFFFFF, 235);
    gfx_blit_tinted(&bs, gfx_image("glyph_volume-2"), sx + 6, sy + 5, 0x6E6E78, 255);
    for (int i = 0; i < 2; i++) {
        int x, y, w, h;
        cc_button_rect(i, &x, &y, &w, &h);
        cc_squish(&x, &y, &w, &h);
        gfx_rrect(&bs, x, y, w, h, 12, 0xFFFFFF, 34);
        gfx_text_center(&bs, &ui_font_medium, x, y + 11, w, i ? "Settings" : "Screenshot", P_TEXT, 255);
    }
}

static void cc_set_volume_from(int x)
{
    int sx, sy, sw, sh;
    cc_slider_rect(&sx, &sy, &sw, &sh);
    int v = (x - sx - sh / 2) * 100 / (sw - sh);
    cc_volume = v < 0 ? 0 : v > 100 ? 100 : v;
    audio_set_volume((uint8_t)cc_volume);
    dirty = 1;
}

/* a press with the panel open: 1 = it was for the panel (or closed it) */
static int cc_press(int x, int y)
{
    if (!cc.open || cc.closing) return 0;
    int px = cc_x(), py = TOPBAR_H + 6;
    if (x < px || x >= px + CC_W || y < py || y >= py + CC_H) {
        cc_toggle();
        return y < TOPBAR_H && x >= vol_icon_x - 6 && x < vol_icon_x + 22;      /* the icon itself only closes it */
    }
    for (int i = 0; i < 4; i++) {
        int tx, ty, tw, th;
        cc_tile_rect(i, &tx, &ty, &tw, &th);
        if (x < tx || x >= tx + tw || y < ty || y >= ty + th) continue;
        if (i == 0) { cc_toggle(); wm_gfx_open_native("netmon", 0); }
        else if (i == 1) { auto_dark = 0; ui_set_dark(!ui_theme.dark); }
        else if (i == 2) notify_set_dnd(!notify_dnd());
        else sound_set_enabled(!sound_get_enabled());
        sound_click();
        dirty = 1;
        return 1;
    }
    int sx, sy, sw, sh;
    cc_slider_rect(&sx, &sy, &sw, &sh);
    if (x >= sx && x < sx + sw && y >= sy - 4 && y < sy + sh + 4) { cc.drag = 1; cc_set_volume_from(x); return 1; }
    for (int i = 0; i < 2; i++) {
        int bx, by, bw, bh;
        cc_button_rect(i, &bx, &by, &bw, &bh);
        if (x < bx || x >= bx + bw || y < by || y >= by + bh) continue;
        cc.open = 0; cc.closing = 0;                                            /* gone at once, so it is not in the picture */
        if (i == 0) shot_at_ms = debugmon_uptime_ms() + 120; else wm_gfx_open_native("settings", 0);
        dirty = 1;
        return 1;
    }
    return 1;
}

static void draw_overlays(void)
{
    if (snap_zone && drag_win) {
        int x, y, w, h;
        snap_rect(snap_zone, &x, &y, &w, &h);
        gfx_rrect(&bs, x + 8, y + 8, w - 16, h - 16, 14, 0xFFFFFF, 60);
        gfx_rrect_outline(&bs, x + 8, y + 8, w - 16, h - 16, 14, C_ACCENT, 230);
    }
    if (at.active) draw_at();
    if (spot.active) draw_spot();
    draw_cc();
    draw_shot_area();
}

/* Logging in: the blurred lock screen clears into the desktop, the way the Mac's does. */
static void login_transition(const uint32_t *from)
{
    compose();
    uint32_t *to = malloc((uint32_t)SW * SH * 4);
    if (!to) return;
    memcpy(to, back, (size_t)SW * SH * 4);
    uint32_t start = debugmon_uptime_ms(), dur = 650 * ANIM_SLOW;
    for (;;) {
        uint32_t el = debugmon_uptime_ms() - start;
        int t = el >= dur ? 1024 : (int)(el * 1024 / dur);
        int a = ease(t) * 255 >> 10;
        if (a >= 255) break;
        for (int i = 0; i < SW * SH; i++) back[i] = gfx_mix(from[i], to[i], a);
        anim_pace();
        present();
    }
    memcpy(back, to, (size_t)SW * SH * 4);
    present();
    free(to);
}

static void shutdown_screen(void)
{
    gfx_fill(&bs, 0, 0, SW, SH, 0x000000);
    memcpy(lfb, back, (size_t)SW * SH * 4);
    bochs_update_rect(&vdev, 0, 0, SW, SH);
    acpi_poweroff();                                                     /* (what follows is for a computer that stays on) */
    gfx_blit_scaled(&bs, icon("launcher", 1), (SW - 72) / 2, SH / 2 - 110, 72, 72, 255);
    gfx_text_center(&bs, &ui_font_title, 0, SH / 2 - 20, SW, "tOS", C_TEXT, 255);
    gfx_text_center(&bs, &ui_font_regular, 0, SH / 2 + 20, SW, "It is now safe to turn off your computer.", C_TEXT_DIM, 255);
    memcpy(lfb, back, (size_t)SW * SH * 4);
    bochs_update_rect(&vdev, 0, 0, SW, SH);
    for (;;) __asm__ volatile("cli; hlt");
}

/* ------------------------------------------------------------------ wallpaper, mode */

static void fmt_num(char *out, uint32_t v);

/* ---- desktop settings, kept in ~/.desktop as key=value lines ---- */

static int set_resolution(int w, int h);
static void set_wallpaper(int choice);
static void prefs_save(void);
static void set_accent(int v);

/* ---- the user's own themes: ~/.themes/NAME/theme.conf, and NAME/<icons folder>/<picture name>.png ---- */

static char utheme_name[8][32];
static int utheme_n, utheme_cur = -1;
static uint32_t utheme_scan_ms;

static void themes_dir(char *out)
{
    strcpy(out, uihost_home());
    if (strcmp(out, "/")) strcat(out, "/");
    strcat(out, ".themes");
}

int uihost_user_themes(void)
{
    uint32_t now = debugmon_uptime_ms();
    if (utheme_scan_ms && now - utheme_scan_ms < 3000) return utheme_n;
    utheme_scan_ms = now ? now : 1;
    static uihost_entry_t e[16];
    char d[96];
    themes_dir(d);
    int n = uihost_list(d, e, 16);
    utheme_n = 0;
    for (int i = 0; i < n && utheme_n < 8; i++)
        if (e[i].is_dir && strlen(e[i].name) < 32) strcpy(utheme_name[utheme_n++], e[i].name);
    return utheme_n;
}

const char *uihost_user_theme_name(int i) { return i >= 0 && i < utheme_n ? utheme_name[i] : ""; }

/* the text after "key=" on its line, up to the end of the line */
static int conf_str(const char *text, const char *key, char *out, int max)
{
    int kl = (int)strlen(key);
    for (const char *p = text; *p; p++) {
        if ((p == text || p[-1] == '\n') && !strncmp(p, key, (size_t)kl) && p[kl] == '=') {
            int n = 0;
            for (p += kl + 1; *p && *p != '\n' && *p != '\r' && n < max - 1; p++) out[n++] = *p;
            out[n] = 0;
            return 1;
        }
    }
    return 0;
}

static int pref_int(const char *text, const char *key, int dflt);
static void set_wallpaper(int choice);
static void set_accent(int v);

static void user_theme_icons(const char *dir)
{
    gfx_overlay_clear();
    for (int k = 0; k < ui_image_count; k++) {
        const char *nm = ui_images[k].name;
        if (!strcmp(nm, "wallpaper") || !strcmp(nm, "cursor")) continue;
        char p[256];
        strcpy(p, dir); strcat(p, "/"); strcat(p, nm); strcat(p, ".png");
        if (!uihost_exists(p)) continue;
        uint8_t *rgba; uint32_t w, h; const char *err;
        if (img_load(p, &rgba, &w, &h, &err) != 0) continue;
        int W = ui_images[k].w, H = ui_images[k].h;
        if ((int)w != W || (int)h != H) {                  /* a picture of another size is scaled to the one it replaces */
            uint8_t *s = malloc((size_t)W * H * 4);
            if (!s) { free(rgba); continue; }
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) memcpy(s + ((size_t)y * W + x) * 4, rgba + (((size_t)y * h / H) * w + (size_t)x * w / W) * 4, 4);
            free(rgba);
            rgba = s;
        }
        gfx_overlay_add(nm, rgba, W, H);
    }
}

static void user_theme_apply(int i)
{
    if (i < 0 || i >= utheme_n) return;
    char dir[160], p[200], v[96];
    themes_dir(dir);
    strcat(dir, "/"); strcat(dir, utheme_name[i]);
    strcpy(p, dir); strcat(p, "/theme.conf");
    uint8_t *d; uint32_t len;
    if (uihost_read(p, &d, &len) != 0) return;
    char *t = malloc(len + 1);
    if (!t) { free(d); return; }
    memcpy(t, d, len); t[len] = 0;
    free(d);
    ui_set_dark(pref_int(t, "dark", 1));
    if (conf_str(t, "accent", v, sizeof v)) {
        uint32_t c = 0;
        for (const char *q = v[0] == '#' ? v + 1 : v; *q; q++) c = c * 16 + (uint32_t)(*q >= 'a' ? *q - 'a' + 10 : *q >= 'A' ? *q - 'A' + 10 : *q - '0');
        ui_accent = c & 0xFFFFFF;
        accent_choice = -1;
    } else set_accent(0);
    gfx_overlay_clear();
    gfx_set_icon_pack(0);
    if (conf_str(t, "icons", v, sizeof v)) {
        if (!strcmp(v, "classic")) gfx_set_icon_pack(1);
        else if (strcmp(v, "whitesur")) { char ip[256]; strcpy(ip, dir); strcat(ip, "/"); strcat(ip, v); user_theme_icons(ip); }
    }
    if (conf_str(t, "wallpaper", v, sizeof v)) {
        if (v[0] >= '0' && v[0] <= '2' && !v[1]) set_wallpaper(v[0] - '0');
        else { char wp[256]; strcpy(wp, dir); strcat(wp, "/"); strcat(wp, v); if (uihost_set_wallpaper(wp) != 0) set_wallpaper(0); }
    } else set_wallpaper(0);
    free(t);
    utheme_cur = i;
    dirty = 1;
}

/* the preset whose settings are all in force, or -1 */
static int theme_match(void)
{
    for (int i = 0; i < ui_preset_count; i++)
        if (ui_presets[i].dark == ui_theme.dark && ui_presets[i].accent == accent_choice &&
            ui_presets[i].wallpaper == wallpaper_choice && ui_presets[i].icons == gfx_icon_pack()) return i;
    return -1;
}

int uihost_get(const char *key)
{
    if (!strcmp(key, "dark")) return ui_theme.dark;
    if (!strcmp(key, "icons")) return gfx_icon_pack();
    if (!strcmp(key, "usertheme")) return utheme_cur;
    if (!strcmp(key, "auto_dark")) return auto_dark;
    if (!strcmp(key, "theme")) return theme_match();
    if (!strcmp(key, "dock_magnify")) return dock_magnify;
    if (!strcmp(key, "mouse_speed")) return mouse_speed;
    if (!strcmp(key, "wallpaper")) return wallpaper_choice;
    if (!strcmp(key, "width")) return SW;
    if (!strcmp(key, "height")) return SH;
    if (!strcmp(key, "dnd")) return notify_dnd();
    if (!strcmp(key, "accent")) return accent_choice;
    if (!strcmp(key, "shadows")) return window_shadows;
    if (!strcmp(key, "indicators")) return dock_indicators;
    if (!strcmp(key, "reduce_motion")) return ds_prefs.reduce_motion;
    if (!strncmp(key, "anim_", 5))
        for (int i = 0; i < DS_ANIMS; i++) { const char *nm = i == DS_A_PAGE ? "anim_page" : i == DS_A_SELECT ? "anim_select" : i == DS_A_CARD ? "anim_card" : "anim_get"; if (!strcmp(key, nm)) return ds_anim_choice[i]; }
    return -1;
}

void uihost_set(const char *key, int v)
{
    if (strcmp(key, "usertheme") && (!strcmp(key, "dark") || !strcmp(key, "icons") || !strcmp(key, "theme") || !strcmp(key, "accent") || !strcmp(key, "wallpaper"))) {
        utheme_cur = -1;                      /* a change of one's own: no user theme is in force any more */
        if (strcmp(key, "dark") && strcmp(key, "accent") && strcmp(key, "wallpaper")) gfx_overlay_clear();
    }
    if (!strcmp(key, "usertheme")) { uihost_user_themes(); user_theme_apply(v); }
    else if (!strcmp(key, "auto_dark")) {
        auto_dark = v ? 1 : 0;
        if (auto_dark) { cmos_time_t ct; cmos_get_time(&ct); ui_set_dark(ct.hour >= 19 || ct.hour < 7); }
    }
    else if (!strcmp(key, "dark")) { auto_dark = 0; ui_set_dark(v); }
    else if (!strcmp(key, "icons")) gfx_set_icon_pack(v);
    else if (!strcmp(key, "theme")) {
        if (v >= 0 && v < ui_preset_count) {
            ui_set_dark(ui_presets[v].dark); set_accent(ui_presets[v].accent);
            set_wallpaper(ui_presets[v].wallpaper); gfx_set_icon_pack(ui_presets[v].icons);
            for (int q = 0; q < MAX_SPACES; q++) space_wall[q] = -1;
            space_wall[cur_space] = ui_presets[v].wallpaper;
        }
    }
    else if (!strcmp(key, "dock_magnify")) dock_magnify = v;
    else if (!strcmp(key, "mouse_speed")) mouse_speed = v;
    else if (!strcmp(key, "wallpaper")) set_wallpaper(v);
    else if (!strcmp(key, "dnd")) notify_set_dnd(v);
    else if (!strcmp(key, "accent")) set_accent(v);
    else if (!strcmp(key, "shadows")) window_shadows = v ? 1 : 0;
    else if (!strcmp(key, "indicators")) dock_indicators = v ? 1 : 0;
    else if (!strcmp(key, "reduce_motion")) ds_prefs.reduce_motion = v ? 1 : 0;
    else if (!strcmp(key, "dock_reset")) { dock_hidden = 0; for (int i = 0; i < NAPPS; i++) dock_rank[i] = i; dock_rank_ready = 1; }
    else if (!strncmp(key, "anim_", 5)) {
        for (int i = 0; i < DS_ANIMS; i++) {
            const char *nm = i == DS_A_PAGE ? "anim_page" : i == DS_A_SELECT ? "anim_select" : i == DS_A_CARD ? "anim_card" : "anim_get";
            if (!strcmp(key, nm) && v >= 0 && v < ds_anim_defs[i].n) ds_anim_choice[i] = v;
        }
    }
    else if (!strcmp(key, "resolution")) {
        static const int rw[5] = { 1024, 1280, 1366, 1600, 1920 }, rh[5] = { 768, 720, 768, 900, 1080 };
        if (v >= 0 && v < 5) set_resolution(rw[v], rh[v]);
    }
    dirty = 1;
    prefs_save();
}

static void prefs_path(char *out)
{
    strcpy(out, uihost_home());
    if (strcmp(out, "/")) strcat(out, "/");
    strcat(out, ".desktop");
}

static const uint32_t accent_colours[7] = { 0x3B82F6, 0xA855F7, 0xEC4899, 0xEF4444, 0xF97316, 0xEAB308, 0x22C55E };

static void set_accent(int v)
{
    if (v < 0 || v >= 7) v = 0;
    accent_choice = v;
    ui_accent = accent_colours[v];
}

static void prefs_save(void)
{
    char b[1100] = "dark=";
    char n[12];
    n[0] = 0; fmt_num(n, (uint32_t)ui_theme.dark); strcat(b, n);
    strcat(b, "\nmagnify="); n[0] = 0; fmt_num(n, (uint32_t)dock_magnify); strcat(b, n);
    strcat(b, "\nspeed="); n[0] = 0; fmt_num(n, (uint32_t)mouse_speed); strcat(b, n);
    strcat(b, "\nwidth="); n[0] = 0; fmt_num(n, (uint32_t)SW); strcat(b, n);
    strcat(b, "\nheight="); n[0] = 0; fmt_num(n, (uint32_t)SH); strcat(b, n);
    strcat(b, "\ndnd="); n[0] = 0; fmt_num(n, (uint32_t)notify_dnd()); strcat(b, n);
    strcat(b, "\naccent="); n[0] = 0; fmt_num(n, (uint32_t)accent_choice); strcat(b, n);
    strcat(b, "\nshadows="); n[0] = 0; fmt_num(n, (uint32_t)window_shadows); strcat(b, n);
    strcat(b, "\nindicators="); n[0] = 0; fmt_num(n, (uint32_t)dock_indicators); strcat(b, n);
    strcat(b, "\nicons="); n[0] = 0; fmt_num(n, (uint32_t)gfx_icon_pack()); strcat(b, n);
    strcat(b, "\nautodark="); strcat(b, auto_dark ? "1" : "0");
    strcat(b, "\nreducemotion="); strcat(b, ds_prefs.reduce_motion ? "1" : "0");
    strcat(b, "\ndockhide="); n[0] = 0; fmt_num(n, dock_hidden); strcat(b, n);
    {                                                                      /* the Dock's order: the ids of its apps, left to right */
        dock_rank_init();
        int ord[NAPPS], no = 0;
        for (int i = 0; i < NAPPS; i++) if (apps[i].dock == 1 || apps[i].dock == 3) ord[no++] = i;
        for (int i = 1; i < no; i++) { int v = ord[i], j = i - 1; while (j >= 0 && dock_rank[ord[j]] > dock_rank[v]) { ord[j + 1] = ord[j]; j--; } ord[j + 1] = v; }
        strcat(b, "\ndockorder=");
        for (int i = 0; i < no; i++) { if (i) strcat(b, ","); strcat(b, apps[ord[i]].id); }
    }
    for (int i = 0; i < DS_ANIMS; i++) { strcat(b, "\nanim"); n[0] = 0; fmt_num(n, (uint32_t)i); strcat(b, n); strcat(b, "="); n[0] = 0; fmt_num(n, (uint32_t)ds_anim_choice[i]); strcat(b, n); }
    strcat(b, "\nspacewalls=");
    for (int q = 0; q < MAX_SPACES; q++) { char c[2] = { (char)(space_wall[q] < 0 ? '9' : '0' + space_wall[q]), 0 }; strcat(b, c); }
    if (utheme_cur >= 0) { strcat(b, "\nusertheme="); strcat(b, utheme_name[utheme_cur]); }
    strcat(b, "\n");
    char p[96];
    prefs_path(p);
    uihost_write(p, b, (uint32_t)strlen(b));
}

static int pref_int(const char *text, const char *key, int dflt)
{
    int kl = (int)strlen(key);
    for (const char *p = text; *p; p++) {
        if ((p == text || p[-1] == '\n') && !strncmp(p, key, (size_t)kl) && p[kl] == '=') {
            int v = 0;
            for (p += kl + 1; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
            return v;
        }
    }
    return dflt;
}

static void prefs_load(void)
{
    char p[96];
    prefs_path(p);
    uint8_t *d; uint32_t n;
    if (uihost_read(p, &d, &n) != 0) return;
    const char *t = (const char *)d;
    ui_set_dark(pref_int(t, "dark", 1));
    dock_magnify = pref_int(t, "magnify", 1);
    mouse_speed = pref_int(t, "speed", 1);
    notify_set_dnd(pref_int(t, "dnd", 0));
    set_accent(pref_int(t, "accent", 0));
    window_shadows = pref_int(t, "shadows", 1) ? 1 : 0;
    dock_indicators = pref_int(t, "indicators", 1) ? 1 : 0;
    gfx_set_icon_pack(pref_int(t, "icons", 0));
    auto_dark = pref_int(t, "autodark", 0);
    ds_prefs.reduce_motion = pref_int(t, "reducemotion", 0) ? 1 : 0;
    dock_hidden = (uint32_t)pref_int(t, "dockhide", 0);
    {
        char ids[400];
        dock_rank_init();
        if (conf_str(t, "dockorder", ids, sizeof ids)) {
            int r = 0;
            for (char *q = ids; *q; ) {
                char *e = q;
                while (*e && *e != ',') e++;
                char sv = *e; *e = 0;
                for (int i = 0; i < NAPPS; i++) if (!strcmp(apps[i].id, q)) dock_rank[i] = r++;
                if (!sv) break;
                q = e + 1;
            }
            for (int i = 0; i < NAPPS; i++) if (apps[i].dock != 1 && apps[i].dock != 3) dock_rank[i] = 100 + i;
        }
    }
    for (int i = 0; i < DS_ANIMS; i++) {
        char k[8] = "anim"; char n[4]; n[0] = 0; fmt_num(n, (uint32_t)i); strcat(k, n);
        int v = pref_int(t, k, 0);
        ds_anim_choice[i] = v >= 0 && v < ds_anim_defs[i].n ? v : 0;
    }
    char sw_[16];
    if (conf_str(t, "spacewalls", sw_, sizeof sw_))
        for (int q = 0; q < MAX_SPACES && sw_[q]; q++) space_wall[q] = sw_[q] >= '0' && sw_[q] <= '2' ? sw_[q] - '0' : -1;
    char ut[40];
    if (conf_str(t, "usertheme", ut, sizeof ut)) {
        uihost_user_themes();
        for (int i = 0; i < utheme_n; i++) if (!strcmp(utheme_name[i], ut)) { user_theme_apply(i); break; }
    }
    int w = pref_int(t, "width", 1280), h = pref_int(t, "height", 720);
    free(d);
    if (w != SW || h != SH) set_resolution(w, h);
}

static char custom_wallpaper[224];

static int load_custom_wallpaper(const char *path)
{
    uint8_t *rgba;
    uint32_t w, h;
    const char *err;
    if (img_load(path, &rgba, &w, &h, &err) != 0) return -1;
    gfx_wallpaper_from(wall, SW, SH, wall_blur, rgba, (int)w, (int)h, 4);
    free(rgba);
    return 0;
}

static void wallpaper_pref_path(char *out)
{
    strcpy(out, uihost_home());
    if (strcmp(out, "/")) strcat(out, "/");
    strcat(out, ".wallpaper");
}

/* Settings and Files call this: a PNG or JPEG becomes the wallpaper, and stays it after a
 * restart (the path is kept in ~/.wallpaper). */
int uihost_set_wallpaper(const char *path)
{
    if (load_custom_wallpaper(path) != 0) return -1;
    strncpy(custom_wallpaper, path, sizeof(custom_wallpaper) - 1);
    wallpaper_choice = 3;
    char pref[96];
    wallpaper_pref_path(pref);
    uihost_write(pref, path, (uint32_t)strlen(path));
    dirty = 1;
    return 0;
}

static void set_wallpaper(int choice)
{
    if (choice >= 0 && choice < 3) space_wall[cur_space] = choice;
    wallpaper_choice = choice;
    if (choice == 3 && custom_wallpaper[0] && load_custom_wallpaper(custom_wallpaper) == 0) { dirty = 1; return; }
    if (choice == 3) wallpaper_choice = choice = 0;
    if (choice != 0) {
        /* a built-in gradient chosen: forget the picture */
        char pref[96];
        wallpaper_pref_path(pref);
        if (custom_wallpaper[0]) { uihost_delete(pref); custom_wallpaper[0] = 0; }
    }
    if (choice == 0) gfx_wallpaper(wall, SW, SH, wall_blur);
    else {
        uint32_t top = choice == 1 ? 0x0B3A66 : 0x2A2C33, bot = choice == 1 ? 0x2BB3C9 : 0x5A5F6B;
        gfx_surface_t ws;
        gfx_surface_init(&ws, wall, SW, SH);
        gfx_gradient_v(&ws, 0, 0, SW, SH, top, bot);
        /* a soft light from the upper left */
        for (int y = 0; y < SH; y++)
            for (int x = 0; x < SW; x++) {
                int dx = x - SW / 4, dy = y - SH / 5;
                int d = (dx * dx + dy * dy) / (SW * 4);
                int a = 70 - d;
                if (a > 0) wall[y * SW + x] = gfx_mix(wall[y * SW + x], 0xFFFFFF, a);
            }
        memcpy(wall_blur, wall, (size_t)SW * SH * 4);      /* already smooth */
    }
    dirty = 1;
}

static int alloc_buffers(int w, int h)
{
    size_t n = (size_t)w * h * 4;
    uint32_t *b = malloc(n), *wl = malloc(n), *bl = malloc(n), *sc = malloc(n);
    if (!b || !wl || !bl || !sc) {
        if (b) free(b);
        if (wl) free(wl);
        if (bl) free(bl);
        if (sc) free(sc);
        return -1;
    }
    if (back) free(back);
    if (wall) free(wall);
    if (wall_blur) free(wall_blur);
    if (scratch) free(scratch);
    back = b; wall = wl; wall_blur = bl; scratch = sc;
    gfx_surface_init(&bs, back, w, h);
    return 0;
}

static void hw_cursor_setup(void);
static int set_resolution(int w, int h)
{
    if (w == SW && h == SH) return 0;
    int oldw = SW, oldh = SH;
    if (bochs_set_mode(&vdev, w, h, 32) != 0) return -1;
    hw_cursor_setup();
    if (alloc_buffers(w, h) != 0) { bochs_set_mode(&vdev, oldw, oldh, 32); return -1; }
    SW = w; SH = h;
    set_wallpaper(wallpaper_choice);
    mouse_set_pixel_mode(w, h);
    mx = w / 2; my = h / 2;
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].open) clamp_window(&windows[i]);
    dirty = 1;
    return 0;
}

/* the pointer of a display that has one (VMware SVGA II, VirtualBox VMSVGA): made from the same picture as the drawn one */
static void hw_cursor_setup(void)
{
    hw_cursor = 0;
    const gfx_image_t *c = gfx_image("cursor");
    if (!c || c->w * c->h > 64 * 64) return;
    uint32_t *argb = malloc((size_t)c->w * c->h * 4);
    if (!argb) return;
    for (int i = 0; i < c->w * c->h; i++) {
        const uint8_t *p = c->rgba + i * 4;
        uint32_t a = p[3];
        argb[i] = (a << 24) | ((uint32_t)(p[0] * a / 255) << 16) | ((uint32_t)(p[1] * a / 255) << 8) | (uint32_t)(p[2] * a / 255);   /* premultiplied */
    }
    if (bochs_cursor_define(&vdev, argb, c->w, c->h, 1, 1) == 0) { hw_cursor = 1; klog_write("gfx: the pointer is the display's own (hardware cursor)\n"); }
    free(argb);
}

void wm_gfx_restore_mode(void)
{
    present_invalidate();                       /* another program had the display: send all of it again */
    bochs_set_mode(&vdev, SW, SH, 32);
    hw_cursor_setup();
    mouse_set_pixel_mode(SW, SH);
    dirty = 1;
}

int wm_gfx_init(void)
{
    if (bochs_init(&vdev) != 0 || !vdev.lfb) return -1;
    if (gfx_init() != 0) return -1;
    /* bochs_init maps 4 MB of the framebuffer; 1920x1080 needs 8 */
    paging_map_range(vdev.lfb, vdev.lfb, 0x1000000, PTE_PRESENT | PTE_WRITABLE);
    SW = 1280; SH = 720;                        /* the first-boot mode */
    present_invalidate();
    if (alloc_buffers(SW, SH) != 0) return -1;
    if (bochs_set_mode(&vdev, SW, SH, 32) != 0) return -1;
    lfb = (uint32_t *)P2V(vdev.lfb);
    hw_cursor_setup();
    bootsplash_handoff();
    load_user_desktop();
    mouse_set_pixel_mode(SW, SH);
    mx = SW / 2; my = SH / 2;
    dirty = 1;
    return 0;
}

/* the wallpaper and the settings of whoever is logged in (home/.desktop, home/.wallpaper) */
static void load_user_desktop(void)
{
    set_wallpaper(0);
    /* the picture chosen last time, if there was one */
    {
        char pref[96];
        wallpaper_pref_path(pref);
        uint8_t *d; uint32_t n;
        if (uihost_read(pref, &d, &n) == 0) {
            char path[224];
            uint32_t k = n < sizeof(path) - 1 ? n : sizeof(path) - 1;
            memcpy(path, d, k); path[k] = 0;
            free(d);
            if (load_custom_wallpaper(path) == 0) { strcpy(custom_wallpaper, path); wallpaper_choice = 3; }
        }
    }
    prefs_load();
}

/* ------------------------------------------------------------------ input */

/* Under QEMU, the debug console (port 0xE9, which reads back 0xE9 there and nothing on real
 * hardware) gets the pointer position, so automated tests can steer the mouse exactly. */
static void debugcon_pointer(void)
{
    static int present = -1;
    if (present < 0) present = inb(0xE9) == 0xE9;
    if (!present) return;
    char b[24];
    int o = 0;
    b[o++] = 'P'; b[o++] = ' ';
    char t[8]; int n;
    int v = mx; n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) b[o++] = t[--n];
    b[o++] = ' ';
    v = my; n = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) b[o++] = t[--n];
    b[o++] = '\n';
    for (int i = 0; i < o; i++) outb(0xE9, (uint8_t)b[i]);
}

static window_t *window_at(int x, int y)
{
    window_t *hit = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open || w->minimized || w->space != cur_space) continue;
        if (x >= w->gx && x < w->gx + w->gw && y >= w->gy && y < w->gy + w->gh)
            if (!hit || w->z > hit->z) hit = w;
    }
    return hit;
}

static void toggle_about(void)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].open && windows[i].kind == WIN_KIND_PANEL && windows[i].panel == PANEL_ABOUT) { wm_close_window(&windows[i]); dirty = 1; return; }
    open_panel(PANEL_ABOUT, "About tOS");
}

static void press(int x, int y)
{
    if (session == 2) { login_press(x, y); return; }
    if (session == 1) {
        if (y < TOPBAR_H) { if (x < 44) { toggle_about(); sound_click(); } return; }
        window_t *rw = window_at(x, y);
        if (!rw) return;
        /* Recovery's own window stays: its traffic lights do nothing */
        if (rw->kind == WIN_KIND_NATIVE && rw->native && !strcmp(((uiapp_t *)rw->native)->cls->id, "recovery") && y - rw->gy < TITLE_H) {
            wm_focus_window(rw); dirty = 1;
            if (x - rw->gx > 72) { drag_win = rw; drag_dx = x - rw->gx; drag_dy = y - rw->gy; }
            return;
        }
    }
    if (session == 0 && cc_press(x, y)) { dirty = 1; return; }
    /* notifications sit above everything but the password sheet */
    {
        char app[24];
        int was_open = notify_center_is_open();
        if (notify_press(x, y, app, sizeof(app))) {
            dirty = 1;
            if (app[0]) wm_open_app(app);
            return;
        }
        if (was_open) dirty = 1;
        if (y < TOPBAR_H && x >= clock_x && x < clock_x + clock_w) {
            if (!was_open) notify_center_toggle();
            menu_which = 0; launcher_open = 0;
            sound_click();
            dirty = 1;
            return;
        }
    }
    /* menus first: a click inside chooses, anywhere else closes */
    if (menu_which) {
        int i = menu_hit(x, y);
        int was = menu_which;
        menu_which = 0;
        dirty = 1;
        if (i >= 0 && menu_items[i].disabled) { menu_which = was; return; }   /* a greyed item: the menu stays */
        if (i >= 0) { sound_click(); do_action(menu_items[i].action); return; }
        if (y < TOPBAR_H) {
            for (int k = 0; k < bar_n; k++)
                if (x >= menu_label_x[k] && x < menu_label_x[k] + menu_label_w[k] && was == bar_kind[k]) return;
            if (was == MENU_EJECT && x >= eject_x - 6 && x < eject_x + 22) return;
        } else return;
    }
    if (launcher_open) {
        int i = launcher_hit(x, y);
        launcher_open = 0;
        dirty = 1;
        if (i >= 0) launch(&apps[i]);
        return;
    }
    if (y < TOPBAR_H) {
        for (int k = 0; k < bar_n; k++)
            if (x >= menu_label_x[k] && x < menu_label_x[k] + menu_label_w[k]) {
                open_menu(bar_kind[k], menu_label_x[k], TOPBAR_H + 2);
                return;
            }
        if (x >= eject_x - 6 && x < eject_x + 22) { open_menu(MENU_EJECT, eject_x - 6, TOPBAR_H + 2); return; }
        if (x >= search_x - 6 && x < search_x + 22) { launcher_open = 1; dirty = 1; }
        else if (x >= eth_icon_x - 6 && x < eth_icon_x + 22) wm_gfx_open_native("netmon", 0);
        else if (x >= vol_icon_x - 6 && x < vol_icon_x + 22) { cc_toggle(); sound_click(); dirty = 1; }
        return;
    }
    int d = dock_hit(x, y);
    if (d >= 0) {
        if (dock[d].special == 1) { launcher_open = 1; sound_click(); }
        else if (dock[d].special == 2) { char t[224]; ui_trash_dir(t); wm_gfx_open_native("files", t); sound_click(); }
        else { ddrag.state = 1; ddrag.app = dock[d].app; ddrag.px = x; ddrag.py = y; ddrag.x = x; ddrag.y = y; }   /* it counts as a click when it is let go, as a drag when it moves */
        dirty = 1;
        return;
    }
    window_t *w = window_at(x, y);
    if (!w) { desktop_disk_press(x, y); return; }
    int was_focused = (w == wm_focused);
    wm_focus_window(w);
    dirty = 1;
    int lx = x - w->gx, ly = y - w->gy;
    if (ly < TITLE_H) {
        for (int i = 0; i < 3; i++) {
            int cx = 18 + i * 20, cy = TITLE_H / 2;
            if ((lx - cx) * (lx - cx) + (ly - cy) * (ly - cy) <= 64) {
                sound_click();
                if (i == 0) close_asked(w);
                else if (i == 1) genie(w, 0);
                else zoom_window(w);
                return;
            }
        }
        uint32_t now = debugmon_uptime_ms();
        if (last_title_click_win == w && now - last_title_click_ms < 400) { zoom_window(w); last_title_click_win = 0; return; }
        last_title_click_win = w; last_title_click_ms = now;
        drag_win = w; drag_dx = lx; drag_dy = ly;
        return;
    }
    if (w->kind == WIN_KIND_NATIVE && w->native) {
        uiapp_t *ap = w->native;
        if (ap->cls->resizable && lx >= w->gw - 16 && ly >= w->gh - 16) { resize_win = w; return; }
        native_grab = w;
        if (ap->cls->press) ap->cls->press(ap, lx, ly - TITLE_H, 1);
        return;
    }
    if (w->kind != WIN_KIND_PANEL && !w->maximized && lx >= w->gw - 16 && ly >= w->gh - 16) {
        resize_win = w;
        return;
    }
    if (w->kind == WIN_KIND_PANEL) {
        if (w->panel == PANEL_SETTINGS) click_settings(lx, ly - TITLE_H);
        return;
    }
    if (w->kind == WIN_KIND_TERMINAL && wm_term_max_view_offset(w) > 0 && lx >= w->gw - 12) {
        int track = w->gh - TITLE_H;
        int maxo = wm_term_max_view_offset(w);
        int vo = maxo - (ly - TITLE_H) * maxo / (track > 1 ? track : 1);
        w->surface.view_offset = vo < 0 ? 0 : vo > maxo ? maxo : vo;
        return;
    }
    if (w->kind == WIN_KIND_TERMINAL && w->surface.mouse_mode) {
        term_mouse_win = w;
        term_mouse_report(w, 0, 0);
        return;
    }
    if (was_focused) {
        content_click_target = w;
        int cx2 = lx - CPAD_X, cy2 = ly - TITLE_H - CPAD_Y;
        content_click_x = cx2 >= 0 ? cx2 / CW : -1;
        content_click_y = cy2 >= 0 ? cy2 / CH : -1;
    }
}

/* Only the contents of the top window changed (a terminal printed, an app's clock ticked): the place under it goes back and it is drawn again. 1 = done.
 * It is done only when nothing else could have changed: no menu or panel is open, the bars and the Dock are out of reach of what the window's contents
 * change (the glass of the bars looks 30 px beyond itself), and nothing else was shown since the picture the snapshot was taken of. */
#define GLASS_REACH 32
/* nothing is open over the windows: no menu, panel, sheet, drag, switcher, Spotlight, Control Center, screenshot frame or banner */
static int overlays_idle_d(void)                                                  /* (a window may be in the hand) */
{
    return !(menu_which || launcher_open || sheet.active || fdrag.active || snap_zone || at.active || spot.active ||
             cc_is_open() || shot.active || notify_center_is_open() || notify_banner_showing());
}
static int overlays_idle(void) { return overlays_idle_d() && !drag_win; }
static int last_simple;                                                           /* the last picture had nothing over the windows but the Dock and the top bar */

/* Only the Dock or the top bar changed (the pointer on the Dock, an icon swelling or bouncing): the two bands they draw in go back to what they were
 * before the bars were drawn, and the bars are drawn again. 1 = done. */
static int chrome_try(void)
{
    if (!csnap.ok || csnap.token != present_token || csnap.session != session) return 0;
    if (!last_simple || !overlays_idle() || session == 2) return 0;
    memcpy(back, csnap.px, (size_t)csnap.y_top * SW * 4);
    if (csnap.y_dock < SH) memcpy(back + (size_t)csnap.y_dock * SW, csnap.px + (size_t)csnap.y_top * SW, (size_t)(SH - csnap.y_dock) * SW * 4);
    draw_chrome();
    present_hint(0, csnap.y_top);
    if (csnap.y_dock < SH) present_hint(csnap.y_dock, SH);
    return 1;
}

#ifdef TOS_GFX_VERIFY
/* the glass keeps its blurred backdrop between pictures and tells a new backdrop by a sample of its pixels, so two pictures of the same screen can differ by a level or two
 * in its shadows: only a channel more than 4 apart counts as different */
static int px_far(uint32_t a, uint32_t b)
{
    for (int sh = 0; sh < 24; sh += 8) { int d = (int)(a >> sh & 255) - (int)(b >> sh & 255); if (d > 4 || d < -4) return 1; }
    return 0;
}
#endif
/* A window is dragged: the picture is put together on the host's graphics card from three layers made once, when the drag begins (the screen under the window,
 * the window with its shadow, the bars), and each frame only says where the window is. When the drag is over (or anything else changes) a whole picture is
 * drawn the usual way and the 2D screen is shown again. The layers are made from the pictures the processor drew: the window and the bars are
 * transparent where they only darken what is under them (a shadow) and where they are not there at all. */
static struct { int active, leaving, win, tbase, tchr, twin, rx0, ry0, rw, rh, gx0, gy0; } gd;
static int gd_off;                                                                 /* the card refused something: no more tries */
static uint64_t gd_cyc, gd_set;                                                    /* what the frames of a drag on the card cost, and the set-up */
static uint32_t gd_n;

static uint32_t layer_px(uint32_t base, uint32_t fin)
{
    if (((base ^ fin) & 0xffffff) == 0) return 0;                                   /* nothing there */
    int a = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int b = (int)(base >> sh & 255), f = (int)(fin >> sh & 255);
        if (f > b) return 0xff000000u | (fin & 0xffffff);                           /* lighter than what is under: opaque */
        if (b > 0) { int d = (b - f) * 255 / b; if (d > a) a = d; }
    }
    for (int sh = 0; sh < 24; sh += 8) {                                            /* a black of that alpha over the base would make this? */
        int b = (int)(base >> sh & 255), f = (int)(fin >> sh & 255), e = b * (255 - a) / 255;
        if (f - e > 3 || e - f > 3) return 0xff000000u | (fin & 0xffffff);
    }
    return (uint32_t)a << 24;
}

static int in_round(int x, int y, int w, int h, int r)                             /* a point of the w x h box inside its rounded corners */
{
    int cx = x < r ? r : x >= w - r ? w - r : -1, cy = y < r ? r : y >= h - r ? h - r : -1;
    if (cx < 0 || cy < 0) return 1;
    int dx = 2 * x + 1 - 2 * cx, dy = 2 * y + 1 - 2 * cy;
    return dx * dx + dy * dy <= 4 * r * r;
}

static void gdrag_free(void)
{
    if (gd.tbase) vgl_tex_free(gd.tbase);
    if (gd.tchr) vgl_tex_free(gd.tchr);
    if (gd.twin) vgl_tex_free(gd.twin);
    gd.tbase = gd.tchr = gd.twin = 0;
}

static int gdrag_frame(window_t *w)
{
    vgl_begin();
    vgl_quad(gd.tbase, 0, 0, SW, SH, 0, 0, SW, SH, 255, 0);
    vgl_quad(gd.twin, gd.rx0 + (w->gx - gd.gx0), gd.ry0 + (w->gy - gd.gy0), gd.rw, gd.rh, 0, 0, gd.rw, gd.rh, 255, 1);
    vgl_quad(gd.tchr, 0, 0, SW, SH, 0, 0, SW, SH, 255, 1);
    return vgl_show();
}

/* the layers are made and the first frame is shown: 1 = the card has the screen now */
static int gdrag_start(void)
{
    if (gd_off || !virtio_gpu_3d() || !fsnap.ok || fsnap.token != present_token || fsnap.session != session || fsnap.space != cur_space) return 0;
    if (!csnap.ok || csnap.token != present_token || csnap.session != session) return 0;
    window_t *w = drag_win;
    if (!w || w != &windows[fsnap.win] || !w->open || w->minimized || w->anim > 0 || w->space != cur_space) return 0;
    if (!last_simple || !overlays_idle_d() || hover_dock >= 0) return 0;
    int lim = session == 0 ? dock_y - 8 : SH;
    if (fsnap.y0 < TOPBAR_H || fsnap.y1 > lim) return 0;                          /* the window's rows are clear of the bars' */
    if (vgl_open(SW, SH) != 0) { gd_off = 1; return 0; }
    uint32_t *bp = 0, *cp = 0, *tp = 0;
    int rw = fsnap.x1 - fsnap.x0, rh = fsnap.y1 - fsnap.y0;
    gd.tbase = vgl_tex_new(SW, SH, &bp);
    gd.tchr = vgl_tex_new(SW, SH, &cp);
    gd.twin = vgl_tex_new(rw, rh, &tp);
    if (!gd.tbase || !gd.tchr || !gd.twin) { gdrag_free(); gd_off = 1; return 0; }
    memcpy(bp, fsnap.px, (size_t)SW * SH * 4);
    memset(cp, 0, (size_t)SW * SH * 4);
    for (int y = 0; y < csnap.y_top; y++)                                            /* the bars: what they changed of the picture under them */
        for (int x = 0; x < SW; x++) cp[(size_t)y * SW + x] = layer_px(csnap.px[(size_t)y * SW + x], back[(size_t)y * SW + x]);
    for (int y = csnap.y_dock; y < SH; y++)
        for (int x = 0; x < SW; x++) cp[(size_t)y * SW + x] = layer_px(csnap.px[(size_t)(csnap.y_top + y - csnap.y_dock) * SW + x], back[(size_t)y * SW + x]);
    for (int y = 0; y < rh; y++)                                                     /* the window: opaque inside, its shadow outside */
        for (int x = 0; x < rw; x++) {
            int px = fsnap.x0 + x, py = fsnap.y0 + y, ix = px - w->gx, iy = py - w->gy;
            uint32_t fin = back[(size_t)py * SW + px];
            if (ix >= 0 && iy >= 0 && ix < w->gw && iy < w->gh && in_round(ix, iy, w->gw, w->gh, RADIUS)) tp[(size_t)y * rw + x] = 0xff000000u | (fin & 0xffffff);
            else tp[(size_t)y * rw + x] = layer_px(fsnap.px[(size_t)py * SW + px], fin);
        }
    int bad = vgl_tex_up(gd.tbase, 0, 0, SW, SH) | vgl_tex_up(gd.twin, 0, 0, rw, rh) |
              vgl_tex_up(gd.tchr, 0, 0, SW, csnap.y_top) | (csnap.y_dock < SH ? vgl_tex_up(gd.tchr, 0, csnap.y_dock, SW, SH - csnap.y_dock) : 0);
    gd.rx0 = fsnap.x0; gd.ry0 = fsnap.y0; gd.rw = rw; gd.rh = rh; gd.gx0 = w->gx; gd.gy0 = w->gy; gd.win = fsnap.win;
    if (bad || gdrag_frame(w) != 0) { gdrag_free(); vgl_hide(); gd_off = 1; return 0; }
    gd.active = 1; gd.leaving = 0; gd_n = 1; gd_cyc = 0;
    return 1;
}

/* a whole picture was drawn and sent: the 2D screen is shown again and the layers given up */
static void gdrag_leave(void)
{
    uint64_t per_us = (uint64_t)debugmon_get_tsc_per_ms() / 1000;
    if (per_us && gd_n) {
        char l[120] = "gfx: a drag on the card: ";
        ui_num(l + strlen(l), gd_n); strcat(l, " frames, set-up "); ui_num(l + strlen(l), (int64_t)(gd_set / per_us)); strcat(l, " us, then ");
        ui_num(l + strlen(l), gd_n > 1 ? (int64_t)(gd_cyc / per_us / (gd_n - 1)) : 0); strcat(l, " us a frame\n");
        klog_write(l);
    }
    vgl_hide();
    gdrag_free();
    gd.active = gd.leaving = 0;
}

static uint32_t pt_why[8];                                                         /* why a picture was not made of one window (counted for the log) */
static int partial_try(uint32_t wd)
{
    if (!snap.ok) { pt_why[1]++; return 0; }
    if (snap.token != present_token) { pt_why[2]++; return 0; }
    if (snap.session != session || snap.space != cur_space) { pt_why[3]++; return 0; }
    if (wd != (1u << snap.win)) { pt_why[4]++; return 0; }
    window_t *w = &windows[snap.win];
    if (!w->open || w->minimized || w->anim > 0 || w->space != cur_space) { pt_why[5]++; return 0; }
    if (w->gx != snap.gx || w->gy != snap.gy || w->gw != snap.gw || w->gh != snap.gh) { pt_why[5]++; return 0; }
    if (!overlays_idle()) { pt_why[6]++; return 0; }
    int ix0 = w->gx - GLASS_REACH, iy0 = w->gy - GLASS_REACH, ix1 = w->gx + w->gw + GLASS_REACH, iy1 = w->gy + w->gh + GLASS_REACH;
    if (iy0 < TOPBAR_H || snap.y0 < TOPBAR_H) { pt_why[7]++; return 0; }          /* the top bar's glass, and its rows */
    if (session == 0 && hover_dock >= 0) { pt_why[7]++; return 0; }               /* an icon's label and its swelling reach up over the window */
    if (session == 0 && (iy1 > dock_y - 8 || snap.y1 > dock_y - 8) && ix1 > dock_x - 40 && ix0 < dock_x + dock_w + 40) { pt_why[7]++; return 0; }     /* the Dock's glass */
    /* a terminal's window: of its contents only the rows whose cells changed (they are opaque, the bars and edges stay) */
    int wi = (int)(w - windows);
    if (w->kind != WIN_KIND_PANEL && w->kind != WIN_KIND_NATIVE && term_rsm[wi].ok && term_rsm[wi].cols == w->w0 && term_rsm[wi].rows == w->h0 - 1 &&
        term_rsm[wi].rows <= TERM_MAXH && term_rsm[wi].bg0 == (uint8_t)(w->surface.cells[0] >> 8)) {
        int rows = term_rsm[wi].rows, cols = term_rsm[wi].cols, changed[TERM_MAXH + 2], nc = 0;
        int cy0 = w->gy + TITLE_H + CPAD_Y;
        int nty = 0, nth = 0, has_new = scroll_thumb(w, &nty, &nth);
        int t0 = term_thumb[wi][0], t1 = term_thumb[wi][1];               /* the scroll bar's thumb, where it was and where it is: the rows under either are drawn again */
        for (int r = 0; r < rows; r++) {
            int ry = cy0 + r * CH;
            int under_old = t1 > t0 && ry < t1 && ry + CH > t0, under_new = has_new && ry < nty + nth && ry + CH > nty;
            if (under_old || under_new || row_sum(w, r, cols) != term_rs[wi][r]) changed[nc++] = r;
        }
        int near_edge = 0;
        for (int k = 0; k < nc; k++) if (cy0 + (changed[k] + 1) * CH > w->gy + w->gh - RADIUS - 3) near_edge = 1;
        if (!near_edge) {
            uint32_t bg = pal[(term_rsm[wi].bg0 >> 4) & 15];
            int ylo = SH, yhi = 0;
            for (int k = 0; k < nc; k++) {
                int r = changed[k], ry = cy0 + r * CH;
                gfx_clip(&bs, w->gx + 3, ry, w->gw - 6, CH);
                gfx_fill(&bs, w->gx + 3, ry, w->gw - 6, CH, bg);
                draw_cell_rows(w, w->gx + CPAD_X, cy0, r, r + 1);
                gfx_unclip(&bs);
                term_rs[wi][r] = row_sum(w, r, cols);
                if (ry < ylo) ylo = ry;
                if (ry + CH > yhi) yhi = ry + CH;
            }
            if (has_new) {
                gfx_rrect(&bs, w->gx + w->gw - 9, nty, 5, nth, 2, 0xFFFFFF, w->surface.view_offset ? 150 : 60);
                term_thumb[wi][0] = nty; term_thumb[wi][1] = nty + nth;
            } else term_thumb[wi][0] = term_thumb[wi][1] = 0;
            if (nc) present_hint(ylo, yhi); else present_hint(0, 1);
            return 1;
        }
    }
    int sw = snap.x1 - snap.x0;
    for (int y = snap.y0; y < snap.y1; y++) memcpy(back + (size_t)y * SW + snap.x0, snap.px + (size_t)(y - snap.y0) * sw, (size_t)sw * 4);
    draw_window_g(w);
    present_hint(snap.y0, snap.y1);
    return 1;
}

static uint64_t prof_partial_cyc;
static uint32_t prof_partial_n, heal_ms;
static int healing;

void wm_gfx_tick(void)
{
    /* another program (DOOM, a graphics .t program, vgatest) has the display: stay out of its
     * way, and repaint everything once it gives the display back */
    if (bochs_graphics_active()) { ext_graphics = 1; return; }
    if (ext_graphics) { ext_graphics = 0; wm_gfx_restore_mode(); }

    mouse_poll();
    int nx, ny;
    uint8_t btn;
    mouse_get_state(&nx, &ny, &btn);
    if (mouse_speed != 1) {
        /* scale motion relative to where the pointer was */
        int dx = nx - mx, dy = ny - my;
        if (mouse_speed == 0) { dx /= 2; dy /= 2; } else { dx = dx * 3 / 2; dy = dy * 3 / 2; }
        nx = mx + dx; ny = my + dy;
        if (nx < 0) nx = 0;
        if (nx >= SW) nx = SW - 1;
        if (ny < 0) ny = 0;
        if (ny >= SH) ny = SH - 1;
    }
    int moved = nx != mx || ny != my;
    mx = nx; my = ny;
    if (moved) debugcon_pointer();

    /* clicks the driver latched between two frames still count, even if the button is already
     * up again by the time it is looked at */
    int cx, cy, rcx, rcy;
    int latched = mouse_get_click(&cx, &cy);
    int rlatched = mouse_get_rclick(&rcx, &rcy);
    int pressed = (btn & 1) && !(prev_btn & 1);
    if (!pressed && latched && !(prev_btn & 1)) pressed = 1;
    int released = !(btn & 1) && (prev_btn & 1);
    int rpressed = ((btn & 2) && !(prev_btn & 2)) || (rlatched && !(prev_btn & 2));
    prev_btn = btn;
    ds_press_pointer(mx, my, btn & 1);
    if (ds_press_busy()) dirty = 1;                             /* a button is still springing back */

    if (sheet.active && !sheet.done) {
        sheet_input(pressed);
        pressed = 0;
        rpressed = 0;
    }

    if (shot_at_ms && debugmon_uptime_ms() >= shot_at_ms) { shot_at_ms = 0; shot_save(back, 0, 0, SW, SH); }
    if (shot.active) { shot_area_step(pressed, released); pressed = rpressed = released = 0; }
    if (cc.drag) { if (btn & 1) { if (moved) cc_set_volume_from(mx); } else cc.drag = 0; }

    /* desktop shortcuts: Ctrl+Left and Ctrl+Right change the Space, Ctrl+Up and F3 show Mission Control */
    {
        int hk = keyboard_hotkey;
        keyboard_hotkey = 0;
        keyboard_hotkey_esc = mc.phase == 1 || spot.active || at.active || shot.active || cc.open;
        if (hk && session == 0 && !launcher_open && !(sheet.active && !sheet.done) && !menu_which && !drag_win && !resize_win) {
            if (hk == 9) { if (cc.open) cc.open = 0; shot_stop(); shot_save(back, 0, 0, SW, SH); }
            else if (hk == 10) shot_area_begin();
            else if (hk == 6 && shot.active) shot_stop();
            else if (hk == 6 && cc.open) cc_toggle();
            else if (hk == 7) { if (spot.active) spot_close(1); else spot_open(); }
            else if (hk == 8) { if (at.active) { at.idx = (at.idx + 1) % at.n; dirty = 1; } else at_open(); }
            else if (hk == 6 && spot.active) spot_close(1);
            else if (hk == 6 && at.active) at_close(0);
            else if (spot.active || at.active) { }
            else if (mc.phase == 0) {
                if (hk == 5 || hk == 3) mc_open();
                else if (hk == 1) space_switch(cur_space - 1);
                else if (hk == 2) space_switch(cur_space + 1);
            } else if (mc.phase == 1) {
                if (hk == 5 || hk == 3 || hk == 4 || hk == 6) mc_leave(-1, -1);
                else if (hk == 1 && cur_space > 0) mc_leave(-1, cur_space - 1);
                else if (hk == 2 && cur_space < nspaces - 1) mc_leave(-1, cur_space + 1);
            }
        }
        if (at.active && !keyboard_alt_held()) at_close(1);               /* Alt let go: the chosen window */
        if (spot.active) spot_keys();
        /* hot corners: the top left one shows Mission Control, the top right one the search */
        if (session == 0 && !mc.phase && !spot.active && !at.active && !launcher_open && !drag_win && !resize_win && !(btn & 1)) {
            static uint32_t corner_ms;
            static int corner_done;
            int c = (mx <= 2 && my <= 2) ? 1 : (mx >= SW - 3 && my <= 2) ? 2 : 0;
            uint32_t cnow = debugmon_uptime_ms();
            if (!c) { corner_ms = 0; corner_done = 0; }
            else if (!corner_ms) corner_ms = cnow ? cnow : 1;
            else if (!corner_done && cnow - corner_ms > 450) { corner_done = 1; if (c == 1) mc_open(); else spot_open(); }
        }
        if (mc.phase) {
            mc_step(pressed, released, moved, btn);
            if (mc.phase) return;
        }
    }

    dock_poll();
    if (ddrag.state) dock_drag_step(btn);
    if (drag_win) {
        if (btn & 1) {
            drag_win->gx = mx - drag_dx;
            drag_win->gy = my - drag_dy;
            clamp_window(drag_win);
            int z = session != 0 ? 0 : mx <= 3 ? 1 : mx >= SW - 4 ? 2 : my <= TOPBAR_H + 2 ? 3 : 0;
            if (z != snap_zone) { snap_zone = z; dirty = 1; }
            if (moved) drag_dirty = 1;
        } else { int z = snap_zone; window_t *dw = drag_win; snap_zone = 0; drag_win = 0; if (z) snap_apply(dw, z); }
    } else if (resize_win) {
        if ((btn & 1) && resize_win->kind == WIN_KIND_NATIVE) {
            uiapp_t *ap = resize_win->native;
            int nw = mx - resize_win->gx, nh = (session == 0 && my > dock_limit() ? dock_limit() : my) - resize_win->gy;
            int minw = ap->cls->w * 2 / 3, minh = TITLE_H + ap->cls->h * 2 / 3;
            if (nw < minw) nw = minw;
            if (nh < minh) nh = minh;
            if (nw != resize_win->gw || nh != resize_win->gh) { resize_win->gw = nw; resize_win->gh = nh; dirty = 1; }
        } else if (btn & 1) {
            int cols = (mx - resize_win->gx - 2 * CPAD_X + CW / 2) / CW;
            int rows = ((session == 0 && my > dock_limit() ? dock_limit() : my) - resize_win->gy - TITLE_H - 2 * CPAD_Y + CH / 2) / CH;
            int oc = resize_win->w0, orow = resize_win->h0;
            set_cells(resize_win, cols, rows);
            if (oc != resize_win->w0 || orow != resize_win->h0) dirty = 1;
        } else resize_win = 0;
    } else if (pressed) {
        if (spot.active) spot_click();
        else if (!at.active) press(mx, my);
    }
    if (term_mouse_win) {                                    /* a button pressed in a terminal that wants the mouse */
        window_t *tw = term_mouse_win;
        if (!tw->open || !tw->surface.mouse_mode) term_mouse_win = 0;
        else if (released || !(btn & 1)) { term_mouse_report(tw, 0, 1); term_mouse_win = 0; }
        else if (moved && tw->surface.mouse_mode >= 2) term_mouse_report(tw, 32, 0);
    } else if (moved && !(btn & 1)) {
        window_t *hw = window_at(mx, my);
        if (hw && hw->kind == WIN_KIND_TERMINAL && hw->surface.mouse_mode == 3 && hw == wm_focused) term_mouse_report(hw, 35, 0);
    }
    (void)released;

    if (session == 2) {
        char lc;
        while (keyboard_try_getchar(&lc)) login_key(lc);
        while (keyboard_get_special()) { }
    }

    if (rpressed && !menu_which && !launcher_open && my >= TOPBAR_H && my < dock_limit()) {
        window_t *rw = window_at(mx, my);
        if (rw && my < rw->gy + TITLE_H && mx - rw->gx > 72) {
            wm_focus_window(rw);
            menu_count = 0;
            menu_add(rw->pinned ? "Unpin" : "Pin (always on top)", A_PIN, 0);
            menu_add("Minimize", A_MINIMIZE, 0);
            menu_add("Close", A_CLOSE, 0);
            menu_w = 180;
            for (int i = 0; i < menu_count; i++) { int tw = gfx_text_width(&ui_font_regular, menu_items[i].label) + 40; if (tw > menu_w) menu_w = tw; }
            menu_which = MENU_CTX; menu_open_ms = debugmon_uptime_ms();
            menu_x = mx; menu_y = my + 4;
            if (menu_x + menu_w > SW - 6) menu_x = SW - 6 - menu_w;
            if (menu_y + menu_height() > SH - 6) menu_y = SH - 6 - menu_height();
            hover_menu = -1; dirty = 1;
        } else if (session == 0 && !rw && dock_hit(mx, my) < 0)
            open_menu(MENU_CTX, mx, my);
    }

    int gest = mouse_get_gesture();                       /* three-finger swipes on a touchpad */
    if (gest == 1) space_switch(cur_space + 1);
    else if (gest == 2) space_switch(cur_space - 1);
    else if (gest == 3) mc_open();

    int wheel = mouse_get_wheel_delta();
    if (wheel) {
        window_t *u = window_at(mx, my);
        if (u && u->kind == WIN_KIND_TERMINAL && u->surface.mouse_mode) {      /* a program that wants the mouse takes the wheel too */
            for (int k = 0; k < (wheel < 0 ? -wheel : wheel) && k < 3; k++) term_mouse_report(u, wheel > 0 ? 64 : 65, 0);
        } else if (u && u->kind == WIN_KIND_TERMINAL && wm_term_max_view_offset(u) > 0) {
            int maxo = wm_term_max_view_offset(u);
            int vo = u->surface.view_offset + wheel * 2;
            u->surface.view_offset = vo < 0 ? 0 : vo > maxo ? maxo : vo;
            dirty = 1;
        } else if (u && u->kind == WIN_KIND_NATIVE && u->native) {
            uiapp_t *ap = u->native;
            if (ap->cls->wheel) ap->cls->wheel(ap, wheel);
        } else if (u) { wheel_target = u; pending_wheel_delta = wheel; }
    }

    /* a file pressed on the desktop: dragged once the pointer moves a little */
    if (desk_arm >= 0) {
        if (!(btn & 1)) desk_arm = -1;
        else if (desk_arm < desk_nfiles && (mx - desk_arm_x) * (mx - desk_arm_x) + (my - desk_arm_y) * (my - desk_arm_y) > 25) {
            char p[224];
            desk_file_path(desk_arm, p);
            desk_arm = -1;
            uihost_drag_files(p);
            fdrag.from_desktop = 1;
        }
    }
    /* files being dragged: where they would go, and dropped there when the button comes up */
    if (fdrag.active) {
        if (btn & 1) { if (moved) { fdrag_target(mx, my); dirty = 1; } }
        else {
            fdrag_target(mx, my);
            fdrag_drop();
            fdrag_leave_window();
            free(fdrag.paths);
            fdrag.paths = 0;
            fdrag.active = 0;
            dirty = 1;
        }
    }

    /* a press inside a native app: it sees the drag and the release (not while it drags files out) */
    if (native_grab) {
        uiapp_t *ap = native_grab->native;
        int lx = mx - native_grab->gx, ly = my - native_grab->gy - TITLE_H;
        if (!ap || !native_grab->open) native_grab = 0;
        else if (btn & 1) { if (moved && ap->cls->drag && !fdrag.active) ap->cls->drag(ap, lx, ly); }
        else { if (ap->cls->release) ap->cls->release(ap, lx, ly); native_grab = 0; }
    }

    /* the pointer over a native app with no button held: it may show what is under it (links, hover styles) */
    if (moved && !native_grab && !(btn & 1)) {
        static window_t *hover_win;
        window_t *u = window_at(mx, my);
        if (u && (u->kind != WIN_KIND_NATIVE || !u->native || my < u->gy + TITLE_H)) u = 0;
        if (hover_win && hover_win != u && hover_win->open && hover_win->native && ((uiapp_t *)hover_win->native)->cls->hover)
            ((uiapp_t *)hover_win->native)->cls->hover(hover_win->native, -1, -1);
        hover_win = u;
        if (u && ((uiapp_t *)u->native)->cls->hover) ((uiapp_t *)u->native)->cls->hover(u->native, mx - u->gx, my - u->gy - TITLE_H);
    }

    /* the keyboard belongs to a focused native app: no task has the focus then */
    if (wm_focused && wm_focused->open && wm_focused->kind == WIN_KIND_NATIVE && wm_focused->native) {
        uiapp_t *ap = wm_focused->native;
        char ch;
        while (keyboard_try_getchar(&ch)) if (ap->cls->key) ap->cls->key(ap, (unsigned char)ch);
        int sp;
        static const int map[5] = { 0, UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_UP, UI_KEY_DOWN };
        while ((sp = keyboard_get_special()) != 0) if (sp >= 1 && sp <= 4 && ap->cls->key) ap->cls->key(ap, map[sp]);
    }
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open || w->kind != WIN_KIND_NATIVE || !w->native) continue;
        uiapp_t *ap = w->native;
        if (!w->minimized && ap->cls->tick && ap->cls->tick(ap)) win_dirty |= 1u << i;
        if (ap->dirty) { ap->dirty = 0; if (!w->minimized) win_dirty |= 1u << i; }
    }

    /* hover states that change the picture */
    if (moved) {
        layout_dock();
        int hd = (!menu_which && !launcher_open && !drag_win) ? dock_hit(mx, my) : -1;
        if (hd != hover_dock) { hover_dock = hd; chrome_dirty = 1; }
        int hm = menu_hit(mx, my);
        if (hm != hover_menu) { hover_menu = hm; dirty = 1; }
        int hl = launcher_open ? launcher_hit(mx, my) : -1;
        if (hl != hover_launch) { hover_launch = hl; dirty = 1; }
        window_t *top = window_at(mx, my);
        int lights = top && mx >= top->gx + 8 && mx < top->gx + 72 && my >= top->gy && my < top->gy + TITLE_H;
        if (lights != hover_lights) { hover_lights = lights; dirty = 1; }
    }

    /* window contents that changed since they were last drawn */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        window_t *w = &windows[i];
        if (!w->open || w->minimized || w->kind == WIN_KIND_PANEL || w->kind == WIN_KIND_NATIVE) continue;
        uint32_t s = surface_sum(w);
        if (s != w->g_sum) { w->g_sum = s; win_dirty |= 1u << i; }
    }

    if (notify_tick()) dirty = 1;
    poll_volumes();
    update_watch();

    cmos_time_t t;
    cmos_get_time(&t);
    if (t.minute != last_minute) {
        last_minute = t.minute;
        dirty = 1;
        if (auto_dark && session == 0) { int nd = t.hour >= 19 || t.hour < 7; if (nd != ui_theme.dark) ui_set_dark(nd); }
    }

    uint32_t now = debugmon_uptime_ms();
    static uint32_t frame_gap = 16;
    /* after pictures made of one window only, a whole one a little later: whatever the short way left out shows up here, and the check says if any did */
    if (heal_ms && now >= heal_ms && !dirty && !win_dirty && !chrome_dirty) { dirty = 1; healing = 1; }
    if (gd.active && (dirty || win_dirty || chrome_dirty || !drag_win || !overlays_idle_d() || hover_dock >= 0)) { gd.leaving = 1; dirty = 1; }
    if ((dirty || win_dirty || chrome_dirty || drag_dirty) && now - last_frame_ms >= frame_gap) {
        last_frame_ms = now;
        uint32_t wd = dirty || drag_dirty ? 0 : win_dirty;
        int co = !dirty && !win_dirty && !drag_dirty && chrome_dirty;
        int dg = !dirty && !win_dirty && !chrome_dirty && drag_dirty && !gd.leaving;
        dirty = 0; win_dirty = 0; chrome_dirty = 0; drag_dirty = 0;
        uint64_t c0 = tsc_read();
        int gpu = 0;
        if (dg && drag_win) {                                              /* a window in the hand: its place on the card's picture, or the picture is put on the card */
            if (gd.active) { uint64_t g0 = tsc_read(); gpu = gdrag_frame(drag_win) == 0; if (!gpu) { gd.leaving = 1; dirty = 1; gd_off = 1; } else { gd_n++; gd_cyc += tsc_read() - g0; } }
            else { uint64_t g0 = tsc_read(); gpu = gdrag_start(); gd_set = tsc_read() - g0; }
        }
        int part = gpu ? 1 : co ? chrome_try() : wd ? partial_try(wd) : 0;
        if (!wd && !co && !dg) pt_why[0]++;
#ifdef TOS_GFX_VERIFY
        if (part && co && !gpu) {                                          /* the short way's picture against a whole one, at once (the whole one is thrown away) */
            static uint32_t *ref;
            if (!ref) ref = malloc((size_t)SW * SH * 4);
            if (ref) {
                memcpy(ref, back, (size_t)SW * SH * 4);
                dock_freeze = 1;
                compose();
                dock_freeze = 0;
                int nd = 0, bx0 = SW, by0 = SH, bx1 = -1, by1 = -1;
                for (int i = 0; i < SW * SH; i++) if (px_far(ref[i], back[i])) { int x = i % SW, y = i / SW; nd++; if (x < bx0) bx0 = x; if (x > bx1) bx1 = x; if (y < by0) by0 = y; if (y > by1) by1 = y; }
                if (nd) {
                    char l[160] = "gfx: bars check, pixels that differ: ";
                    ui_num(l + strlen(l), nd); strcat(l, " in "); ui_num(l + strlen(l), bx0); strcat(l, ","); ui_num(l + strlen(l), by0);
                    strcat(l, " to "); ui_num(l + strlen(l), bx1); strcat(l, ","); ui_num(l + strlen(l), by1);
                    strcat(l, " hover "); ui_num(l + strlen(l), hover_dock); strcat(l, "\n");
                    klog_write(l);
                    int shown_n = 0;                                          /* the first few: where, the short way's colour, the whole one's */
                    for (int i = 0; i < SW * SH && shown_n < 4; i += 1) if (px_far(ref[i], back[i]) && (i % SW) % 97 == 0) {
                        char m[120] = "gfx:   at "; ui_num(m + strlen(m), i % SW); strcat(m, ","); ui_num(m + strlen(m), i / SW);
                        static const char hx[] = "0123456789abcdef"; int n = (int)strlen(m); m[n++] = ' ';
                        for (int sh = 28; sh >= 0; sh -= 4) m[n++] = hx[(ref[i] >> sh) & 15];
                        m[n++] = ' ';
                        for (int sh = 28; sh >= 0; sh -= 4) m[n++] = hx[(back[i] >> sh) & 15];
                        m[n++] = '\n'; m[n] = 0; klog_write(m); shown_n++;
                    }
                }
                memcpy(back, ref, (size_t)SW * SH * 4);
            }
        }
#endif
        if (!part) {
#ifdef TOS_GFX_VERIFY
            static uint32_t *chk;
            if (healing && !chk) chk = malloc((size_t)SW * SH * 4);
            if (healing && chk) memcpy(chk, back, (size_t)SW * SH * 4);
#endif
            compose();
#ifdef TOS_GFX_VERIFY
            if (healing && chk) {
                int nd = 0, fx = -1, fy = -1;
                for (int i = 0; i < SW * SH; i++) if (px_far(chk[i], back[i])) { if (!nd) { fx = i % SW; fy = i / SW; } nd++; }
                char l[140] = "gfx: heal check, pixels that differ: ";
                ui_num(l + strlen(l), nd); strcat(l, " first at "); ui_num(l + strlen(l), fx); strcat(l, ","); ui_num(l + strlen(l), fy);
                strcat(l, " hover "); ui_num(l + strlen(l), hover_dock); strcat(l, "\n");
                klog_write(l);
            }
#endif
            heal_ms = 0; healing = 0;
        } else {
            heal_ms = now + 800;
        }
        uint64_t c1 = tsc_read();
        if (!gpu) {
            present();
            if (gd.active) gdrag_leave();                                   /* the whole picture is on the 2D screen: show that */
        }
        if (snap.ok) snap.token = present_token;
        if (csnap.ok) csnap.token = present_token;
        if (fsnap.ok) fsnap.token = present_token;
        if (!gpu) last_simple = overlays_idle_d();
        uint64_t c2 = tsc_read();
        if (part) { prof_partial_cyc += c1 - c0; prof_partial_n++; }
        prof_compose += c1 - c0; prof_present += c2 - c1; prof_frames++;
        uint32_t took = debugmon_uptime_ms() - now;
        /* frames are 16 ms apart (60 per second); a frame that took longer is followed at once by the next. Only while a Linux program (an X
         * server and its clients) has a window is a slow frame followed by a pause, so that they get the time they need */
        frame_gap = (fbwin_active() && took > 12) ? took * 2 : 16;
        if (now - prof_t0 >= 2000) {                                       /* what a frame costs, in the log every two seconds while the desktop is drawing */
            uint64_t per_us = (uint64_t)debugmon_get_tsc_per_ms() / 1000;
            if (per_us && prof_frames) {
                char l[300] = "gfx: "; 
                ui_num(l + strlen(l), (int64_t)prof_frames); strcat(l, " frames, compose ");
                ui_num(l + strlen(l), (int64_t)(prof_compose / per_us / prof_frames)); strcat(l, " us, present ");
                ui_num(l + strlen(l), (int64_t)(prof_present / per_us / prof_frames)); strcat(l, " us, of compose the glass ");
                ui_num(l + strlen(l), (int64_t)(ds_glass_cycles / per_us / prof_frames)); strcat(l, " us (the blur ");
                ui_num(l + strlen(l), (int64_t)(ds_glass_blur_cycles / per_us / prof_frames)); strcat(l, " us), wallpaper ");
                ui_num(l + strlen(l), (int64_t)(prof_wall / per_us / prof_frames)); strcat(l, " us, windows ");
                ui_num(l + strlen(l), (int64_t)(prof_wins / per_us / prof_frames)); strcat(l, " us, dock and bars ");
                ui_num(l + strlen(l), (int64_t)(prof_chrome / per_us / prof_frames)); strcat(l, " us, of the frames ");
                ui_num(l + strlen(l), (int64_t)prof_partial_n); strcat(l, " were one window, ");
                ui_num(l + strlen(l), prof_partial_n ? (int64_t)(prof_partial_cyc / per_us / prof_partial_n) : 0); strcat(l, " us each\n");
                klog_write(l);
#ifdef TOS_GFX_VERIFY                                                           /* with -DTOS_GFX_VERIFY in CFLAGS the build also checks its short ways (the heal check) and tells why a picture was not made of one window */
                                char w2[160] = "gfx: not one window: other ";
                for (int i = 0; i < 8; i++) { ui_num(w2 + strlen(w2), pt_why[i]); strcat(w2, i < 7 ? " " : "\n"); }
                klog_write(w2);   /* other, no snapshot, token, session, dirty windows, window, panel, zone */
#endif
            }
            prof_compose = prof_present = 0; prof_frames = 0; prof_t0 = now;
            ds_glass_cycles = ds_glass_blur_cycles = 0;
            prof_wall = prof_wins = prof_chrome = 0;
            prof_partial_cyc = 0; prof_partial_n = 0;
        }
    } else if (moved) {
        int ox = cur_x, oy = cur_y;
        cursor_erase();
        cursor_draw();
        /* only where the pointer was and where it is now */
        if (ox > -50) bochs_update_rect(&vdev, ox, oy, 26, 28);
        bochs_update_rect(&vdev, cur_x, cur_y, 26, 28);
    }
}

/* ------------------------------------------------------------------ notifications for apps */

int uihost_notify(const char *app, const char *icon, const char *title, const char *body, const char *act1, const char *act2)
{
    int id = notify_post(app, icon, title, body, act1, act2);
    dirty = 1;
    return id;
}

int uihost_notify_result(int id) { return notify_result(id); }

void uihost_close_window(void *app)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].open && windows[i].kind == WIN_KIND_NATIVE && windows[i].native == app) { wm_close_window(&windows[i]); dirty = 1; return; }
}
