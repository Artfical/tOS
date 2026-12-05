#ifndef DS_DEMO_H
#define DS_DEMO_H

#include "gfx.h"
#include "ds.h"

/*
 * A small live demonstration of each animation a user can choose (ds_anim_defs): what System Settings shows when the pointer is over
 * an option, and what the clean videos of the catalog are recorded from. It is a plain function of time: the same t gives the same
 * picture, so it can be played, paused, slowed or stepped a frame at a time. The movements are a little larger than in the real thing
 * so they can be seen in a small box. Loops every DS_DEMO_LOOP ms.
 */
#define DS_DEMO_LOOP 2600

/* draws variant `variant` of animation `anim` into the box (x, y, w, h) at time t (ms into the loop); the caller sets the clip */
void ds_demo_draw(gfx_surface_t *s, int anim, int variant, int x, int y, int w, int h, int t);
/* the time that shows the animation at rest, for a still picture of it */
int ds_demo_poster_time(int anim);

#endif
