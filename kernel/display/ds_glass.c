#include "ds_glass.h"
#include "ds.h"
#include "memory.h"
#include "string.h"
#include "tsc.h"

/* ── scratch ────────────────────────────────────────────────────────────────── */
static uint32_t *buf_a, *buf_t;                      /* blur work space */
static size_t buf_cap;

static int scratch(size_t n)
{
    if (n <= buf_cap) return 1;
    free(buf_a); free(buf_t);
    buf_cap = 0;
    buf_a = malloc(n * 4); buf_t = malloc(n * 4);
    if (!buf_a || !buf_t) { free(buf_a); free(buf_t); buf_a = buf_t = 0; return 0; }
    buf_cap = n;
    return 1;
}

/* blurred backdrops kept between draws, one per place the glass is drawn */
#define SLOTS 24
typedef struct { uint32_t *px; size_t cap; int sx0, sy0, sw, sh, blur, sat, dim, opaque, ds, bw, bh; uint32_t fill, hash;
    int rvalid; uint32_t rsig; size_t rcap; uint32_t *rcol; uint8_t *rcov; } glass_slot_t;   /* rcol, rcov: the finished glass (colour and cover of each pixel), kept while nothing it depends on changes */
static glass_slot_t slots[SLOTS];
static int slot_next;
static int last_lum = 128;
uint64_t ds_glass_cycles, ds_glass_blur_cycles;
int ds_glass_last_luminance(void) { return last_lum; }

int ds_glass_surface_luminance(const gfx_surface_t *s, int x, int y, int w, int h)
{
    int sum = 0, n = 0;
    for (int j = y; j < y + h; j += 3)
        for (int i = x; i < x + w; i += 3) {
            if (i < 0 || j < 0 || i >= s->w || j >= s->h) continue;
            uint32_t c = s->px[(size_t)j * s->w + i];
            sum += ((c >> 16 & 255) * 77 + (c >> 8 & 255) * 150 + (c & 255) * 29) >> 8; n++;
        }
    return n ? sum / n : 128;
}

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int iabs(int a) { return a < 0 ? -a : a; }
static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, b = 1ULL << 62;
    while (b > v) b >>= 2;
    while (b) {
        if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1;
        b >>= 2;
    }
    return (uint32_t)r;
}

/* ── blur: box passes with a running sum ────────────────────────────────────── */
static void blur_h(const uint32_t *src, uint32_t *dst, int w, int h, int r)
{
    if (r <= 0) { memcpy(dst, src, (size_t)w * h * 4); return; }
    int win = 2 * r + 1, inv = 65536 / win;
    for (int y = 0; y < h; y++) {
        const uint32_t *row = src + (size_t)y * w;
        uint32_t *out = dst + (size_t)y * w;
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) { uint32_t c = row[clamp(i, 0, w - 1)]; sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255; }
        for (int x = 0; x < w; x++) {
            out[x] = ((uint32_t)((sr * inv) >> 16) << 16) | ((uint32_t)((sg * inv) >> 16) << 8) | (uint32_t)((sb * inv) >> 16);
            uint32_t a = row[clamp(x + r + 1, 0, w - 1)], b = row[clamp(x - r, 0, w - 1)];
            sr += ((a >> 16) & 255) - ((b >> 16) & 255);
            sg += ((a >> 8) & 255) - ((b >> 8) & 255);
            sb += (a & 255) - (b & 255);
        }
    }
}

static void blur_v(const uint32_t *src, uint32_t *dst, int w, int h, int r)
{
    if (r <= 0) { memcpy(dst, src, (size_t)w * h * 4); return; }
    int win = 2 * r + 1, inv = 65536 / win;
    for (int x = 0; x < w; x++) {
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) { uint32_t c = src[(size_t)clamp(i, 0, h - 1) * w + x]; sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255; }
        for (int y = 0; y < h; y++) {
            dst[(size_t)y * w + x] = ((uint32_t)((sr * inv) >> 16) << 16) | ((uint32_t)((sg * inv) >> 16) << 8) | (uint32_t)((sb * inv) >> 16);
            uint32_t a = src[(size_t)clamp(y + r + 1, 0, h - 1) * w + x], b = src[(size_t)clamp(y - r, 0, h - 1) * w + x];
            sr += ((a >> 16) & 255) - ((b >> 16) & 255);
            sg += ((a >> 8) & 255) - ((b >> 8) & 255);
            sb += (a & 255) - (b & 255);
        }
    }
}

