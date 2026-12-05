#ifndef DS_GLASS_H
#define DS_GLASS_H

#include "gfx.h"

/*
 * The one glass material of tOS. Everything translucent is drawn by ds_glass_draw(); nothing else blurs or tints.
 * It reads what is already in the surface under the shape (the backdrop), so it must be called after the backdrop is drawn.
 *
 *   blur + saturation   the backdrop, frosted and made more vivid
 *   lensing             near the edge the backdrop is bent (displaced along the edge normal, a little more for red than blue)
 *   specular rim        a bright edge whose strength follows the light direction
 *   adaptive tint       the tint gets stronger the less contrast the backdrop leaves the label
 *   morphing            two shapes joined by a smooth union (the shape is a signed distance field)
 *
 * Reduce Transparency (ds_prefs) draws an opaque surface; Increase Contrast adds a border.
 * Integer only. The numbers in the presets are not measured yet.
 */

typedef struct { int x, y, w, h, r; } ds_rrect_t;
typedef struct {
    int n;                  /* 1 or 2 rounded rectangles */
    ds_rrect_t rr[2];
    int k;                  /* px of smooth union between the two (0 = a plain union); the drop that merges and splits */
} ds_glass_shape_t;

typedef enum { DS_GLASS_FROSTED, DS_GLASS_REGULAR, DS_GLASS_CLEAR, DS_GLASS_TINTED, DS_GLASS_LOOKS } ds_glass_look_t;

typedef struct {
    int blur;               /* px radius of each of two box passes */
    int sat;                /* Q8 saturation (256 = unchanged) */
    int lens_px;            /* width of the band that bends the backdrop; 0 = none */
    int lens_str;           /* Q8: how far the bend pulls, as a share of lens_px */
    int dispersion;         /* Q8: how much more red bends than blue */
    int tint_scale;         /* Q8 of the colour token's alpha */
    int adapt;              /* Q8: extra tint per unit of backdrop that fights the label */
    int rim, glow;          /* 0..255: the thin specular edge, and the wider soft one */
    int accent_tint;        /* 1: tinted with the accent instead of the mode's glass tint */
    int light_deg;          /* where the light is, degrees clockwise from straight up */
    int elevation;          /* ds_elev_t of the shadow under it */
    int dim;                /* Q8: bright parts of the backdrop are darkened by up to this much, so a light label always has something to stand on (clear glass) */
} ds_glass_t;

ds_glass_t ds_glass_look(ds_glass_look_t look);
/* how bright the backdrop under the last glass drawn was (0..255): clear glass has no tint to speak of, so its label colour follows this */
int ds_glass_last_luminance(void);
/* time spent drawing glass (TSC cycles), and in it blurring: the desktop logs them with the cost of a frame */
extern uint64_t ds_glass_cycles, ds_glass_blur_cycles;
/* the same for a rectangle of the surface as it is now: ask it for the place a label sits, after the glass was drawn */
int ds_glass_surface_luminance(const gfx_surface_t *s, int x, int y, int w, int h);
void ds_glass_draw(gfx_surface_t *s, const ds_glass_shape_t *shape, const ds_glass_t *p);
static inline ds_glass_shape_t ds_glass_rect(int x, int y, int w, int h, int r)
{
    ds_glass_shape_t sh = { 1, {{ x, y, w, h, r }, { 0, 0, 0, 0, 0 }}, 0 };
    return sh;
}
static inline ds_glass_shape_t ds_glass_pair(ds_rrect_t a, ds_rrect_t b, int k)
{
    ds_glass_shape_t sh = { 2, { a, b }, k };
    return sh;
}

/* pictures drawn into a surface of their own and put on the screen: a copy, a (bilinear) scaled copy, and the corners cut round */
void ds_blit(gfx_surface_t *dst, const gfx_surface_t *src, int dx, int dy);
void ds_blit_scaled(gfx_surface_t *dst, const gfx_surface_t *src, int dx, int dy, int dw, int dh);
void ds_round_corners(gfx_surface_t *s, int x, int y, int w, int h, int r, uint32_t behind);

#endif
