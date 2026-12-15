/* RK3506 RGA flush backend: one reused CMA draw buffer, existing fbcon FB.
 * The source is never imported from a malloc address: this RGA has no MMU.
 * All calls are synchronous on the LVGL thread. No modesets or new DRM FBs.
 */
#define _GNU_SOURCE
#include "rga-display.h"
#ifdef HWORB_USE_RGA
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/dma-buf.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include "im2d.h"

#ifndef DRM_IOCTL_MODE_GETFB2
#define DRM_IOCTL_MODE_GETFB2 DRM_IOWR(0xCE, struct drm_mode_fb_cmd2)
#endif
/* The compiler's old UAPI lacks dma-heap.h. This layout and ioctl match the
 * running SDK kernel's include/uapi/linux/dma-heap.h. */
struct orb_dma_heap_allocation {
    uint64_t len;
    uint32_t fd, fd_flags;
    uint64_t heap_flags;
};
#define ORB_DMA_HEAP_ALLOC _IOWR('H', 0, struct orb_dma_heap_allocation)
#define ORB_DRAW_WIDTH 960u
#define ORB_DRAW_HEIGHT 18u
#define ORB_DRAW_BYTES (ORB_DRAW_WIDTH * ORB_DRAW_HEIGHT * 4u)
#define ORB_PANEL_CROP 60u
#define ORB_XRGB8888 0x34325258u

static struct {
    int source_fd, destination_fd, cpu_write;
    rga_buffer_handle_t source_handle, destination_handle;
    uint8_t *map;
    size_t bytes;
    unsigned fb_width, fb_height, fb_stride;
    struct orb_rga_stats stats;
} g = {.source_fd = -1, .destination_fd = -1};

static int orb_ioctl(int fd, unsigned long request, void *arg) {
    int rc;
    do {
        rc = ioctl(fd, request, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

static unsigned long long orb_us(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t))
        return 0;
    return (unsigned long long)t.tv_sec * 1000000ull + t.tv_nsec / 1000u;
}

static void orb_failure(const char *operation, int code) {
    g.stats.ready = 0;
    g.stats.errors++;
    snprintf(g.stats.error, sizeof g.stats.error, "%s: %s (%d)", operation,
             code ? strerror(code) : "failed", code);
}

static int orb_source_sync(int begin) {
    struct dma_buf_sync s = {.flags = DMA_BUF_SYNC_WRITE |
                                      (begin ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END)};
    if (orb_ioctl(g.source_fd, DMA_BUF_IOCTL_SYNC, &s))
        return -1;
    g.cpu_write = begin;
    return 0;
}

/* Every GETFB2 handle is a new reference belonging to this DRM file. Export
 * the matching single-plane linear XRGB buffer, close each unique handle,
 * then close the DRM file. The exported dma-buf retains its own reference;
 * the original fbcon framebuffer retains ownership independently. */
static int orb_export_fb(unsigned width, unsigned height, unsigned stride) {
    int card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (card < 0)
        return -1;
    int result = -1, saved = ENOENT;
    struct drm_mode_card_res resources = {0};
    uint32_t crtcs[32] = {0};
    if (orb_ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &resources)) {
        saved = errno;
        goto done;
    }
    if (resources.count_crtcs > 32) {
        saved = EOVERFLOW;
        goto done;
    }
    resources.crtc_id_ptr = (uintptr_t)crtcs;
    resources.count_fbs = resources.count_connectors = resources.count_encoders = 0;
    if (orb_ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &resources)) {
        saved = errno;
        goto done;
    }
    if (resources.count_crtcs > 32) {
        saved = EOVERFLOW;
        goto done;
    }
    for (unsigned i = 0; i < resources.count_crtcs; ++i) {
        struct drm_mode_crtc crtc = {.crtc_id = crtcs[i]};
        if (orb_ioctl(card, DRM_IOCTL_MODE_GETCRTC, &crtc)) {
            saved = errno;
            continue;
        }
        if (!crtc.mode_valid || !crtc.fb_id)
            continue;
        struct drm_mode_fb_cmd2 fb = {.fb_id = crtc.fb_id};
        if (orb_ioctl(card, DRM_IOCTL_MODE_GETFB2, &fb)) {
            saved = errno;
            continue;
        }
        if (fb.width == width && fb.height == height && fb.pixel_format == ORB_XRGB8888 &&
            fb.pitches[0] == stride && fb.offsets[0] == 0 && fb.modifier[0] == 0 && fb.handles[0] &&
            !fb.handles[1] && !fb.handles[2] && !fb.handles[3]) {
            struct drm_prime_handle prime = {
                .handle = fb.handles[0], .flags = DRM_CLOEXEC | DRM_RDWR, .fd = -1};
            if (!orb_ioctl(card, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime))
                result = prime.fd;
            else
                saved = errno;
        } else
            saved = fb.handles[0] ? ENOTSUP : EACCES;
        for (unsigned p = 0; p < 4; ++p) {
            if (!fb.handles[p])
                continue;
            int duplicate = 0;
            for (unsigned j = 0; j < p; ++j)
                if (fb.handles[j] == fb.handles[p])
                    duplicate = 1;
            if (!duplicate) {
                struct drm_gem_close c = {.handle = fb.handles[p]};
                /* Closing card below also releases a handle if close fails. */
                (void)orb_ioctl(card, DRM_IOCTL_GEM_CLOSE, &c);
            }
        }
        if (result >= 0)
            break;
    }
