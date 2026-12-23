/*
 * xm_fb0.h - Xmicro nanokernel GOP framebuffer ABI, version 1
 *
 * The kernel exposes /dev/fb0. Query this structure with ioctl(fd,
 * XM_FB_IOCTL_GETINFO, &info), then map it with mmap(..., MAP_SHARED, fd, 0).
 * All dimensions and size fields are in bytes/pixels as named.
 *
 * Pixel format values match UEFI GOP PixelFormat:
 *   0 = RGB-reserved-8, 1 = BGR-reserved-8, 2 = bitmask (masks[] valid).
 * This interface is specific to the current FreeBSD-numbered prototype ABI;
 * it is not the Linux fbdev ioctl ABI.
 */
#ifndef XM_FB0_H
#define XM_FB0_H
#include <stdint.h>

#define XM_FB_IOCTL_GETINFO UINT64_C(0x584D0001)

typedef struct xm_fb_info {
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t format;
    uint32_t reserved;
    uint32_t masks[4]; /* red, green, blue, reserved */
    uint64_t size;
} xm_fb_info_t;

#endif
