#ifndef DS_H
#define DS_H

#include <stdint.h>

/*
 * tOS design system: tokens. Nothing in a component may hold a colour, size, radius, shadow or timing of its own;
 * it asks for a token here. Integer only: fractions are Q16 (65536 = 1.0).
 * Values marked "tunable" are not measured yet.
 */

#define DS_Q 65536

/* ── preferences: what the user chose ───────────────────────────────────────── */
typedef enum { DS_LIGHT, DS_DARK, DS_TINTED, DS_CLEAR, DS_MODES } ds_mode_t;

typedef struct {
    ds_mode_t mode;
    int accent;                 /* index in the accent palette, or -1 for accent_custom */
    uint32_t accent_custom;
    int reduce_transparency;    /* glass becomes opaque */
    int increase_contrast;      /* edges get a border */
    int reduce_motion;          /* state changes stay, travel goes, crossfade */
    int touch;                  /* hit targets grow to 44 */
    int type_scale;             /* dynamic type, percent (100 = default) */
} ds_prefs_t;
extern ds_prefs_t ds_prefs;

/* ── colour ─────────────────────────────────────────────────────────────────── */
typedef enum {
    DS_C_LABEL, DS_C_LABEL2, DS_C_LABEL3, DS_C_LABEL_DISABLED,
    DS_C_BACKGROUND, DS_C_SURFACE, DS_C_SURFACE_RAISED,
    DS_C_FILL, DS_C_FILL2, DS_C_FILL_HOVER, DS_C_FILL_PRESSED,
    DS_C_SEPARATOR, DS_C_FOCUS_RING,
    DS_C_ACCENT, DS_C_ON_ACCENT,
    DS_C_DESTRUCTIVE, DS_C_SUCCESS, DS_C_WARNING,
    DS_C_GLASS_TINT, DS_C_GLASS_EDGE, DS_C_SHADOW,
    DS_COLORS
} ds_color_t;

uint32_t ds_color(ds_color_t c);        /* 0x00RRGGBB for the current mode, accent included */
int      ds_color_alpha(ds_color_t c);  /* 0..255: most fills and edges are see-through */
int      ds_accent_count(void);
const char *ds_accent_name(int i);

/* ── type ───────────────────────────────────────────────────────────────────── */
typedef enum {
    DS_T_LARGE_TITLE, DS_T_TITLE1, DS_T_TITLE2, DS_T_TITLE3,
    DS_T_HEADLINE, DS_T_BODY, DS_T_CALLOUT, DS_T_SUBHEADLINE,
    DS_T_FOOTNOTE, DS_T_CAPTION1, DS_T_CAPTION2, DS_T_STYLES
} ds_type_t;
typedef struct { int size, line, weight, tracking100; } ds_style_t;    /* weight: 0 regular, 1 medium, 2 semibold; tracking in 1/100 px */
ds_style_t ds_type(ds_type_t t);                                      /* scaled by ds_prefs.type_scale */

/* ── space and shape ────────────────────────────────────────────────────────── */
#define DS_SP(n)  ((n) * 4)                 /* the 4 pt grid: DS_SP(2) is 8 */
typedef enum { DS_R_NONE, DS_R_SMALL, DS_R_MEDIUM, DS_R_LARGE, DS_R_WINDOW, DS_R_CAPSULE, DS_RADII } ds_radius_t;
int ds_radius(ds_radius_t r, int w, int h);                           /* capsule: half the shorter side */
int ds_concentric(int outer_radius, int padding);                     /* inner = outer - padding, never below 0 */

/* ── elevation: shadow layers ───────────────────────────────────────────────── */
typedef enum { DS_E_FLAT, DS_E_RAISED, DS_E_POPOVER, DS_E_WINDOW, DS_E_WINDOW_ACTIVE, DS_ELEVATIONS } ds_elev_t;
typedef struct { int blur, dy, alpha; } ds_shadow_t;                  /* one soft layer; ds_elevation gives two (contact + ambient) */
void ds_elevation(ds_elev_t e, ds_shadow_t out[2]);

