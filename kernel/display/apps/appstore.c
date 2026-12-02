#include "../uiapp.h"
#include "../uihost.h"
#include "string.h"
#include "memory.h"
#include "tpkg_gui.h"

/*
 * App Store: the apps tOS's package server offers (the packages it lists in /pkg/api/store), each
 * with its icon, what it is, its size, and screenshots from foto.artfical.com. "Get" asks for the
 * password (installing changes the system) and then runs tpkg's own install, on a task of its
 * own, with its progress shown here; "Open" starts the app; "Update" installs the newer version.
 * Click an app for its page.
 */

#define ROW_H 76
#define PAD 24
#define HEAD_H 74

typedef struct {
    int sel;                      /* -1: the list, else the app whose page is open */
    int scroll, content, dragging;
    int asked;                    /* the list has been asked for */
    int hover;                    /* what the pointer is over: row index, or 100 + button */
    int auth_op;                  /* a password is being asked for: TPKG_OP_*, or 0 */
    char auth_name[40];
    char msg[110];
    unsigned gen;
    int shown_state;
    void *fetch[TPKG_GUI_SHOTS];
    uint8_t *rgba[TPKG_GUI_SHOTS];
    int sw[TPKG_GUI_SHOTS], sh[TPKG_GUI_SHOTS];
    int sstate[TPKG_GUI_SHOTS];   /* 0 not asked, 1 coming, 2 there, 3 failed */
    char sapp[40];                /* whose screenshots these are */
} as_t;

static void shots_free(as_t *st)
{
    for (int i = 0; i < TPKG_GUI_SHOTS; i++) {
        if (st->fetch[i]) { uihost_fetch_free(st->fetch[i]); st->fetch[i] = 0; }
        if (st->rgba[i]) { free(st->rgba[i]); st->rgba[i] = 0; }
        st->sstate[i] = 0;
    }
    st->sapp[0] = 0;
}

static const gfx_image_t *app_icon(const tpkg_app_t *a)
{
    char key[40] = "icon48_";
    strcat(key, a->icon);
    const gfx_image_t *ic = gfx_image(key);
    return ic ? ic : gfx_image("icon48_appstore");
}

static void wrap_text(gfx_surface_t *s, const ui_font_t *f, int x, int *y, int w, const char *t, uint32_t c)
{
    char line[200];
    while (*t) {
        int best = 0, i = 0;
        while (t[i] && i < 198) {
            line[i] = t[i]; line[i + 1] = 0;
            if (gfx_text_width(f, line) > w) break;
            if (t[i] == ' ') best = i;
            i++;
        }
        int take = !t[i] ? i : (best ? best : i);
        memcpy(line, t, (size_t)take);
        line[take] = 0;
        gfx_text(s, f, x, *y, line, c, 255);
        *y += f->line_h + 2;
        t += take;
        while (*t == ' ') t++;
    }
}

static void size_text(char *out, uint32_t bytes)
{
    out[0] = 0;
    ui_size(out, bytes);
}

/* the button an app has: its label, and what it does */
static const char *button_label(const tpkg_app_t *a, const tpkg_job_t *j)
{
    if (j->state == TPKG_WORKING && !strcmp(j->name, a->name) && j->op != TPKG_OP_REFRESH) return j->op == TPKG_OP_REMOVE ? "Removing" : "Installing";
    if (!a->installed) return "Get";
    return a->update ? "Update" : "Open";
}

static void progress_bar(gfx_surface_t *s, int x, int y, int w, int pct)
{
    gfx_rrect(s, x, y, w, 6, 3, UI_LINE, 255);
    if (pct > 0) gfx_rrect(s, x, y, w * pct / 100 < 6 ? 6 : w * pct / 100, 6, 3, UI_ACCENT, 255);
}

static int busy(const tpkg_job_t *j) { return j->state == TPKG_WORKING; }

