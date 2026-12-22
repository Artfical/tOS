#include "../uiapp.h"
#include "../uihost.h"
#include "../ds.h"
#include "../ds_glass.h"
#include "string.h"
#include "memory.h"
#include "tpkg_gui.h"

/*
 * App Store: the apps tOS's package server offers (the packages it lists in /pkg/api/store), laid out the way the Mac App Store is:
 * a translucent sidebar with Search and Discover, Create, Work, Play, Develop, Categories and Updates; Discover opens with a featured
 * card and rows of apps; an app's page has its icon, its developer, a Get button, a strip of facts, previews and a description.
 * "Get" asks for the password (installing changes the system) and then runs tpkg's own install on a task of its own; the button turns
 * into a progress ring while it works, and into "Open" when it is done. All the colours, sizes and motion come from ds.h.
 *
 * Motion: the sidebar's selection glides (spring); a page change crossfades (the old page leaves in 132 ms, the new one comes in
 * over 220 ms with ease-out); Get stretches into a ring and back (spring); buttons and the featured card squish when pressed (the
 * spring chosen in the Material Lab). Capture mode (key c, then n = 1/60 s) steps the clock by hand, to record all of it.
 */

/* The animations that are still being chosen (the lab shows them side by side; the ones not chosen are removed afterwards).
 * Keys, with the Search field not focused: v page change, b Get, x sidebar selection, h featured card press, g a pretend install. */
#define var_page (ds_anim_choice[DS_A_PAGE])
#define var_get  (ds_anim_choice[DS_A_GET])
#define var_side (ds_anim_choice[DS_A_SELECT])
#define var_hero (ds_anim_choice[DS_A_CARD])
static const char *const var_page_name[4] = { "crossfade", "push", "rise", "instant" };
static const char *const var_get_name[3] = { "ring", "fill", "spinner" };
static const char *const var_side_name[3] = { "glide", "stretch", "instant" };
static const char *const var_hero_name[3] = { "squish", "dip", "lift" };

#define SIDE 216
#define PADX 28
#define MAXHITS 128
#define ROW_H 80
#define HERO_H 280

enum { N_DISCOVER, N_CREATE, N_WORK, N_PLAY, N_DEVELOP, N_CATEGORIES, N_UPDATES, N_COUNT };
static const char *const nav_name[N_COUNT] = { "Discover", "Create", "Work", "Play", "Develop", "Categories", "Updates" };
static const char *const nav_glyph[N_COUNT] = { "star", "pen-tool", "plane", "rocket", "square-terminal", "layout-grid", "download" };

enum { H_NAV = 1000, H_SEARCH = 1100, H_BACK, H_SEEALL, H_UPDALL, H_REMOVE, H_CLEAR, H_HERO, H_GET = 2000, H_ROW = 3000, H_CAT = 4000 };

typedef struct { int x, y, w, h, id; } hit_t;

typedef struct {
    int nav, cat, sel;               /* sidebar item; an opened category (-1: none); the app whose page is open (-1: none) */
    char q[40]; int qlen, focus;     /* the search field */
    int scroll, content, dragging;
    int asked, hover, pressid;
    int auth_op;                     /* a password is being asked for: TPKG_OP_*, or 0 */
    char want[40];                   /* an app whose page was asked for (a link from the web), shown as soon as the list has it */
    int updall;                      /* Update All is going through the apps one after another */
    char updall_last[40];            /* the app it started last: the same one twice in a row means it failed, and the list stops */
    char auth_name[40];
    char msg[110];
    unsigned gen;
    int shown_state;
    void *fetch[TPKG_GUI_SHOTS];
    uint8_t *rgba[TPKG_GUI_SHOTS];
    int sw[TPKG_GUI_SHOTS], sh[TPKG_GUI_SHOTS];
    int sstate[TPKG_GUI_SHOTS];      /* 0 not asked, 1 coming, 2 there, 3 failed */
    char sapp[40];                   /* whose screenshots these are */
    hit_t hits[MAXHITS]; int nhits;
    int vx, vy, vw, vh;              /* the part of the window the hits may be in */
    int ox, oy;                      /* where the window's content is on the screen: the hits are in screen coordinates, the pointer events in the content's */
    /* motion */
    ds_anim_t pill, pillb;           /* the sidebar's selection: its top and its bottom, in px (Q16) */
    int hero_press;                  /* the featured card is held (or is springing back from it) */
    int fake, fake_t, fake_done, fake_done_t;                /* a pretend install (key g) on app `fake`: for recording the Get button without a network */
    ds_anim_t ring[TPKG_GUI_MAX];    /* each Get: 0 = a capsule, 1 = a ring */
    ds_anim_t psx, psy;              /* what is being pressed: its scale (Q16) */
    int trans_on, trans_prog;        /* a page change: 0..65536 over 220 ms */
    uint32_t *last, *from; int lw, lh;
    uint32_t last_ms;
    int capture, vstep, vacc, vt;
    uint32_t *hero; int herow;
} as_t;

/* who makes what, and the colours of an app's card: the store list does not say (tunable) */
static const struct { const char *name, *publisher; uint32_t top, bot; } meta[] = {
    { "firefox",    "Mozilla",                     0xFF8A3D, 0x6C2BD9 },
    { "wine",       "WineHQ",                      0xC2506B, 0x4E1330 },
    { "gcc",        "GNU Project",                 0x6C8BD0, 0x1B2F66 },
    { "python3.13", "Python Software Foundation",  0x4C9BE8, 0x1B3F8F },
    { "node24",     "OpenJS Foundation",           0x7BC36B, 0x1F5B2E },
    { "git",        "Git Project",                 0xF39B6B, 0xA32F23 },
    { "vim",        "Vim contributors",            0x5FB760, 0x16573A },
    { "libreoffice", "The Document Foundation",       0x4FC35A, 0x0F6B1E },
    { "vlc",        "VideoLAN",                    0xF7A24A, 0xB34A0E },
    { "geany", "Geany contributors", 0x6EC8EC, 0x1F5F94 },
    { "nano", "GNU Project", 0x78C8AA, 0x1E7864 },
    { "htop", "htop team", 0x78DC78, 0x1E823C },
    { "tmux", "tmux contributors", 0x6E788C, 0x282E42 },
    { "ripgrep", "Andrew Gallant", 0xFFAA6E, 0xC85028 },
    { "jq", "jq contributors", 0x96A0E6, 0x3C46A0 },
    { "sqlite", "SQLite", 0x6EBEF0, 0x1E5AAA },
    { "openssh", "OpenBSD Project", 0x6E7882, 0x282E38 },
    { "wget", "GNU Project", 0xB4BECD, 0x5A6478 },
    { "curl", "Daniel Stenberg", 0x5AC8C8, 0x146E82 },
    { "strace", "strace contributors", 0xFAC85A, 0xC87814 },
    { "gdb", "GNU Project", 0xF07878, 0x961E32 },
};

static int meta_of(const tpkg_app_t *a)
{
    for (unsigned i = 0; i < sizeof(meta) / sizeof(meta[0]); i++) if (!strcmp(meta[i].name, a->name)) return (int)i;
    return -1;
}
static const char *publisher(const tpkg_app_t *a) { int m = meta_of(a); return m >= 0 ? meta[m].publisher : "tOS"; }

static int nav_of(const tpkg_app_t *a)
{
    if (!strcmp(a->category, "Developer")) return N_DEVELOP;
    if (!strcmp(a->category, "Games")) return N_PLAY;
    if (!strcmp(a->category, "Graphics") || !strcmp(a->category, "Media")) return N_CREATE;
    return N_WORK;
}