/* ── the shape: a signed distance field, in 1/16 px ─────────────────────────── */
typedef struct { int n, cx[2], cy[2], hx[2], hy[2], r[2], k; } sdf_t;

static int sdf_one(const sdf_t *f, int i, int px, int py)
{
    int qx = iabs(px - f->cx[i]) - (f->hx[i] - f->r[i]);
    int qy = iabs(py - f->cy[i]) - (f->hy[i] - f->r[i]);
    int ox = imax(qx, 0), oy = imax(qy, 0);
    int out = (ox || oy) ? (int)isqrt64((uint64_t)((int64_t)ox * ox + (int64_t)oy * oy)) : 0;
    return out + imin(imax(qx, qy), 0) - f->r[i];
}

static int sdf_at(const sdf_t *f, int px, int py)
{
    int a = sdf_one(f, 0, px, py);
    if (f->n == 1) return a;
    int b = sdf_one(f, 1, px, py);
    if (f->k <= 0) return imin(a, b);
    int h = imax(f->k - iabs(a - b), 0);                       /* polynomial smooth minimum: the two shapes pull into each other */
    return imin(a, b) - (int)((int64_t)h * h / (4 * f->k));
}

/* ── colour ─────────────────────────────────────────────────────────────────── */
static uint32_t mix(uint32_t a, uint32_t b, int t)             /* t: 0 = a, 255 = b */
{
    int ia = 255 - t;
    return ((((a >> 16 & 255) * ia + (b >> 16 & 255) * t) / 255) << 16) | ((((a >> 8 & 255) * ia + (b >> 8 & 255) * t) / 255) << 8) |
           (((a & 255) * ia + (b & 255) * t) / 255);
}

static uint32_t saturate(uint32_t c, int sat)
{
    int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    int l = (r * 77 + g * 150 + b * 29) >> 8;
    r = clamp(l + (((r - l) * sat) >> 8), 0, 255);
    g = clamp(l + (((g - l) * sat) >> 8), 0, 255);
    b = clamp(l + (((b - l) * sat) >> 8), 0, 255);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* bilinear sample of the blurred copy at a position in 1/16 px, relative to the copy's origin */
static uint32_t sample(const uint32_t *p, int w, int h, int xq, int yq)
{
    int fx = xq - 8, fy = yq - 8;
    int x0 = fx >> 4, y0 = fy >> 4, wx = fx & 15, wy = fy & 15;
    int x1 = clamp(x0 + 1, 0, w - 1), y1 = clamp(y0 + 1, 0, h - 1);
    x0 = clamp(x0, 0, w - 1); y0 = clamp(y0, 0, h - 1);
    uint32_t c00 = p[(size_t)y0 * w + x0], c10 = p[(size_t)y0 * w + x1], c01 = p[(size_t)y1 * w + x0], c11 = p[(size_t)y1 * w + x1];
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int a = c00 >> sh & 255, b = c10 >> sh & 255, c = c01 >> sh & 255, d = c11 >> sh & 255;
        int top = a * (16 - wx) + b * wx, bot = c * (16 - wx) + d * wx;
        out |= (uint32_t)((top * (16 - wy) + bot * wy) >> 8) << sh;
    }
    return out;
}