done:
    close(card);
    if (result < 0)
        errno = saved;
    return result;
}

void orb_rga_close(void) {
    g.stats.ready = 0;
    if (g.source_fd >= 0 && g.cpu_write)
        (void)orb_source_sync(0);
    if (g.source_handle)
        releasebuffer_handle(g.source_handle);
    if (g.destination_handle)
        releasebuffer_handle(g.destination_handle);
    g.source_handle = g.destination_handle = 0;
    if (g.map)
        munmap(g.map, g.bytes);
    g.map = NULL;
    if (g.source_fd >= 0)
        close(g.source_fd);
    if (g.destination_fd >= 0)
        close(g.destination_fd);
    g.source_fd = g.destination_fd = -1;
    g.cpu_write = 0;
    g.bytes = 0;
}

void *orb_rga_open(size_t draw_bytes, unsigned fb_width, unsigned fb_height, unsigned fb_stride) {
    orb_rga_close();
    memset(&g.stats, 0, sizeof g.stats);
    const char *enabled = getenv("HWORB_RGA");
    if (enabled && !strcmp(enabled, "0")) {
        snprintf(g.stats.error, sizeof g.stats.error, "disabled by HWORB_RGA=0");
        return NULL;
    }
    if (draw_bytes != ORB_DRAW_BYTES || fb_width != 420 || fb_height != 960 ||
        fb_stride != fb_width * 4) {
        orb_failure("unsupported display/draw buffer geometry", EINVAL);
        return NULL;
    }
    if (access("/dev/rga", R_OK | W_OK)) {
        orb_failure("open /dev/rga", errno);
        return NULL;
    }
    g.fb_width = fb_width;
    g.fb_height = fb_height;
    g.fb_stride = fb_stride;
    g.bytes = draw_bytes;
    int heap = open("/dev/dma_heap/linux,cma", O_RDWR | O_CLOEXEC);
    if (heap < 0) {
        orb_failure("open CMA heap", errno);
        goto fail;
    }
    struct orb_dma_heap_allocation allocation = {.len = draw_bytes, .fd_flags = O_RDWR | O_CLOEXEC};
    int allocated = orb_ioctl(heap, ORB_DMA_HEAP_ALLOC, &allocation);
    int alloc_error = errno;
    close(heap);
    if (allocated) {
        orb_failure("allocate CMA draw buffer", alloc_error);
        goto fail;
    }
    g.source_fd = (int)allocation.fd;
    void *map = mmap(NULL, draw_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, g.source_fd, 0);
    if (map == MAP_FAILED) {
        orb_failure("map CMA draw buffer", errno);
        goto fail;
    }
    g.map = map;
    g.destination_fd = orb_export_fb(fb_width, fb_height, fb_stride);
    if (g.destination_fd < 0) {
        orb_failure("export existing DRM framebuffer", errno);
        goto fail;
    }
    im_handle_param_t source_param = {
        .width = ORB_DRAW_WIDTH, .height = ORB_DRAW_HEIGHT, .format = RK_FORMAT_BGRX_8888};
    im_handle_param_t destination_param = {
        .width = fb_stride / 4, .height = fb_height, .format = RK_FORMAT_BGRX_8888};
    g.source_handle = importbuffer_fd(g.source_fd, &source_param);
    if (!g.source_handle) {
        orb_failure("import RGA source DMA-BUF", errno);
        goto fail;
    }
    g.destination_handle = importbuffer_fd(g.destination_fd, &destination_param);
    if (!g.destination_handle) {
        orb_failure("import RGA destination DMA-BUF", errno);
        goto fail;
    }
    if (orb_source_sync(1)) {
        orb_failure("source CPU write begin", errno);
        goto fail;
    }
    g.stats.ready = 1;
    return g.map;
fail:
    orb_rga_close();
    return NULL;
}