/* ── small helpers ──────────────────────────────────────────────────────────── */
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

static const gfx_image_t *glyph(const char *name)
{
    char key[40] = "glyph_";
    strcat(key, name);
    return gfx_image(key);
}

static void wrap_text(gfx_surface_t *s, const ui_font_t *f, int x, int *y, int w, const char *t, uint32_t c, int alpha)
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
        gfx_text(s, f, x, *y, line, c, alpha);
        *y += f->line_h + 3;
        t += take;
        while (*t == ' ') t++;
    }
}

static void upper(char *out, const char *in, int max)
{
    int i = 0;
    for (; in[i] && i < max - 1; i++) out[i] = (in[i] >= 'a' && in[i] <= 'z') ? (char)(in[i] - 32) : in[i];
    out[i] = 0;
}

static void size_text(char *out, uint32_t bytes) { out[0] = 0; ui_size(out, bytes); }

static const char *button_label(const tpkg_app_t *a)
{
    if (!a->installed) return "Get";
    return a->update ? "Update" : "Open";
}

static int busy(const tpkg_job_t *j) { return j->state == TPKG_WORKING; }
static int working_on(const tpkg_job_t *j, const tpkg_app_t *a) { return busy(j) && j->op != TPKG_OP_REFRESH && !strcmp(j->name, a->name); }

static void tok_text(gfx_surface_t *s, const ui_font_t *f, int x, int y, const char *t, ds_color_t tok)
{
    gfx_text(s, f, x, y, t, ds_color(tok), ds_color_alpha(tok));
}
static void tok_fill(gfx_surface_t *s, int x, int y, int w, int h, int r, ds_color_t tok)
{
    gfx_rrect(s, x, y, w, h, r, ds_color(tok), ds_color_alpha(tok));
}
static void fit(gfx_surface_t *s, const ui_font_t *f, int x, int y, int maxw, const char *t, ds_color_t tok)
{
    gfx_surface_t c = *s;
    gfx_clip(&c, x, y - 2, maxw, f->line_h + 6);
    if (gfx_text_width(f, t) <= maxw) { tok_text(&c, f, x, y, t, tok); return; }
    ui_text_fit(&c, f, x, y, maxw, t, ds_color(tok));
}

static void reg(as_t *st, int x, int y, int w, int h, int id)
{
    if (y + h < st->vy || y > st->vy + st->vh || x + w < st->vx || x > st->vx + st->vw || st->nhits >= MAXHITS) return;
    st->hits[st->nhits++] = (hit_t){ x, y, w, h, id };
}

static int hit_at(as_t *st, int px, int py)
{
    for (int i = st->nhits - 1; i >= 0; i--) {
        hit_t *h = &st->hits[i];
        if (px >= h->x && px < h->x + h->w && py >= h->y && py < h->y + h->h) return h->id;
    }
    return -1;
}

static void go(as_t *st)           /* a page change: what is on the screen now is kept, and fades while the new page comes in */
{
    if (st->last) memcpy(st->from, st->last, (size_t)st->lw * st->lh * 4);
    st->trans_on = st->last != 0 && var_page != 3; st->trans_prog = 0; st->scroll = 0;
}

/* ── the Get button ─────────────────────────────────────────────────────────── */
/* right edge at xr, centred on yc. A capsule that becomes a ring while the app is installing, then a capsule again. on_dark: over a dark picture. */
static void get_button(as_t *st, gfx_surface_t *c, int xr, int yc, const tpkg_app_t *ap, int idx, int big, int on_dark, int mode_prom)
{
    int t = ds_prefs.reduce_motion ? (st->ring[idx].target ? DS_Q : 0) : st->ring[idx].x;
    if (t < 0) t = 0;
    if (t > DS_Q) t = DS_Q;
    int bw0 = big ? 92 : 72, bh = big ? 32 : 28;
    int bw = var_get == 0 ? bw0 + (bh - bw0) * t / DS_Q : bw0;               /* only the ring variant changes its width */
    int pressed = st->pressid == H_GET + idx;
    int w = bw * (pressed ? st->psx.x : DS_Q) / DS_Q, h = bh * (pressed ? st->psy.x : DS_Q) / DS_Q;
    int x0 = xr - (bw + w) / 2, y0 = yc - h / 2;
    int hot = st->hover == H_GET + idx;
    int r = h / 2;
    if (mode_prom) gfx_rrect(c, x0, y0, w, h, r, hot ? gfx_mix(ds_color(DS_C_ACCENT), 0xFFFFFF, 30) : ds_color(DS_C_ACCENT), 255);
    else if (on_dark) gfx_rrect(c, x0, y0, w, h, r, 0xFFFFFF, hot ? 70 : 52);
    else tok_fill(c, x0, y0, w, h, r, hot ? DS_C_FILL_HOVER : DS_C_FILL2);
    if (pressed && !mode_prom && !on_dark) tok_fill(c, x0, y0, w, h, r, DS_C_FILL_PRESSED);
    reg(st, xr - bw, yc - bh / 2, bw, bh, H_GET + idx);
    const tpkg_job_t *jb = tpkg_gui_job();
    int pctv = st->fake == idx ? ((st->fake_t - 150) * 100 / 1200 < 0 ? 0 : (st->fake_t - 150) * 100 / 1200) : working_on(jb, ap) ? jb->pct : 0;
    if (var_get == 1 && t > 0) {                                              /* fill: the capsule fills with colour from the left as it goes */
        gfx_surface_t cc = *c;
        int fw = pctv > 0 ? w * pctv / 100 : 0, fx = x0;
        if (pctv <= 0) { fw = 44; fx = x0 + (int)((uihost_ms() / 5) % (unsigned)(w + 44)) - 44; }
        gfx_clip(&cc, fx, y0, fw, h);
        gfx_rrect(&cc, x0, y0, w, h, r, mode_prom ? 0xFFFFFF : ds_color(DS_C_ACCENT), mode_prom ? 90 : 255 * t / DS_Q);
    }
    if (var_get == 1) {
        const char *l = t > DS_Q / 2 ? "Installing" : st->fake_done == idx ? "Open" : button_label(ap);
        uint32_t tc = t > DS_Q / 2 ? (mode_prom || on_dark ? 0xFFFFFF : ds_color(DS_C_LABEL)) : mode_prom ? ds_color(DS_C_ON_ACCENT) : on_dark ? 0xFFFFFF : ds_color(DS_C_ACCENT);
        gfx_text_center(c, &ui_font_medium, x0, y0 + (h - 17) / 2, w, l, tc, 255);
    } else if (t < DS_Q / 2 || var_get == 2) {
        const char *l = st->fake_done == idx ? "Open" : button_label(ap);
        uint32_t tc = mode_prom ? ds_color(DS_C_ON_ACCENT) : on_dark ? 0xFFFFFF : ds_color(DS_C_ACCENT);
        int la = var_get == 2 ? 255 - 255 * t / DS_Q : (t * 2 > DS_Q ? 0 : 255 - 255 * t * 2 / DS_Q);
        if (la > 0) gfx_text_center(c, &ui_font_medium, x0, y0 + (h - 17) / 2, w, l, tc, la);
    }
    if (var_get != 1 && (var_get == 2 ? t > 0 : t > DS_Q / 3)) {                                       /* the ring: a track, the part that is done, a stop square */
        int cx = x0 + w / 2, cy = y0 + h / 2, pct = pctv;
        int a = var_get == 2 ? 255 * t / DS_Q : 255 * (t - DS_Q / 3) / (DS_Q * 2 / 3);
        uint32_t rc = mode_prom || on_dark ? 0xFFFFFF : ds_color(DS_C_ACCENT);
        int spin = (int)((uihost_ms() / 6) % 360);
        for (int d = 0; d < 360; d += 6) {
            int px = cx + gfx_sin(d) * 9 / 4096, py = cy - gfx_cos(d) * 9 / 4096;
            int done = pct > 0 ? d < pct * 360 / 100 : ((d - spin + 360) % 360) < 70;
            gfx_circle(c, px, py, 1, done ? rc : (mode_prom || on_dark ? 0xFFFFFF : ds_color(DS_C_SEPARATOR)), done ? a : a / 3);
        }
        if (var_get == 0) gfx_rrect(c, cx - 3, cy - 3, 6, 6, 1, rc, a);
    }
}