/* ── looks ──────────────────────────────────────────────────────────────────── */
ds_glass_t ds_glass_look(ds_glass_look_t look)
{
    ds_glass_t g = { 18, 300, 0, 0, 0, 256, 60, 70, 0, 0, -35, DS_E_POPOVER, 0 };
    switch (look) {
    case DS_GLASS_FROSTED:                                              /* the plain frosted pane: blur, tint, a faint edge */
        break;
    case DS_GLASS_REGULAR:                                              /* liquid: lensing at the rim, a specular edge, adaptive tint */
        g.blur = 14; g.sat = 420; g.lens_px = 12; g.lens_str = 190; g.dispersion = 24; g.tint_scale = 256; g.adapt = 110; g.rim = 210; g.glow = 70;
        break;
    case DS_GLASS_CLEAR:                                                /* clear: hardly blurred, almost no tint, the bend does the work */
        g.blur = 4; g.sat = 360; g.lens_px = 16; g.lens_str = 256; g.dispersion = 40; g.tint_scale = 70; g.adapt = 40; g.rim = 230; g.glow = 90; g.dim = 150;
        break;
    case DS_GLASS_TINTED:                                               /* tinted: liquid, with the accent in it */
        g.blur = 14; g.sat = 420; g.lens_px = 12; g.lens_str = 190; g.dispersion = 24; g.tint_scale = 256; g.adapt = 40; g.rim = 210; g.glow = 70; g.accent_tint = 1;
        break;
    default: break;
    }
    return g;
}

