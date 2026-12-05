#include "ds_press.h"
#include "ds.h"
#include "debugmon.h"

#define MAXP 16
typedef struct { int used, x, y, w, h; ds_anim_t sx, sy; uint32_t ms; } press_t;
static press_t tab[MAXP];
static int px, py, down, down_x, down_y;

void ds_press_pointer(int x, int y, int d)
{
    if (d && !down) { down_x = x; down_y = y; }                 /* where this press began */
    px = x; py = y; down = d;
}

static int inside(int x, int y, int w, int h, int qx, int qy) { return qx >= x && qx < x + w && qy >= y && qy < y + h; }

void ds_press_scale(int x, int y, int w, int h, int *sx, int *sy)
{
    *sx = *sy = DS_Q;
    if (ds_prefs.reduce_motion) return;
    int pressed = down && inside(x, y, w, h, down_x, down_y) && inside(x, y, w, h, px, py);
    press_t *e = 0;
    for (int i = 0; i < MAXP; i++) if (tab[i].used && tab[i].x == x && tab[i].y == y && tab[i].w == w && tab[i].h == h) { e = &tab[i]; break; }
    if (!e) {
        if (!pressed) return;
        for (int i = 0; i < MAXP && !e; i++) if (!tab[i].used) e = &tab[i];
        if (!e) return;
        e->used = 1; e->x = x; e->y = y; e->w = w; e->h = h; e->ms = debugmon_uptime_ms();
        ds_anim_set(&e->sx, DS_Q); ds_anim_set(&e->sy, DS_Q);
    }
    uint32_t now = debugmon_uptime_ms();
    int dt = (int)(now - e->ms);
    if (dt > 250) dt = 250;
    e->ms = now;
    ds_spring_cfg_t c = ds_spring_preset(DS_SPRING_BOUNCY);
    ds_anim_to(&e->sx, pressed ? 67600 : DS_Q);                 /* Squish: 1.03 wide, 0.95 high: the volume stays */
    ds_anim_to(&e->sy, pressed ? 62300 : DS_Q);
    ds_anim_step(&e->sx, c, dt); ds_anim_step(&e->sy, c, dt);
    if (!pressed && ds_anim_done(&e->sx) && ds_anim_done(&e->sy)) { e->used = 0; return; }
    *sx = e->sx.x; *sy = e->sy.x;
}

int ds_press_busy(void)
{
    for (int i = 0; i < MAXP; i++) if (tab[i].used) return 1;
    return 0;
}