/* ── rows ───────────────────────────────────────────────────────────────────── */
static void app_row(as_t *st, gfx_surface_t *c, int x, int y, int w, const tpkg_app_t *apps, int i, int line)
{
    const tpkg_app_t *ap = &apps[i];
    int hot = st->hover == H_ROW + i || (st->hover >= H_GET && st->hover < H_GET + 100 && st->hover - H_GET == i);
    if (st->pressid == H_ROW + i) tok_fill(c, x - 10, y + 2, w + 20, ROW_H - 4, 12, DS_C_FILL_PRESSED);
    else if (hot) tok_fill(c, x - 10, y + 2, w + 20, ROW_H - 4, 12, DS_C_FILL);
    reg(st, x - 10, y, w + 20, ROW_H, H_ROW + i);
    gfx_blit_scaled(c, app_icon(ap), x, y + 12, 56, 56, 255);
    gfx_rrect_outline(c, x, y + 12, 56, 56, 13, 0x000000, 26);
    tok_text(c, &ui_font_medium, x + 72, y + 16, ap->title, DS_C_LABEL);
    fit(c, &ui_font_regular, x + 72, y + 38, w - 72 - 92, ap->desc, DS_C_LABEL2);
    get_button(st, c, x + w, y + ROW_H / 2, ap, i, 0, 0, 0);
    if (line) gfx_hline(c, x + 72, y + ROW_H - 1, w - 72, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
}

static void empty_state(gfx_surface_t *c, int x, int y, int w, const char *glyph_name, const char *title, const char *sub)
{
    gfx_blit_tinted(c, glyph(glyph_name), x + w / 2 - 8, y, ds_color(DS_C_LABEL3), 255);
    gfx_text_center(c, &ui_font_medium, x, y + 30, w, title, ds_color(DS_C_LABEL2), 255);
    gfx_text_center(c, &ui_font_small, x, y + 54, w, sub, ds_color(DS_C_LABEL3), 255);
}

static void page_title(gfx_surface_t *c, int x, int y, const char *t) { tok_text(c, &ui_font_title, x, y, t, DS_C_LABEL); }

/* ── the featured card: drawn into a picture of its own, so it can be pressed (squished) as a whole ──────────────── */
static void hero_card(as_t *st, gfx_surface_t *c, int x, int y, int w, const tpkg_app_t *apps, int i)
{
    const tpkg_app_t *ap = &apps[i];
    int m = meta_of(ap);
    uint32_t top = m >= 0 ? meta[m].top : ds_color(DS_C_ACCENT), bot = m >= 0 ? meta[m].bot : 0x202030;
    if (!st->hero || st->herow != w) {
        free(st->hero);
        st->hero = malloc((size_t)w * HERO_H * 4); st->herow = w;
    }
    if (!st->hero) return;
    gfx_surface_t hb;
    gfx_surface_init(&hb, st->hero, w, HERO_H);
    uint32_t behind = ds_color(DS_C_SURFACE);
    gfx_fill(&hb, 0, 0, w, HERO_H, behind);
    gfx_gradient_v(&hb, 0, 0, w, HERO_H, top, bot);
    gfx_circle(&hb, w - 150, 70, 150, 0xFFFFFF, 46);
    gfx_circle(&hb, w - 60, 200, 110, 0xFFFFFF, 30);
    gfx_circle(&hb, 120, HERO_H + 20, 130, 0x000000, 36);
    gfx_blit_scaled(&hb, app_icon(ap), w - 214, 34, 140, 140, 255);
    char cap[64];
    upper(cap, ap->category, 64);
    gfx_text(&hb, &ui_font_small, 28, 26, cap, 0xFFFFFF, 190);
    gfx_text(&hb, &ui_font_title, 28, 46, ap->title, 0xFFFFFF, 255);
    int ty = 82;
    wrap_text(&hb, &ui_font_regular, 28, &ty, w - 28 - 260, ap->desc, 0xFFFFFF, 225);
    /* the lockup: Clear glass over the card, with the icon, the name and Get */
    ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
    g.elevation = DS_E_FLAT;
    ds_glass_shape_t sh = ds_glass_rect(14, HERO_H - 14 - 68, w - 28, 68, 16);
    ds_glass_draw(&hb, &sh, &g);
    gfx_blit_scaled(&hb, app_icon(ap), 28, HERO_H - 14 - 68 + 11, 46, 46, 255);
    gfx_text(&hb, &ui_font_medium, 86, HERO_H - 14 - 68 + 14, ap->title, 0xFFFFFF, 255);
    gfx_text(&hb, &ui_font_small, 86, HERO_H - 14 - 68 + 36, publisher(ap), 0xFFFFFF, 200);
    ds_round_corners(&hb, 0, 0, w, HERO_H, 20, behind);

    int kf = var_hero == 0 ? 4 : 10;                                          /* squish keeps a share of the stretch; dip and lift are uniform */
    int sx = DS_Q + (st->hero_press ? (st->psx.x - DS_Q) * kf / 10 : 0);
    int sy = DS_Q + (st->hero_press ? (st->psy.x - DS_Q) * kf / 10 : 0);
    int sw = w * sx / DS_Q, shh = HERO_H * sy / DS_Q;
    if (var_hero == 2 && sw > w) gfx_shadow(c, x + (w - sw) / 2, y + (HERO_H - shh) / 2, sw, shh, 40 + (sw - w) * 255 / (w / 40 + 1) / 3);
    if (sw == w && shh == HERO_H) ds_blit(c, &hb, x, y);
    else ds_blit_scaled(c, &hb, x + (w - sw) / 2, y + (HERO_H - shh) / 2, sw, shh);
    reg(st, x, y, w, HERO_H, H_HERO);
    /* Get sits in the lockup: it is drawn on the screen (not in the picture) so it can be pressed on its own */
    get_button(st, c, x + w - 28, y + HERO_H - 14 - 34, ap, i, 0, 1, 0);
}

/* ── pages ──────────────────────────────────────────────────────────────────── */
static void rows_for(as_t *st, gfx_surface_t *c, int x, int *y, int w, const tpkg_app_t *apps, int n, int nav, int cat_filter, const char *category)
{
    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (nav >= 0 && nav_of(&apps[i]) != nav) continue;
        if (category && strcmp(apps[i].category, category)) continue;
        (void)cat_filter;
        app_row(st, c, x, *y, w, apps, i, 1);
        *y += ROW_H; shown++;
    }
    if (!shown) { empty_state(c, x, *y + 60, w, "download", "Nothing here yet", "More apps arrive with the next updates."); *y += 160; }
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

static void app_page(as_t *st, gfx_surface_t *c, int x, int *y, int w, const tpkg_app_t *apps, int n)
{
    int i = st->sel;
    if (i < 0 || i >= n) return;
    const tpkg_app_t *ap = &apps[i];
    shots_fetch(st, ap);
    int hot = st->hover == H_BACK;
    gfx_blit_tinted(c, glyph("chevron-left"), x - 4, *y + 1, ds_color(DS_C_ACCENT), 255);
    gfx_text(c, &ui_font_regular, x + 14, *y, "Back", hot ? gfx_mix(ds_color(DS_C_ACCENT), 0x000000, 30) : ds_color(DS_C_ACCENT), 255);
    reg(st, x - 8, *y - 6, 80, 28, H_BACK);
    *y += 40;
    gfx_blit_scaled(c, app_icon(ap), x, *y, 120, 120, 255);
    gfx_rrect_outline(c, x, *y, 120, 120, 27, 0x000000, 30);
    int tx = x + 144;
    tok_text(c, &ui_font_title, tx, *y + 6, ap->title, DS_C_LABEL);
    fit(c, &ui_font_regular, tx, *y + 38, w - 144, ap->desc, DS_C_LABEL2);
    gfx_text(c, &ui_font_regular, tx, *y + 60, publisher(ap), ds_color(DS_C_ACCENT), 255);
    const tpkg_job_t *j = tpkg_gui_job();
    get_button(st, c, tx + 92, *y + 100, ap, i, 1, 0, 1);
    if (ap->installed && !working_on(j, ap)) {
        int hh = st->hover == H_REMOVE, pr = st->pressid == H_REMOVE;
        tok_fill(c, tx + 104, *y + 84, 84, 32, 16, pr ? DS_C_FILL_PRESSED : hh ? DS_C_FILL_HOVER : DS_C_FILL2);
        gfx_text_center(c, &ui_font_medium, tx + 104, *y + 91, 84, "Remove", ds_color(DS_C_ACCENT), 255);
        reg(st, tx + 104, *y + 84, 84, 32, H_REMOVE);
    }
    *y += 120 + 26;

    /* the strip of facts, as on an app's page: developer, category, version, size, language */
    char sz[24], v[40];
    size_text(sz, ap->size);
    strcpy(v, ap->version);
    const char *cap[5] = { "DEVELOPER", "CATEGORY", "VERSION", "SIZE", "LANGUAGE" };
    const char *val[5] = { publisher(ap), ap->category, v, sz, "EN" };
    int cw = w / 5;
    gfx_hline(c, x, *y, w, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
    for (int k = 0; k < 5; k++) {
        int cx = x + k * cw;
        gfx_text_center(c, &ui_font_small, cx, *y + 12, cw, cap[k], ds_color(DS_C_LABEL3), 255);
        char t[40];
        strncpy(t, val[k], 39); t[39] = 0;
        while (gfx_text_width(&ui_font_medium, t) > cw - 16 && strlen(t) > 3) t[strlen(t) - 1] = 0;
        gfx_text_center(c, &ui_font_medium, cx, *y + 34, cw, t, ds_color(DS_C_LABEL2), 255);
        if (k) gfx_hline(c, cx, *y + 14, 1, ds_color(DS_C_SEPARATOR), 0);
        if (k) gfx_fill(c, cx, *y + 12, 1, 44, ds_color(DS_C_SEPARATOR));
    }
    *y += 66;
    gfx_hline(c, x, *y, w, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
    *y += 24;

    if (ap->nshots) {
        tok_text(c, &ui_font_medium, x, *y, "Preview", DS_C_LABEL);
        *y += 30;
        int sx = x, row_h = 220;
        for (int k = 0; k < ap->nshots; k++) {
            if (st->sstate[k] == 2 && st->rgba[k]) {
                int sw = st->sw[k] * row_h / (st->sh[k] ? st->sh[k] : 1);
                gfx_image_t im = { st->sw[k], st->sh[k], st->rgba[k] };
                gfx_blit_scaled(c, &im, sx, *y, sw, row_h, 255);
                gfx_rrect_outline(c, sx, *y, sw, row_h, 10, 0x000000, 34);
                sx += sw + 14;
            } else if (st->sstate[k] == 1) {
                tok_fill(c, sx, *y, 300, row_h, 10, DS_C_FILL);
                gfx_text_center(c, &ui_font_small, sx, *y + row_h / 2 - 8, 300, "Loading preview...", ds_color(DS_C_LABEL3), 255);
                sx += 314;
            }
        }
        *y += row_h + 28;
    }
    tok_text(c, &ui_font_medium, x, *y, "Description", DS_C_LABEL);
    *y += 28;
    wrap_text(c, &ui_font_regular, x, y, w - 8, ap->text[0] ? ap->text : ap->desc, ds_color(DS_C_LABEL), 255);
    *y += 18;
    tok_text(c, &ui_font_medium, x, *y, "What's New", DS_C_LABEL);
    *y += 28;
    strcpy(v, "Version "); strcat(v, ap->version);
    tok_text(c, &ui_font_regular, x, *y, v, DS_C_LABEL2);
    *y += 34;
    tok_text(c, &ui_font_medium, x, *y, "Information", DS_C_LABEL);
    *y += 28;
    const char *k2[3] = { "Seller", "Category", "Size" };
    const char *v2[3] = { publisher(ap), ap->category, sz };
    for (int k = 0; k < 3; k++) {
        gfx_hline(c, x, *y, w, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
        tok_text(c, &ui_font_regular, x, *y + 9, k2[k], DS_C_LABEL2);
        tok_text(c, &ui_font_regular, x + 160, *y + 9, v2[k], DS_C_LABEL);
        *y += 36;
    }
    *y += 20;
}

static int matches(const tpkg_app_t *a, const char *q)
{
    char hay[300], nq[48];
    int i = 0;
    for (const char *p = a->title; *p && i < 100; p++) hay[i++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    hay[i++] = ' ';
    for (const char *p = a->desc; *p && i < 200; p++) hay[i++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    hay[i++] = ' ';
    for (const char *p = a->category; *p && i < 240; p++) hay[i++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    hay[i++] = ' ';
    for (const char *p = publisher(a); *p && i < 298; p++) hay[i++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    hay[i] = 0;
    int k = 0;
    for (const char *p = q; *p && k < 46; p++) nq[k++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
    nq[k] = 0;
    return strstr(hay, nq) != 0;
}

static void page_render(uiapp_t *a, gfx_surface_t *c, int x0, int y0, int mw)
{
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    const tpkg_job_t *j = tpkg_gui_job();
    int x = x0 + PADX, w = mw - 2 * PADX - 8;
    int y = y0 + 22 - st->scroll;
    if (st->sel >= 0 && st->sel < n) { app_page(st, c, x, &y, w, apps, n); st->content = y + st->scroll - y0; return; }
    if (st->qlen) {
        char t[80] = "Results for \xE2\x80\x9C";
        strcat(t, st->q); strcat(t, "\xE2\x80\x9D");
        page_title(c, x, y, t);
        y += 52;
        int shown = 0;
        for (int i = 0; i < n; i++) if (matches(&apps[i], st->q)) { app_row(st, c, x, y, w, apps, i, 1); y += ROW_H; shown++; }
        if (!shown) { empty_state(c, x, y + 70, w, "search", "No results", "Check the spelling or try a different search."); y += 170; }
    } else if (st->nav == N_DISCOVER) {
        page_title(c, x, y, "Discover");
        y += 52;
        if (!n) {
            const char *m = busy(j) ? "Looking for apps..." : (j->state == TPKG_FAILED && j->what[0] ? j->what : "No apps yet.");
            empty_state(c, x, y + 80, w, "download", m, "Apps come from apps.artfical.com.");
            y += 200;
        } else {
            int hi = 0;
            for (int i = 0; i < n; i++) if (!strcmp(apps[i].name, "firefox")) hi = i;
            hero_card(st, c, x, y, w, apps, hi);
            y += HERO_H + 34;
            tok_text(c, &ui_font_medium, x, y, "Apps We Love", DS_C_LABEL);
            gfx_text(c, &ui_font_regular, x + w - gfx_text_width(&ui_font_regular, "See All"), y + 1, "See All", st->hover == H_SEEALL ? gfx_mix(ds_color(DS_C_ACCENT), 0x000000, 30) : ds_color(DS_C_ACCENT), 255);
            reg(st, x + w - 60, y - 4, 60, 26, H_SEEALL);
            y += 30;
            gfx_hline(c, x, y, w, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
            int colw = (w - 40) / 2, col = 0, ry = y;
            for (int i = 0; i < n; i++) {
                if (i == hi) continue;
                app_row(st, c, x + col * (colw + 40), ry, colw, apps, i, 1);
                if (col) { col = 0; ry += ROW_H; } else col = 1;
            }
            y = ry + (col ? ROW_H : 0) + 24;
        }
    } else if (st->nav == N_CATEGORIES && st->cat < 0) {
        page_title(c, x, y, "Categories");
        y += 52;
        char seen[8][24]; int cnt[8], ns = 0;
        for (int i = 0; i < n; i++) {
            int k;
            for (k = 0; k < ns; k++) if (!strcmp(seen[k], apps[i].category)) break;
            if (k == ns && ns < 8) { strcpy(seen[ns], apps[i].category); cnt[ns++] = 0; }
            if (k < ns) cnt[k]++;
        }
        for (int k = 0; k < ns; k++) {
            if (st->pressid == H_CAT + k) tok_fill(c, x - 10, y + 2, w + 20, 52, 12, DS_C_FILL_PRESSED);
            else if (st->hover == H_CAT + k) tok_fill(c, x - 10, y + 2, w + 20, 52, 12, DS_C_FILL);
            tok_text(c, &ui_font_medium, x, y + 8, seen[k], DS_C_LABEL);
            char t[24]; t[0] = 0; ui_num(t, cnt[k]); strcat(t, cnt[k] == 1 ? " app" : " apps");
            tok_text(c, &ui_font_small, x, y + 30, t, DS_C_LABEL3);
            gfx_blit_tinted(c, glyph("chevron-right"), x + w - 18, y + 18, ds_color(DS_C_LABEL3), 255);
            gfx_hline(c, x, y + 55, w, ds_color(DS_C_SEPARATOR), ds_color_alpha(DS_C_SEPARATOR));
            reg(st, x - 10, y, w + 20, 56, H_CAT + k);
            y += 56;
        }
        if (!ns) { empty_state(c, x, y + 70, w, "layout-grid", "No categories yet", "Apps are grouped here once the store has them."); y += 170; }
    } else if (st->nav == N_CATEGORIES) {
        char seen[8][24]; int ns = 0;
        for (int i = 0; i < n; i++) {
            int k;
            for (k = 0; k < ns; k++) if (!strcmp(seen[k], apps[i].category)) break;
            if (k == ns && ns < 8) strcpy(seen[ns++], apps[i].category);
        }
        const char *cn = st->cat < ns ? seen[st->cat] : "";
        page_title(c, x, y, cn);
        y += 52;
        rows_for(st, c, x, &y, w, apps, n, -1, 1, cn);
    } else if (st->nav == N_UPDATES) {
        page_title(c, x, y, "Updates");
        int pending = 0;
        for (int i = 0; i < n; i++) if (apps[i].installed && apps[i].update) pending++;
        if (pending) {
            int hh = st->hover == H_UPDALL, pr = st->pressid == H_UPDALL;
            int bw = 100 * (pr ? st->psx.x : DS_Q) / DS_Q, bh = 30 * (pr ? st->psy.x : DS_Q) / DS_Q;
            gfx_rrect(c, x + w - (100 + bw) / 2, y + 8 + (30 - bh) / 2, bw, bh, bh / 2, hh ? gfx_mix(ds_color(DS_C_ACCENT), 0xFFFFFF, 30) : ds_color(DS_C_ACCENT), 255);
            gfx_text_center(c, &ui_font_medium, x + w - 100, y + 15, 100, "Update All", ds_color(DS_C_ON_ACCENT), 255);
            reg(st, x + w - 100, y + 8, 100, 30, H_UPDALL);
        }
        y += 52;
        int shown = 0;
        for (int i = 0; i < n; i++) if (apps[i].installed && apps[i].update) { app_row(st, c, x, y, w, apps, i, 1); y += ROW_H; shown++; }
        if (shown) y += 12;
        int inst = 0;
        for (int i = 0; i < n; i++) if (apps[i].installed && !apps[i].update) inst++;
        if (inst) {
            tok_text(c, &ui_font_medium, x, y, "Installed", DS_C_LABEL);
            y += 30;
            for (int i = 0; i < n; i++) if (apps[i].installed && !apps[i].update) { app_row(st, c, x, y, w, apps, i, 1); y += ROW_H; }
        }
        if (!shown && !inst) { empty_state(c, x, y + 70, w, "download", "Everything is up to date", "Apps you get from the store are kept here."); y += 170; }
    } else {
        page_title(c, x, y, nav_name[st->nav]);
        y += 52;
        rows_for(st, c, x, &y, w, apps, n, st->nav, 0, 0);
    }
    st->content = y + st->scroll - y0 + 20;
}

/* ── the sidebar ────────────────────────────────────────────────────────────── */
#define NAV_Y0 64
#define NAV_H 34

static void sidebar(as_t *st, gfx_surface_t *s, int x, int y, int h)
{
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    int svx = st->vx, svy = st->vy, svw = st->vw, svh = st->vh;
    st->vx = x; st->vy = y; st->vw = SIDE; st->vh = h;                           /* the sidebar's hits are in the sidebar, not in the page */
    uihost_wallpaper(s, x, y, SIDE, h);
    ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
    g.elevation = DS_E_FLAT;
    ds_glass_shape_t sh = ds_glass_rect(x - 80, y - 80, SIDE + 80, h + 160, 0);      /* wider than the window: only the right edge shows its rim and lens */
    gfx_surface_t gs = *s;
    gfx_clip(&gs, x, y, SIDE, h);
    ds_glass_draw(&gs, &sh, &g);
    gfx_surface_t c = *s;
    gfx_clip(&c, x, y, SIDE, h);

    int fx = x + 12, fy = y + 16, fw = SIDE - 24;
    gfx_rrect(&c, fx, fy, fw, 30, 15, 0xFFFFFF, st->focus ? 64 : 44);
    if (st->focus) gfx_rrect_outline(&c, fx - 1, fy - 1, fw + 2, 32, 16, ds_color(DS_C_ACCENT), 255);
    gfx_blit_tinted(&c, glyph("search"), fx + 10, fy + 7, 0xFFFFFF, 210);
    if (st->qlen) {
        gfx_text(&c, &ui_font_regular, fx + 32, fy + 6, st->q, 0xFFFFFF, 255);
        if (st->focus) gfx_fill(&c, fx + 32 + gfx_text_width(&ui_font_regular, st->q) + 1, fy + 7, 1, 16, 0xFFFFFF);
        gfx_blit_tinted(&c, glyph("x"), fx + fw - 24, fy + 7, 0xFFFFFF, 200);
        reg(st, fx + fw - 30, fy, 30, 30, H_CLEAR);
    } else {
        gfx_text(&c, &ui_font_regular, fx + 32, fy + 6, "Search", 0xFFFFFF, 190);
        if (st->focus) gfx_fill(&c, fx + 32, fy + 7, 1, 16, 0xFFFFFF);
    }
    reg(st, fx, fy, fw - 30, 30, H_SEARCH);

    int py = y + (st->pill.x + DS_Q / 2) / DS_Q, pb = y + (st->pillb.x + DS_Q / 2) / DS_Q;
    if (pb - py < 20) pb = py + 20;
    gfx_rrect(&c, x + 10, py, SIDE - 20, pb - py, 10, 0xFFFFFF, 52);
    int pending = 0;
    for (int i = 0; i < n; i++) if (apps[i].installed && apps[i].update) pending++;
    for (int i = 0; i < N_COUNT; i++) {
        int iy = y + NAV_Y0 + i * NAV_H;
        int sel = !st->qlen && st->nav == i;
        if (!sel && st->hover == H_NAV + i) gfx_rrect(&c, x + 10, iy, SIDE - 20, 32, 10, 0xFFFFFF, 22);
        if (st->pressid == H_NAV + i) gfx_rrect(&c, x + 10, iy, SIDE - 20, 32, 10, 0xFFFFFF, 30);
        gfx_blit_tinted(&c, glyph(nav_glyph[i]), x + 22, iy + 8, 0xFFFFFF, sel ? 255 : 225);
        gfx_text(&c, sel ? &ui_font_medium : &ui_font_regular, x + 48, iy + 7, nav_name[i], 0xFFFFFF, 255);
        if (i == N_UPDATES && pending) {
            char t[8]; t[0] = 0; ui_num(t, pending);
            gfx_circle(&c, x + SIDE - 28, iy + 16, 9, ds_color(DS_C_ACCENT), 255);
            gfx_text_center(&c, &ui_font_small, x + SIDE - 37, iy + 8, 18, t, 0xFFFFFF, 255);
        }
        reg(st, x + 10, iy, SIDE - 20, 32, H_NAV + i);
    }
    /* the account, at the bottom */
    gfx_circle(&c, x + 30, y + h - 34, 14, 0xFFFFFF, 60);
    gfx_blit_tinted(&c, glyph("user-round"), x + 22, y + h - 42, 0xFFFFFF, 255);
    gfx_text(&c, &ui_font_medium, x + 52, y + h - 42, "Account", 0xFFFFFF, 240);
    st->vx = svx; st->vy = svy; st->vw = svw; st->vh = svh;
}

/* ── draw ───────────────────────────────────────────────────────────────────── */
static int enter_ease(int prog) { return ds_bezier_at(ds_easing(DS_EASE_OUT), prog); }

static void as_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    as_t *st = a->st;
    ds_prefs.mode = ui_theme.dark ? DS_DARK : DS_LIGHT;
    st->ox = x; st->oy = y;
    int mx = x + SIDE, mw = w - SIDE;
    if (mw < 100) return;
    if (!st->last || st->lw != mw || st->lh != h) {
        free(st->last); free(st->from);
        st->last = malloc((size_t)mw * h * 4); st->from = malloc((size_t)mw * h * 4);
        st->lw = mw; st->lh = h;
        if (!st->last || !st->from) { free(st->last); free(st->from); st->last = st->from = 0; }
        else { memset(st->last, 0, (size_t)mw * h * 4); st->trans_on = 0; }
    }
    st->nhits = 0;
    st->vx = mx; st->vy = y; st->vw = mw; st->vh = h;
    gfx_surface_t c = *s;
    gfx_clip(&c, mx, y, mw, h);
    gfx_fill(&c, mx, y, mw, h, ds_color(DS_C_SURFACE));

    int ent = st->trans_on ? enter_ease(st->trans_prog) : DS_Q;
    int yoff = ds_prefs.reduce_motion ? 0 : (DS_Q - ent) * (var_page == 2 ? 28 : var_page == 1 ? 0 : 10) / DS_Q;
    int dxn = ds_prefs.reduce_motion || var_page != 1 ? 0 : (DS_Q - ent) * 56 / DS_Q;           /* push: the new page slides in from the right */
    page_render(a, &c, mx + dxn, y + yoff, mw);
    st->content += 0;

    if (st->trans_on && st->from) {
        /* the new page comes in over 220 ms; the old one has left after 132 ms (an exit is shorter than an entrance) */
        int na = 256 - ent * 256 / DS_Q;                                     /* how much of the new page is still see-through */
        int ex = st->trans_prog * 220 / 132; if (ex > DS_Q) ex = DS_Q;
        int oa = 256 - enter_ease(ex) * 256 / DS_Q;                          /* how much of the old page is still there */
        uint32_t bg = ds_color(DS_C_SURFACE);
        int osh = ds_prefs.reduce_motion || var_page != 1 ? 0 : enter_ease(ex) * 28 / DS_Q;     /* push: the old page goes left a little */
        int j0 = y > s->cy0 ? y : s->cy0, j1 = y + h < s->cy1 ? y + h : s->cy1, i0 = mx > s->cx0 ? mx : s->cx0, i1 = mx + mw < s->cx1 ? mx + mw : s->cx1;
        for (int j = j0; j < j1; j++) {
            uint32_t *sp = s->px + (size_t)j * s->w;
            const uint32_t *fp = st->from + (size_t)(j - y) * mw - mx;
            for (int i = i0; i < i1; i++) {
                uint32_t n = sp[i], o = (i + osh < mx + mw) ? fp[i + osh] : bg;
                if (na) {
                    uint32_t rb = (((n & 0xFF00FF) * (256 - na) + (bg & 0xFF00FF) * na) >> 8) & 0xFF00FF, gg = (((n & 0x00FF00) * (256 - na) + (bg & 0x00FF00) * na) >> 8) & 0x00FF00;
                    n = rb | gg;
                }
                if (oa) {
                    uint32_t rb = (((n & 0xFF00FF) * (256 - oa) + (o & 0xFF00FF) * oa) >> 8) & 0xFF00FF, gg = (((n & 0x00FF00) * (256 - oa) + (o & 0x00FF00) * oa) >> 8) & 0x00FF00;
                    n = rb | gg;
                }
                sp[i] = n;
            }
        }
    }
    if (st->last) {                                                          /* what is on the screen now: where the next page change leaves from */
        int j0 = y > s->cy0 ? y : s->cy0, j1 = y + h < s->cy1 ? y + h : s->cy1, i0 = mx > s->cx0 ? mx : s->cx0, i1 = mx + mw < s->cx1 ? mx + mw : s->cx1;
        for (int j = j0; j < j1; j++) memcpy(st->last + (size_t)(j - y) * mw + (i0 - mx), s->px + (size_t)j * s->w + i0, (size_t)(i1 - i0) * 4);
    }
    ui_scrollbar(s, x + w - 13, y, h, st->content, st->scroll);

    sidebar(st, s, x, y, h);

    if (st->msg[0]) {                                                         /* a word at the bottom: Clear glass, a pill */
        int tw = gfx_text_width(&ui_font_regular, st->msg) + 40;
        if (tw > mw - 40) tw = mw - 40;
        ds_glass_t g = ds_glass_look(DS_GLASS_CLEAR);
        ds_glass_shape_t sh = ds_glass_rect(mx + (mw - tw) / 2, y + h - 56, tw, 38, 19);
        ds_glass_draw(s, &sh, &g);
        gfx_surface_t cc = *s;
        gfx_clip(&cc, mx + (mw - tw) / 2 + 16, y + h - 56, tw - 32, 38);
        gfx_text(&cc, &ui_font_regular, mx + (mw - tw) / 2 + 20, y + h - 46, st->msg, 0xFFFFFF, 255);
    }
    if (st->capture) {
        char vt[120] = "t = "; ui_num(vt + 4, st->vt); strcat(vt, " ms | page: "); strcat(vt, var_page_name[var_page]); strcat(vt, " | get: "); strcat(vt, var_get_name[var_get]);
        strcat(vt, " | sidebar: "); strcat(vt, var_side_name[var_side]); strcat(vt, " | card: "); strcat(vt, var_hero_name[var_hero]);
        gfx_text(s, &ui_font_small, x + w - 520, y + 6, vt, ds_color(DS_C_LABEL3), 255);
    }
}

/* ── input ──────────────────────────────────────────────────────────────────── */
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

static int squishy(int id) { return (id >= H_GET && id < H_GET + 100) || id == H_HERO || id == H_UPDALL || id == H_REMOVE; }

static void as_press(uiapp_t *a, int px, int py, int b)
{
    (void)b;
    as_t *st = a->st;
    if (px >= a->w - 16 && px < a->w) {
        st->dragging = 1;
        st->scroll = ui_scroll_drag(py, 0, a->h, st->content);
        a->dirty = 1;
        return;
    }
    int id = hit_at(st, px + st->ox, py + st->oy);
    st->pressid = id;
    if (squishy(id) && !ds_prefs.reduce_motion) {
        int tx = 67600, ty = 62300;                                          /* Squish: 1.03 x 0.95 (the volume stays) */
        if (id == H_HERO && var_hero == 1) tx = ty = DS_PRESS_SCALE_Q;       /* dip */
        if (id == H_HERO && var_hero == 2) tx = ty = 66846;                  /* lift: 1.02 */
        ds_anim_to(&st->psx, tx);
        ds_anim_to(&st->psy, ty);
    }
    st->hero_press = id == H_HERO;
    st->focus = id == H_SEARCH;
    a->dirty = 1;
}

static void as_release(uiapp_t *a, int px, int py)
{
    as_t *st = a->st;
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    st->dragging = 0;
    int id = st->pressid;
    st->pressid = -1;
    ds_anim_to(&st->psx, DS_Q); ds_anim_to(&st->psy, DS_Q);
    a->dirty = 1;
    if (id < 0 || hit_at(st, px + st->ox, py + st->oy) != id) return;                          /* it counts when it is let go over what it was pressed on */
    if (id >= H_NAV && id < H_NAV + N_COUNT) {
        st->nav = id - H_NAV; st->cat = -1; st->sel = -1; st->qlen = 0; st->q[0] = 0; st->focus = 0;
        go(st);
    } else if (id == H_CLEAR) { st->qlen = 0; st->q[0] = 0; go(st); }
    else if (id == H_BACK) { st->sel = -1; shots_free(st); go(st); }
    else if (id == H_SEEALL) { st->nav = N_DEVELOP; go(st); }
    else if (id == H_UPDALL) { st->updall = 1; st->updall_last[0] = 0; }
    else if (id == H_REMOVE && st->sel >= 0 && st->sel < n) start(a, TPKG_OP_REMOVE, &apps[st->sel]);
    else if (id == H_HERO) { for (int i = 0; i < n; i++) if (!strcmp(apps[i].name, "firefox")) { st->sel = i; go(st); } }
    else if (id >= H_GET && id < H_GET + 100) { if (id - H_GET < n) act(a, &apps[id - H_GET]); }
    else if (id >= H_ROW && id < H_ROW + 100) { if (id - H_ROW < n) { st->sel = id - H_ROW; go(st); } }
    else if (id >= H_CAT && id < H_CAT + 20) { st->cat = id - H_CAT; go(st); }
}

static void as_hover(uiapp_t *a, int px, int py)
{
    as_t *st = a->st;
    int h = px < 0 ? -1 : hit_at(st, px + st->ox, py + st->oy);
    if (h != st->hover) { st->hover = h; a->dirty = 1; }
}

static void as_drag(uiapp_t *a, int px, int py)
{
    (void)px;
    as_t *st = a->st;
    if (st->dragging) { st->scroll = ui_scroll_drag(py, 0, a->h, st->content); a->dirty = 1; }
}

static void as_wheel(uiapp_t *a, int d)
{
    as_t *st = a->st;
    st->scroll = ui_scroll_clamp(st->scroll - d * 48, a->h, st->content);
    a->dirty = 1;
}

static void as_key(uiapp_t *a, int k)
{
    as_t *st = a->st;
    if (st->focus) {
        if (k == UI_KEY_ESC) { st->qlen = 0; st->q[0] = 0; st->focus = 0; go(st); }
        else if (k == '\n' || k == '\r') st->focus = 0;
        else if (k == 8 || k == UI_KEY_DEL) { if (st->qlen) { st->q[--st->qlen] = 0; st->scroll = 0; if (!st->qlen) go(st); } }
        else if (k >= 32 && k < 127 && st->qlen < 38) { if (!st->qlen) { st->sel = -1; go(st); } st->q[st->qlen++] = (char)k; st->q[st->qlen] = 0; st->scroll = 0; }
        a->dirty = 1;
        return;
    }
    if (k == 'v') var_page = (var_page + 1) % 4;
    else if (k == 'b') var_get = (var_get + 1) % 3;
    else if (k == 'x') var_side = (var_side + 1) % 3;
    else if (k == 'h') var_hero = (var_hero + 1) % 3;
    else if (k == 'g') { const tpkg_app_t *ap; int n = tpkg_gui_apps(&ap); st->fake = -1; for (int i = 0; i < n; i++) if (!ap[i].installed) { st->fake = i; st->fake_t = -400; st->fake_done = -1; break; } }
    else if (k == 'c') { st->capture ^= 1; st->vstep = 0; st->vt = 0; st->vacc = 0; }
    else if (k == 'n' && st->capture) { st->vacc += 1000; st->vstep = st->vacc / 60; st->vacc %= 60; }
    else if (k == UI_KEY_ESC && st->sel >= 0) { st->sel = -1; shots_free(st); go(st); }
    else if (k == UI_KEY_DOWN) as_wheel(a, -1);
    else if (k == UI_KEY_UP) as_wheel(a, 1);
    a->dirty = 1;
}

static int as_tick(uiapp_t *a)
{
    as_t *st = a->st;
    int redraw = 0;
    const tpkg_job_t *j = tpkg_gui_job();
    uint32_t now = uihost_ms();
    int dt = st->last_ms ? (int)(now - st->last_ms) : 16;
    st->last_ms = now;
    if (st->capture) { dt = st->vstep; st->vstep = 0; if (dt) { st->vt += dt; redraw = 1; } }
    if (dt > 250) dt = 250;                              /* the clock decides how far a motion has got: a slow frame skips ahead */
    if (!st->asked) { st->asked = 1; if (!busy(j)) tpkg_gui_start(TPKG_OP_REFRESH, ""); redraw = 1; }
    if (st->auth_op) {
        int r = uihost_authorized();
        if (r != 0) {
            int op = st->auth_op;
            st->auth_op = 0;
            if (r > 0) {
                if (uihost_store_start(op, st->auth_name) != 0) strcpy(st->msg, "Another job is running.");
            } else { strcpy(st->msg, "Not installed: the password was not given."); st->updall = 0; }
            redraw = 1;
        }
    }
    if (st->want[0]) {                                    /* an app's page that a link asked for: when the list has it */
        const tpkg_app_t *wa;
        int wn = tpkg_gui_apps(&wa);
        if (wn > 0) {
            for (int i = 0; i < wn; i++)
                if (!strcmp(wa[i].name, st->want)) { st->sel = i; st->nav = nav_of(&wa[i]); st->cat = -1; go(st); break; }
            st->want[0] = 0;
        }
        redraw = 1;
    }
    if (st->updall && !st->auth_op && !busy(j)) {         /* the next app that has an update (each one asks for the password: it changes the system) */
        const tpkg_app_t *ua;
        int un = tpkg_gui_apps(&ua), pick = -1;
        for (int i = 0; i < un && pick < 0; i++) if (ua[i].installed && ua[i].update) pick = i;
        if (pick < 0 || !strcmp(ua[pick].name, st->updall_last)) st->updall = 0;
        else { strcpy(st->updall_last, ua[pick].name); start(a, TPKG_OP_INSTALL, &ua[pick]); }
        redraw = 1;
    }
    if (st->shown_state != j->state) {
        st->shown_state = j->state;
        if (j->state == TPKG_FAILED && j->op != TPKG_OP_REFRESH && j->what[0]) strcpy(st->msg, j->what);
        else if (j->state == TPKG_DONE && j->op != TPKG_OP_REFRESH) st->msg[0] = 0;
        redraw = 1;
    }
    if (st->gen != tpkg_gui_gen()) { st->gen = tpkg_gui_gen(); redraw = 1; }
    if (busy(j)) redraw = 1;
    if (shots_poll(st)) redraw = 1;
    for (int i = 0; i < TPKG_GUI_SHOTS; i++) if (st->sstate[i] == 1) redraw = 1;

    if (!dt) return redraw;
    if (st->fake >= 0) {                                  /* a pretend install: wait 0.4 s, press 0.15 s, work 1.2 s, then say Open for 0.9 s */
        st->fake_t += dt;
        if (st->fake_t >= 0 && st->fake_t < 150 && st->pressid != H_GET + st->fake) {
            st->pressid = H_GET + st->fake;
            ds_anim_to(&st->psx, 67600); ds_anim_to(&st->psy, 62300);
        } else if (st->fake_t >= 150 && st->pressid == H_GET + st->fake) {
            st->pressid = -1; ds_anim_to(&st->psx, DS_Q); ds_anim_to(&st->psy, DS_Q);
        }
        if (st->fake_t >= 1350) { st->fake_done = st->fake; st->fake_done_t = 0; st->fake = -1; st->fake_t = 0; }
        redraw = 1;
    }
    if (st->fake_done >= 0) { st->fake_done_t += dt; if (st->fake_done_t >= 900) st->fake_done = -1; redraw = 1; }
    /* motion */
    const tpkg_app_t *apps;
    int n = tpkg_gui_apps(&apps);
    ds_spring_cfg_t snappy = ds_spring_preset(DS_SPRING_SNAPPY), bouncy = ds_spring_preset(DS_SPRING_BOUNCY);
    int pill_target = (st->qlen ? -60 : (st->nav * NAV_H + NAV_Y0)) * DS_Q;
    ds_anim_to(&st->pill, pill_target);
    ds_anim_to(&st->pillb, pill_target + 32 * DS_Q);
    if (ds_prefs.reduce_motion || var_side == 2) { ds_anim_set(&st->pill, pill_target); ds_anim_set(&st->pillb, pill_target + 32 * DS_Q); }
    else if (var_side == 1) {                                                /* stretch: the edge that leads is fast, the one behind is slow */
        ds_spring_cfg_t slow = ds_spring_preset(DS_SPRING_SMOOTH);
        int down = pill_target > st->pill.x;
        ds_anim_step(&st->pill, down ? slow : snappy, dt);
        ds_anim_step(&st->pillb, down ? snappy : slow, dt);
    } else { ds_anim_step(&st->pill, snappy, dt); ds_anim_step(&st->pillb, snappy, dt); }
    if (!ds_anim_done(&st->pill) || !ds_anim_done(&st->pillb)) redraw = 1;
    for (int i = 0; i < n && i < TPKG_GUI_MAX; i++) {
        int on = working_on(j, &apps[i]) || (st->auth_op && !strcmp(st->auth_name, apps[i].name)) || (st->fake == i && st->fake_t >= 150);
        ds_anim_to(&st->ring[i], on ? DS_Q : 0);
        if (ds_prefs.reduce_motion) ds_anim_set(&st->ring[i], on ? DS_Q : 0); else ds_anim_step(&st->ring[i], bouncy, dt);
        if (!ds_anim_done(&st->ring[i])) redraw = 1;
    }
    if (ds_prefs.reduce_motion) { ds_anim_set(&st->psx, st->psx.target); ds_anim_set(&st->psy, st->psy.target); }
    else { ds_anim_step(&st->psx, bouncy, dt); ds_anim_step(&st->psy, bouncy, dt); }
    if (!ds_anim_done(&st->psx) || !ds_anim_done(&st->psy)) redraw = 1;
    else st->hero_press = 0;
    if (st->trans_on) {
        st->trans_prog += dt * DS_Q / (ds_prefs.reduce_motion ? 120 : ds_duration(DS_DUR_BASE, 0));
        if (st->trans_prog >= DS_Q) { st->trans_prog = DS_Q; st->trans_on = 0; }
        redraw = 1;
    }
    return redraw;
}

static void as_init(uiapp_t *a, const char *arg)
{
    as_t *st = a->st;
    if (arg) { strncpy(st->want, arg, sizeof(st->want) - 1); st->want[sizeof(st->want) - 1] = 0; }
    st->sel = -1; st->cat = -1;
    st->hover = -1; st->pressid = -1;
    st->shown_state = tpkg_gui_job()->state;
    ds_anim_set(&st->pill, NAV_Y0 * DS_Q); ds_anim_set(&st->pillb, (NAV_Y0 + 32) * DS_Q);
    st->fake = -1; st->fake_done = -1;
    ds_anim_set(&st->psx, DS_Q); ds_anim_set(&st->psy, DS_Q);
    for (int i = 0; i < TPKG_GUI_MAX; i++) ds_anim_set(&st->ring[i], 0);
}

static void as_show(uiapp_t *a, const char *arg)
{
    as_t *st = a->st;
    if (!arg) return;
    strncpy(st->want, arg, sizeof(st->want) - 1);
    st->want[sizeof(st->want) - 1] = 0;
    st->qlen = 0; st->q[0] = 0; st->focus = 0;
    a->dirty = 1;
}

static void as_close(uiapp_t *a)
{
    as_t *st = a->st;
    shots_free(st);
    free(st->last); free(st->from); free(st->hero);
    st->last = st->from = st->hero = 0;
}

const uiapp_class_t app_appstore = {
    "appstore", "App Store", "appstore", 1000, 560, 1, sizeof(as_t),
    as_init, as_draw, as_press, as_drag, as_release, as_key, as_wheel, as_tick, as_close,
    0, 0, 0,
    as_hover,
    0,
    as_show,
};
