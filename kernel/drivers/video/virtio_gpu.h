#ifndef TOS_VIRTIO_GPU_H
#define TOS_VIRTIO_GPU_H

#include <stdint.h>
#include "pci.h"

int virtio_gpu_init(void);
void virtio_gpu_shutdown(void);

/* the 2D display of a virtio-gpu (QEMU's -vga virtio, virtio-gpu-pci; crosvm, UTM): 0 = ready */
int virtio_gpu_attach(const pci_device_t *p);
uint32_t virtio_gpu_pixels(void);                       /* physical address of the screen's pixels (rows are the mode's width), 0 = none */
int virtio_gpu_set_mode(int w, int h);
void virtio_gpu_flush(int x, int y, int w, int h);      /* the changed rectangle goes to the host (not waited for) */
uint64_t virtio_gpu_fence_sent(void);                   /* the newest frame sent, and the newest the host has finished (a page flip is done when done >= its sent) */
uint64_t virtio_gpu_fence_done(void);
void virtio_gpu_wait_idle(void);                        /* everything sent has been done by the device */
int virtio_gpu_cursor_define(const uint32_t *argb, int w, int h, int hotx, int hoty);   /* premultiplied */
void virtio_gpu_cursor_move(int x, int y);              /* the hotspot's place */

#endif
