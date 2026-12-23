#include "../uiapp.h"
#include "../uihost.h"
#include "../ds.h"
#include "../ds_glass.h"
#include "../ds_demo.h"
#include "string.h"
#include "memory.h"

/* Material Lab: the glass material in four looks and the press feedback of a button in four ways, side by side, over a
 * backdrop with things to bend, and the switches that change the system's look (mode, accent, Reduce Transparency, Increase
 * Contrast, Reduce Motion, Touch). It is where the design is chosen; the frame time of the last draws is on screen. */

#define PANELS 4
#define PRESSES 4

typedef struct {
    ds_anim_t sx, sy;               /* the scale of a button, Q16 */
    int dim;                        /* 0..65536: how much darker it is pressed */
    int prog, down;                 /* the timed variant: progress 0..65536 */
    uint32_t last_ms;
} pressbtn_t;

typedef struct {
    pressbtn_t pb[PRESSES];
    ds_anim_t gap;                  /* the morph demo: distance between the two drops, Q16 of 0..1 */
    int merged;
    int light_deg;
    uint32_t last_ms;
    int ms_last, ms_max, ms_sum, ms_n;
    int period;                     /* ms between the last two draws: what the desktop really manages */
    uint32_t last_draw;
    int demo_view, demo_anim, demo_var;   /* the demo view: one animation of ds_demo, alone on a plain page (for the clean videos) */
    int capture, vstep, vacc, vt;   /* capture mode: the clock moves only when asked, 1/60 s a step, so a slow machine still records every frame */
    uint32_t *bg; int bgw, bgh;     /* the backdrop, drawn once */
} lab_t;

static const char *const look_name[PANELS] = { "Frosted", "Regular", "Clear", "Tinted" };
static const char *const look_note[PANELS] = { "blur + tint", "lens + rim + adaptive", "light blur, strong lens", "accent tint" };
static const char *const press_name[PRESSES] = { "Dip 0.97", "Deep 0.94 + dim", "Squish", "Inset (timed)" };
static const char *const mode_name[DS_MODES] = { "Light", "Dark", "Tinted", "Clear" };

/* layout (content coordinates) */
#define PAD 24
#define PANEL_W 214
#define PANEL_H 150
#define PANEL_Y 64
#define MORPH_Y 238
#define PRESS_Y 330
#define PRESS_W 196
#define PRESS_H 40
#define SW_Y 424

static int hit(int px, int py, int x, int y, int w, int h) { return px >= x && px < x + w && py >= y && py < y + h; }

static int deg_to(int dx, int dy)                       /* degrees clockwise from straight up, towards (dx, dy) */
{
    int best = 0, bd = -(1 << 30);
    for (int d = 0; d < 360; d += 3) {
        int dot = dx * gfx_sin(d) - dy * gfx_cos(d);
        if (dot > bd) { bd = dot; best = d; }
    }
    return best;
}

static void backdrop(gfx_surface_t *s, int x, int y, int w, int h)
{
    gfx_gradient_v(s, x, y, w, h, 0x2B2A7A, 0xD2506E);
    gfx_circle(s, x + 120, y + 130, 90, 0xFFC857, 255);
    gfx_circle(s, x + w - 150, y + 200, 120, 0x28D7B4, 255);
    gfx_circle(s, x + w / 2, y + 40, 70, 0xFFFFFF, 255);
    gfx_circle(s, x + 340, y + 330, 100, 0x1E90FF, 255);
    for (int i = 0; i < 14; i++)
        gfx_capsule(s, x + i * 80 - 40, y + h, x + i * 80 + 160, y + 20, 10, i % 2 ? 0x101018 : 0xF4F4F8, 255);
    gfx_text(s, &ui_font_huge, x + 40, y + 70, "tOS Liquid", 0xFFFFFF, 255);
    gfx_text(s, &ui_font_huge, x + 40, y + 340, "The quick brown fox 0123456789", 0x101018, 255);
}