static void draw_button(gfx_surface_t *s, int x, int y, int w, int h, const char *label, int hot, int enabled)
{
    ui_button(s, x, y, w, h, label, enabled ? UI_ACCENT : UI_CARD2, enabled ? 0xFFFFFF : UI_DIM, hot && enabled);
}

static void list_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    const tpkg_job_t *j = tpkg_gui_job();
    gfx_fill(s, x, y, w, h, UI_BG);
    gfx_blit_scaled(s, gfx_image("icon48_appstore"), x + PAD, y + 16, 44, 44, 255);
    gfx_text(s, &ui_font_title, x + PAD + 56, y + 14, "App Store", UI_TEXT, 255);
    gfx_text(s, &ui_font_regular, x + PAD + 56, y + 44, "Apps for tOS from apps.artfical.com", UI_DIM, 255);
    draw_button(s, x + w - PAD - 90, y + 24, 90, 28, "Refresh", st->hover == 100, !busy(j));
    gfx_hline(s, x + PAD, y + HEAD_H, w - 2 * PAD, UI_LINE, 255);
    int top = y + HEAD_H + 1, bottom = y + h - ((busy(j) || st->msg[0]) ? 36 : 0);
    gfx_surface_t c = *s;
    gfx_clip(&c, x, top, w, bottom - top);
    if (!n) {
        const char *m = busy(j) ? "Looking for apps..." : (j->state == TPKG_FAILED && j->what[0] ? j->what : "No apps yet.");
        gfx_text_center(&c, &ui_font_regular, x, top + 90, w, m, UI_DIM, 255);
    }
    for (int i = 0; i < n; i++) {
        const tpkg_app_t *ap = &apps[i];
        int ry = top + i * ROW_H - st->scroll;
        if (ry + ROW_H < top || ry > bottom) continue;
        if (st->hover == i) gfx_rrect(&c, x + PAD - 8, ry + 2, w - 2 * PAD + 16, ROW_H - 4, 10, UI_CARD, 255);
        gfx_blit_scaled(&c, app_icon(ap), x + PAD, ry + 12, 52, 52, 255);
        gfx_text(&c, &ui_font_medium, x + PAD + 66, ry + 12, ap->title, UI_TEXT, 255);
        ui_text_fit(&c, &ui_font_regular, x + PAD + 66, ry + 34, w - 2 * PAD - 66 - 120, ap->desc, UI_DIM);
        char v[96];
        v[0] = 0; strcat(v, ap->category); strcat(v, " \xC2\xB7 "); strcat(v, ap->version); strcat(v, " \xC2\xB7 ");
        size_text(v + strlen(v), ap->size);
        gfx_text(&c, &ui_font_small, x + PAD + 66, ry + 54, v, UI_DIM, 255);
        const char *bl = button_label(ap, j);
        int act = !busy(j);
        draw_button(&c, x + w - PAD - 84, ry + 22, 84, 30, bl, st->hover == 200 + i, act);
        if (i + 1 < n) gfx_hline(&c, x + PAD + 66, ry + ROW_H - 1, w - 2 * PAD - 66, UI_LINE, 120);
    }
    st->content = n * ROW_H + HEAD_H + 1 + (busy(j) ? 36 : 0);
    ui_scrollbar(s, x + w - 13, top, bottom - top, n * ROW_H, st->scroll);
}

static void shots_fetch(as_t *st, const tpkg_app_t *ap)
{
    if (strcmp(st->sapp, ap->name)) { shots_free(st); strcpy(st->sapp, ap->name); }
    for (int i = 0; i < ap->nshots; i++) {
        if (st->sstate[i] == 0) {
            st->fetch[i] = uihost_fetch(ap->shots[i]);
            st->sstate[i] = st->fetch[i] ? 1 : 3;
        }
    }
}

