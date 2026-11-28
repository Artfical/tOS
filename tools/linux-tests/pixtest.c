/* pixman on its own: fill a picture, composite a solid colour, convert a colour; prints the pixels. Writes /tmp/pixtest.txt.
 *   gcc pixtest.c -o pixtest $(pkg-config --cflags --libs pixman-1) */
#include <pixman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    FILE *f = fopen("/tmp/pixtest.txt", "w");
    uint32_t buf[16 * 16];
    memset(buf, 0, sizeof buf);
    pixman_image_t *dst = pixman_image_create_bits(PIXMAN_x8r8g8b8, 16, 16, buf, 64);
    pixman_color_t yellow = { 0xFFFF, 0xFFFF, 0, 0xFFFF };
    pixman_rectangle16_t r = { 2, 2, 8, 8 };
    int ok = pixman_image_fill_rectangles(PIXMAN_OP_SRC, dst, &yellow, 1, &r);
    fprintf(f, "fill_rectangles SRC yellow: ok=%d pixel=%08x (want 00ffff00)\n", ok, buf[4 * 16 + 4]);
    pixman_image_t *solid = pixman_image_create_solid_fill(&yellow);
    pixman_image_composite32(PIXMAN_OP_SRC, solid, NULL, dst, 0, 0, 0, 0, 0, 12, 4, 4);
    fprintf(f, "composite solid SRC: pixel=%08x (want 00ffff00)\n", buf[13 * 16 + 1]);
    uint32_t red = 0xFFFF0000;
    pixman_fill(buf, 16, 32, 10, 10, 4, 4, red);
    fprintf(f, "pixman_fill red: pixel=%08x (want ffff0000)\n", buf[11 * 16 + 11]);
    pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, 4, 4, (uint32_t[16]){ 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF, 0xFF0000FF }, 16);
    pixman_image_composite32(PIXMAN_OP_OVER, src, NULL, dst, 0, 0, 0, 0, 11, 0, 4, 4);
    fprintf(f, "composite OVER blue: pixel=%08x (want 000000ff)\n", buf[1 * 16 + 12]);
    fclose(f);
    return 0;
}