static void checkbox(gfx_surface_t *s, int x, int y, const char *label, int on)
{
    int r = ds_radius(DS_R_SMALL, 16, 16);
    gfx_rrect(s, x, y, 16, 16, r, on ? ds_color(DS_C_ACCENT) : ds_color(DS_C_FILL2), on ? 255 : ds_color_alpha(DS_C_FILL2));
    if (on) { gfx_capsule(s, x + 4, y + 8, x + 7, y + 11, 6, ds_color(DS_C_ON_ACCENT), 255); gfx_capsule(s, x + 7, y + 11, x + 12, y + 5, 6, ds_color(DS_C_ON_ACCENT), 255); }
    gfx_text(s, &ui_font_small, x + 24, y, label, 0xFFFFFF, 255);
}

static void press_draw(gfx_surface_t *s, lab_t *L, int i, int x, int y)
{
    pressbtn_t *b = &L->pb[i];
    int w = PRESS_W * b->sx.x / DS_Q, h = PRESS_H * b->sy.x / DS_Q;
    int bx = x + (PRESS_W - w) / 2, by = y + (PRESS_H - h) / 2;
    int r = ds_radius(DS_R_CAPSULE, w, h);
    int dim = i == 3 ? ds_bezier_at(ds_easing(DS_EASE_OUT), b->prog) : b->dim;
    uint32_t face = ds_color(DS_C_ACCENT);
    uint32_t shade = gfx_mix(face, 0x000000, dim * (i == 1 ? 90 : i == 3 ? 110 : 40) / DS_Q);
    gfx_rrect(s, bx, by, w, h, r, shade, 255);
    if (i == 3) gfx_rrect_outline(s, bx, by, w, h, r, 0x000000, dim * 60 / DS_Q);     /* inset: the edge darkens, nothing moves */
    else gfx_rrect_outline(s, bx, by, w, h, r, 0xFFFFFF, 60 - dim * 40 / DS_Q);
    gfx_text_center(s, &ui_font_medium, bx, by + (h - 16) / 2, w, press_name[i], ds_color(DS_C_ON_ACCENT), 255);
}