static int shots_poll(as_t *st)
{
    int changed = 0;
    for (int i = 0; i < TPKG_GUI_SHOTS; i++) {
        if (st->sstate[i] != 1 || !st->fetch[i]) continue;
        int p = uihost_fetch_poll(st->fetch[i]);
        if (!p) continue;
        changed = 1;
        if (p > 0) {
            uint32_t len; int status;
            const uint8_t *body = uihost_fetch_result(st->fetch[i], &len, &status, 0, 0, 0);
            uint8_t *rgba; int w, h;
            if (body && status == 200 && uihost_image_decode(body, len, 1200, 900, &rgba, &w, &h) == 0) {
                st->rgba[i] = rgba; st->sw[i] = w; st->sh[i] = h; st->sstate[i] = 2;
            } else st->sstate[i] = 3;
        } else st->sstate[i] = 3;
        uihost_fetch_free(st->fetch[i]);
        st->fetch[i] = 0;
    }
    return changed;
}

static void page_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    const tpkg_job_t *j = tpkg_gui_job();
    gfx_fill(s, x, y, w, h, UI_BG);
    if (st->sel >= n) { st->sel = -1; return; }
    const tpkg_app_t *ap = &apps[st->sel];
    shots_fetch(st, ap);
    int bottom = y + h - (busy(j) || st->msg[0] ? 36 : 0);
    gfx_surface_t c = *s;
    gfx_clip(&c, x, y, w - 14, bottom - y);
    int px = x + PAD, pw = w - 2 * PAD - 8;
    int yy = y + 16 - st->scroll;
    gfx_text(&c, &ui_font_regular, px, yy, "\xE2\x80\xB9 All apps", st->hover == 101 ? UI_TEXT : UI_ACCENT, 255);
    yy += 34;
    gfx_blit_scaled(&c, app_icon(ap), px, yy, 96, 96, 255);
    gfx_text(&c, &ui_font_title, px + 114, yy + 4, ap->title, UI_TEXT, 255);
    char v[120];
    v[0] = 0; strcat(v, ap->category); strcat(v, " \xC2\xB7 version "); strcat(v, ap->version); strcat(v, " \xC2\xB7 ");
    size_text(v + strlen(v), ap->size);
    gfx_text(&c, &ui_font_regular, px + 114, yy + 36, v, UI_DIM, 255);
    const char *bl = button_label(ap, j);
    int act = !busy(j);
    draw_button(&c, px + 114, yy + 62, 110, 32, bl, st->hover == 102, act);
    if (ap->installed) {
        draw_button(&c, px + 114 + 122, yy + 62, 90, 32, "Remove", st->hover == 103, act);
        if (ap->update) {
            v[0] = 0; strcat(v, "Installed: "); strcat(v, ap->inst_version);
            gfx_text(&c, &ui_font_small, px + 114 + 226, yy + 71, v, UI_DIM, 255);
        }
    }
    yy += 118;
    gfx_hline(&c, px, yy, pw, UI_LINE, 255);
    yy += 14;
    wrap_text(&c, &ui_font_regular, px, &yy, pw, ap->text[0] ? ap->text : ap->desc, UI_TEXT);
    yy += 12;
    for (int i = 0; i < ap->nshots; i++) {
        if (st->sstate[i] == 2 && st->rgba[i]) {
            int sw = pw < 640 ? pw : 640, sh = st->sh[i] * sw / (st->sw[i] ? st->sw[i] : 1);
            gfx_image_t im = { st->sw[i], st->sh[i], st->rgba[i] };
            gfx_blit_scaled(&c, &im, px, yy, sw, sh, 255);
            gfx_rrect_outline(&c, px, yy, sw, sh, 6, UI_LINE, 255);
            yy += sh + 14;
        } else if (st->sstate[i] == 1) {
            gfx_rrect(&c, px, yy, pw < 640 ? pw : 640, 120, 6, UI_CARD, 255);
            gfx_text_center(&c, &ui_font_regular, px, yy + 50, pw < 640 ? pw : 640, "Loading screenshot...", UI_DIM, 255);
            yy += 134;
        }
    }
    st->content = yy + st->scroll - y + 20;
    ui_scrollbar(s, x + w - 13, y, bottom - y, st->content, st->scroll);
}