/* ── draw ───────────────────────────────────────────────────────────────────── */
void ds_glass_draw(gfx_surface_t *s, const ds_glass_shape_t *shape, const ds_glass_t *p)
{
    sdf_t f;
    f.n = shape->n > 1 ? 2 : 1; f.k = shape->k * 16;
    int bx0 = 1 << 30, by0 = 1 << 30, bx1 = -(1 << 30), by1 = -(1 << 30);
    for (int i = 0; i < f.n; i++) {
        const ds_rrect_t *q = &shape->rr[i];
        f.cx[i] = (q->x * 2 + q->w) * 8; f.cy[i] = (q->y * 2 + q->h) * 8;
        f.hx[i] = q->w * 8; f.hy[i] = q->h * 8;
        f.r[i] = imin(q->r, imin(q->w, q->h) / 2) * 16;
        bx0 = imin(bx0, q->x); by0 = imin(by0, q->y); bx1 = imax(bx1, q->x + q->w); by1 = imax(by1, q->y + q->h);
    }
    int pad = f.k / 16 + 2;
    bx0 -= pad; by0 -= pad; bx1 += pad; by1 += pad;

    const int opaque = ds_prefs.reduce_transparency;
    const int blur = opaque ? 0 : p->blur;
    int m = blur * 2 + p->lens_px + 2;                                   /* what the blur and the bend can reach beyond the shape */
    int sx0 = imax(bx0 - m, 0), sy0 = imax(by0 - m, 0), sx1 = imin(bx1 + m, s->w), sy1 = imin(by1 + m, s->h);
    int sw = sx1 - sx0, sh = sy1 - sy0;
    if (sw <= 0 || sh <= 0) return;
    if (!scratch((size_t)sw * sh)) return;

    /* The blurred backdrop is kept between draws: when the pixels under the shape are the same as last time (a hash of every third
     * pixel of every third row) the blur is not done again. It is made smaller first (every 2nd, or 4th, pixel: a blur does not need the rest)
     * and blurred there: a quarter, or a sixteenth, of the work. */
    uint64_t t_start = tsc_read();
    int dsh = opaque ? 0 : blur >= 12 ? 2 : blur >= 3 ? 1 : 0, ds = 1 << dsh;
    int bw = (sw + ds - 1) >> dsh, bh = (sh + ds - 1) >> dsh;
    uint32_t hash = 2166136261u;
    for (int y = 0; y < sh; y += 3) {
        const uint32_t *row = s->px + (size_t)(sy0 + y) * s->w + sx0;
        for (int x = 0; x < sw; x += 3) hash = (hash ^ row[x]) * 16777619u;
    }
    glass_slot_t *sl = 0;
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].px && slots[i].sx0 == sx0 && slots[i].sy0 == sy0 && slots[i].sw == sw && slots[i].sh == sh && slots[i].blur == blur &&
            slots[i].sat == p->sat && slots[i].dim == p->dim && slots[i].opaque == opaque && slots[i].fill == (opaque ? ds_color(DS_C_SURFACE) : 0)) { sl = &slots[i]; break; }
    if (!sl) { sl = &slots[slot_next]; slot_next = (slot_next + 1) % SLOTS; sl->hash = hash + 1; sl->rvalid = 0; }
    if (sl->cap < (size_t)bw * bh) {
        free(sl->px);
        sl->px = malloc((size_t)bw * bh * 4);
        sl->cap = sl->px ? (size_t)bw * bh : 0;
        if (!sl->px) return;
        sl->hash = hash + 1;
    }
    sl->sx0 = sx0; sl->sy0 = sy0; sl->sw = sw; sl->sh = sh; sl->blur = blur; sl->sat = p->sat; sl->dim = p->dim; sl->opaque = opaque; sl->fill = opaque ? ds_color(DS_C_SURFACE) : 0;
    sl->ds = ds; sl->bw = bw; sl->bh = bh;
    uint32_t *B = sl->px;
    if (sl->hash != hash) {
        sl->hash = hash;
        if (opaque) {
            uint32_t c = ds_color(DS_C_SURFACE);
            for (size_t i = 0; i < (size_t)bw * bh; i++) B[i] = c;
        } else {
            uint64_t t_blur = tsc_read();
            for (int y = 0; y < bh; y++)                                   /* the smaller picture: each pixel the average of a ds x ds block */
                for (int x = 0; x < bw; x++) {
                    int r = 0, g = 0, b = 0, n = 0;
                    for (int j = 0; j < ds; j++) {
                        int yy = (y << dsh) + j;
                        if (yy >= sh) break;
                        const uint32_t *row = s->px + (size_t)(sy0 + yy) * s->w + sx0;
                        for (int i = 0; i < ds; i++) {
                            int xx = (x << dsh) + i;
                            if (xx >= sw) break;
                            uint32_t c = row[xx];
                            r += c >> 16 & 255; g += c >> 8 & 255; b += c & 255; n++;
                        }
                    }
                    buf_a[(size_t)y * bw + x] = ((uint32_t)(r / n) << 16) | ((uint32_t)(g / n) << 8) | (uint32_t)(b / n);
                }
            int rb = (blur + ds - 1) >> dsh;
            blur_h(buf_a, buf_t, bw, bh, rb); blur_v(buf_t, B, bw, bh, rb);
            blur_h(B, buf_t, bw, bh, rb);     blur_v(buf_t, B, bw, bh, rb);
            if (p->sat != 256) for (size_t i = 0; i < (size_t)bw * bh; i++) B[i] = saturate(B[i], p->sat);
            if (p->dim) for (size_t i = 0; i < (size_t)bw * bh; i++) {          /* the brighter a pixel, the more it is darkened */
                uint32_t c = B[i];
                int l = ((c >> 16 & 255) * 77 + (c >> 8 & 255) * 150 + (c & 255) * 29) >> 8;
                int k = 256 - (p->dim * l >> 8);
                B[i] = ((uint32_t)((c >> 16 & 255) * k >> 8) << 16) | ((uint32_t)((c >> 8 & 255) * k >> 8) << 8) | (uint32_t)((c & 255) * k >> 8);
            }
            ds_glass_blur_cycles += tsc_read() - t_blur;
        }
    }

    /* the shadow goes under the glass, after the backdrop was taken (so the blur does not drink it) */
    if (f.n == 1 && p->elevation != DS_E_FLAT) {
        ds_shadow_t sd[2];
        ds_elevation((ds_elev_t)p->elevation, sd);
        gfx_shadow_r(s, shape->rr[0].x, shape->rr[0].y, shape->rr[0].w, shape->rr[0].h, shape->rr[0].r, clamp((sd[0].alpha + sd[1].alpha) * 2, 0, 255));
    }

    /* adaptive tint: how bright the backdrop under the shape is, and the tint that keeps the label readable on it */
    int lum = 128, cnt = 0, lsum = 0;
    for (int y = by0 + pad; y < by1 - pad; y += 8)
        for (int x = bx0 + pad; x < bx1 - pad; x += 8) {
            int ix = x - sx0, iy = y - sy0;
            if (ix < 0 || iy < 0 || ix >= sw || iy >= sh) continue;
            uint32_t c = B[(size_t)(iy >> dsh) * bw + (ix >> dsh)];
            lsum += ((c >> 16 & 255) * 77 + (c >> 8 & 255) * 150 + (c & 255) * 29) >> 8; cnt++;
        }
    if (cnt) lum = lsum / cnt;
    last_lum = lum;
    uint32_t tint = p->accent_tint ? ds_color(DS_C_ACCENT) : ds_color(DS_C_GLASS_TINT);
    int ta = opaque ? 0 : ds_color_alpha(DS_C_GLASS_TINT) * p->tint_scale / 256;
    if (p->accent_tint) ta = opaque ? 0 : 118;
    if (!opaque) ta = clamp(ta + ((ds_prefs.mode == DS_LIGHT ? 255 - lum : lum) * p->adapt >> 8), 0, 235);

    /* where the light is: the direction from the surface towards it, Q12 */
    int lx = gfx_sin(((p->light_deg % 360) + 360) % 360), ly = -gfx_cos(((p->light_deg % 360) + 360) % 360);
    uint32_t edge = 0xFFFFFF;
    int edge_a = ds_color_alpha(DS_C_GLASS_EDGE);
    int lens = opaque ? 0 : p->lens_px * 16;
    int band = imax(lens, 96);
    int border = ds_prefs.increase_contrast;
    uint32_t bcol = ds_color(DS_C_SEPARATOR);
    int ba = border ? 200 : 0;

    /* deep inside a single shape nothing but the tinted blur shows: no distance field there */
    int fx0 = 1 << 30, fy0 = 1 << 30, fx1 = -(1 << 30), fy1 = -(1 << 30);
    if (f.n == 1) {
        int m2 = imax(band / 16, f.r[0] / 16) + 3;
        fx0 = shape->rr[0].x + m2; fy0 = shape->rr[0].y + m2; fx1 = shape->rr[0].x + shape->rr[0].w - m2; fy1 = shape->rr[0].y + shape->rr[0].h - m2;
    }
    int tr = tint >> 16 & 255, tg = tint >> 8 & 255, tb = tint & 255, tq = ta + (ta >> 7);       /* tint alpha, 0..256 */

    /* The finished glass is kept: when the backdrop (its hash), the shape, the look and the colours are the same as last time, the glass is copied
     * from what was made then, instead of working out the distance field, the lens and the rim of every pixel again. */
    int rx0 = imax(bx0, s->cx0), ry0 = imax(by0, s->cy0), rx1 = imin(bx1, s->cx1), ry1 = imin(by1, s->cy1);
    if (rx1 <= rx0 || ry1 <= ry0) { ds_glass_cycles += tsc_read() - t_start; return; }
    int rw = rx1 - rx0;
    size_t rn = (size_t)rw * (ry1 - ry0);
    uint32_t sig = 2166136261u;
