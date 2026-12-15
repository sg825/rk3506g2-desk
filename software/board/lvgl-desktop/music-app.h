/* SPDX-License-Identifier: MIT
 * Landscape vinyl UI. Audio and media time are supplied by the authenticated PC.
 * Only the active track's bounded lyric window lives in this page's allocation.
 */
#define MUSIC_AMBER 0xe3a45b
#define MUSIC_CREAM 0xf5dfb6
#define MUSIC_BRASS 0xa6814f
static uint32_t music_mix(uint32_t a, uint32_t b, unsigned amount) {
    if (amount > 255)
        amount = 255;
    unsigned r = (((a >> 16) & 255) * (255 - amount) + ((b >> 16) & 255) * amount) / 255;
    unsigned g = (((a >> 8) & 255) * (255 - amount) + ((b >> 8) & 255) * amount) / 255,
             bl = ((a & 255) * (255 - amount) + (b & 255) * amount) / 255;
    return (r << 16) | (g << 8) | bl;
}
static void music_round(lv_layer_t *l, int x, int y, int w, int h, int radius, uint32_t bg,
                        uint32_t border, int width) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(bg);
    d.bg_opa = 255;
    d.radius = radius;
    d.border_color = lv_color_hex(border);
    d.border_width = width;
    d.border_opa = 255;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(l, &d, &a);
}
static void music_screw(lv_layer_t *l, int x, int y, int r) {
    pc_circle(l, x + 1, y + 1, r, 0x17120d, r);
    pc_circle(l, x, y, r, 0x30251a, r);
    pc_circle(l, x, y, r - 2, 0x86633e, 1);
    pc_line(l, x - 2, y + 2, x + 2, y - 2, 0xb48b55, 1);
}
static int music_in_clip(lv_layer_t *l, int x, int y, int w, int h) {
    return x <= l->_clip_area.x2 && x + w > l->_clip_area.x1 && y <= l->_clip_area.y2 &&
           y + h > l->_clip_area.y1;
}
static void music_frame(lv_event_t *e) {
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *l = lv_event_get_layer(e);
    int x = a.x1, y = a.y1;
    /* Sparse deterministic grain: native draw commands, no texture allocation. */
    for (int yy = 3; yy < 360; yy += 9)
        if (music_in_clip(l, x, y + yy, 960, 1))
            pc_line(l, x, y + yy, x + 959, y + yy, yy % 2 ? 0x211a13 : 0x271e16, 1);
    /* Lyric-only invalidation must not enqueue hundreds of off-screen texture tasks. */
    if (music_in_clip(l, x + 11, y + 49, 318, 251)) {
        music_round(l, x + 11, y + 49, 317, 250, 9, 0x332319, 0x110f0c, 2);
        music_round(l, x + 14, y + 51, 310, 244, 8, 0xa77d50, 0xc49a69, 1);
        for (int i = 0; i < 59; i++) {
            int yy = 55 + i * 4;
            uint32_t c = music_mix(0xb48b5c, 0x956e46, (unsigned)(i * 255 / 58));
            pc_rect(l, x + 17, y + yy, 304, 4, c);
        }
        uint32_t grain = 0x3506;
        for (int i = 0; i < 210; i++) {
            grain = grain * 1664525u + 1013904223u;
            int gx = 19 + (int)((grain >> 8) % 298);
            grain = grain * 1664525u + 1013904223u;
            int gy = 56 + (int)((grain >> 8) % 232);
            pc_line(l, x + gx, y + gy, x + gx + 1 + (i % 3 == 0), y + gy,
                    i % 2 ? 0xbd9366 : 0x875e3b, 1);
        }
        for (int i = 0; i < 8; i++) {
            int yy = 73 + i * 26;
            pc_line(l, x + 20, y + yy, x + 27 + i % 3, y + yy + 1, 0xc39a69, 1);
            pc_line(l, x + 312 - i % 3, y + yy + 8, x + 320, y + yy + 7, 0x825a34, 1);
        }
        /* Scuffed corners and the shallow bevel of the paper-covered plinth. */
        pc_line(l, x + 24, y + 52, x + 97, y + 52, 0xddb583, 1);
        pc_line(l, x + 18, y + 63, x + 18, y + 276, 0xbb9160, 1);
        pc_line(l, x + 31, y + 294, x + 309, y + 294, 0x704b2b, 2);
        pc_line(l, x + 323, y + 66, x + 323, y + 284, 0x654528, 2);
        music_screw(l, x + 32, y + 69, 7);
        music_screw(l, x + 306, y + 281, 5);
    }
    if (music_in_clip(l, x + 334, y + 51, 614, 245)) {
        music_round(l, x + 334, y + 51, 613, 244, 10, 0x30291f, 0x0d0d0b, 2);
        music_round(l, x + 339, y + 56, 603, 234, 8, 0x171813, 0x785a35, 1);
        music_round(l, x + 343, y + 60, 595, 226, 6, 0x191a15, 0x080b08, 1);
        for (int yy = 65; yy < 283; yy += 6)
            if (music_in_clip(l, x + 347, y + yy, 587, 1))
                pc_line(l, x + 347, y + yy, x + 933, y + yy, 0x1d1e17, 1);
        music_screw(l, x + 344, y + 61, 3);
        music_screw(l, x + 936, y + 61, 3);
        music_screw(l, x + 344, y + 284, 3);
        music_screw(l, x + 936, y + 284, 3);
        /* Warm lyric light rail; only actual synchronized lyrics are emphasized. */
        music_round(l, x + 352, y + 174, 576, 39, 3, 0x2c271b, 0x2c271b, 0);
        pc_line(l, x + 356, y + 213, x + 924, y + 213, 0x674522, 1);
        pc_line(l, x + 373, y + 213, x + 907, y + 213, 0xa8753b, 1);
        pc_circle(l, x + 361, y + 213, 4, 0x77441d, 4);
        pc_circle(l, x + 361, y + 213, 2, 0xf9c67a, 2);
        pc_circle(l, x + 919, y + 213, 4, 0x77441d, 4);
        pc_circle(l, x + 919, y + 213, 2, 0xf9c67a, 2);
    }
    if (music_in_clip(l, x + 14, y + 303, 933, 47)) {
        music_round(l, x + 14, y + 303, 932, 46, 7, 0x242019, 0x5a4630, 1);
        pc_line(l, x + 23, y + 305, x + 936, y + 305, 0x3d3326, 1);
        pc_line(l, x + 182, y + 311, x + 182, y + 341, 0x413323, 1);
    }
    if (music_in_clip(l, x + 346, y + 25, 420, 2)) {
        pc_line(l, x + 346, y + 25, x + 765, y + 25, 0x57432c, 1);
        pc_line(l, x + 346, y + 26, x + 765, y + 26, 0x130f0b, 1);
    }
}
static void music_vinyl_draw(lv_event_t *e) {
    if (!pcui)
        return;
    struct pc_apps *p = pcui;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *l = lv_event_get_layer(e);
    int cx = a.x1 + 132, cy = a.y1 + 105, angle = (int)p->reel_angle;
    pc_circle(l, cx + 2, cy + 4, 110, 0x765334, 5);
    pc_circle(l, cx, cy, 109, 0x32271b, 3);
    pc_circle(l, cx, cy, 106, 0x090c0b, 106);
    pc_circle(l, cx, cy, 105, 0x4e493b, 1);
    pc_circle(l, cx, cy, 102, 0x151814, 2);
    /* Fixed reflected light plus moving pressing marks make real record motion readable. */
    for (int r = 42; r < 101; r += 2) {
        pc_circle(l, cx, cy, r, r % 4 ? 0x20221c : 0x191c17, 1);
        pc_arc(l, cx, cy, r, 204, 243, r % 4 ? 0x393a2e : 0x292d24, 1);
        pc_arc(l, cx, cy, r, 27, 63, 0x2b2c23, 1);
    }
    for (int i = 0; i < 3; i++) {
        pc_arc(l, cx, cy, 96 - i * 3, angle + 15, angle + 43, 0x6e5a3c, 1);
        pc_arc(l, cx, cy, 86 - i * 3, angle + 192, angle + 205, 0x454637, 1);
    }
    pc_circle(l, cx, cy, 40, 0x9b6b3d, 40);
    pc_circle(l, cx, cy, 39, 0xc39458, 1);
    pc_circle(l, cx, cy, 36, 0x6f492b, 1);
    for (int yy = -20; yy <= 20; yy += 4)
        pc_line(l, cx - 22, cy + yy, cx + 22, cy + yy, yy % 8 ? 0x99693b : 0xa57545, 1);
    pc_arc(l, cx, cy, 33, angle + 7, angle + 60, 0xc9a16b, 1);
    pc_arc(l, cx, cy, 33, angle + 187, angle + 240, 0x6e492a, 1);
    double phase = p->reel_angle * .01745329252;
    pc_circle(l, cx + (int)(27 * cos(phase)), cy + (int)(27 * sin(phase)), 2, 0xe2c08b, 2);
    pc_circle(l, cx, cy, 13, 0x392b1d, 13);
    pc_circle(l, cx, cy, 12, 0x624428, 1);
    pc_circle(l, cx, cy, 4, 0xd5b681, 4);
    pc_circle(l, cx, cy, 2, 0x937246, 2);
    /* Brass pivot, two-tone arm and ebony cartridge stay stationary. */
    int bx = a.x1 + 267, by = a.y1 + 24;
    pc_line(l, bx + 2, by + 4, bx - 7, by + 86, 0x67472c, 9);
    pc_line(l, bx - 7, by + 86, bx - 44, by + 143, 0x67472c, 9);
    pc_line(l, bx, by, bx - 9, by + 82, 0x8d7148, 7);
    pc_line(l, bx - 9, by + 82, bx - 46, by + 139, 0x8d7148, 7);
    pc_line(l, bx - 1, by, bx - 10, by + 82, 0xe1c08a, 2);
    pc_line(l, bx - 10, by + 82, bx - 47, by + 139, 0xe1c08a, 2);
    pc_circle(l, bx, by, 17, 0x4b3723, 17);
    pc_circle(l, bx, by, 15, 0xb58c54, 1);
    pc_circle(l, bx, by, 12, 0x25231b, 12);
    pc_circle(l, bx, by, 8, 0x6b5436, 1);
    pc_circle(l, bx, by, 3, 0xad8653, 3);
    pc_line(l, bx - 44, by + 133, bx - 54, by + 151, 0x181b16, 14);
    pc_line(l, bx - 49, by + 136, bx - 59, by + 151, 0x6c6046, 1);
    pc_line(l, bx - 54, by + 151, bx - 57, by + 156, 0xca9a55, 7);
    /* Bounded 24-band real-audio VU strip, amber to oxide-red at the high end. */
    music_round(l, a.x1 + 15, a.y1 + 217, 259, 18, 3, 0x30261a, 0x6d4e2e, 1);
    for (int i = 0; i < 24; i++)
        pc_rect(l, a.x1 + 23 + i * 244 / 24, a.y1 + 220, 7, 11, 0x493621);
    for (int i = 0; i < 24; i++) {
        int h = (int)(p->shown_bands[i] * 11), x = a.x1 + 23 + i * 244 / 24;
        uint32_t c = i < 18 ? music_mix(0xd09549, 0xf2c57b, i * 255 / 23) : 0xc96f39;
        if (h > 0) {
            pc_rect(l, x, a.y1 + 231 - h, 7, h, c);
            pc_rect(l, x, a.y1 + 231 - h, 7, 1, 0xf4d39c);
        }
    }
}
static void music_enabled(lv_obj_t *o, int enabled) {
    if (enabled)
        lv_obj_remove_state(o, LV_STATE_DISABLED);
    else
        lv_obj_add_state(o, LV_STATE_DISABLED);
}
static void music_cancel_edit(struct pc_apps *p) {
    p->music_edit = 0;
    lv_obj_remove_state(p->seek, LV_STATE_EDITED);
    lv_obj_remove_state(p->volume, LV_STATE_EDITED);
}
static void music_control_pressed(lv_event_t *e) {
    (void)e;
    if (pcui && pcui->music_edit)
        music_cancel_edit(pcui);
}
static void music_commit_slider(struct pc_apps *p, int volume) {
    if (p->stale)
        return;
    if (volume && p->can_volume) {
        pc_send_command("volume", lv_slider_get_value(p->volume));
        p->volume_hold = milliseconds() + 1200;
    }
    if (!volume && p->can_seek && p->position_known && p->seek_duration > 0 &&
        !strcmp(p->seek_track, p->track_id)) {
        pc_send_command("seek", p->seek_duration * lv_slider_get_value(p->seek) / 1000);
        p->seek_hold = milliseconds() + 1200;
    }
}
static void music_slider_event(lv_event_t *e) {
    if (!pcui)
        return;
    struct pc_apps *p = pcui;
    lv_obj_t *o = lv_event_get_target(e);
    int volume = o == p->volume;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        music_cancel_edit(p);
        if (volume)
            p->volume_drag = 1;
        else {
            p->seek_drag = 1;
            p->seek_duration = p->duration;
            snprintf(p->seek_track, sizeof(p->seek_track), "%s", p->track_id);
        }
    }
    if (code == LV_EVENT_VALUE_CHANGED) {
        char b[40];
        int v = lv_slider_get_value(o);
        if (volume) {
            snprintf(b, sizeof(b), "%d%%", v);
            label_text(p->volume_label, b);
        } else if (p->duration > 0) {
            int64_t ms = p->duration * v / 1000;
            snprintf(b, sizeof(b), "%02lld:%02lld", (long long)(ms / 60000),
                     (long long)(ms / 1000 % 60));
            label_text(p->elapsed, b);
        }
    }
    if (code == LV_EVENT_RELEASED) {
        if (volume)
            p->volume_drag = 0;
        else
            p->seek_drag = 0;
        music_commit_slider(p, volume);
    }
    if (code == LV_EVENT_PRESS_LOST) {
        p->volume_drag = p->seek_drag = 0;
    }
}
static lv_obj_t *music_slider(lv_obj_t *parent, int x, int y, int width, int range,
                              uint32_t color) {
    lv_obj_t *s = lv_slider_create(parent);
    lv_obj_remove_style_all(s);
    lv_obj_set_pos(s, x, y);
    lv_obj_set_size(s, width, 6);
    lv_slider_set_range(s, 0, range);
    lv_obj_set_style_radius(s, 5, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(0x493927), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, 255, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 5, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, 255, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(0xf3d7a4), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s, 255, LV_PART_KNOB);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 5, LV_PART_KNOB);
    lv_obj_set_style_border_color(s, lv_color_hex(color), LV_PART_KNOB);
    lv_obj_set_style_border_width(s, 2, LV_PART_KNOB);
    lv_obj_set_style_opa(s, 90, LV_STATE_DISABLED);
    lv_obj_set_style_outline_color(s, lv_color_hex(color), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(s, 1, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(s, 7, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(s, lv_color_hex(MUSIC_CREAM), LV_STATE_EDITED);
    lv_obj_set_style_outline_width(s, 2, LV_STATE_EDITED);
    lv_obj_set_ext_click_area(s, 12);
    lv_obj_add_event_cb(s, music_slider_event, LV_EVENT_ALL, NULL);
    lv_group_add_obj(focus, s);
    return s;
}
#define MUSIC_LYRIC_MS 420
static const int music_lyric_centers[6] = {8, 40, 76, 112, 146, 180};
static const int music_lyric_opacity[6] = {110, 185, 0, 185, 110, 0};
static double music_lyric_fade(double t) { return t < 0 ? 0 : t > 1 ? 1 : t; }
/* Six pooled small rows and two large emphasis overlays. text_opa blends glyphs
 * directly: no scaled label layers, frame buffers or per-lyric object allocation. */
static void music_lyric_pose(struct pc_apps *p, double q) {
    for (int i = 0; i < 6; i++) {
        int from = music_lyric_centers[i], to = i ? music_lyric_centers[i - 1] : -24;
        int alpha =
            p->lyrics_synced ? music_lyric_opacity[i] : (i == 2 ? 220 : music_lyric_opacity[i]);
        int end = i ? music_lyric_opacity[i - 1] : 0;
        int cy = from + (int)lround((to - from) * q);
        double opacity = alpha + (end - alpha) * q;
        /* Fade through the font change, never superimpose differently sized
         * copies of one word. The two large lines crossfade with each other. */
        if (p->lyrics_synced && i == 2)
            opacity = 185 * music_lyric_fade((q - .78) / .22);
        if (p->lyrics_synced && i == 3)
            opacity = 185 * (1 - music_lyric_fade(q / .22));
        lv_obj_set_y(p->lyrics[i], cy - 11);
        lv_obj_set_style_text_opa(p->lyrics[i], (lv_opa_t)lround(opacity), 0);
    }
    int old_y = 76 - (int)lround(36 * q), new_y = 112 - (int)lround(36 * q);
    lv_obj_set_y(p->lyric_focus[0], old_y - 19);
    lv_obj_set_y(p->lyric_focus[1], new_y - 19);
    lv_obj_set_style_text_opa(
        p->lyric_focus[0],
        p->lyrics_synced ? (lv_opa_t)lround(255 * (1 - music_lyric_fade(q / .78))) : 0, 0);
    lv_obj_set_style_text_opa(
        p->lyric_focus[1],
        p->lyrics_synced ? (lv_opa_t)lround(255 * music_lyric_fade((q - .22) / .78)) : 0, 0);
}
static void music_lyric_texts(struct pc_apps *p, int idx) {
    for (int i = 0; i < 6; i++) {
        int line = p->position_known ? idx + i - 2 : i;
        const char *s = line >= 0 && line < p->nlines ? p->lines[line].text : "";
        if (!p->nlines) {
            s = "";
            if (i == 2)
                s = p->lyric_status[0] ? p->lyric_status : "正在准备歌词";
        }
        label_text(p->lyrics[i], s);
    }
    label_text(p->lyric_focus[0], p->lyrics_synced && idx >= 0 ? p->lines[idx].text : "");
}
static void music_lyric_snap(struct pc_apps *p, int idx) {
    p->lyric_scrolling = 0;
    p->lyric_animation_at = 0;
    music_lyric_texts(p, idx);
    label_text(p->lyric_focus[1], "");
    music_lyric_pose(p, 0);
    if (p->timer)
        lv_timer_set_period(p->timer, 40);
}
static void music_lyric_tick(struct pc_apps *p, uint64_t now) {
    if (!p->lyric_scrolling)
        return;
    uint64_t dt = now >= p->lyric_animation_at ? now - p->lyric_animation_at : 0;
    if (dt >= MUSIC_LYRIC_MS) {
        /* Recycle only the row that has left the clipped viewport. All other
         * rows retain their text and reach the exact next resting positions. */
        lv_obj_t *old = p->lyrics[0];
        for (int i = 0; i < 5; i++)
            p->lyrics[i] = p->lyrics[i + 1];
        p->lyrics[5] = old;
        old = p->lyric_focus[0];
        p->lyric_focus[0] = p->lyric_focus[1];
        p->lyric_focus[1] = old;
        music_lyric_snap(p, p->lyric_index);
        return;
    }
    double t = (double)dt / MUSIC_LYRIC_MS, q = t * t * (3 - 2 * t);
    music_lyric_pose(p, q);
}
static void music_lyrics_update(struct pc_apps *p, int idx, int64_t pos, uint64_t now) {
    int synced = p->position_known && p->nlines > 0, was_synced = p->lyrics_synced;
    int64_t current_ms = idx >= 0 ? p->lines[idx].ms : -1;
    int same = p->lyric_ready && current_ms == p->shown_lyric_ms && synced == was_synced;
    int64_t elapsed = p->lyric_last_update && now >= p->lyric_last_update
                          ? (int64_t)(now - p->lyric_last_update)
                          : 0;
    int64_t jump =
        p->lyric_last_update ? pos - p->lyric_last_position - (p->playing ? elapsed : 0) : 0;
    int discontinuity = jump > 600 || jump < -600 || elapsed > 2000;
    int old_idx = -1;
    for (int i = 0; i < p->nlines; i++)
        if (p->lines[i].ms == p->shown_lyric_ms) {
            old_idx = i;
            break;
        }
    int animate = !same && p->lyric_ready && synced && was_synced && old_idx >= 0 &&
                  current_ms >= 0 && current_ms == p->next_lyric_ms && !p->lyric_scrolling &&
                  p->playing && !p->stale && !discontinuity && !p->seek_drag && now >= p->seek_hold;
    p->lyrics_synced = synced;
    p->lyric_index = idx;
    if (animate) {
        music_lyric_texts(p, old_idx);
        label_text(p->lyric_focus[1], p->lines[idx].text);
        p->lyric_scrolling = 1;
        p->lyric_animation_at = now;
        music_lyric_pose(p, 0);
        if (p->timer)
            lv_timer_set_period(p->timer, 16);
    } else if (!same || (p->lyric_scrolling && (p->stale || discontinuity)))
        music_lyric_snap(p, idx);
    else if (!p->lyric_scrolling)
        music_lyric_texts(p, idx);
    p->shown_lyric_ms = current_ms;
    p->next_lyric_ms = idx + 1 < p->nlines ? p->lines[idx + 1].ms : -1;
    p->lyric_ready = 1;
    p->lyric_last_position = pos;
    p->lyric_last_update = now;
}
static void music_update(struct pc_apps *p, uint64_t now) {
    label_text(p->title, p->media_available ? p->media_title : "等待电脑播放");
    label_text(p->artist, p->media_available ? p->media_artist : "电脑播放 · 蓝牙同步");
    int changed = strcmp(p->track_id, p->shown_track) != 0;
    if (changed) {
        snprintf(p->shown_track, sizeof(p->shown_track), "%s", p->track_id);
        p->lyric_ready = 0;
        p->lyric_scrolling = 0;
        p->lyric_animation_at = p->lyric_last_update = 0;
        p->seek_hold = 0;
        p->seek_drag = 0;
        p->displayed_position_valid = 0;
        if (p->music_edit == 1)
            music_cancel_edit(p);
    }
    int64_t pos =
        p->stale && p->displayed_position_valid ? p->displayed_position : pc_position(p, now);
    if (!p->stale) {
        p->displayed_position = pos;
        p->displayed_position_valid = 1;
    }
    int idx = -1;
    for (int i = 0; p->position_known && i < p->nlines; i++)
        if (p->lines[i].ms <= pos)
            idx = i;
        else
            break;
    music_lyrics_update(p, idx, pos, now);
    char b[288];
    if (!p->position_known) {
        label_text(p->elapsed, "--:--");
        lv_slider_set_value(p->seek, 0, LV_ANIM_OFF);
    } else {
        if (!p->seek_drag && !p->music_edit && now >= p->seek_hold) {
            snprintf(b, sizeof(b), "%02lld:%02lld", (long long)(pos / 60000),
                     (long long)(pos / 1000 % 60));
            label_text(p->elapsed, b);
            lv_slider_set_value(p->seek, p->duration ? 1000 * pos / p->duration : 0, LV_ANIM_OFF);
        }
    }
    /* Catalog duration is useful even when the player supplies no position. */
    if (p->duration > 0)
        snprintf(b, sizeof(b), "总 %02lld:%02lld", (long long)(p->duration / 60000),
                 (long long)(p->duration / 1000 % 60));
    else
        snprintf(b, sizeof(b), "总 --:--");
    label_text(p->duration_text, b);
    if (p->position_known && p->duration > 0) {
        int64_t left = p->duration - pos;
        if (left < 0)
            left = 0;
        snprintf(b, sizeof(b), "余 %02lld:%02lld", (long long)(left / 60000),
                 (long long)(left / 1000 % 60));
    } else
        snprintf(b, sizeof(b), "余 --:--");
    label_text(p->remaining_text, b);
    if (!p->volume_drag && !p->music_edit && now >= p->volume_hold) {
        if (isfinite(p->volume_pct)) {
            snprintf(b, sizeof(b), "%.0f%%", p->volume_pct);
            lv_slider_set_value(p->volume, (int)p->volume_pct, LV_ANIM_OFF);
        } else
            snprintf(b, sizeof(b), "--");
        label_text(p->volume_label, b);
    }
    label_text(lv_obj_get_child(p->play, 0), p->playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    music_enabled(p->play, !p->stale && p->can_play);
    music_enabled(p->previous, !p->stale && p->can_previous);
    music_enabled(p->next, !p->stale && p->can_next);
    music_enabled(p->seek, !p->stale && p->can_seek && p->position_known && p->duration > 0);
    music_enabled(p->volume, !p->stale && p->can_volume && isfinite(p->volume_pct));
    if (p->music_edit &&
        lv_obj_has_state(p->music_edit == 2 ? p->volume : p->seek, LV_STATE_DISABLED))
        music_cancel_edit(p);
    if (local_music_active(p))
        local_music_status(p, b, sizeof(b));
    else if (p->stale)
        snprintf(b, sizeof(b), "蓝牙已断开，等待电脑连接");
    else if (!p->position_known)
        snprintf(b, sizeof(b), "%s · %s · 歌词预览，未同步",
                 p->lyrics_cached     ? "歌词已缓存"
                 : p->lyric_status[0] ? p->lyric_status
                                      : "正在准备歌词",
                 p->audio_available ? "系统声音频谱" : "等待音频");
    else
        snprintf(b, sizeof(b), "%s · %s", p->lyrics_cached ? "当前歌曲歌词已缓存" : p->lyric_status,
                 p->audio_available
                     ? (strstr(p->audio_source, "System") ? "系统声音频谱" : "音乐频谱")
                     : "音频数据未提供");
    if (headless) {
        size_t len = strlen(b);
        snprintf(b + len, sizeof(b) - len, " · 界面测试数据");
    }
    label_text(p->status, b);
}
static void music_tick(struct pc_apps *p, uint64_t now) {
    if (!local_music_active(p) && now - p->last_music_open >= 2000) {
        pc_send_command("music_open", 0);
        p->last_music_open = now;
    }
    music_lyric_tick(p, now);
    if (p->last_music_draw && now - p->last_music_draw < 40)
        return;
    uint64_t dt = p->last_music_draw ? now - p->last_music_draw : now - p->animation_at;
    p->last_music_draw = now;
    int moving = p->playing && p->media_available && !p->stale;
    if (moving)
        p->reel_angle = fmod(p->reel_angle + dt * .2, 360);
    int audible = !p->stale && p->audio_available && (!p->playing_known || p->playing);
    double level = audible ? p->audio_level : 0;
    p->shown_level += (level - p->shown_level) * (level > p->shown_level ? .6 : .16);
    int dirty = moving || fabs(p->shown_level - level) > .002;
    for (int i = 0; i < 24; i++) {
        double v = audible ? p->audio_bands[i] : 0, old = p->shown_bands[i];
        p->shown_bands[i] += (v - old) * (v > old ? .65 : .18);
        if (fabs(old - p->shown_bands[i]) > .001)
            dirty = 1;
    }
    if (dirty)
        lv_obj_invalidate(p->vinyl);
}
static lv_obj_t *music_button(int x, int y, int w, int h, const char *symbol, const char *action) {
    int main = action && strcmp(action, "play_pause") == 0;
    lv_obj_t *b = button(app->root, x, y, w, h, symbol, main ? 0x78552e : 0x30271c);
    lv_obj_set_style_radius(b, h / 2, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(main ? 0xd4a66a : 0x705837), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(MUSIC_CREAM), 0);
    lv_obj_t *t = lv_obj_get_child(b, 0);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(MUSIC_CREAM), 0);
    lv_obj_set_style_opa(b, 80, LV_STATE_DISABLED);
    lv_obj_set_style_outline_color(b, lv_color_hex(MUSIC_AMBER), LV_STATE_FOCUSED);
    lv_obj_center(t);
    lv_obj_add_event_cb(b, pc_command, LV_EVENT_CLICKED, (void *)action);
    lv_obj_add_event_cb(b, music_control_pressed, LV_EVENT_PRESSED, NULL);
    lv_group_add_obj(focus, b);
    return b;
}
static void music_create(struct pc_apps *p) {
    lv_obj_set_style_bg_color(app->root, lv_color_hex(0x211a13), 0);
    lv_obj_add_event_cb(app->root, music_frame, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_set_pos(app->back, 18, 11);
    lv_obj_set_size(app->back, 60, 30);
    lv_obj_set_style_radius(app->back, 4, 0);
    lv_obj_set_style_bg_color(app->back, lv_color_hex(0x3c3020), 0);
    lv_obj_set_style_border_color(app->back, lv_color_hex(0x8b6942), 0);
    lv_obj_set_style_border_width(app->back, 1, 0);
    lv_obj_set_style_outline_color(app->back, lv_color_hex(MUSIC_AMBER), LV_STATE_FOCUSED);
    lv_obj_set_style_text_color(lv_obj_get_child(app->back, 0), lv_color_hex(MUSIC_CREAM), 0);
    label(app->root, 95, 10, 230, "VINYL MODE", &orb_font26, 0xd5b282);
    lv_obj_set_pos(p->clock, 791, 13);
    lv_obj_set_style_text_color(p->clock, lv_color_hex(0xc8ab7f), 0);
    local_music_add_button(p);
    p->vinyl = panel(app->root, 22, 56, 296, 237, 0, 0);
    lv_obj_set_style_bg_opa(p->vinyl, 0, 0);
    lv_obj_remove_flag(p->vinyl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p->vinyl, music_vinyl_draw, LV_EVENT_DRAW_MAIN, NULL);
    p->title = label(app->root, 357, 63, 568, "", &orb_font26, MUSIC_CREAM);
    lv_obj_set_height(p->title, 36);
    lv_label_set_long_mode(p->title, LV_LABEL_LONG_DOT);
    p->artist = label(app->root, 359, 96, 564, "", &orb_font16, 0xb4986c);
    lv_obj_set_height(p->artist, 23);
    lv_label_set_long_mode(p->artist, LV_LABEL_LONG_DOT);
    p->lyric_view = panel(app->root, 352, 117, 576, 155, 0, 0);
    lv_obj_set_style_bg_opa(p->lyric_view, 0, 0);
    lv_obj_remove_flag(p->lyric_view, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 6; i++) {
        p->lyrics[i] = label(p->lyric_view, 4, 0, 568, "", &orb_font16, MUSIC_CREAM);
        lv_obj_set_height(p->lyrics[i], 23);
        lv_label_set_long_mode(p->lyrics[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(p->lyrics[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    for (int i = 0; i < 2; i++) {
        p->lyric_focus[i] = label(p->lyric_view, 4, 0, 568, "", &orb_font26, MUSIC_CREAM);
        lv_obj_set_height(p->lyric_focus[i], 38);
        lv_label_set_long_mode(p->lyric_focus[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(p->lyric_focus[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_opa(p->lyric_focus[i], 0, 0);
    }
    p->status = label(app->root, 359, 273, 564, "", &orb_font16, 0xa08962);
    lv_obj_set_height(p->status, 20);
    lv_label_set_long_mode(p->status, LV_LABEL_LONG_DOT);
    p->previous = music_button(27, 310, 36, 32, LV_SYMBOL_PREV, "previous");
    p->play = music_button(77, 308, 40, 36, LV_SYMBOL_PLAY, "play_pause");
    p->next = music_button(131, 310, 36, 32, LV_SYMBOL_NEXT, "next");
    p->elapsed = label(app->root, 187, 316, 56, "--:--", &lv_font_montserrat_16, 0xe3c79a);
    p->duration_text = label(app->root, 697, 306, 73, "总 --:--", &orb_font16, 0xe3c79a);
    p->remaining_text = label(app->root, 697, 327, 73, "余 --:--", &orb_font16, 0xb49a70);
    p->seek = music_slider(app->root, 246, 323, 440, 1000, MUSIC_AMBER);
    label(app->root, 773, 317, 28, LV_SYMBOL_VOLUME_MAX, &lv_font_montserrat_16, 0xd5b788);
    p->volume_label = label(app->root, 884, 309, 50, "--", &orb_font16, 0xbfa373);
    lv_obj_set_style_text_align(p->volume_label, LV_TEXT_ALIGN_RIGHT, 0);
    p->volume = music_slider(app->root, 816, 334, 112, 100, MUSIC_AMBER);
    p->shown_lyric_ms = p->next_lyric_ms = -1;
    p->lyrics_synced = -1;
    pc_send_command("music_open", 0);
    p->last_music_open = milliseconds();
    music_tick(p, milliseconds());
}
/* Physical keys: menu toggles slider edit, up/down adjust, menu commits. */
static int music_menu(lv_obj_t *target) {
    struct pc_apps *p = pcui;
    if (!p || p->route != MUSIC)
        return 0;
    if (p->music_edit && target != (p->music_edit == 2 ? p->volume : p->seek))
        music_cancel_edit(p);
    if ((target != p->seek && target != p->volume) || lv_obj_has_state(target, LV_STATE_DISABLED)) {
        if (p->music_edit)
            music_cancel_edit(p);
        return 0;
    }
    if (!p->music_edit) {
        p->music_edit = target == p->volume ? 2 : 1;
        p->seek_duration = p->duration;
        snprintf(p->seek_track, sizeof(p->seek_track), "%s", p->track_id);
        lv_obj_add_state(target, LV_STATE_EDITED);
    } else {
        music_commit_slider(p, p->music_edit == 2);
        music_cancel_edit(p);
    }
    return 1;
}
static int music_navigate(int direction) {
    struct pc_apps *p = pcui;
    if (!p || p->route != MUSIC || !p->music_edit)
        return 0;
    lv_obj_t *s = p->music_edit == 2 ? p->volume : p->seek;
    if (lv_obj_has_state(s, LV_STATE_DISABLED)) {
        music_cancel_edit(p);
        return 0;
    }
    int step = p->music_edit == 2 ? 5 : p->duration > 0 ? (int)(5000 * 1000 / p->duration) : 10;
    if (step < 1)
        step = 1;
    lv_slider_set_value(s, lv_slider_get_value(s) + (direction < 0 ? -step : step), LV_ANIM_OFF);
    lv_obj_send_event(s, LV_EVENT_VALUE_CHANGED, NULL);
    return 1;
}
static int music_ui_self_test(void) {
    if (!headless || !pcui || pcui->route != MUSIC)
        return 1;
    struct pc_apps *p = pcui;
    lv_timer_pause(p->timer);
    uint64_t now = milliseconds();
    p->valid = p->media_available = p->playing = p->playing_known = p->position_known =
        p->can_seek = p->can_play = p->can_previous = p->can_volume = p->audio_available = 1;
    p->can_next = 0;
    p->stale = 0;
    p->received = p->animation_at = now;
    p->position = 1000;
    p->duration = 12000;
    p->volume_pct = 42;
    p->audio_level = .8;
    strcpy(p->track_id, "0123456789abcdef");
    p->nlines = 8;
    for (int i = 0; i < 8; i++) {
        p->lines[i].ms = i * 1000;
        snprintf(p->lines[i].text, 256, "Original test line %d", i);
    }
    for (int i = 0; i < 24; i++)
        p->audio_bands[i] = .6;
    music_update(p, now);
    music_tick(p, now + 40);
    if (p->reel_angle <= 0 || p->shown_bands[0] <= 0 ||
        strcmp(lv_label_get_text(p->lyrics[2]), "Original test line 1"))
        return 1;
    if (lv_obj_has_state(p->play, LV_STATE_DISABLED) ||
        !lv_obj_has_state(p->next, LV_STATE_DISABLED))
        return 1;
    if (strcmp(lv_label_get_text(p->duration_text), "总 00:12") ||
        strcmp(lv_label_get_text(p->remaining_text), "余 00:11"))
        return 1;
    p->position_known = 0;
    music_update(p, now);
    if (strcmp(lv_label_get_text(p->duration_text), "总 00:12") ||
        strcmp(lv_label_get_text(p->remaining_text), "余 --:--") ||
        strcmp(lv_label_get_text(p->elapsed), "--:--") ||
        !lv_obj_has_state(p->seek, LV_STATE_DISABLED))
        return 1;
    p->position_known = 1;
    music_update(p, now);
    double angle = p->reel_angle, level = p->shown_bands[0];
    p->playing = 0;
    p->animation_at = now + 40;
    music_tick(p, now + 80);
    if (p->reel_angle != angle || p->shown_bands[0] >= level)
        return 1;
    /* A natural boundary keeps both strings at their original visual positions.
     * Halfway they move monotonically and crossfade; only completion recycles. */
    p->playing = 1;
    p->position = 1960;
    p->received = now + 100;
    music_update(p, now + 100);
    p->position = 2000;
    p->received = now + 140;
    music_update(p, now + 140);
    music_tick(p, now + 140);
    lv_obj_update_layout(p->lyric_view);
    lv_obj_t *old_focus = p->lyric_focus[0], *incoming = p->lyric_focus[1];
    int first_y = lv_obj_get_y(incoming);
    if (!p->lyric_scrolling || strcmp(lv_label_get_text(old_focus), "Original test line 1") ||
        strcmp(lv_label_get_text(incoming), "Original test line 2") ||
        lv_obj_get_style_text_opa(incoming, 0) != 0)
        return 1;
    music_lyric_tick(p, now + 350);
    lv_obj_update_layout(p->lyric_view);
    int middle_y = lv_obj_get_y(incoming);
    unsigned alpha = lv_obj_get_style_text_opa(incoming, 0);
    if (middle_y >= first_y || middle_y <= 57 || alpha < 85 || alpha > 100 ||
        lv_obj_get_style_text_opa(old_focus, 0) < 85)
        return 1;
    if (lv_obj_get_style_text_opa(p->lyrics[2], 0) || lv_obj_get_style_text_opa(p->lyrics[3], 0))
        return 1;
    music_lyric_tick(p, now + 560);
    lv_obj_update_layout(p->lyric_view);
    if (p->lyric_scrolling || p->lyric_focus[0] != incoming || lv_obj_get_y(incoming) != 57 ||
        lv_obj_get_style_text_opa(incoming, 0) != 255 ||
        strcmp(lv_label_get_text(p->lyrics[2]), "Original test line 2"))
        return 1;
    p->playing = 0;
    music_lyric_tick(p, now + 900);
    if (p->lyric_scrolling || lv_obj_get_y(incoming) != 57 ||
        lv_obj_get_style_text_opa(incoming, 0) != 255)
        return 1;
    /* Seeking (even to the next timestamp) and track changes snap instead of
     * scrolling through unrelated lyrics or replaying an old animation. */
    p->playing = 1;
    p->position = 3990;
    p->received = now + 600;
    music_update(p, now + 600);
    if (p->lyric_scrolling || strcmp(lv_label_get_text(p->lyric_focus[0]), "Original test line 3"))
        return 1;
    strcpy(p->track_id, "1111111111111111");
    p->position = 4000;
    p->received = now + 640;
    music_update(p, now + 640);
    if (p->lyric_scrolling || strcmp(lv_label_get_text(p->lyric_focus[0]), "Original test line 4"))
        return 1;
    strcpy(p->seek_track, "fedcba9876543210");
    p->seek_duration = 12000;
    p->seek_hold = 0;
    music_commit_slider(p, 0);
    if (p->seek_hold)
        return 1;
    music_menu(p->seek);
    music_menu(p->volume);
    if (lv_obj_has_state(p->seek, LV_STATE_EDITED) || p->music_edit != 2)
        return 1;
    p->playing = 1;
    p->received = now;
    p->position = 3000;
    music_update(p, now + 4000);
    int64_t frozen = p->displayed_position;
    p->stale = 1;
    music_update(p, now + 7000);
    if (p->displayed_position != frozen || p->music_edit ||
        !lv_obj_has_state(p->seek, LV_STATE_DISABLED) ||
        !lv_obj_has_state(p->volume, LV_STATE_DISABLED) ||
        !lv_obj_has_state(p->play, LV_STATE_DISABLED))
        return 1;
    return 0;
}