static void as_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    as_t *st = a->st;
    if (st->sel < 0) list_draw(a, s, x, y, w, h);
    else page_draw(a, s, x, y, w, h);
    const tpkg_job_t *j = tpkg_gui_job();
    if (busy(j) || st->msg[0]) {                      /* the strip along the bottom: what is happening */
        gfx_fill(s, x, y + h - 36, w, 36, UI_TOOLBAR);
        gfx_hline(s, x, y + h - 36, w, UI_LINE, 255);
        if (busy(j) && j->op != TPKG_OP_REFRESH) {
            ui_text_fit(s, &ui_font_small, x + PAD, y + h - 28, w - 2 * PAD - 160, j->what[0] ? j->what : "Working...", UI_TEXT);
            progress_bar(s, x + w - PAD - 140, y + h - 20, 140, j->pct);
        } else ui_text_fit(s, &ui_font_small, x + PAD, y + h - 24, w - 2 * PAD, busy(j) ? "Looking for apps..." : st->msg, UI_TEXT);
    }
}

/* what is under the pointer: 100 Refresh, 101 back, 102 the page's main button, 103 Remove, 200 + i a row's button, i a row, -1 nothing */
static int hit(uiapp_t *a, int px, int py)
{
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    int w = a->w;
    if (st->sel < 0) {
        if (ui_hit(px, py, w - PAD - 90, 24, 90, 28)) return 100;
        int top = HEAD_H + 1;
        if (py < top || py >= a->h) return -1;
        int i = (py - top + st->scroll) / ROW_H;
        if (i < 0 || i >= n) return -1;
        int ry = top + i * ROW_H - st->scroll;
        if (ui_hit(px, py, w - PAD - 84, ry + 22, 84, 30)) return 200 + i;
        return i;
    }
    int base = 16 - st->scroll + 34;
    if (ui_hit(px, py, PAD, 16 - st->scroll, 90, 22)) return 101;
    if (ui_hit(px, py, PAD + 114, base + 62, 110, 32)) return 102;
    if (st->sel < n && apps[st->sel].installed && ui_hit(px, py, PAD + 114 + 122, base + 62, 90, 32)) return 103;
    return -1;
}

static void start(uiapp_t *a, int op, const tpkg_app_t *ap)
{
    as_t *st = a->st;
    st->msg[0] = 0;
    st->auth_op = op;
    strcpy(st->auth_name, ap->name);
    char why[96];
    strcpy(why, op == TPKG_OP_REMOVE ? "remove " : "install ");
    strcat(why, ap->title);
    uihost_authorize(why);
}

static void act(uiapp_t *a, const tpkg_app_t *ap)
{
    const tpkg_job_t *j = tpkg_gui_job();
    if (busy(j)) return;
    if (ap->installed && !ap->update) {
        if (ap->command[0]) uihost_store_launch(ap->command);
        return;
    }
    start(a, TPKG_OP_INSTALL, ap);
}

static void as_press(uiapp_t *a, int px, int py, int b)
{
    (void)b;
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    if (px >= a->w - 16 && px < a->w) {
        int view = a->h - HEAD_H - 1;
        if (st->sel >= 0) view = a->h;
        st->dragging = 1;
        st->scroll = ui_scroll_drag(py, st->sel < 0 ? HEAD_H + 1 : 0, view, st->content);
        a->dirty = 1;
        return;
    }
    int h = hit(a, px, py);
    if (h == 100) { if (!busy(tpkg_gui_job())) tpkg_gui_start(TPKG_OP_REFRESH, ""); }
    else if (h == 101) { st->sel = -1; st->scroll = 0; shots_free(st); }
    else if (h == 102 && st->sel >= 0 && st->sel < n) act(a, &apps[st->sel]);
    else if (h == 103 && st->sel >= 0 && st->sel < n) start(a, TPKG_OP_REMOVE, &apps[st->sel]);
    else if (h >= 200) act(a, &apps[h - 200]);
    else if (h >= 0 && h < n) { st->sel = h; st->scroll = 0; st->msg[0] = 0; }
    a->dirty = 1;
}