int orb_rga_flush(const uint8_t *map, unsigned src_stride, int x1, int y1, int width, int height,
                  int landscape) {
    if (!g.stats.ready) {
        g.stats.fallbacks++;
        return 0;
    }
    unsigned visible_width = g.fb_width - ORB_PANEL_CROP;
    int logical_width = landscape ? (int)g.fb_height : (int)visible_width;
    int logical_height = landscape ? (int)visible_width : (int)g.fb_height;
    if (map != g.map || width <= 0 || height <= 0 || x1 < 0 || y1 < 0 || width > logical_width ||
        height > logical_height || x1 > logical_width - width || y1 > logical_height - height ||
        !src_stride || src_stride % 4 || src_stride / 4 < (unsigned)width ||
        (size_t)src_stride > g.bytes / (unsigned)height) {
        orb_failure("invalid RGA flush bounds", EINVAL);
        g.stats.fallbacks++;
        return 0;
    }
    if (width < 2 || height < 2 || (unsigned)width * (unsigned)height < 1024u) {
        g.stats.fallbacks++;
        return 0;
    }
    rga_buffer_t source = wrapbuffer_handle_t(g.source_handle, width, height, src_stride / 4,
                                              height, RK_FORMAT_BGRX_8888);
    rga_buffer_t destination =
        wrapbuffer_handle_t(g.destination_handle, g.fb_width, g.fb_height, g.fb_stride / 4,
                            g.fb_height, RK_FORMAT_BGRX_8888);
    rga_buffer_t empty = {0};
    im_rect source_rect = {.x = 0, .y = 0, .width = width, .height = height};
    im_rect destination_rect = {.x = landscape ? (int)g.fb_width - (y1 + height)
                                               : x1 + (int)ORB_PANEL_CROP,
                                .y = landscape ? x1 : y1,
                                .width = landscape ? height : width,
                                .height = landscape ? width : height};
    /* This SDK's rga_check_info rejects a rectangle origin of exactly one
     * pixel (im2d_impl.cpp), including destinations. It is a supported CPU
     * fallback case, not a reason to disable acceleration for later areas. */
    if (destination_rect.x == 1 || destination_rect.y == 1) {
        g.stats.fallbacks++;
        return 0;
    }
    im_rect empty_rect = {0};
    int usage = IM_SYNC | (landscape ? IM_HAL_TRANSFORM_ROT_90 : 0);
    unsigned long long started = orb_us();
    if (orb_source_sync(0)) {
        orb_failure("source CPU write end", errno);
        g.stats.fallbacks++;
        return 0;
    }
    IM_STATUS result =
        improcess(source, destination, empty, source_rect, destination_rect, empty_rect, usage);
    int sync_result = orb_source_sync(1);
    int sync_error = errno;
    unsigned long long ended = orb_us();
    if (ended >= started)
        g.stats.total_us += ended - started;
    if (result != IM_STATUS_SUCCESS) {
        g.stats.ready = 0;
        g.stats.errors++;
        snprintf(g.stats.error, sizeof g.stats.error, "RGA flush: %.100s (%d)",
                 imStrError_t(result), (int)result);
    }
    if (sync_result)
        orb_failure("source CPU write restart", sync_error);
    if (!g.stats.ready) {
        g.stats.fallbacks++;
        return 0;
    }
    g.stats.jobs++;
    g.stats.pixels += (unsigned)width * (unsigned)height;
    return 1;
}

void orb_rga_get_stats(struct orb_rga_stats *stats) {
    if (stats)
        *stats = g.stats;
}
#endif
