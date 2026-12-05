#include "ds_demo.h"
#include "ds_glass.h"
#include "string.h"

static int lerp(int a, int b, int f) { return a + (int)((int64_t)(b - a) * f / DS_Q); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int out(int ms, int dur) { return ds_bezier_at(ds_easing(DS_EASE_OUT), clampi(ms, 0, dur) * DS_Q / dur); }

/* ── page change ────────────────────────────────────────────────────────────── */
static void page(gfx_surface_t *s, int which, int x, int y, int w, int h, int alpha, int dx, int dy)
{
    if (alpha <= 0) return;
    uint32_t col = which ? ds_color(DS_C_SUCCESS) : ds_color(DS_C_ACCENT);
    int px = x + 8 + dx, py = y + 8 + dy, pw = w - 16, ph = h - 16;
    gfx_rrect(s, px, py, pw, ph, 8, col, 60 * alpha / 255);
    gfx_rrect(s, px + 10, py + 12, pw * (which ? 40 : 55) / 100, 7, 3, ds_color(DS_C_LABEL), 230 * alpha / 255);
    for (int i = 0; i < 3; i++) gfx_rrect(s, px + 10, py + 28 + i * 12, pw - 20 - i * pw / 6, 5, 2, ds_color(DS_C_LABEL2), 150 * alpha / 255);
    gfx_rrect(s, px + 10, py + ph - 24, pw / 3, 14, 7, col, 230 * alpha / 255);
}

static void demo_page(gfx_surface_t *s, int v, int x, int y, int w, int h, int t)
{
    int t0 = t >= 1600 ? 1600 : 600;
    int from = t >= 1600 ? 1 : 0, to = 1 - from;
    int d = t - t0;
    if (d < 0) { page(s, 0, x, y, w, h, 255, 0, 0); return; }
    if (v == 3) { page(s, d >= 0 ? to : from, x, y, w, h, 255, 0, 0); return; }
    int ent = out(d, 220);                                           /* the new page: 220 ms, ease-out */
    int ex = out(d * 220 / 132, 220);                                /* the old one has gone after 132 ms: an exit is shorter */
    int dxn = 0, dyn = 0, dxo = 0;
    if (v == 0) dyn = (DS_Q - ent) * (h / 24) / DS_Q;
    if (v == 1) { dxn = (DS_Q - ent) * (w / 5) / DS_Q; dxo = -ex * (w / 11) / DS_Q; }
    if (v == 2) dyn = (DS_Q - ent) * (h / 6) / DS_Q;
    page(s, from, x, y, w, h, 255 * (DS_Q - ex) / DS_Q, dxo, 0);
    page(s, to, x, y, w, h, 255 * ent / DS_Q, dxn, dyn);
}

/* ── selection ──────────────────────────────────────────────────────────────── */
static void demo_select(gfx_surface_t *s, int v, int x, int y, int w, int h, int t)
{
    int rows = 4, rh = (h - 16) / rows, ph = rh - 4, x0 = x + 10, bw = w - 20;
    gfx_rrect(s, x + 4, y + 4, w - 8, h - 8, 10, ds_color(DS_C_FILL), ds_color_alpha(DS_C_FILL));
    int ra = 0, rb = 2, t0 = 600;
    if (t >= 1700) { ra = 2; rb = 0; t0 = 1700; }
    if (t < 600) { ra = rb = 0; }
    int ya = y + 8 + ra * rh, yb = y + 8 + rb * rh, d = t - t0, top, bot;
    if (v == 2 || d < 0) { top = d < 0 ? ya : yb; bot = top + ph; }
    else if (v == 0) { top = lerp(ya, yb, ds_spring_at(DS_SPRING_SNAPPY, d)); bot = top + ph; }
    else {                                                              /* stretch: the edge that leads is fast, the other follows */
        int down = yb > ya;
        top = lerp(ya, yb, ds_spring_at(down ? DS_SPRING_SMOOTH : DS_SPRING_SNAPPY, d));
        bot = lerp(ya + ph, yb + ph, ds_spring_at(down ? DS_SPRING_SNAPPY : DS_SPRING_SMOOTH, d));
    }
    if (bot - top < 8) bot = top + 8;
    gfx_rrect(s, x0 - 4, top, bw + 8, bot - top, 7, ds_color(DS_C_ACCENT), 255);
    for (int i = 0; i < rows; i++) {
        int cy = y + 8 + i * rh + ph / 2;
        gfx_circle(s, x0 + 8, cy, 4, 0xFFFFFF, 220);
        gfx_rrect(s, x0 + 22, cy - 3, bw * (i == 0 ? 45 : i == 1 ? 55 : i == 2 ? 40 : 50) / 100, 6, 3, 0xFFFFFF, 220);
    }
}

/* ── card press ─────────────────────────────────────────────────────────────── */
static void demo_card(gfx_surface_t *s, int v, int x, int y, int w, int h, int t)
{
    int tx = DS_Q, ty = DS_Q;                                         /* what it is pressed towards */
    ds_spring_t sp = v == 0 ? DS_SPRING_BOUNCY : v == 1 ? DS_SPRING_SNAPPY : DS_SPRING_BOUNCY;
    if (v == 0) { tx = 68800; ty = 61600; }                           /* squish: a little wider, shorter (shown larger than it is) */
    if (v == 1) tx = ty = 61600;                                      /* dip */
    if (v == 2) tx = ty = 69500;                                      /* lift */
    int f = 0;
    if (t >= 600 && t < 1500) f = ds_spring_at(sp, t - 600);
    else if (t >= 1500) f = DS_Q - ds_spring_at(sp, t - 1500);
    int sx = lerp(DS_Q, tx, f), sy = lerp(DS_Q, ty, f);
    int cw0 = w * 62 / 100, ch0 = h * 62 / 100;
    int cw = cw0 * sx / DS_Q, ch = ch0 * sy / DS_Q;
    int cx = x + (w - cw) / 2, cy = y + (h - ch) / 2;
    if (v == 2 && f > 0) {                                            /* lift: the shadow grows with it */
        gfx_rrect(s, cx + 3, cy + 6 + 4 * f / DS_Q, cw, ch, 14, 0x000000, 20 + 50 * f / DS_Q);
        gfx_rrect(s, cx + 1, cy + 3, cw, ch, 14, 0x000000, 20 + 30 * f / DS_Q);
    }
    gfx_rrect(s, cx, cy, cw, ch, 14, ds_color(DS_C_ACCENT), 255);
    gfx_circle(s, cx + cw - 14, cy + 12, ch / 3, 0xFFFFFF, 40);
    gfx_rrect(s, cx + 10, cy + 12, cw * 36 / 100, 7, 3, 0xFFFFFF, 240);
    gfx_rrect(s, cx + 10, cy + 25, cw * 55 / 100, 5, 2, 0xFFFFFF, 170);
    gfx_rrect(s, cx + 8, cy + ch - 24, cw - 16, 16, 8, 0xFFFFFF, 60);
}

/* ── the Get button ─────────────────────────────────────────────────────────── */
static void demo_get(gfx_surface_t *s, int v, int x, int y, int w, int h, int t)
{
    int bw0 = w * 52 / 100, bh = h * 26 / 100, cxm = x + w / 2, cym = y + h / 2;
    int on = t >= 700 && t < 1900;                                    /* installing: 1.2 s */
    int done = t >= 1900;
    int tt = on ? t - 700 : 0;
    int m = on ? (tt < 600 ? ds_spring_at(DS_SPRING_BOUNCY, tt) : DS_Q) : (done ? DS_Q - ds_spring_at(DS_SPRING_BOUNCY, t - 1900) : 0);
    if (m < 0) m = 0;
    int press = (t >= 450 && t < 700) ? ds_spring_at(DS_SPRING_BOUNCY, t - 450) : (t >= 700 && t < 1000) ? DS_Q - ds_spring_at(DS_SPRING_BOUNCY, t - 700) : 0;
    int bw = v == 0 ? lerp(bw0, bh, m) : bw0;
    int pw = lerp(bw, bw * 103 / 100, press > DS_Q ? DS_Q : press), ph = lerp(bh, bh * 95 / 100, press > DS_Q ? DS_Q : press);
    int bx = cxm - pw / 2, by = cym - ph / 2, r = ph / 2;
    gfx_rrect(s, bx, by, pw, ph, r, ds_color(DS_C_FILL2), ds_color_alpha(DS_C_FILL2) + 20);
    int pct = on ? tt * 100 / 1200 : done ? 100 : 0;
    if (v == 1 && m > 0 && !done) {                                   /* fill */
        gfx_surface_t c = *s;
        gfx_clip(&c, bx, by, pw * pct / 100, ph);
        gfx_rrect(&c, bx, by, pw, ph, r, ds_color(DS_C_ACCENT), 255);
    }
    const char *label = done ? "Open" : (on && v == 1) ? "Installing" : "Get";
    uint32_t lc = (v == 1 && on && pct > 50) ? 0xFFFFFF : ds_color(DS_C_ACCENT);
    int la = (v == 0) ? (m > DS_Q / 2 ? 0 : 255 - 255 * m * 2 / DS_Q) : (v == 2 && on ? 0 : 255);
    if (v == 1 && on) lc = ds_color(DS_C_LABEL);
    if (la > 0) gfx_text_center(s, &ui_font_medium, bx, by + (ph - 17) / 2, pw, label, lc, la);
    if (on && (v == 0 || v == 2)) {                                   /* the ring, or the spinner */
        int a = v == 2 ? 255 : 255 * clampi(m - DS_Q / 3, 0, DS_Q) / (DS_Q * 2 / 3);
        for (int dg = 0; dg < 360; dg += 6) {
            int px = cxm + gfx_sin(dg) * 9 / 4096, py = cym - gfx_cos(dg) * 9 / 4096;
            int lit = v == 0 ? dg < pct * 360 / 100 : ((dg - (tt / 3) % 360 + 720) % 360) < 80;
            gfx_circle(s, px, py, 1, lit ? ds_color(DS_C_ACCENT) : ds_color(DS_C_SEPARATOR), lit ? a : a / 3);
        }
        if (v == 0) gfx_rrect(s, cxm - 3, cym - 3, 6, 6, 1, ds_color(DS_C_ACCENT), a);
    }
}

void ds_demo_draw(gfx_surface_t *s, int anim, int variant, int x, int y, int w, int h, int t)
{
    t %= DS_DEMO_LOOP;
    if (t < 0) t += DS_DEMO_LOOP;
    switch (anim) {
    case DS_A_PAGE:   demo_page(s, variant, x, y, w, h, t); break;
    case DS_A_SELECT: demo_select(s, variant, x, y, w, h, t); break;
    case DS_A_CARD:   demo_card(s, variant, x, y, w, h, t); break;
    case DS_A_GET:    demo_get(s, variant, x, y, w, h, t); break;
    default: break;
    }
}

int ds_demo_poster_time(int anim)
{
    return anim == DS_A_GET ? 2500 : anim == DS_A_SELECT ? 300 : anim == DS_A_CARD ? 300 : 300;
}
