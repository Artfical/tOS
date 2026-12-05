#ifndef DS_PRESS_H
#define DS_PRESS_H

#include <stdint.h>

/*
 * The press of a button, for every button of the desktop and its apps at once (the Squish chosen in the Material Lab): while the pointer
 * is held on a button it gets a little wider and shorter, and springs back when let go. Buttons are drawn from scratch every frame, so this
 * remembers, by where a button is, how far its spring has got. The window manager says where the pointer is (ds_press_pointer, once a frame);
 * a button asks how much to scale itself (ds_press_scale) and draws itself there.
 */
void ds_press_pointer(int x, int y, int down);
/* the scale of the button at (x, y, w, h), Q16 each way (65536 = none); a button nobody holds costs a quick look through a short list */
void ds_press_scale(int x, int y, int w, int h, int *sx, int *sy);
/* 1 while a button is still springing: the desktop keeps drawing */
int ds_press_busy(void);

#endif
