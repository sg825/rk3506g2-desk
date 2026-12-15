#ifndef HW_ORB_RGA_DISPLAY_H
#define HW_ORB_RGA_DISPLAY_H
#include <stddef.h>
#include <stdint.h>

struct orb_rga_stats {
    int ready;
    unsigned long long jobs, pixels, fallbacks, errors, total_us;
    char error[128];
};

#ifdef HWORB_USE_RGA
/* Returned mapping belongs to this backend, not malloc/free. Call close after
 * LVGL has stopped using it. No framebuffer allocation or modesetting occurs. */
void *orb_rga_open(size_t draw_bytes, unsigned fb_width, unsigned fb_height, unsigned fb_stride);
/* src_stride is bytes; map must be the mapping returned by open. Synchronous.
 * 1 means the rectangle was copied by RGA; 0 requests existing CPU fallback. */
int orb_rga_flush(const uint8_t *map, unsigned src_stride, int x1, int y1, int width, int height,
                  int landscape);
void orb_rga_close(void);
void orb_rga_get_stats(struct orb_rga_stats *stats);
#else
static inline void *orb_rga_open(size_t n, unsigned w, unsigned h, unsigned s) {
    (void)n;
    (void)w;
    (void)h;
    (void)s;
    return NULL;
}
static inline int orb_rga_flush(const uint8_t *p, unsigned s, int x, int y, int w, int h, int l) {
    (void)p;
    (void)s;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)l;
    return 0;
}
static inline void orb_rga_close(void) {}
static inline void orb_rga_get_stats(struct orb_rga_stats *s) {
    if (s)
        *s = (struct orb_rga_stats){.error = "RGA not enabled in this build"};
}
#endif
#endif
