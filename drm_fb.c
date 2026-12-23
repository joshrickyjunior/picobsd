/*
 * drm_fb.c - Minimal libdrm example for /dev/dri/card1
 *
 * Creates a dumb framebuffer, fills it with pixels, and shows it
 * on the first connected connector with drmModeSetCrtc.
 *
 * Build: make
 * Run:   sudo ./drm_fb
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_mode.h>
#include <drm_fourcc.h>

#define DRM_DEVICE "/dev/dri/card1"

static void die(const char *msg)
{
    fprintf(stderr, "Error: %s: %s\n", msg, strerror(errno));
    exit(EXIT_FAILURE);
}

int main(void)
{
    int fd;
    drmModeRes *res = NULL;
    drmModeConnector *conn = NULL;
    drmModeEncoder *enc = NULL;
    drmModeCrtc *saved_crtc = NULL;

    int crtc_id = -1;
    uint32_t conn_id = 0;
    drmModeModeInfo mode;
    int width, height;

    struct drm_mode_create_dumb create = {0};
    struct drm_mode_map_dumb map = {0};
    uint32_t fb_id = 0;
    uint8_t *pixels = NULL;
    int ret = EXIT_FAILURE;

    /* 1. Open the DRM device. */
    fd = open(DRM_DEVICE, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        die("open " DRM_DEVICE);

    /* 2. Get device resources. */
    res = drmModeGetResources(fd);
    if (!res)
        die("drmModeGetResources");

    /* 3. Find a connected connector with a valid mode and encoder. */
    for (int i = 0; i < res->count_connectors && conn_id == 0; i++) {
        drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);
        if (!c)
            continue;

        if (c->connection == DRM_MODE_CONNECTED &&
            c->count_modes > 0 &&
            c->encoder_id != 0) {
            conn = c;
            conn_id = c->connector_id;
            mode = c->modes[0]; /* preferred mode */
        } else {
            drmModeFreeConnector(c);
        }
    }
    if (!conn) {
        fprintf(stderr, "No connected connector with a mode found.\n");
        goto cleanup;
    }

    /* 4. Find the encoder and a CRTC for this connector. */
    enc = drmModeGetEncoder(fd, conn->encoder_id);
    if (!enc) {
        fprintf(stderr, "drmModeGetEncoder failed.\n");
        goto cleanup;
    }
    crtc_id = enc->crtc_id;
    if (crtc_id == 0 && res->count_crtcs > 0)
        crtc_id = res->crtcs[0];
    if (crtc_id == 0) {
        fprintf(stderr, "No CRTC found.\n");
        goto cleanup;
    }

    printf("Connector %d, CRTC %d, mode %dx%d @ %d Hz\n",
           conn_id, crtc_id, mode.hdisplay, mode.vdisplay, mode.vrefresh);

    /* 5. Save the current CRTC state so we can restore it on exit. */
    saved_crtc = drmModeGetCrtc(fd, crtc_id);

    width = mode.hdisplay;
    height = mode.vdisplay;

    /* 6. Create a dumb buffer (32 bpp, XRGB8888). */
    create.width = width;
    create.height = height;
    create.bpp = 32;
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) < 0)
        die("DRM_IOCTL_MODE_CREATE_DUMB");

    if (drmModeAddFB(fd, width, height, 24, 32, create.pitch,
                     create.handle, &fb_id) != 0)
        die("drmModeAddFB");

    /* 7. Map the dumb buffer into our address space. */
    map.handle = create.handle;
    if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0)
        die("DRM_IOCTL_MODE_MAP_DUMB");

    pixels = mmap(NULL, create.size, PROT_READ | PROT_WRITE,
                  MAP_SHARED, fd, map.offset);
    if (pixels == MAP_FAILED) {
        pixels = NULL;
        die("mmap");
    }

    /* 8. Write pixels: vertical gradient from red to blue. */
    for (int y = 0; y < height; y++) {
        uint8_t g = (uint8_t)(255 * y / (height > 1 ? height - 1 : 1));
        for (int x = 0; x < width; x++) {
            uint8_t r = (uint8_t)(255 * x / (width > 1 ? width - 1 : 1));
            uint8_t b = (uint8_t)(255 - g);
            uint32_t color = ((uint32_t)r << 16) |
                             ((uint32_t)g << 8) |
                             (uint32_t)b;
            ((uint32_t *)(pixels + y * create.pitch))[x] = color;
        }
    }

    /* 9. Show the framebuffer on the CRTC. */
    if (drmModeSetCrtc(fd, crtc_id, fb_id, 0, 0,
                       &conn_id, 1, &mode) != 0)
        die("drmModeSetCrtc");

    printf("Framebuffer %u is shown on %s. Press Enter to exit.\n",
           fb_id, DRM_DEVICE);
    getchar();

    ret = EXIT_SUCCESS;

cleanup:
    /* 10. Restore the old CRTC state, then free resources. */
    if (saved_crtc) {
        drmModeSetCrtc(fd, saved_crtc->crtc_id, saved_crtc->buffer_id,
                       saved_crtc->x, saved_crtc->y,
                       &conn_id, 1, &saved_crtc->mode);
        drmModeFreeCrtc(saved_crtc);
    }
    if (pixels && create.size)
        munmap(pixels, create.size);
    if (fb_id)
        drmModeRmFB(fd, fb_id);
    if (create.handle) {
        struct drm_mode_destroy_dumb destroy = {0};
        destroy.handle = create.handle;
        drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
    if (enc)
        drmModeFreeEncoder(enc);
    if (conn)
        drmModeFreeConnector(conn);
    if (res)
        drmModeFreeResources(res);
    if (fd >= 0)
        close(fd);

    return ret;
}
