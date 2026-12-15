/* SPDX-License-Identifier: MIT
 * Landscape clock. All drawing stays in the existing LVGL partial buffer;
 * the folding effect uses clipped objects, never full-screen image layers.
 */
#include "weather-data.h"
#define FLIP_TILE_W 92
#define FLIP_TILE_H 164
#define FLIP_HALF (FLIP_TILE_H / 2)
#define FLIP_DURATION 320u
#define FLIP_IDLE_MS 300000u

struct flip_digit {
    lv_obj_t *top, *bottom, *flap;
    lv_obj_t *top_text, *bottom_text, *flap_text;
    char value, next;
    int animating;
    uint64_t began;
    uint32_t top_color, bottom_color, text_color;
};
struct flip_clock {
    lv_timer_t *timer;
    lv_obj_t *content, *date, *status, *seconds;
    lv_obj_t *weather_icon, *weather_temp, *weather_condition, *weather_humidity, *weather_wind,
        *weather_stamp, *weather_source;
    struct flip_digit digits[6];
    int saved_brightness, view_brightness, dimmed;
    int offset_x, offset_y;
    uint64_t last_activity, next_shift;
    time_t displayed_time;
    unsigned flips, shift_index;
    int initialized;
    char text[7];
    struct weather_data weather;
    int weather_has_data, weather_pending, weather_failed, weather_fd, weather_eof, weather_preview;
    pid_t weather_pid;
    long weather_age_s;
    int64_t weather_updated;
    uint64_t weather_started, weather_next_fetch, weather_last_render;
    char weather_line[256];
    size_t weather_used;
};

#include "clock-weather.h"

static int flip_label_y(void) {
    /* Center the visible cap-height, rather than the font's ascender and
     * descender box. Segoe UI Bold 112 has an 80px '8', baseline extent -1. */
    return (FLIP_TILE_H + 80) / 2 - 1 - (orb_flip112.line_height - orb_flip112.base_line);
}

static void flip_set_char(lv_obj_t *obj, char value) {
    char text[2] = {value, 0};
    label_text(obj, text);
}

static lv_obj_t *flip_half_label(lv_obj_t *clip, int y, uint32_t color) {
    lv_obj_t *text = label(clip, 0, y, FLIP_TILE_W, "-", &orb_flip112, color);
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(text, 0, 0);
    lv_label_set_long_mode(text, LV_LABEL_LONG_CLIP);
    lv_obj_remove_flag(text, LV_OBJ_FLAG_CLICKABLE);
    return text;
}

