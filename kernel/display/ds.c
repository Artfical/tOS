#include "ds.h"

ds_prefs_t ds_prefs = { DS_LIGHT, 0, 0, 0, 0, 0, 0, 100 };

/* ── colour ─────────────────────────────────────────────────────────────────── */
typedef struct { uint32_t rgb; uint8_t a; } ds_c_t;

/* one row per token, one column per mode: light, dark, tinted, clear. The values are tOS's own (tunable). */
static const ds_c_t colors[DS_COLORS][DS_MODES] = {
    /* LABEL          */ {{0x1D1D1F,255},{0xF5F5F7,255},{0xFFFFFF,255},{0xFFFFFF,255}},
    /* LABEL2         */ {{0x3C3C43,153},{0xEBEBF5,153},{0xFFFFFF,184},{0xFFFFFF,191}},
    /* LABEL3         */ {{0x3C3C43,76}, {0xEBEBF5,76}, {0xFFFFFF,110},{0xFFFFFF,120}},
    /* LABEL_DISABLED */ {{0x3C3C43,64}, {0xEBEBF5,64}, {0xFFFFFF,90}, {0xFFFFFF,100}},
    /* BACKGROUND     */ {{0xF2F2F4,255},{0x1C1C1E,255},{0x2B2B33,255},{0x101014,255}},
    /* SURFACE        */ {{0xFFFFFF,255},{0x2A2A2D,255},{0x383842,255},{0x1A1A1F,255}},
    /* SURFACE_RAISED */ {{0xFFFFFF,255},{0x343438,255},{0x42424E,255},{0x24242B,255}},
    /* FILL           */ {{0x000000,13}, {0xFFFFFF,20}, {0xFFFFFF,26}, {0xFFFFFF,28}},
    /* FILL2          */ {{0x000000,26}, {0xFFFFFF,36}, {0xFFFFFF,44}, {0xFFFFFF,46}},
    /* FILL_HOVER     */ {{0x000000,20}, {0xFFFFFF,30}, {0xFFFFFF,36}, {0xFFFFFF,38}},
    /* FILL_PRESSED   */ {{0x000000,36}, {0xFFFFFF,46}, {0xFFFFFF,54}, {0xFFFFFF,56}},
    /* SEPARATOR      */ {{0x000000,26}, {0xFFFFFF,31}, {0xFFFFFF,41}, {0xFFFFFF,46}},
    /* FOCUS_RING     */ {{0x000000,0},  {0x000000,0},  {0x000000,0},  {0x000000,0}},   /* the accent, at 60% (below) */
    /* ACCENT         */ {{0x000000,255},{0x000000,255},{0x000000,255},{0x000000,255}}, /* from the palette (below) */
    /* ON_ACCENT      */ {{0xFFFFFF,255},{0xFFFFFF,255},{0xFFFFFF,255},{0xFFFFFF,255}},
    /* DESTRUCTIVE    */ {{0xE5383B,255},{0xFF5A5F,255},{0xFF6B6F,255},{0xFF6B6F,255}},
    /* SUCCESS        */ {{0x1FA85A,255},{0x34D17A,255},{0x3EDC84,255},{0x3EDC84,255}},
    /* WARNING        */ {{0xE08A00,255},{0xFFA726,255},{0xFFB340,255},{0xFFB340,255}},
    /* GLASS_TINT     */ {{0xFFFFFF,92}, {0x1E1E22,96}, {0x2A2A36,92}, {0xFFFFFF,18}},
    /* GLASS_EDGE     */ {{0xFFFFFF,200},{0xFFFFFF,70}, {0xFFFFFF,90}, {0xFFFFFF,110}},
    /* SHADOW         */ {{0x000000,255},{0x000000,255},{0x000000,255},{0x000000,255}},
};

static const struct { const char *name; uint32_t light, dark; } accents[] = {
    { "Blue",     0x2F6FEB, 0x4C8DFF }, { "Violet",   0x7A4DE0, 0x9B78FF }, { "Pink",     0xD6368B, 0xFF5CAA },
    { "Red",      0xE5383B, 0xFF5A5F }, { "Orange",   0xE8730C, 0xFF9533 }, { "Yellow",   0xC99A00, 0xFFCC33 },
    { "Green",    0x1FA85A, 0x34D17A }, { "Graphite", 0x6B7280, 0x9AA1AD },
};
#define ACCENTS ((int)(sizeof accents / sizeof accents[0]))

int ds_accent_count(void) { return ACCENTS; }
const char *ds_accent_name(int i) { return i >= 0 && i < ACCENTS ? accents[i].name : "Custom"; }

static uint32_t accent_rgb(void)
{
    if (ds_prefs.accent < 0 || ds_prefs.accent >= ACCENTS) return ds_prefs.accent_custom;
    return ds_prefs.mode == DS_LIGHT ? accents[ds_prefs.accent].light : accents[ds_prefs.accent].dark;
}

uint32_t ds_color(ds_color_t c)
{
    if (c >= DS_COLORS) return 0;
    if (c == DS_C_ACCENT || c == DS_C_FOCUS_RING) return accent_rgb();
    return colors[c][ds_prefs.mode].rgb;
}

