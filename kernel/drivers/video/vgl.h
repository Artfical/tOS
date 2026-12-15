#ifndef TOS_VGL_H
#define TOS_VGL_H

#include <stdint.h>

/* The kernel's own use of the host's graphics card (virgl): it makes a context, textures and shaders and draws with them, as Mesa does for a
 * program, so that the desktop can be put together on the card. Needs virtio_gpu_3d(). */
int vgl_selftest(int w, int h);      /* draws a picture made in memory as a textured quad on a render target and shows that: 0 = every command was accepted */

#endif