#define SIGMIX(v) (sig = (sig ^ (uint32_t)(v)) * 16777619u)
    SIGMIX(f.n); SIGMIX(f.k);
    for (int i = 0; i < f.n; i++) { SIGMIX(shape->rr[i].x); SIGMIX(shape->rr[i].y); SIGMIX(shape->rr[i].w); SIGMIX(shape->rr[i].h); SIGMIX(shape->rr[i].r); }
    SIGMIX(p->blur); SIGMIX(p->sat); SIGMIX(p->lens_px); SIGMIX(p->lens_str); SIGMIX(p->dispersion); SIGMIX(p->tint_scale); SIGMIX(p->adapt);
    SIGMIX(p->rim); SIGMIX(p->glow); SIGMIX(p->accent_tint); SIGMIX(p->light_deg); SIGMIX(p->dim);
    SIGMIX(ds_prefs.mode); SIGMIX(ds_prefs.accent); SIGMIX(ds_prefs.accent_custom); SIGMIX(ds_prefs.reduce_transparency); SIGMIX(ds_prefs.increase_contrast);
    SIGMIX(tint); SIGMIX(ta); SIGMIX(edge_a); SIGMIX(bcol); SIGMIX(rx0); SIGMIX(ry0); SIGMIX(rx1); SIGMIX(ry1); SIGMIX(sl->hash);