static void lab_draw(uiapp_t *a, gfx_surface_t *s, int x, int y, int w, int h)
{
    lab_t *L = a->st;
    if (L->demo_view) {                                  /* a clean picture: the demo alone, 640 x 400, 160 px in and 60 down; no text */
        ds_prefs.mode = ui_theme.dark ? DS_DARK : DS_LIGHT;
        gfx_fill(s, x, y, w, h, ds_color(DS_C_SURFACE));
        gfx_surface_t c = *s;
        gfx_clip(&c, x + 160, y + 60, 640, 400);
        gfx_fill(&c, x + 160, y + 60, 640, 400, ds_color(DS_C_SURFACE));
        ds_demo_draw(&c, L->demo_anim, L->demo_var, x + 160, y + 60, 640, 400, L->capture ? L->vt : (int)(uihost_ms() % DS_DEMO_LOOP));
        return;
    }
    uint32_t t0 = uihost_ms();
    L->period = L->last_draw ? (int)(t0 - L->last_draw) : 0;
    L->last_draw = t0;
    if (!L->bg || L->bgw != w || L->bgh != h) {          /* the backdrop is drawn once into a picture and copied: its thick lines and big type are slow */
        free(L->bg);
        L->bg = malloc((size_t)w * h * 4); L->bgw = w; L->bgh = h;
        if (L->bg) { gfx_surface_t bs; gfx_surface_init(&bs, L->bg, w, h); backdrop(&bs, 0, 0, w, h); }
    }
    if (L->bg) { for (int j = 0; j < h; j++) memcpy(s->px + (size_t)(y + j) * s->w + x, L->bg + (size_t)j * w, (size_t)w * 4); }
    else backdrop(s, x, y, w, h);

    for (int i = 0; i < PANELS; i++) {
        int px = x + PAD + i * (PANEL_W + 14), py = y + PANEL_Y;
        ds_glass_t g = ds_glass_look((ds_glass_look_t)i);
        g.light_deg = L->light_deg;
        ds_glass_shape_t sh = ds_glass_rect(px, py, PANEL_W, PANEL_H, ds_radius(DS_R_WINDOW, PANEL_W, PANEL_H));
        ds_glass_draw(s, &sh, &g);
        int ip = DS_SP(4);
        /* clear glass darkens the bright parts of what is under it (dim), so its labels are always light; the other looks use the token */
        int f1 = i == DS_GLASS_CLEAR && 1;
        int f2 = i == DS_GLASS_CLEAR && 1;
        int f3 = i == DS_GLASS_CLEAR && 1;
        gfx_text(s, &ui_font_medium, px + ip, py + ip, look_name[i], f1 ? 0xFFFFFF : ds_color(DS_C_LABEL), 255);
        gfx_text(s, &ui_font_small, px + ip, py + ip + 24, look_note[i], f2 ? 0xE6E6EE : ds_color(DS_C_LABEL2), f2 ? 220 : ds_color_alpha(DS_C_LABEL2));
        gfx_text(s, &ui_font_regular, px + ip, py + ip + 56, "Sample 1,284", f3 ? 0xFFFFFF : ds_color(DS_C_LABEL), 255);
        int pill_w = PANEL_W - 2 * ip, pill_h = 28;
        gfx_rrect(s, px + ip, py + PANEL_H - ip - pill_h, pill_w, pill_h, ds_radius(DS_R_CAPSULE, pill_w, pill_h), ds_color(DS_C_FILL2), ds_color_alpha(DS_C_FILL2));
        gfx_text_center(s, &ui_font_small, px + ip, py + PANEL_H - ip - pill_h + 7, pill_w, "Label", i == DS_GLASS_CLEAR ? 0xFFFFFF : ds_color(DS_C_LABEL), 255);
    }

    /* glass morphing: two drops that join and split */
    {
        int gapx = L->gap.x * 150 / DS_Q;                                   /* centre distance 70 .. 220 */
        int cx = x + w / 2, dw = 150, dh = 56, d = 70 + gapx;
        ds_glass_t g = ds_glass_look(DS_GLASS_REGULAR);
        g.light_deg = L->light_deg;
        g.elevation = DS_E_FLAT;
        ds_rrect_t A = { cx - d - dw / 2, y + MORPH_Y, dw, dh, dh / 2 }, B = { cx + d - dw / 2, y + MORPH_Y, dw, dh, dh / 2 };
        ds_glass_shape_t sh = ds_glass_pair(A, B, 40);
        ds_glass_draw(s, &sh, &g);
        gfx_text_center(s, &ui_font_medium, A.x, A.y + 18, dw, "Back", ds_color(DS_C_LABEL), 255);
        gfx_text_center(s, &ui_font_medium, B.x, B.y + 18, dw, "Forward", ds_color(DS_C_LABEL), 255);
        gfx_text(s, &ui_font_small, x + PAD, y + MORPH_Y + 20, L->merged ? "click: split" : "click: merge", 0xFFFFFF, 255);
    }

    /* press feedback */
    for (int i = 0; i < PRESSES; i++) press_draw(s, L, i, x + PAD + i * (PRESS_W + 14), y + PRESS_Y);
    gfx_text(s, &ui_font_small, x + PAD, y + PRESS_Y - 18, "press and hold the buttons", 0xFFFFFF, 255);

    /* switches */
    int sy = y + SW_Y;
    for (int i = 0; i < DS_MODES; i++) {
        int bx = x + PAD + i * 96;
        int on = ds_prefs.mode == (ds_mode_t)i;
        gfx_rrect(s, bx, sy, 88, 28, 14, on ? ds_color(DS_C_ACCENT) : 0x000000, on ? 255 : 90);
        gfx_text_center(s, &ui_font_small, bx, sy + 7, 88, mode_name[i], 0xFFFFFF, 255);
    }
    for (int i = 0; i < ds_accent_count(); i++) {
        int bx = x + PAD + 400 + i * 28;
        int save = ds_prefs.accent; ds_prefs.accent = i;
        uint32_t c = ds_color(DS_C_ACCENT);
        ds_prefs.accent = save;
        gfx_circle(s, bx + 10, sy + 14, 10, c, 255);
        if (ds_prefs.accent == i) gfx_rrect_outline(s, bx - 1, sy + 3, 22, 22, 11, 0xFFFFFF, 255);
    }
    checkbox(s, x + PAD, sy + 46, "Reduce Transparency", ds_prefs.reduce_transparency);
    checkbox(s, x + PAD + 200, sy + 46, "Increase Contrast", ds_prefs.increase_contrast);
    checkbox(s, x + PAD + 400, sy + 46, "Reduce Motion", ds_prefs.reduce_motion);
    checkbox(s, x + PAD + 580, sy + 46, "Touch", ds_prefs.touch);

    /* frame time of the last draws */
    uint32_t dt = uihost_ms() - t0;
    L->ms_last = (int)dt; if ((int)dt > L->ms_max) L->ms_max = (int)dt;
    L->ms_sum += (int)dt; L->ms_n++;
    if (L->ms_n > 60) { L->ms_sum = (int)dt; L->ms_n = 1; L->ms_max = (int)dt; }
    char buf[64] = "draw ";
    ui_num(buf + 5, L->ms_last); strcat(buf, " ms (avg "); ui_num(buf + strlen(buf), L->ms_sum / L->ms_n); strcat(buf, ", max "); ui_num(buf + strlen(buf), L->ms_max); strcat(buf, ") every "); ui_num(buf + strlen(buf), L->period); strcat(buf, " ms");
    gfx_text(s, &ui_font_small, x + w - 330, y + 12, buf, 0xFFFFFF, 255);
    if (L->capture) {                                                       /* capture mode: say what time the picture is */
        char vt[40] = "t = "; ui_num(vt + 4, L->vt); strcat(vt, " ms (virtual, 60 fps steps)");
        gfx_text(s, &ui_font_small, x + w - 330, y + 30, vt, 0xFFFFFF, 255);
    }
}