static lv_obj_t *flip_clip(lv_obj_t *parent, int y, uint32_t color) {
    lv_obj_t *obj = panel(parent, 0, y, FLIP_TILE_W, FLIP_HALF, color, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    return obj;
}

static void flip_digit_create(struct flip_clock *clock, int index, int x) {
    struct flip_digit *digit = &clock->digits[index];
    digit->top_color = index < 2 ? 0xf1ddb8 : 0x5c3d2b;
    digit->bottom_color = index < 2 ? 0xe8cea4 : 0x4b3023;
    digit->text_color = index < 2 ? 0x523823 : 0xf0dfbf;
    lv_obj_t *tile = panel(clock->content, x, 83, FLIP_TILE_W, FLIP_TILE_H, digit->bottom_color, 8);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_clip_corner(tile, true, 0);
    digit->top = flip_clip(tile, 0, digit->top_color);
    digit->top_text = flip_half_label(digit->top, flip_label_y(), digit->text_color);
    digit->bottom = flip_clip(tile, FLIP_HALF, digit->bottom_color);
    digit->bottom_text =
        flip_half_label(digit->bottom, flip_label_y() - FLIP_HALF, digit->text_color);
    digit->flap = flip_clip(tile, 0, digit->top_color);
    digit->flap_text = flip_half_label(digit->flap, flip_label_y(), digit->text_color);
    lv_obj_add_flag(digit->flap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *seam = panel(tile, 0, FLIP_HALF - 1, FLIP_TILE_W, 2, 0x302015, 0);
    lv_obj_remove_flag(seam, LV_OBJ_FLAG_CLICKABLE);
    for (int side = 0; side < 2; side++) {
        lv_obj_t *hinge =
            panel(tile, side ? FLIP_TILE_W - 4 : 0, FLIP_HALF - 7, 4, 14, 0x99764b, 2);
        lv_obj_remove_flag(hinge, LV_OBJ_FLAG_CLICKABLE);
    }
    digit->value = digit->next = '-';
}

static void flip_digit_finish(struct flip_digit *digit) {
    digit->value = digit->next;
    if (!digit->top_text) {
        digit->animating = 0;
        return;
    }
    flip_set_char(digit->top_text, digit->value);
    flip_set_char(digit->bottom_text, digit->value);
    lv_obj_add_flag(digit->flap, LV_OBJ_FLAG_HIDDEN);
    digit->animating = 0;
}

static void flip_digit_begin(struct flip_clock *clock, struct flip_digit *digit, char value,
                             uint64_t now, int animate) {
    if (digit->animating)
        flip_digit_finish(digit);
    if (digit->value == value)
        return;
    digit->next = value;
    if (!digit->top_text) {
        flip_digit_finish(digit);
        return;
    }
    if (!animate) {
        flip_digit_finish(digit);
        return;
    }
    flip_set_char(digit->top_text, value);
    flip_set_char(digit->flap_text, digit->value);
    lv_obj_set_pos(digit->flap, 0, 0);
    lv_obj_set_height(digit->flap, FLIP_HALF);
    lv_obj_set_y(digit->flap_text, flip_label_y());
    lv_obj_set_style_bg_color(digit->flap, lv_color_hex(digit->top_color), 0);
    lv_obj_remove_flag(digit->flap, LV_OBJ_FLAG_HIDDEN);
    digit->began = now;
    digit->animating = 1;
    clock->flips++;
}

static void flip_digit_frame(struct flip_digit *digit, uint64_t now) {
    if (!digit->animating)
        return;
    uint64_t elapsed = now - digit->began;
    if (elapsed >= FLIP_DURATION) {
        flip_digit_finish(digit);
        return;
    }
    if (elapsed < FLIP_DURATION / 2) {
        int h = FLIP_HALF - (int)(elapsed * FLIP_HALF / (FLIP_DURATION / 2));
        if (h < 1)
            h = 1;
        lv_obj_set_y(digit->flap, FLIP_HALF - h);
        lv_obj_set_height(digit->flap, h);
        lv_obj_set_y(digit->flap_text, flip_label_y() - (FLIP_HALF - h));
    } else {
        int h = (int)((elapsed - FLIP_DURATION / 2) * FLIP_HALF / (FLIP_DURATION / 2));
        if (h < 1)
            h = 1;
        flip_set_char(digit->flap_text, digit->next);
        lv_obj_set_style_bg_color(digit->flap, lv_color_hex(digit->bottom_color), 0);
        lv_obj_set_y(digit->flap, FLIP_HALF);
        lv_obj_set_height(digit->flap, h);
        lv_obj_set_y(digit->flap_text, flip_label_y() - FLIP_HALF);
    }
}

static void flip_status(struct flip_clock *clock) {
    label_text(clock->status,
               clock->dimmed ? "防残影已调暗 · 轻触唤亮" : "每分钟微移 · 静置5分钟调暗");
}

/* Explicit clocks make midnight rollover, idle dimming and drift testable
 * without sleeping or changing the system's NTP-synchronized wall clock. */
static void flip_tick_at(struct flip_clock *clock, time_t wall, uint64_t now) {
    if (!clock->initialized || wall != clock->displayed_time) {
        struct tm local;
        localtime_r(&wall, &local);
        char text[32], date[128];
        int valid = local.tm_year + 1900 >= 2024;
        if (valid) {
            strftime(text, sizeof(text), "%H%M%S", &local);
            const char *days[] = {"日", "一", "二", "三", "四", "五", "六"};
            snprintf(date, sizeof(date), "%d.%02d.%02d  星期%s", local.tm_year + 1900,
                     local.tm_mon + 1, local.tm_mday, days[local.tm_wday]);
        } else {
            snprintf(text, sizeof(text), "------");
            snprintf(date, sizeof(date), "等待网络校时");
        }
        for (int i = 0; i < 6; i++)
            flip_digit_begin(clock, &clock->digits[i], text[i], now, clock->initialized && valid);
        memcpy(clock->text, text, 7);
        char seconds[16];
        snprintf(seconds, sizeof(seconds), "%c%c 秒", text[4], text[5]);
        label_text(clock->seconds, seconds);
        label_text(clock->date, date);
        clock->displayed_time = wall;
        clock->initialized = 1;
    }
    int animating = 0;
    for (int i = 0; i < 6; i++) {
        flip_digit_frame(&clock->digits[i], now);
        animating |= clock->digits[i].animating;
    }
    if (now >= clock->next_shift) {
        /* All content moves, including captions and controls. The 10px
         * reserved margin keeps every position inside the active glass. */
        static const int8_t shifts[][2] = {{0, 0},  {4, 2},  {8, 4},  {4, 8},   {0, 4},
                                           {-4, 8}, {-8, 4}, {-4, 0}, {-8, -4}, {-4, -8},
                                           {0, -4}, {4, -8}, {8, -4}, {4, 0}};
        clock->shift_index = (clock->shift_index + 1) % (sizeof(shifts) / sizeof(shifts[0]));
        clock->offset_x = shifts[clock->shift_index][0];
        clock->offset_y = shifts[clock->shift_index][1];
        lv_obj_set_pos(clock->content, 10 + clock->offset_x, 10 + clock->offset_y);
        clock->next_shift = now + 60000;
    }
    if (!clock->dimmed && now - clock->last_activity >= FLIP_IDLE_MS) {
        if (!set_brightness(clock->saved_brightness < 2 ? clock->saved_brightness : 2)) {
            clock->dimmed = 1;
            flip_status(clock);
        }
    }
    if (clock->timer)
        lv_timer_set_period(clock->timer, animating ? 16 : 100);
    flip_weather_tick(clock, wall, now);
}

static void flip_timer(lv_timer_t *timer) {
    struct flip_clock *clock = lv_timer_get_user_data(timer);
    flip_tick_at(clock, time(NULL), milliseconds());
}

static void flip_activity(void) {
    if (!app || !app->flip)
        return;
    struct flip_clock *clock = app->flip;
    clock->last_activity = milliseconds();
    if (clock->dimmed && !set_brightness(clock->view_brightness)) {
        clock->dimmed = 0;
        flip_status(clock);
    }
}

static void flip_round(lv_layer_t *l, int x, int y, int w, int h, int radius, uint32_t color,
                       uint32_t edge, int border) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = 255;
    d.radius = radius;
    d.border_color = lv_color_hex(edge);
    d.border_width = border;
    d.border_opa = 255;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(l, &d, &a);
}
static void flip_line(lv_layer_t *l, int x1, int y1, int x2, int y2, uint32_t color, int width) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = width;
    d.opa = 255;
    d.p1 = (lv_point_precise_t){x1, y1};
    d.p2 = (lv_point_precise_t){x2, y2};
    lv_draw_line(l, &d);
}
static void flip_circle(lv_layer_t *l, int x, int y, int r, uint32_t color, int width) {
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = (lv_point_t){x, y};
    d.radius = r;
    d.width = width;
    d.color = lv_color_hex(color);
    d.opa = 255;
    d.start_angle = 0;
    d.end_angle = 360;
    lv_draw_arc(l, &d);
}
static int flip_visible(lv_layer_t *l, int x, int y, int w, int h) {
    return x <= l->_clip_area.x2 && x + w > l->_clip_area.x1 && y <= l->_clip_area.y2 &&
           y + h > l->_clip_area.y1;
}
static void flip_screw(lv_layer_t *l, int x, int y) {
    flip_circle(l, x + 1, y + 2, 12, 0x735137, 12);
    flip_circle(l, x, y, 11, 0xddc9ac, 11);
    flip_circle(l, x, y, 9, 0x846a50, 2);
    flip_circle(l, x, y, 6, 0xbfa789, 6);
    flip_line(l, x - 3, y + 4, x + 3, y - 4, 0x654c37, 2);
}
static void flip_frame(lv_event_t *event) {
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(event), &a);
    lv_layer_t *l = lv_event_get_layer(event);
    int x = a.x1, y = a.y1;
    flip_round(l, x + 1, y + 1, 938, 338, 25, 0x765238, 0xe9d8ba, 2);
    flip_round(l, x + 5, y + 5, 930, 330, 22, 0xc0a385, 0x67442c, 2);
    flip_round(l, x + 9, y + 9, 922, 322, 20, 0x62432d, 0xf2dfbd, 2);
    flip_round(l, x + 13, y + 13, 914, 314, 17, 0xdec099, 0x926b47, 1);
    /* The leather is sparse native marks, not an image or hundreds of objects. */
    if (flip_visible(l, x + 15, y + 15, 910, 220)) {
        uint32_t g = 0x3506;
        for (int i = 0; i < 140; i++) {
            g = g * 1664525u + 1013904223u;
            int px = 23 + (int)((g >> 9) % 892);
            g = g * 1664525u + 1013904223u;
            int py = 21 + (int)((g >> 9) % 205);
            if (flip_visible(l, x + px, y + py, 4, 3)) {
                flip_line(l, x + px, y + py, x + px + 3, y + py + 1, i % 3 ? 0xe3c8a4 : 0xd1ae83,
                          1);
            }
        }
    }
    if (flip_visible(l, x + 13, y + 232, 914, 95)) {
        flip_round(l, x + 13, y + 232, 914, 95, 16, 0x774b32, 0x5b3926, 1);
        for (int xx = 29; xx < 914; xx += 10)
            flip_line(l, x + xx, y + 236, x + xx + 5, y + 236, 0xbf8d5b, 1);
        for (int i = 0; i < 94; i++) {
            int px = 24 + (i * 79) % 889, py = 246 + (i * 37) % 71;
            flip_line(l, x + px, y + py, x + px + 3, y + py - 2, i % 2 ? 0x805238 : 0x6d422c, 1);
        }
    }
    for (int ix = 0; ix < 2; ix++)
        for (int iy = 0; iy < 2; iy++) {
            int sx = x + (ix ? 907 : 32), sy = y + (iy ? 307 : 31);
            if (flip_visible(l, sx - 13, sy - 13, 28, 28))
                flip_screw(l, sx, sy);
        }
    if (flip_visible(l, x + 39, y + 72, 513, 191)) {
        flip_round(l, x + 41, y + 75, 510, 185, 17, 0x7c5941, 0x5b3927, 2);
        flip_round(l, x + 44, y + 74, 504, 181, 15, 0xc2a589, 0xf0dabe, 2);
        flip_round(l, x + 49, y + 79, 494, 172, 12, 0x291e16, 0x71533a, 2);
        for (int stack = 0; stack < 4; stack++) {
            flip_round(l, x + 62, y + 88 + stack * 2, 187, 166, 7, 0xbc9565, 0xd5b27f, 1);
            flip_round(l, x + 336, y + 88 + stack * 2, 187, 166, 7, 0x38251c, 0x714a32, 1);
        }
        for (int side = 0; side < 2; side++) {
            int gx = x + (side ? 545 : 40);
            flip_round(l, gx - 4, y + 148, 8, 38, 2, 0x4b3527, 0xa9875f, 1);
            for (int gy = 151; gy < 183; gy += 4)
                flip_line(l, gx - 3, y + gy, gx + 3, y + gy, 0xb59a78, 1);
        }
    }
    /* Brushed-metal spine, bridge and weighted oval-like pedestal. */
    if (flip_visible(l, x + 205, y + 50, 194, 253)) {
        flip_round(l, x + 207, y + 275, 190, 29, 14, 0x392b20, 0x36261a, 1);
        flip_round(l, x + 211, y + 265, 182, 35, 16, 0xc2ac91, 0x6e5740, 2);
        flip_round(l, x + 220, y + 258, 164, 24, 12, 0x977f65, 0xd3bda0, 1);
        flip_round(l, x + 273, y + 244, 57, 25, 6, 0xbca68a, 0x644b35, 2);
        flip_line(l, x + 280, y + 262, x + 323, y + 262, 0xf1ddbd, 2);
        flip_round(l, x + 235, y + 55, 135, 21, 4, 0xbda68a, 0x6e533b, 2);
        flip_line(l, x + 241, y + 56, x + 364, y + 56, 0xf1e0c5, 2);
        flip_round(l, x + 280, y + 51, 43, 203, 8, 0xb69c7f, 0x654b36, 2);
        for (int i = 0; i < 9; i++)
            flip_line(l, x + 285 + i * 3, y + 59, x + 285 + i * 3, y + 245,
                      i < 3   ? 0xd2bda0
                      : i < 6 ? 0xb69b7c
                              : 0x987d60,
                      2);
        flip_round(l, x + 277, y + 52, 49, 18, 4, 0xc8b498, 0x6f543d, 2);
        flip_line(l, x + 282, y + 54, x + 320, y + 54, 0xf2e0c3, 2);
        flip_round(l, x + 244, y + 69, 5, 21, 2, 0x957a5b, 0xd1b797, 1);
        flip_round(l, x + 355, y + 69, 5, 21, 2, 0x957a5b, 0xd1b797, 1);
    }
    if (flip_visible(l, x + 586, y + 59, 334, 235)) {
        flip_round(l, x + 587, y + 63, 332, 231, 17, 0x775134, 0x6a472e, 1);
        flip_round(l, x + 586, y + 59, 330, 230, 16, 0xf0d9b2, 0xc39967, 2);
        flip_round(l, x + 591, y + 64, 320, 220, 13, 0xefddbd, 0xf9e9cd, 1);
        flip_circle(l, x + 600, y + 73, 4, 0xd2aa68, 4);
        flip_circle(l, x + 902, y + 73, 4, 0xd2aa68, 4);
        for (int xx = 608; xx < 897; xx += 11)
            flip_line(l, x + xx, y + 215, x + xx + 6, y + 215, 0xc5ad87, 1);
        /* Thermometer shape is decorative; the numeric temperature is data. */
        flip_round(l, x + 885, y + 126, 13, 64, 6, 0xd4c8b5, 0xa9977f, 1);
        flip_round(l, x + 889, y + 132, 5, 49, 2, 0xf7ead4, 0xf7ead4, 0);
        flip_circle(l, x + 891, y + 190, 10, 0xd4c8b5, 10);
        flip_circle(l, x + 891, y + 190, 7, 0xb66b48, 7);
    }
}
static void flip_weather_icon_draw(lv_event_t *event) {
    struct flip_clock *c = lv_event_get_user_data(event);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(event), &a);
    lv_layer_t *l = lv_event_get_layer(event);
    int x = a.x1, y = a.y1, code = c->weather.code;
    if (!c->weather_has_data || !strcmp(weather_code_text(code), "未知天气")) {
        flip_circle(l, x + 42, y + 38, 24, 0xc4ae88, 2);
        flip_line(l, x + 29, y + 38, x + 55, y + 38, 0xb69b72, 3);
        return;
    }
    int clear = code == 0, cloud = code >= 1 && code <= 3,
        rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82),
        snow = (code >= 71 && code <= 77) || (code >= 85 && code <= 86),
        storm = code >= 95 && code <= 99, fog = code == 45 || code == 48;
    if (!(clear || cloud || rain || snow || storm || fog)) {
        flip_circle(l, x + 42, y + 38, 24, 0xc4ae88, 2);
        flip_line(l, x + 29, y + 38, x + 55, y + 38, 0xb69b72, 3);
        return;
    }
    if (clear || (cloud && code != 3)) {
        if (c->weather.is_day) {
            for (int i = 0; i < 8; i++) {
                double t = i * .7853981634;
                flip_line(l, x + 34 + (int)(26 * cos(t)), y + 30 + (int)(26 * sin(t)),
                          x + 34 + (int)(31 * cos(t)), y + 30 + (int)(31 * sin(t)), 0xdba039, 3);
            }
            flip_circle(l, x + 34, y + 30, 21, 0xe7ad47, 21);
            flip_circle(l, x + 32, y + 28, 17, 0xf4c66a, 17);
        } else {
            flip_circle(l, x + 34, y + 30, 22, 0xd0b686, 22);
            flip_circle(l, x + 43, y + 24, 19, 0xefddbd, 19);
        }
    }
    if (!clear) {
        uint32_t shade = storm ? 0x9d9e99 : 0xd8dbcf;
        flip_circle(l, x + 32, y + 48, 19, shade, 19);
        flip_circle(l, x + 55, y + 40, 23, shade, 23);
        flip_circle(l, x + 74, y + 51, 16, shade, 16);
        flip_round(l, x + 17, y + 48, 72, 19, 8, shade, shade, 0);
        flip_line(l, x + 29, y + 65, x + 77, y + 65, 0xafb6ac, 2);
        if (rain)
            for (int i = 0; i < 3; i++)
                flip_line(l, x + 28 + i * 22, y + 74, x + 24 + i * 22, y + 83, 0x7b9ea6, 3);
        if (snow)
            for (int i = 0; i < 3; i++) {
                int sx = x + 27 + i * 24;
                flip_line(l, sx - 4, y + 79, sx + 4, y + 79, 0x91a9ad, 2);
                flip_line(l, sx, y + 75, sx, y + 83, 0x91a9ad, 2);
            }
        if (storm) {
            flip_line(l, x + 49, y + 61, x + 40, y + 75, 0xd49a3c, 5);
            flip_line(l, x + 40, y + 75, x + 53, y + 75, 0xd49a3c, 5);
            flip_line(l, x + 53, y + 75, x + 43, y + 88, 0xd49a3c, 5);
        }
        if (fog)
            for (int i = 0; i < 3; i++)
                flip_line(l, x + 13, y + 72 + i * 6, x + 84, y + 72 + i * 6, 0xb7ae96, 2);
    }
}