#undef SIGMIX
    if (sl->rvalid && sl->rsig == sig && sl->rcap >= rn) {
        for (int py = ry0; py < ry1; py++) {
            const uint32_t *cc = sl->rcol + (size_t)(py - ry0) * rw;
            const uint8_t *ca = sl->rcov + (size_t)(py - ry0) * rw;
            uint32_t *dp = s->px + (size_t)py * s->w + rx0;
            for (int i = 0; i < rw; i++) {
                int a = ca[i];
                if (a == 255) dp[i] = cc[i];
                else if (a) dp[i] = mix(dp[i], cc[i], a);
            }
        }
        ds_glass_cycles += tsc_read() - t_start;
        return;
    }
    if (sl->rcap < rn) {                                                  /* room for the finished glass of this shape */
        free(sl->rcol); free(sl->rcov);
        sl->rcol = malloc(rn * 4); sl->rcov = malloc(rn);
        sl->rcap = (sl->rcol && sl->rcov) ? rn : 0;
        if (!sl->rcap) { free(sl->rcol); free(sl->rcov); sl->rcol = 0; sl->rcov = 0; }
    }
    int keep = sl->rcap >= rn;
    if (keep) memset(sl->rcov, 0, rn);
    sl->rvalid = 0;

    for (int py = imax(by0, s->cy0); py < imin(by1, s->cy1); py++) {
        for (int px = imax(bx0, s->cx0); px < imin(bx1, s->cx1); px++) {
            if (px >= fx0 && px < fx1 && py >= fy0 && py < fy1) {
                int ix = px - sx0, iy = py - sy0;
                uint32_t c = B[(size_t)(iy >> dsh) * bw + (ix >> dsh)];
                int r = ((c >> 16 & 255) * (256 - tq) + tr * tq) >> 8, g = ((c >> 8 & 255) * (256 - tq) + tg * tq) >> 8, b = ((c & 255) * (256 - tq) + tb * tq) >> 8;
                uint32_t out_c = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
                s->px[py * s->w + px] = out_c;
                if (keep) { size_t ri = (size_t)(py - ry0) * rw + (px - rx0); sl->rcol[ri] = out_c; sl->rcov[ri] = 255; }
                continue;
            }
            int qx = px * 16 + 8, qy = py * 16 + 8;
            int d = sdf_at(&f, qx, qy);
            if (d >= 8) continue;
            int cov = d <= -8 ? 255 : (8 - d) * 255 / 16;
            int t = -d;                                                   /* depth below the edge, 1/16 px */
            uint32_t base;
            int nx = 0, ny = 0;                                           /* outward normal, Q8 */
            if (t < band) {
                int gx = sdf_at(&f, qx + 16, qy) - sdf_at(&f, qx - 16, qy);
                int gy = sdf_at(&f, qx, qy + 16) - sdf_at(&f, qx, qy - 16);
                int gl = (int)isqrt64((uint64_t)((int64_t)gx * gx + (int64_t)gy * gy));
                if (gl) { nx = gx * 256 / gl; ny = gy * 256 / gl; }
            }
            int ix = px - sx0, iy = py - sy0;
            if (lens && t < lens) {
                int u = 256 - (t > 0 ? t : 0) * 256 / lens;               /* 1 at the edge, 0 at the end of the band */
                int disp = (lens * p->lens_str >> 8) * (u * u >> 8) >> 8;   /* 1/16 px, the bend eases out towards the inside */
                int cxq = (ix * 16 + 8) >> dsh, cyq = (iy * 16 + 8) >> dsh;               /* in the smaller picture's own 1/16 px */
                uint32_t cr = sample(B, bw, bh, cxq - ((nx * (disp * (256 + p->dispersion) >> 8) >> 8) >> dsh), cyq - ((ny * (disp * (256 + p->dispersion) >> 8) >> 8) >> dsh));
                uint32_t cg = sample(B, bw, bh, cxq - ((nx * disp >> 8) >> dsh), cyq - ((ny * disp >> 8) >> dsh));
                uint32_t cb = sample(B, bw, bh, cxq - ((nx * (disp * (256 - p->dispersion) >> 8) >> 8) >> dsh), cyq - ((ny * (disp * (256 - p->dispersion) >> 8) >> 8) >> dsh));
                base = (cr & 0xFF0000) | (cg & 0x00FF00) | (cb & 0x0000FF);
            } else {
                base = (ix >= 0 && iy >= 0 && ix < sw && iy < sh) ? B[(size_t)(iy >> dsh) * bw + (ix >> dsh)] : 0;
            }
            if (ta) base = mix(base, tint, ta);

            /* the specular edge: strongest where the surface faces the light, a weaker one on the far side */
            if (!opaque || border) {
                int facing = (nx * lx + ny * ly) >> 12;                   /* -256..256 */
                int lit = imax(facing, 0), far = imax(-facing, 0) / 2;
                int a = 0;
                if (t < 32) a = p->rim * (lit + far) / 256 * edge_a / 255 * (t < 12 ? 256 : 256 - (t - 12) * 256 / 20) / 256;
                if (t < 96) a += p->glow * lit / 256 * (96 - t) / 96 * edge_a / 255 / 3;
                if (a > 0) base = mix(base, edge, clamp(a, 0, 255));
            }
            if (ba && t < 20) base = mix(base, bcol, ba * (20 - (t > 0 ? t : 0)) / 20);
            uint32_t *dp = &s->px[py * s->w + px];
            *dp = cov == 255 ? base : mix(*dp, base, cov);
            if (keep) { size_t ri = (size_t)(py - ry0) * rw + (px - rx0); sl->rcol[ri] = base; sl->rcov[ri] = (uint8_t)cov; }
        }
    }
    if (keep) { sl->rsig = sig; sl->rvalid = 1; }
    ds_glass_cycles += tsc_read() - t_start;
}