static void press_set(lab_t *L, int i, int down)
{
    pressbtn_t *b = &L->pb[i];
    b->down = down;
    int still = ds_prefs.reduce_motion;                 /* Reduce Motion: the state changes, nothing travels */
    int tx = DS_Q, ty = DS_Q;
    if (down && !still) {
        if (i == 0) tx = ty = DS_PRESS_SCALE_Q;
        else if (i == 1) tx = ty = 61600;               /* 0.94 */
        else if (i == 2) { tx = 67600; ty = 62300; }    /* 1.03 x 0.95: the volume stays */
    }
    ds_anim_to(&b->sx, tx); ds_anim_to(&b->sy, ty);
}

static void lab_press(uiapp_t *a, int x, int y, int button)
{
    lab_t *L = a->st;
    (void)button;
    for (int i = 0; i < PRESSES; i++)
        if (hit(x, y, PAD + i * (PRESS_W + 14), PRESS_Y, PRESS_W, PRESS_H)) press_set(L, i, 1);
    for (int i = 0; i < DS_MODES; i++) if (hit(x, y, PAD + i * 96, SW_Y, 88, 28)) ds_prefs.mode = (ds_mode_t)i;
    for (int i = 0; i < ds_accent_count(); i++) if (hit(x, y, PAD + 400 + i * 28, SW_Y, 22, 28)) ds_prefs.accent = i;
    if (hit(x, y, PAD, SW_Y + 46, 190, 18)) ds_prefs.reduce_transparency ^= 1;
    if (hit(x, y, PAD + 200, SW_Y + 46, 190, 18)) ds_prefs.increase_contrast ^= 1;
    if (hit(x, y, PAD + 400, SW_Y + 46, 170, 18)) ds_prefs.reduce_motion ^= 1;
    if (hit(x, y, PAD + 580, SW_Y + 46, 100, 18)) ds_prefs.touch ^= 1;
    if (hit(x, y, PAD, MORPH_Y - 6, a->w - 2 * PAD, 70)) { L->merged ^= 1; ds_anim_to(&L->gap, L->merged ? 0 : DS_Q); if (ds_prefs.reduce_motion) ds_anim_set(&L->gap, L->merged ? 0 : DS_Q); }
    a->dirty = 1;
}