static void flip_create(void) {
    struct flip_clock *clock = calloc(1, sizeof(*clock));
    if (!clock)
        abort();
    app->flip = clock;
    clock->saved_brightness = brightness;
    clock->view_brightness = brightness < 6 ? brightness : 6;
    clock->last_activity = milliseconds();
    clock->next_shift = clock->last_activity + 60000;
    set_brightness(clock->view_brightness);
    clock->content = panel(app->root, 10, 10, 940, 340, 0x000000, 0);
    lv_obj_remove_flag(clock->content, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(clock->content, flip_frame, LV_EVENT_DRAW_MAIN, NULL);
    app->back = button(clock->content, 50, 12, 72, 30, "返回", 0xcfac7c);
    lv_obj_set_style_radius(app->back, 6, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(app->back, 0), lv_color_hex(0x62442d), 0);
    lv_obj_set_style_outline_color(app->back, lv_color_hex(0x947047), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(app->back, 1, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(app->back, 2, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)HOME);
    lv_obj_t *title = label(clock->content, 163, 23, 360, "FLIP CLOCK  /  LOCAL TIME",
                            &lv_font_montserrat_16, 0x8c6741);
    lv_obj_set_style_text_letter_space(title, 3, 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    const int positions[] = {64, 156, 338, 430};
    for (int i = 0; i < 4; i++)
        flip_digit_create(clock, i, positions[i]);
    clock->digits[4].value = clock->digits[4].next = clock->digits[5].value =
        clock->digits[5].next = '-';
    clock->seconds = label(clock->content, 433, 275, 104, "-- 秒", &orb_font26, 0xebd4b1);
    lv_obj_set_style_text_align(clock->seconds, LV_TEXT_ALIGN_RIGHT, 0);
    label(clock->content, 608, 74, 280, WEATHER_LOCATION, &orb_font26, 0x61452d);
    clock->weather_icon = panel(clock->content, 601, 112, 96, 96, 0, 0);
    lv_obj_set_style_bg_opa(clock->weather_icon, 0, 0);
    lv_obj_remove_flag(clock->weather_icon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(clock->weather_icon, flip_weather_icon_draw, LV_EVENT_DRAW_MAIN, clock);
    clock->weather_condition =
        label(clock->content, 710, 111, 190, "获取天气中", &orb_font26, 0x62432a);
    lv_obj_set_height(clock->weather_condition, 34);
    lv_label_set_long_mode(clock->weather_condition, LV_LABEL_LONG_DOT);
    clock->weather_temp = label(clock->content, 699, 140, 141, "--", &orb_clock72, 0x62412b);
    lv_obj_set_height(clock->weather_temp, 79);
    lv_obj_set_style_text_align(clock->weather_temp, LV_TEXT_ALIGN_CENTER, 0);
    label(clock->content, 841, 158, 45, "°C", &orb_font26, 0x62412b);
    clock->weather_humidity =
        label(clock->content, 608, 224, 142, "湿度 --", &orb_font16, 0x755a3e);
    clock->weather_wind = label(clock->content, 755, 224, 145, "风力 --", &orb_font16, 0x755a3e);
    clock->weather_stamp = label(clock->content, 608, 243, 292, "", &orb_font16, 0x8a7050);
    lv_label_set_long_mode(clock->weather_stamp, LV_LABEL_LONG_DOT);
    lv_obj_set_height(clock->weather_stamp, 20);
    clock->weather_source =
        label(clock->content, 608, 262, 292, "open-meteo.com · 天气预估", &orb_font16, 0x9c805e);
    lv_obj_set_height(clock->weather_source, 19);
    lv_label_set_long_mode(clock->weather_source, LV_LABEL_LONG_DOT);
    clock->date = label(clock->content, 577, 292, 330, "", &orb_font26, 0xf0ddbf);
    lv_obj_set_style_text_align(clock->date, LV_TEXT_ALIGN_CENTER, 0);
    clock->status = label(clock->content, 49, 305, 495, "", &orb_font16, 0xc9a780);
    lv_obj_set_style_text_align(clock->status, LV_TEXT_ALIGN_CENTER, 0);
    flip_status(clock);
    flip_weather_init(clock, clock->last_activity);
    flip_tick_at(clock, time(NULL), clock->last_activity);
    clock->timer = lv_timer_create(flip_timer, 100, clock);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->back);
}

static void flip_destroy(void) {
    if (!app || !app->flip)
        return;
    struct flip_clock *clock = app->flip;
    if (clock->timer)
        lv_timer_delete(clock->timer);
    flip_weather_cancel(clock);
    if (set_brightness(clock->saved_brightness))
        log_event("CLOCK_BRIGHTNESS_RESTORE_FAILED", clock->saved_brightness);
    free(clock);
    app->flip = NULL;
}