/* ── controls ───────────────────────────────────────────────────────────────── */
typedef enum { DS_SZ_MINI, DS_SZ_SMALL, DS_SZ_REGULAR, DS_SZ_LARGE, DS_SZ_XLARGE, DS_SIZES } ds_size_t;
typedef struct { int height, pad_x, radius, icon; ds_type_t font; } ds_control_t;
ds_control_t ds_control(ds_size_t s);
int ds_hit_pad(int visual_h);                                         /* touch: how much each side the hit area grows so it is 44 */
typedef enum {
    DS_B_BORDERED, DS_B_PROMINENT, DS_B_BORDERLESS, DS_B_GLASS, DS_B_GLASS_PROMINENT,
    DS_B_DESTRUCTIVE, DS_B_TOOLBAR, DS_B_ICON, DS_BUTTON_KINDS
} ds_button_t;
typedef enum {
    DS_S_DEFAULT, DS_S_HOVER, DS_S_PRESSED, DS_S_FOCUSED, DS_S_DISABLED, DS_S_SELECTED, DS_S_LOADING, DS_S_ERROR, DS_STATES
} ds_state_t;
#define DS_PRESS_SCALE_Q  63570                                       /* 0.97: tunable, final value comes from the prototype */

/* ── motion ─────────────────────────────────────────────────────────────────── */
typedef struct { int stiffness, damping; } ds_spring_cfg_t;           /* mass is always 1 */
typedef enum { DS_SPRING_SNAPPY, DS_SPRING_SMOOTH, DS_SPRING_BOUNCY, DS_SPRINGS } ds_spring_t;
ds_spring_cfg_t ds_spring_preset(ds_spring_t s);
typedef enum { DS_DUR_INSTANT, DS_DUR_FAST, DS_DUR_BASE, DS_DUR_SLOW, DS_DURATIONS } ds_dur_t;
int ds_duration(ds_dur_t d, int exiting);                             /* ms; an exit is shorter than its entrance */
typedef struct { int x1, y1, x2, y2; } ds_bezier_t;                   /* Q16 control points */
typedef enum { DS_EASE_OUT, DS_EASE_IN_OUT, DS_EASE_LINEAR, DS_EASES } ds_ease_t;   /* there is no ease-in: an entrance is never ease-in */
ds_bezier_t ds_easing(ds_ease_t e);
int ds_bezier_at(ds_bezier_t b, int x);                               /* y for x, both Q16 */

/* a spring that keeps its position and velocity when its target changes: interruptible by construction */
typedef struct { int x, v, target, xr, vr; } ds_anim_t;               /* Q16 (v in Q16 per second); xr, vr: fractions carried between steps */
void ds_anim_set(ds_anim_t *a, int value);
void ds_anim_to(ds_anim_t *a, int target);                            /* nothing else is reset */
void ds_anim_kick(ds_anim_t *a, int velocity);                        /* the release velocity of a gesture */
void ds_anim_step(ds_anim_t *a, ds_spring_cfg_t cfg, int dt_ms);
int  ds_anim_done(const ds_anim_t *a);

/* ── the animations a user can choose between (System Settings > Animations; the catalog lists the same) ───────────────────────── */
typedef enum { DS_A_PAGE, DS_A_SELECT, DS_A_CARD, DS_A_GET, DS_ANIMS } ds_anim_id_t;
typedef struct { const char *name, *note; int n; const char *variant[4]; } ds_anim_def_t;
extern const ds_anim_def_t ds_anim_defs[DS_ANIMS];
extern int ds_anim_choice[DS_ANIMS];                                  /* the variant in force for each (0 .. n-1); saved with the desktop's settings */
/* where a preset spring is `ms` after it was let go from 0 towards 1 (Q16): a table made once, so a demo is a plain function of time */
int ds_spring_at(ds_spring_t preset, int ms);

#endif