static void lab_release(uiapp_t *a, int x, int y)
{
    lab_t *L = a->st;
    (void)x; (void)y;
    for (int i = 0; i < PRESSES; i++) if (L->pb[i].down) press_set(L, i, 0);
    a->dirty = 1;
}

static void lab_hover(uiapp_t *a, int x, int y)
{
    lab_t *L = a->st;
    if (x < 0) return;
    L->light_deg = deg_to(x - a->w / 2, y - a->h / 3);          /* the light follows the pointer */
    a->dirty = 1;
}

static int lab_tick(uiapp_t *a)
{
    lab_t *L = a->st;
    uint32_t now = uihost_ms();
    int dt = L->last_ms ? (int)(now - L->last_ms) : 16;
    L->last_ms = now;
    if (L->capture) { dt = L->vstep; L->vstep = 0; if (!dt) return 0; L->vt += dt; }
    if (dt > 250) dt = 250;                              /* the clock decides how far an animation has got: a slow frame skips ahead, it does not slow the motion */
    int busy = 0;
    for (int i = 0; i < PRESSES; i++) {
        pressbtn_t *b = &L->pb[i];
        ds_spring_cfg_t c = ds_spring_preset(i == 2 ? DS_SPRING_BOUNCY : DS_SPRING_SNAPPY);
        if (ds_prefs.reduce_motion) { ds_anim_set(&b->sx, b->sx.target); ds_anim_set(&b->sy, b->sy.target); }
        else { ds_anim_step(&b->sx, c, dt); ds_anim_step(&b->sy, c, dt); }
        if (!ds_anim_done(&b->sx) || !ds_anim_done(&b->sy)) busy = 1;
        {                                                       /* the dim: timed, 90 ms in and 60 ms out (the inset variant shapes it with ease-out) */
            int target = b->down ? DS_Q : 0;
            int step = dt * DS_Q / (b->down ? 90 : 60);
            if (b->prog < target) { b->prog += step; if (b->prog > target) b->prog = target; }
            else if (b->prog > target) { b->prog -= step; if (b->prog < target) b->prog = target; }
            if (b->prog != target) busy = 1;
            b->dim = b->prog;
        }
    }
    ds_spring_cfg_t gc = ds_spring_preset(DS_SPRING_SMOOTH);
    ds_anim_step(&L->gap, gc, dt);
    if (!ds_anim_done(&L->gap)) busy = 1;
    return busy;
}

/* c: capture mode on/off; n: one step of 1/60 s (the steps are 17, 17, 16 ms: 50 ms every three) */
static void lab_key(uiapp_t *a, int k)
{
    lab_t *L = a->st;
    if (k == 'd') { L->demo_view ^= 1; L->vt = 0; L->vacc = 0; }
    else if (k == 'a' && L->demo_view) { L->demo_anim = (L->demo_anim + 1) % DS_ANIMS; L->demo_var = 0; L->vt = 0; L->vacc = 0; }
    else if (k == 'v' && L->demo_view) { L->demo_var = (L->demo_var + 1) % ds_anim_defs[L->demo_anim].n; L->vt = 0; L->vacc = 0; }
    else if (k == 'c') { L->capture ^= 1; L->vstep = 0; L->vt = 0; L->vacc = 0; }
    else if (k == 'n' && L->capture) { L->vacc += 1000; L->vstep = L->vacc / 60; L->vacc %= 60; }
    a->dirty = 1;
}

static void lab_close(uiapp_t *a) { lab_t *L = a->st; free(L->bg); L->bg = 0; }

static void lab_init(uiapp_t *a, const char *arg)
{
    lab_t *L = a->st;
    (void)arg;
    for (int i = 0; i < PRESSES; i++) { ds_anim_set(&L->pb[i].sx, DS_Q); ds_anim_set(&L->pb[i].sy, DS_Q); }
    ds_anim_set(&L->gap, DS_Q);
    L->light_deg = -35;
}

const uiapp_class_t app_matlab = {
    "matlab", "Material Lab", "paint", 960, 520, 1, sizeof(lab_t),
    lab_init, lab_draw, lab_press, 0, lab_release, lab_key, 0, lab_tick, lab_close,
    0, 0, 0,
    lab_hover,
    0, 0, 0,
};
