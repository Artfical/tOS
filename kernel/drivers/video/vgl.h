#ifndef TOS_VGL_H
#define TOS_VGL_H

#include <stdint.h>

/* The kernel's own use of the host's graphics card (virgl): it makes a context, textures and shaders and draws with them, as Mesa does for a
 * program. The desktop uses it to put a picture together from layers while something moves (a window in the hand): the layers are textures made once,
 * and a frame is a few quads. Everything needs virtio_gpu_3d(); the calls say no (0 or negative) when the card is not there or refuses. */
int vgl_open(int w, int h);        /* the context, the shaders and the screen-sized render target; 0 = ready */
int vgl_ok(void);                  /* ready */
void vgl_close(void);              /* gives all of it up (the 2D screen is shown again) */

int vgl_tex_new(int w, int h, uint32_t **pixels);               /* a texture (B8G8R8A8) and the memory behind it, to fill: a handle (1..), or 0 */
int vgl_tex_up(int tex, int x, int y, int w, int h);            /* the rows of the memory in that box go to the host's copy: 0 = done */
void vgl_tex_free(int tex);

void vgl_begin(void);                                           /* a frame */
void vgl_quad(int tex, int dx, int dy, int dw, int dh, int sx, int sy, int sw, int sh, int alpha, int blend);   /* the texture's box to the screen's; alpha 0..255; blend 0 = opaque */
int vgl_show(void);                                             /* the frame is drawn and shown (the render target is the screen): 0 = done */
void vgl_hide(void);                                            /* the 2D screen is shown again, the whole of it */

#endif