int ds_color_alpha(ds_color_t c)
{
    if (c >= DS_COLORS) return 0;
    if (c == DS_C_FOCUS_RING) return 153;
    int a = colors[c][ds_prefs.mode].a;
    /* Reduce Transparency: every see-through surface material is opaque; fills keep their alpha (they sit on opaque surfaces) */
    if (ds_prefs.reduce_transparency && c == DS_C_GLASS_TINT) return 255;
    /* Increase Contrast: separators and edges are stronger */
    if (ds_prefs.increase_contrast && (c == DS_C_SEPARATOR || c == DS_C_GLASS_EDGE)) return a * 2 > 255 ? 255 : a * 2;
    return a;
}

/* ── type ───────────────────────────────────────────────────────────────────── */
/* size, line height, weight, tracking (1/100 px). The sizes follow the macOS text styles (documented); tracking tunable. */
static const ds_style_t styles[DS_T_STYLES] = {
    /* LARGE_TITLE  */ {26, 32, 0, -26},
    /* TITLE1       */ {22, 26, 0, -22},
    /* TITLE2       */ {17, 22, 0, -12},
    /* TITLE3       */ {15, 20, 0, -8},
    /* HEADLINE     */ {13, 16, 2, 0},
    /* BODY         */ {13, 16, 0, 0},
    /* CALLOUT      */ {12, 15, 0, 0},
    /* SUBHEADLINE  */ {11, 14, 0, 0},
    /* FOOTNOTE     */ {10, 13, 0, 0},
    /* CAPTION1     */ {10, 13, 0, 0},
    /* CAPTION2     */ {10, 13, 1, 10},
};

ds_style_t ds_type(ds_type_t t)
{
    ds_style_t s = styles[t < DS_T_STYLES ? t : DS_T_BODY];
    int k = ds_prefs.type_scale < 50 ? 50 : ds_prefs.type_scale > 300 ? 300 : ds_prefs.type_scale;
    s.size = (s.size * k + 50) / 100;
    s.line = (s.line * k + 50) / 100;
    return s;
}

/* ── shape ──────────────────────────────────────────────────────────────────── */
int ds_radius(ds_radius_t r, int w, int h)
{
    switch (r) {
    case DS_R_NONE:    return 0;
    case DS_R_SMALL:   return 4;
    case DS_R_MEDIUM:  return 8;
    case DS_R_LARGE:   return 12;
    case DS_R_WINDOW:  return 16;
    case DS_R_CAPSULE: return (w < h ? w : h) / 2;
    default:           return 0;
    }
}

int ds_concentric(int outer_radius, int padding)
{
    int r = outer_radius - padding;
    return r < 0 ? 0 : r;
}

/* ── elevation ──────────────────────────────────────────────────────────────── */
void ds_elevation(ds_elev_t e, ds_shadow_t out[2])
{
    static const ds_shadow_t tab[DS_ELEVATIONS][2] = {
        /* FLAT          */ {{0, 0, 0},   {0, 0, 0}},
        /* RAISED        */ {{2, 1, 30},  {8, 2, 18}},
        /* POPOVER       */ {{4, 2, 40},  {24, 10, 36}},
        /* WINDOW        */ {{6, 2, 44},  {32, 12, 40}},
        /* WINDOW_ACTIVE */ {{8, 3, 56},  {48, 18, 60}},
    };
    out[0] = tab[e < DS_ELEVATIONS ? e : 0][0];
    out[1] = tab[e < DS_ELEVATIONS ? e : 0][1];
}

/* ── controls ───────────────────────────────────────────────────────────────── */
/* heights on the 4 pt grid; macOS 26's own sizes are not measured yet (tunable) */
ds_control_t ds_control(ds_size_t s)
{
    static const ds_control_t tab[DS_SIZES] = {
        /* MINI   */ {20,  8, 6,  12, DS_T_CAPTION1},
        /* SMALL  */ {24, 10, 7,  14, DS_T_CALLOUT},
        /* REGULAR*/ {28, 12, 8,  16, DS_T_BODY},
        /* LARGE  */ {36, 16, 10, 18, DS_T_BODY},
        /* XLARGE */ {44, 20, 12, 22, DS_T_TITLE3},
    };
    return tab[s < DS_SIZES ? s : DS_SZ_REGULAR];
}

int ds_hit_pad(int visual_h)
{
    if (!ds_prefs.touch || visual_h >= 44) return 0;
    return (44 - visual_h + 1) / 2;
}

/* ── motion ─────────────────────────────────────────────────────────────────── */
/* ω = sqrt(k), ζ = c / (2 sqrt(k)):  snappy ζ≈0.9, smooth ζ≈1, bouncy ζ≈0.5  (tunable) */
ds_spring_cfg_t ds_spring_preset(ds_spring_t s)
{
    static const ds_spring_cfg_t tab[DS_SPRINGS] = {
        /* SNAPPY */ {500, 40},
        /* SMOOTH */ {170, 26},
        /* BOUNCY */ {300, 18},
    };
    return tab[s < DS_SPRINGS ? s : DS_SPRING_SMOOTH];
}