/* ── pictures: drawn off to the side, then copied or scaled onto the screen ──────────────────────────────────────── */
void ds_blit(gfx_surface_t *dst, const gfx_surface_t *src, int dx, int dy)
{
    for (int j = 0; j < src->h; j++) {
        int y = dy + j;
        if (y < dst->cy0 || y >= dst->cy1) continue;
        int x0 = imax(dx, dst->cx0), x1 = imin(dx + src->w, dst->cx1);
        if (x1 > x0) memcpy(dst->px + (size_t)y * dst->w + x0, src->px + (size_t)j * src->w + (x0 - dx), (size_t)(x1 - x0) * 4);
    }
}

void ds_blit_scaled(gfx_surface_t *dst, const gfx_surface_t *src, int dx, int dy, int dw, int dh)
{
    if (dw <= 0 || dh <= 0) return;
    for (int j = 0; j < dh; j++) {
        int y = dy + j;
        if (y < dst->cy0 || y >= dst->cy1) continue;
        int yq = (int)((int64_t)(j * 2 + 1) * src->h * 16 / (2 * dh));
        for (int i = 0; i < dw; i++) {
            int x = dx + i;
            if (x < dst->cx0 || x >= dst->cx1) continue;
            int xq = (int)((int64_t)(i * 2 + 1) * src->w * 16 / (2 * dw));
            dst->px[(size_t)y * dst->w + x] = sample(src->px, src->w, src->h, xq, yq);
        }
    }
}

/* the four corners of a picture, outside a radius r, painted with the colour behind it (anti-aliased) */
void ds_round_corners(gfx_surface_t *s, int x, int y, int w, int h, int r, uint32_t behind)
{
    for (int j = 0; j < r; j++)
        for (int i = 0; i < r; i++) {
            int dx = r - i, dy = r - j;                                   /* distance of the pixel centre from the corner's circle centre, in px */
            int d = (int)isqrt64((uint64_t)((int64_t)(dx * 16 - 8) * (dx * 16 - 8) + (int64_t)(dy * 16 - 8) * (dy * 16 - 8)));   /* 1/16 px */
            int cov = clamp((r * 16 + 8 - d) * 255 / 16, 0, 255);       /* how much of the picture stays */
            if (cov == 255) continue;
            int px[4] = { x + i, x + w - 1 - i, x + i, x + w - 1 - i }, py[4] = { y + j, y + j, y + h - 1 - j, y + h - 1 - j };
            for (int k = 0; k < 4; k++) {
                if (px[k] < s->cx0 || px[k] >= s->cx1 || py[k] < s->cy0 || py[k] >= s->cy1) continue;
                uint32_t *p = &s->px[(size_t)py[k] * s->w + px[k]];
                *p = mix(behind, *p, cov);
            }
        }
}
