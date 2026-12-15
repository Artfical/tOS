#ifndef TOS_VIRTGPU_DRM_H
#define TOS_VIRTGPU_DRM_H

#include <stdint.h>

/* /dev/dri/renderD128: Linux's virtio_gpu DRM ioctls over a virtio-gpu whose host renders 3D (virgl); see virtgpu_drm.c */
int virtgpu_drm_ioctl(uint32_t req, uint64_t arg, int (*wr_ok)(uint64_t, uint64_t));   /* 0 ok, negative errno, 1 not a DRM ioctl */
uint32_t virtgpu_drm_page(uint64_t off);               /* the page at an mmap offset (handle << 28, plus the offset in the resource), or 0 */
void virtgpu_drm_release(uint32_t pid);                /* the resources and the context of a program that ends */

#endif