int ds_duration(ds_dur_t d, int exiting)
{
    static const int tab[DS_DURATIONS] = { 0, 120, 200, 320 };
    int ms = tab[d < DS_DURATIONS ? d : DS_DUR_BASE];
    return exiting ? ms * 3 / 5 : ms;                       /* the way out is 60% of the way in */
}

ds_bezier_t ds_easing(ds_ease_t e)
{
    switch (e) {
    case DS_EASE_OUT:    return (ds_bezier_t){ 15073, 65536, 20972, 65536 };       /* (0.23, 1, 0.32, 1) */
    case DS_EASE_IN_OUT: return (ds_bezier_t){ 50463, 0, 11469, 65536 };           /* (0.77, 0, 0.175, 1) */
    default:             return (ds_bezier_t){ 0, 0, 65536, 65536 };
    }
}

static int64_t bez(int64_t p1, int64_t p2, int64_t t)         /* one axis of a cubic bezier from (0,0) to (1,1), t in Q16 */
{
    int64_t u = DS_Q - t;
    int64_t uu = u * u / DS_Q, tt = t * t / DS_Q;                 /* Q16 */
    return 3 * (uu * t / DS_Q) * p1 / DS_Q + 3 * (u * tt / DS_Q) * p2 / DS_Q + tt * t / DS_Q;
}

int ds_bezier_at(ds_bezier_t b, int x)
{
    if (x <= 0) return 0;
    if (x >= DS_Q) return DS_Q;
    int64_t lo = 0, hi = DS_Q;
    for (int i = 0; i < 18; i++) {                              /* x(t) rises with t: bisection */
        int64_t mid = (lo + hi) / 2;
        if (bez(b.x1, b.x2, mid) < x) lo = mid; else hi = mid;
    }
    return (int)bez(b.y1, b.y2, (lo + hi) / 2);
}

void ds_anim_set(ds_anim_t *a, int value) { a->x = a->target = value; a->v = a->xr = a->vr = 0; }
void ds_anim_to(ds_anim_t *a, int target) { a->target = target; }
void ds_anim_kick(ds_anim_t *a, int velocity) { a->v = velocity; }

void ds_anim_step(ds_anim_t *a, ds_spring_cfg_t cfg, int dt_ms)
{
    /* semi-implicit Euler in 4 ms substeps: stable for every preset (ω·dt < 0.1) */
    while (dt_ms > 0) {
        int step = dt_ms > 4 ? 4 : dt_ms;
        int64_t dt = (int64_t)step * DS_Q / 1000;                           /* seconds, Q16 */
        int64_t acc = -(int64_t)cfg.stiffness * (a->x - a->target) - (int64_t)cfg.damping * a->v;   /* mass 1 */
        /* what is lost below one unit is carried to the next step (xr, vr), or a slow approach stalls short of its target */
        int64_t dv = acc * dt + a->vr;
        a->v += (int)(dv / DS_Q); a->vr = (int)(dv % DS_Q);
        int64_t dx = (int64_t)a->v * dt + a->xr;
        a->x += (int)(dx / DS_Q); a->xr = (int)(dx % DS_Q);
        dt_ms -= step;
    }
}

int ds_anim_done(const ds_anim_t *a)
{
    int d = a->x - a->target;
    return (d < 0 ? -d : d) < 66 && (a->v < 0 ? -a->v : a->v) < 660;       /* within 0.001 and 0.01 per second */
}

/* ── the animations a user can choose between ──────────────────────────────── */
const ds_anim_def_t ds_anim_defs[DS_ANIMS] = {
    { "Page change",      "When another page opens",                  4, { "Crossfade", "Push", "Rise", "Instant" } },
    { "Selection",        "The highlight that marks where you are",   3, { "Glide", "Stretch", "Instant" } },
    { "Card press",       "A big card, held and let go",              3, { "Squish", "Dip", "Lift" } },
    { "Get button",       "A button that works for a while",          3, { "Ring", "Fill", "Spinner" } },
};
int ds_anim_choice[DS_ANIMS];

int ds_spring_at(ds_spring_t preset, int ms)
{
    static int tab[DS_SPRINGS][257];
    static int ready;
    if (!ready) {
        for (int p = 0; p < DS_SPRINGS; p++) {
            ds_anim_t a;
            ds_anim_set(&a, 0); ds_anim_to(&a, DS_Q);
            for (int i = 0; i <= 256; i++) { tab[p][i] = a.x; ds_anim_step(&a, ds_spring_preset((ds_spring_t)p), 4); }
        }
        ready = 1;
    }
    if (preset >= DS_SPRINGS) preset = DS_SPRING_SMOOTH;
    if (ms <= 0) return 0;
    int i = ms / 4;
    if (i >= 256) return DS_Q;
    return tab[preset][i] + (tab[preset][i + 1] - tab[preset][i]) * (ms % 4) / 4;
}
