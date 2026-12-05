#ifndef BOCHS_H
#define BOCHS_H
#include <stdint.h>
#define VBE_DISPI_IOPORT_INDEX 0x01CE
#define VBE_DISPI_IOPORT_DATA 0x01CF
#define VBE_DISPI_INDEX_ID 0
#define VBE_DISPI_INDEX_XRES 1
#define VBE_DISPI_INDEX_YRES 2
#define VBE_DISPI_INDEX_BPP 3
#define VBE_DISPI_INDEX_ENABLE 4
#define VBE_DISPI_INDEX_BANK 5
#define VBE_DISPI_INDEX_VIRT_WIDTH 6
#define VBE_DISPI_INDEX_VIRT_HEIGHT 7
#define VBE_DISPI_INDEX_X_OFFSET 8
#define VBE_DISPI_INDEX_Y_OFFSET 9
#define VBE_DISPI_DISABLED 0x00
#define VBE_DISPI_ENABLED 0x01
#define VBE_DISPI_GETCAPS 0x02
#define VBE_DISPI_8BIT_DAC 0x20
#define VBE_DISPI_LFB_ENABLED 0x40
#define VBE_DISPI_NOCLEARMEM 0x80
#define VBE_DISPI_ID4 0xB0C4
#define VBE_DISPI_ID5 0xB0C5
typedef struct {
    int present;
    int width;
    int height;
    int bpp;
    int pitch;
    int is_vmware;
    uint32_t lfb;
    uint32_t fb_start;
    uint32_t fb_offset;
    uint32_t fifo;
    uint32_t fifo_size;
    uint16_t vmware_index_port;
    uint16_t vmware_value_port;
    uint32_t caps;              /* SVGA_REG_CAPABILITIES (VMware SVGA II, which VirtualBox's VMSVGA is too) */
    int hw_cursor;              /* the pointer is the device's own: moving it costs a few register writes, nothing is drawn */
    int cursor_shown;
    int is_virtio;              /* a virtio-gpu: the pixels are memory of ours, sent to the host a rectangle at a time */
} bochs_device_t;
int bochs_init(bochs_device_t *dev);
int bochs_set_mode(bochs_device_t *dev, int width, int height, int bpp);
uint16_t bochs_get_virt_width(void);
void bochs_put_pixel(bochs_device_t *dev, int x, int y, uint32_t color);
void bochs_update_rect(bochs_device_t *dev, int x, int y, int width, int height);
/* the hardware pointer (VMware SVGA II / VirtualBox VMSVGA): 0 = defined and on, -1 = the device has none (draw it yourself). argb: premultiplied, w * h pixels */
int  bochs_cursor_define(bochs_device_t *dev, const uint32_t *argb, int w, int h, int hotx, int hoty);
void bochs_cursor_move(bochs_device_t *dev, int x, int y);

/* Turns VBE back off. Unlike hand-rolled legacy VGA mode switching
 * (CRTC/Sequencer/Graphics Controller/Attribute Controller register
 * gymnastics -- fragile enough that a from-scratch mode 13h attempt
 * here left the screen corrupted on the way back to text mode), VBE
 * is a strict overlay on top of the legacy VGA state: disabling it
 * cleanly falls back to whatever text mode was already active
 * underneath, no manual register restore needed. */
void bochs_disable(void);

/* Whether *any* code path has switched the display into real VBE
 * pixel graphics (DOOM, vgatest, fbtest, SYS_GFX_INIT, ...) and hasn't
 * switched it back yet. GUI mode's desktop task (wm.c's
 * wm_desktop_tick()) checks this the same way it already checks
 * crash_screen_is_active() -- skip the tick entirely rather than
 * write 0xB8000 while some other task owns the display, so a
 * graphics-mode caller doesn't need its own bespoke window kind
 * (WIN_KIND_DOOM) just to keep the desktop from fighting it. */
void bochs_set_graphics_active(int active);
int  bochs_graphics_active(void);
#endif