static void as_hover(uiapp_t *a, int px, int py)
{
    as_t *st = a->st;
    int h = px < 0 ? -1 : hit(a, px, py);
    if (h != st->hover) { st->hover = h; a->dirty = 1; }
}

static void as_drag(uiapp_t *a, int px, int py)
{
    (void)px;
    as_t *st = a->st;
    if (st->dragging) { st->scroll = ui_scroll_drag(py, st->sel < 0 ? HEAD_H + 1 : 0, st->sel < 0 ? a->h - HEAD_H - 1 : a->h, st->content); a->dirty = 1; }
}

static void as_release(uiapp_t *a, int px, int py) { (void)px; (void)py; ((as_t *)a->st)->dragging = 0; }

static void as_wheel(uiapp_t *a, int d)
{
    as_t *st = a->st;
    int view = st->sel < 0 ? a->h - HEAD_H - 1 : a->h;
    int content = st->sel < 0 ? st->content - HEAD_H - 1 : st->content;
    st->scroll = ui_scroll_clamp(st->scroll - d * 48, view, content);
    a->dirty = 1;
}

static void as_key(uiapp_t *a, int k)
{
    as_t *st = a->st;
    if (k == UI_KEY_ESC && st->sel >= 0) { st->sel = -1; st->scroll = 0; shots_free(st); a->dirty = 1; }
    else if (k == UI_KEY_DOWN) as_wheel(a, -1);
    else if (k == UI_KEY_UP) as_wheel(a, 1);
}

static int as_tick(uiapp_t *a)
{
    as_t *st = a->st;
    int redraw = 0;
    const tpkg_job_t *j = tpkg_gui_job();
    if (!st->asked) { st->asked = 1; if (!busy(j)) tpkg_gui_start(TPKG_OP_REFRESH, ""); redraw = 1; }
    if (st->auth_op) {
        int r = uihost_authorized();
        if (r != 0) {
            int op = st->auth_op;
            st->auth_op = 0;
            if (r > 0) {
                if (uihost_store_start(op, st->auth_name) != 0) strcpy(st->msg, "Another job is running.");
            } else strcpy(st->msg, "Not installed: the password was not given.");
            redraw = 1;
        }
    }
    if (st->shown_state != j->state) {
        st->shown_state = j->state;
        if (j->state == TPKG_FAILED && j->op != TPKG_OP_REFRESH && j->what[0]) { strcpy(st->msg, j->what); }
        else if (j->state == TPKG_DONE && j->op != TPKG_OP_REFRESH) { st->msg[0] = 0; }
        redraw = 1;
    }
    if (st->gen != tpkg_gui_gen()) { st->gen = tpkg_gui_gen(); redraw = 1; }
    if (busy(j)) redraw = 1;
    if (shots_poll(st)) redraw = 1;
    for (int i = 0; i < TPKG_GUI_SHOTS; i++) if (st->sstate[i] == 1) redraw = 1;
    return redraw;
}

static void as_init(uiapp_t *a, const char *arg)
{
    as_t *st = a->st;
    (void)arg;
    st->sel = -1;
    st->hover = -1;
    st->shown_state = tpkg_gui_job()->state;
}

static void as_close(uiapp_t *a) { shots_free(a->st); }

const uiapp_class_t app_appstore = {
    "appstore", "App Store", "appstore", 820, 580, 1, sizeof(as_t),
    as_init, as_draw, as_press, as_drag, as_release, as_key, as_wheel, as_tick, as_close,
    0, 0, 0,
    as_hover,
    0,
};
