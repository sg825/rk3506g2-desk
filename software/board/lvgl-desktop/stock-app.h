/* SPDX-License-Identifier: MIT
 * Landscape market viewer. UI-owned timer/process/arrays are released on exit.
 */
#include "stock-data.h"
#include "quote-data.h"
#define STOCK_PAPER 0xf0dfbf
#define STOCK_CARD 0xf6e9cd
#define STOCK_INK 0x4f3325
#define STOCK_MUTED 0x8c6b4c
#define STOCK_RULE 0xc8aa7f
#define STOCK_RED 0x923e30
#define STOCK_GREEN 0x315d43
#define STOCK_CHART_LEFT 7
#define STOCK_CHART_RIGHT 85
#define STOCK_VISIBLE_BARS 60
struct stock_flip {
    lv_obj_t *top, *bottom, *flap, *top_text, *bottom_text, *flap_text;
    char value[24], next[24];
    uint64_t began;
    int animating;
};
struct stock_app {
    lv_timer_t *timer;
    lv_obj_t *list, *name, *price, *quote_note, *status, *chart, *range, *dialog, *input,
        *market_button;
    lv_obj_t *add_button, *delete_button, *quote_status;
    lv_obj_t *row_name[STOCK_MAX_WATCH], *row_code[STOCK_MAX_WATCH], *row_price[STOCK_MAX_WATCH],
        *row_change[STOCK_MAX_WATCH];
    lv_obj_t *index_change[3], *index_stamp[3];
    struct stock_flip index_flip[3];
    lv_obj_t *period_buttons[4], *period_hint, *axis[3], *time_axis[3];
    char watch[STOCK_MAX_WATCH][9];
    int watch_count, selected, interval, market;
    int fd, complete, failed, request, selected_bar, child_done, child_status;
    pid_t pid;
    uint64_t began, next_fetch;
    char line[512];
    size_t used;
    struct stock_data data, pending;
    struct quote_batch quotes;
    char quote_expected[QUOTE_MAX_RECORDS][9];
    int quote_expected_count;
    int quote_fd, quote_pending, quote_failed, quote_request, quote_preview;
    pid_t quote_pid;
    uint64_t quote_began, quote_next_fetch, quote_last_age;
    char quote_output[QUOTE_OUTPUT_MAX + 1];
    size_t quote_used;
    uint32_t refreshes, quote_refreshes;
};
static struct stock_app *stocks;
static const char stock_index_codes[3][9] = {"sh000001", "sz399001", "sz399006"};
static void stock_start(uint64_t now);
static void stock_rebuild_list(void);
static void stock_focus(void);
static void stock_close_dialog(void);
static void stock_refresh_quotes(int animate);
static void stock_quotes_cancel(void);
static void stock_quotes_tick(uint64_t now);
static const struct quote_record *stock_quote_find(const char *code);
static const char *stock_period_text(int interval) {
    return interval == 1 ? "分时" : interval == 5 ? "5分钟" : interval == 60 ? "60分钟" : "日K";
}
static void stock_cancel(void) {
    if (!stocks)
        return;
    if (stocks->fd >= 0) {
        close(stocks->fd);
        stocks->fd = -1;
    }
    if (stocks->pid > 0) {
        kill(stocks->pid, SIGKILL);
        while (waitpid(stocks->pid, NULL, 0) < 0 && errno == EINTR) {
        }
        stocks->pid = 0;
    }
    stocks->child_done = 0;
}
static int stock_watch_save(void) {
    if (headless)
        return 0;
    const char *path = "/etc/hw-orb-stocks.conf", *temp = "/etc/hw-orb-stocks.conf.new";
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    char data[STOCK_MAX_WATCH * 9 + 32];
    size_t used = 0;
    for (int i = 0; i < stocks->watch_count; i++)
        used += (size_t)snprintf(data + used, sizeof(data) - used, "%s\n", stocks->watch[i]);
    int ok = write(fd, data, used) == (ssize_t)used && fsync(fd) == 0;
    close(fd);
    if (ok && rename(temp, path) == 0)
        return 0;
    unlink(temp);
    return -1;
}
static void stock_watch_load(void) {
    char b[512];
    if (!headless && read_text("/etc/hw-orb-stocks.conf", b, sizeof(b)) >= 0) {
        char *save = NULL;
        for (char *s = strtok_r(b, "\n\r", &save); s && stocks->watch_count < STOCK_MAX_WATCH;
             s = strtok_r(NULL, "\n\r", &save)) {
            if (!stock_valid_code(s))
                continue;
            int duplicate = 0;
            for (int i = 0; i < stocks->watch_count; i++)
                if (!strcmp(stocks->watch[i], s))
                    duplicate = 1;
            if (!duplicate)
                strcpy(stocks->watch[stocks->watch_count++], s);
        }
    } else {
        /* A market index is the initial overview, never a buy recommendation. */
        strcpy(stocks->watch[0], "sh000001");
        stocks->watch_count = 1;
    }
}
static void stock_line_draw(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color,
                            int width) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    d.color = lv_color_hex(color);
    d.width = width;
    lv_draw_line(layer, &d);
}
static void stock_rect_draw(lv_layer_t *layer, int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0)
        return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &a);
}
static int stock_visible(lv_layer_t *l, int x, int y, int w, int h) {
    return x <= l->_clip_area.x2 && y <= l->_clip_area.y2 && x + w > l->_clip_area.x1 &&
           y + h > l->_clip_area.y1;
}
static void stock_frame_draw(lv_event_t *event) {
    lv_layer_t *l = lv_event_get_layer(event);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(event), &a);
    int x = a.x1, y = a.y1;
    stock_line_draw(l, x + 213, y + 49, x + 213, y + 330, STOCK_RULE, 1);
    stock_line_draw(l, x + 711, y + 49, x + 711, y + 330, STOCK_RULE, 1);
    stock_line_draw(l, x + 218, y + 43, x + 704, y + 43, 0xb38e64, 1);
    uint32_t seed = 0x3506;
    /* Sparse deterministic paper fibres. Chart coordinates are never jittered. */
    for (int i = 0; i < 125; i++) {
        seed = seed * 1664525u + 1013904223u;
        int px = 14 + (int)((seed >> 9) % 932);
        seed = seed * 1664525u + 1013904223u;
        int py = 12 + (int)((seed >> 9) % 336);
        if (stock_visible(l, x + px, y + py, 3, 2))
            stock_line_draw(l, x + px, y + py, x + px + 2, y + py, i % 3 ? 0xe6d0a9 : 0xe0c6a0, 1);
    }
}
static void stock_style_button(lv_obj_t *b, uint32_t fill) {
    lv_obj_set_style_radius(b, 4, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(fill), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(0xd1b58a), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xb9976c), 0);
    lv_obj_set_style_outline_color(b, lv_color_hex(0x855b37), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(b, 1, LV_STATE_FOCUSED);
    if (lv_obj_get_child_count(b)) {
        lv_obj_t *t = lv_obj_get_child(b, 0);
        lv_obj_set_style_text_color(t, lv_color_hex(STOCK_INK), 0);
        lv_obj_set_style_text_font(t, &orb_font16, 0);
        lv_obj_center(t);
    }
}
static void stock_flip_finish(struct stock_flip *f) {
    strcpy(f->value, f->next);
    label_text(f->top_text, f->value);
    label_text(f->bottom_text, f->value);
    lv_obj_add_flag(f->flap, LV_OBJ_FLAG_HIDDEN);
    f->animating = 0;
}
static void stock_flip_set(struct stock_flip *f, const char *value, uint64_t now, int animate) {
    if (f->animating)
        stock_flip_finish(f);
    if (!strcmp(f->value, value))
        return;
    snprintf(f->next, sizeof(f->next), "%s", value);
    if (!animate || !f->value[0] || !strcmp(f->value, "--") || !strcmp(value, "--")) {
        stock_flip_finish(f);
        return;
    }
    label_text(f->top_text, value);
    label_text(f->flap_text, f->value);
    lv_obj_set_pos(f->flap, 0, 0);
    lv_obj_set_height(f->flap, 20);
    lv_obj_set_y(f->flap_text, -1);
    lv_obj_set_style_bg_color(f->flap, lv_color_hex(0xf1e2c2), 0);
    lv_obj_remove_flag(f->flap, LV_OBJ_FLAG_HIDDEN);
    f->began = now;
    f->animating = 1;
}
static int stock_flip_frame(struct stock_flip *f, uint64_t now) {
    if (!f->animating)
        return 0;
    uint64_t elapsed = now >= f->began ? now - f->began : 0;
    if (elapsed >= 300) {
        stock_flip_finish(f);
        return 0;
    }
    if (elapsed < 150) {
        int h = 20 - (int)(elapsed * 20 / 150);
        if (h < 1)
            h = 1;
        lv_obj_set_y(f->flap, 20 - h);
        lv_obj_set_height(f->flap, h);
        lv_obj_set_y(f->flap_text, -1 - (20 - h));
    } else {
        int h = (int)((elapsed - 150) * 20 / 150);
        if (h < 1)
            h = 1;
        label_text(f->flap_text, f->next);
        lv_obj_set_style_bg_color(f->flap, lv_color_hex(0xe9d4ae), 0);
        lv_obj_set_y(f->flap, 20);
        lv_obj_set_height(f->flap, h);
        lv_obj_set_y(f->flap_text, -21);
    }
    return 1;
}
static void stock_flip_create(lv_obj_t *card, struct stock_flip *f) {
    lv_obj_t *deck = panel(card, 8, 25, 210, 40, 0xe9d4ae, 4);
    lv_obj_remove_flag(deck, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_clip_corner(deck, true, 0);
    f->top = panel(deck, 0, 0, 210, 20, 0xf1e2c2, 0);
    f->bottom = panel(deck, 0, 20, 210, 20, 0xe9d4ae, 0);
    f->flap = panel(deck, 0, 0, 210, 20, 0xf1e2c2, 0);
    lv_obj_t *clips[] = {f->top, f->bottom, f->flap};
    lv_obj_t **texts[] = {&f->top_text, &f->bottom_text, &f->flap_text};
    for (int i = 0; i < 3; i++) {
        lv_obj_remove_flag(clips[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(clips[i], LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        *texts[i] =
            label(clips[i], 0, i == 1 ? -21 : -1, 210, "--", &lv_font_montserrat_32, 0x30271e);
        lv_obj_set_style_text_align(*texts[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_line_space(*texts[i], 0, 0);
        lv_obj_remove_flag(*texts[i], LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *seam = panel(deck, 0, 19, 210, 1, 0xb7996f, 0);
    lv_obj_remove_flag(seam, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *hinge = panel(deck, i ? 206 : 0, 16, 4, 8, 0x90704d, 1);
        lv_obj_remove_flag(hinge, LV_OBJ_FLAG_CLICKABLE);
    }
    strcpy(f->next, "--");
    stock_flip_finish(f);
}
static int stock_first_bar(void) {
    return stocks->interval == 1                     ? 0
           : stocks->data.count > STOCK_VISIBLE_BARS ? stocks->data.count - STOCK_VISIBLE_BARS
                                                     : 0;
}
static int stock_minute_x(const char *date) {
    int hour = 0, minute = 0;
    if (strlen(date) != 16 || sscanf(date + 11, "%d:%d", &hour, &minute) != 2)
        return -1;
    int t = hour * 60 + minute;
    if (t >= 570 && t <= 690)
        return t - 570;
    if (t >= 780 && t <= 900)
        return t - 660;
    return -1;
}
static void stock_price_range(int first, double *low, double *high) {
    *low = stocks->data.bars[first].low;
    *high = stocks->data.bars[first].high;
    for (int i = first; i < stocks->data.count; i++) {
        struct stock_bar *b = &stocks->data.bars[i];
        if (b->low < *low)
            *low = b->low;
        if (b->high > *high)
            *high = b->high;
    }
    if (stocks->interval == 1 && stocks->data.prev_close > 0) {
        if (stocks->data.prev_close < *low)
            *low = stocks->data.prev_close;
        if (stocks->data.prev_close > *high)
            *high = stocks->data.prev_close;
    }
    double margin = (*high - *low) * .08;
    if (margin < .01)
        margin = .01;
    *low -= margin;
    *high += margin;
}
static void stock_chart_draw(lv_event_t *event) {
    if (!stocks)
        return;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t a;
    lv_obj_get_coords(stocks->chart, &a);
    int line_mode = stocks->interval == 1;
    int left = a.x1 + STOCK_CHART_LEFT, top = a.y1 + 8,
        w = lv_area_get_width(&a) - STOCK_CHART_RIGHT - STOCK_CHART_LEFT,
        h = lv_area_get_height(&a) - (line_mode ? 60 : 47);
    for (int i = 0; i < 5; i++)
        stock_line_draw(layer, left, top + i * h / 4, left + w, top + i * h / 4, 0xd2bb94, 1);
    for (int i = 0; i < 5; i++)
        stock_line_draw(layer, left + i * w / 4, top, left + i * w / 4, top + h + 30, 0xddc8a4, 1);
    int first = stock_first_bar(), n = stocks->data.count - first;
    if (!n)
        return;
    double low, high, maxvol = 1;
    stock_price_range(first, &low, &high);
    for (int i = first; i < stocks->data.count; i++)
        if (stocks->data.bars[i].volume > maxvol)
            maxvol = stocks->data.bars[i].volume;
    double step = (double)w / n;
    int bw = (int)(step * 0.68);
    if (bw < 2)
        bw = 2;
    if (bw > 14)
        bw = 14;
    if (line_mode) {
        if (stocks->data.prev_close > 0) {
            int y = top + (int)((high - stocks->data.prev_close) / (high - low) * h);
            for (int x = 0; x < w; x += 8)
                stock_line_draw(layer, left + x, y, left + x + 3, y, 0xb09573, 1);
        }
        int px = 0, py = 0;
        for (int i = 0; i < n; i++) {
            struct stock_bar *b = &stocks->data.bars[i];
            int minute = stock_minute_x(b->date);
            if (minute < 0)
                continue;
            int x = left + minute * w / 240, y = top + (int)((high - b->close) / (high - low) * h);
            if (i)
                stock_line_draw(layer, px, py, x, y, 0x785039, 3);
            px = x;
            py = y;
            if (b->volume > 0) {
                int vh = (int)(b->volume / maxvol * 22);
                if (vh < 1)
                    vh = 1;
                stock_rect_draw(layer, x - 1, top + h + 30 - vh, 2, vh, 0xac8b63);
            }
        }
        if (n == 1) {
            int x = left + stock_minute_x(stocks->data.bars[0].date) * w / 240;
            int y = top + (int)((high - stocks->data.bars[0].close) / (high - low) * h);
            stock_rect_draw(layer, x - 2, y - 2, 4, 4, 0x785039);
        }
    } else
        for (int i = 0; i < n; i++) {
            struct stock_bar *b = &stocks->data.bars[first + i];
            uint32_t color = b->close >= b->open ? STOCK_RED : STOCK_GREEN;
            int x = left + (int)(step * (i + 0.5));
            int yo = top + (int)((high - b->open) / (high - low) * h),
                yc = top + (int)((high - b->close) / (high - low) * h);
            int yh = top + (int)((high - b->high) / (high - low) * h),
                yl = top + (int)((high - b->low) / (high - low) * h);
            stock_line_draw(layer, x, yh, x, yl, color, 2);
            int y = yo < yc ? yo : yc, bh = abs(yo - yc) + 1;
            stock_rect_draw(layer, x - bw / 2, y, bw, bh, color);
            if (bw >= 5 && bh > 3)
                stock_line_draw(layer, x - bw / 2 + 1, y + 1, x - bw / 2 + 1, y + bh - 2,
                                b->close >= b->open ? 0xb5674c : 0x617c58, 1);
            if (b->volume > 0) {
                int vh = (int)(b->volume / maxvol * 22);
                if (vh < 1)
                    vh = 1;
                stock_rect_draw(layer, x - bw / 2, top + h + 30 - vh, bw, vh, color);
            }
        }
    if (stocks->selected_bar >= first && stocks->selected_bar < stocks->data.count) {
        int x = line_mode
                    ? left + stock_minute_x(stocks->data.bars[stocks->selected_bar].date) * w / 240
                    : left + (int)(step * (stocks->selected_bar - first + 0.5));
        stock_line_draw(layer, x, top, x, top + h + 30, 0x65442c, 1);
    }
}
static void stock_update_quote(void) {
    char b[256];
    int count = stocks->data.count;
    int line_mode = stocks->interval == 1;
    for (int j = 0; j < 3; j++) {
        lv_obj_set_y(stocks->axis[j], j * (line_mode ? 107 : 120) / 2);
        if (line_mode)
            lv_obj_remove_flag(stocks->time_axis[j], LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(stocks->time_axis[j], LV_OBJ_FLAG_HIDDEN);
    }
    if (!count) {
        if (stocks->watch_count) {
            const struct quote_record *q = stock_quote_find(stocks->watch[stocks->selected]);
            snprintf(
                b, sizeof(b), "%s · %s",
                q ? q->name
                  : (!strncmp(stocks->watch[stocks->selected], "sh", 2) ? "上海证券" : "深圳证券"),
                stocks->watch[stocks->selected] + 2);
            label_text(stocks->name, b);
        } else
            label_text(stocks->name, "添加股票代码");
        label_text(stocks->price, "--");
        label_text(stocks->quote_note,
                   line_mode ? "等待最新交易日分钟数据" : "轻触K线查看开高低收");
        label_text(stocks->range, "");
        for (int j = 0; j < 3; j++)
            label_text(stocks->axis[j], "");
        return;
    }
    int i = stocks->selected_bar >= 0 && stocks->selected_bar < count ? stocks->selected_bar
                                                                      : count - 1;
    struct stock_bar *bar = &stocks->data.bars[i];
    double ref = line_mode ? stocks->data.prev_close : bar->open;
    double change = ref ? (bar->close / ref - 1) * 100 : 0;
    snprintf(b, sizeof(b), "%.2f  %+.2f%%", bar->close, change);
    label_text(stocks->price, b);
    lv_obj_set_style_text_color(stocks->price, lv_color_hex(change >= 0 ? STOCK_RED : STOCK_GREEN),
                                0);
    if (line_mode)
        snprintf(b, sizeof(b), "%s  分钟价 %.2f  量 %.0f", bar->date + 5, bar->close, bar->volume);
    else
        snprintf(b, sizeof(b), "开 %.2f  高 %.2f  低 %.2f  收 %.2f", bar->open, bar->high, bar->low,
                 bar->close);
    label_text(stocks->quote_note, b);
    int first = stock_first_bar();
    if (stocks->selected_bar >= 0 || line_mode)
        snprintf(b, sizeof(b), "%s  [%s]", bar->date,
                 line_mode                 ? "1 MIN"
                 : stocks->interval == 101 ? "DAY"
                 : stocks->interval == 60  ? "60 MIN"
                                           : "5 MIN");
    else
        snprintf(b, sizeof(b), "%s - %s", stocks->data.bars[first].date + 5,
                 stocks->data.bars[count - 1].date + 5);
    label_text(stocks->range, b);
    double low, high;
    stock_price_range(first, &low, &high);
    for (int j = 0; j < 3; j++) {
        snprintf(b, sizeof(b), "%.2f", high - (high - low) * j / 2);
        label_text(stocks->axis[j], b);
    }
}
static void stock_chart_touch(lv_event_t *event) {
    if (!stocks || !stocks->data.count)
        return;
    lv_indev_t *in = lv_event_get_indev(event);
    if (!in)
        return;
    lv_point_t point;
    lv_indev_get_point(in, &point);
    lv_area_t a;
    lv_obj_get_coords(stocks->chart, &a);
    int first = stock_first_bar(), n = stocks->data.count - first,
        w = lv_area_get_width(&a) - STOCK_CHART_LEFT - STOCK_CHART_RIGHT;
    int idx = first + (point.x - a.x1 - STOCK_CHART_LEFT) * n / w;
    if (stocks->interval == 1) {
        int minute = (point.x - a.x1 - STOCK_CHART_LEFT) * 240 / w, best = 10000;
        idx = 0;
        for (int i = 0; i < n; i++) {
            int distance = abs(stock_minute_x(stocks->data.bars[i].date) - minute);
            if (distance < best) {
                best = distance;
                idx = i;
            }
        }
    }
    if (idx < first)
        idx = first;
    if (idx >= stocks->data.count)
        idx = stocks->data.count - 1;
    stocks->selected_bar = idx;
    stock_update_quote();
    lv_obj_invalidate(stocks->chart);
}
static void stock_select(lv_event_t *event) {
    if (!stocks)
        return;
    int n = (int)(intptr_t)lv_event_get_user_data(event);
    if (n < 0 || n >= stocks->watch_count)
        return;
    stocks->selected = n;
    stocks->selected_bar = -1;
    stock_cancel();
    memset(&stocks->data, 0, sizeof(stocks->data));
    stock_update_quote();
    stock_rebuild_list();
    stocks->request = 1;
    lv_obj_invalidate(stocks->chart);
}
static void stock_period(lv_event_t *event) {
    if (!stocks)
        return;
    stocks->interval = (int)(intptr_t)lv_event_get_user_data(event);
    stocks->selected_bar = -1;
    stock_cancel();
    memset(&stocks->data, 0, sizeof(stocks->data));
    stock_update_quote();
    stocks->request = 1;
    const int periods[] = {1, 5, 60, 101};
    for (int i = 0; i < 4; i++)
        lv_obj_set_style_bg_color(
            stocks->period_buttons[i],
            lv_color_hex(periods[i] == stocks->interval ? 0xd9bb8e : STOCK_CARD), 0);
    label_text(stocks->period_hint,
               stocks->interval == 1 ? "相对昨收 · 午休压缩" : "红涨绿跌 · 开收变幅");
    lv_obj_invalidate(stocks->chart);
}
static void stock_rebuild_list(void) {
    if (pressed_target) {
        lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        pressed_target = NULL;
    }
    lv_obj_clean(stocks->list);
    for (int i = 0; i < stocks->watch_count; i++) {
        lv_obj_t *item = button(stocks->list, 0, i * 44, 180, 42, "",
                                i == stocks->selected ? 0xe1c79d : STOCK_CARD);
        stock_style_button(item, i == stocks->selected ? 0xe1c79d : STOCK_CARD);
        lv_obj_clean(item);
        stocks->row_name[i] = label(item, 5, 3, 104, "--", &orb_font16, STOCK_INK);
        lv_label_set_long_mode(stocks->row_name[i], LV_LABEL_LONG_DOT);
        lv_obj_set_height(stocks->row_name[i], 18);
        stocks->row_code[i] =
            label(item, 113, 4, 62, stocks->watch[i] + 2, &orb_mono16, STOCK_MUTED);
        stocks->row_price[i] = label(item, 5, 23, 92, "--", &orb_mono16, STOCK_INK);
        stocks->row_change[i] = label(item, 93, 23, 82, "--", &orb_mono16, STOCK_MUTED);
        lv_obj_set_style_text_align(stocks->row_change[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_height(stocks->row_price[i], 18);
        lv_label_set_long_mode(stocks->row_price[i], LV_LABEL_LONG_DOT);
        lv_obj_set_height(stocks->row_change[i], 18);
        lv_label_set_long_mode(stocks->row_change[i], LV_LABEL_LONG_DOT);
        for (uint32_t j = 0; j < lv_obj_get_child_count(item); j++)
            lv_obj_remove_flag(lv_obj_get_child(item, j), LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(item, stock_select, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    stock_refresh_quotes(0);
    stock_focus();
}
static void stock_focus(void) {
    if (stocks->dialog)
        return;
    lv_group_remove_all_objs(focus);
    lv_group_add_obj(focus, app->back);
    int visible = (int)lv_obj_get_child_count(stocks->list);
    for (int i = 0; i < visible; i++)
        lv_group_add_obj(focus, lv_obj_get_child(stocks->list, (uint32_t)i));
    for (int i = 0; i < 4; i++)
        lv_group_add_obj(focus, stocks->period_buttons[i]);
    lv_group_add_obj(focus, stocks->add_button);
    lv_group_add_obj(focus, stocks->delete_button);
    if (stocks->selected >= 0 && stocks->selected < visible)
        lv_group_focus_obj(lv_obj_get_child(stocks->list, (uint32_t)stocks->selected));
    else
        lv_group_focus_obj(app->back);
}
static void stock_remove(lv_event_t *event) {
    (void)event;
    if (!stocks || stocks->watch_count == 0)
        return;
    char saved[9];
    strcpy(saved, stocks->watch[stocks->selected]);
    int position = stocks->selected;
    for (int i = position; i < stocks->watch_count - 1; i++)
        strcpy(stocks->watch[i], stocks->watch[i + 1]);
    stocks->watch_count--;
    if (stock_watch_save()) {
        for (int i = stocks->watch_count; i > position; i--)
            strcpy(stocks->watch[i], stocks->watch[i - 1]);
        strcpy(stocks->watch[position], saved);
        stocks->watch_count++;
        label_text(stocks->status, "自选保存失败，未删除");
        return;
    }
    stock_cancel();
    stocks->selected = 0;
    stocks->selected_bar = -1;
    stocks->quote_request = 1;
    memset(&stocks->data, 0, sizeof(stocks->data));
    stock_update_quote();
    stock_rebuild_list();
    lv_obj_invalidate(stocks->chart);
    if (stocks->watch_count)
        stocks->request = 1;
    else {
        label_text(stocks->name, "添加股票代码");
        label_text(stocks->status, "暂无自选，点左下角添加沪深股票或指数");
    }
}
static void stock_toggle_market(lv_event_t *event) {
    (void)event;
    if (!stocks)
        return;
    stocks->market = !stocks->market;
    lv_obj_t *text = lv_obj_get_child(stocks->market_button, 0);
    label_text(text, stocks->market ? "深圳 SZ" : "上海 SH");
}
static void stock_dialog_cancel(lv_event_t *event) {
    (void)event;
    stock_close_dialog();
}
static void stock_dialog_save(lv_event_t *event) {
    (void)event;
    if (!stocks || !stocks->input)
        return;
    const char *digits = lv_textarea_get_text(stocks->input);
    char code[9];
    snprintf(code, sizeof(code), "%s%.6s", stocks->market ? "sz" : "sh", digits);
    if (strlen(digits) != 6 || !stock_valid_code(code)) {
        lv_textarea_set_placeholder_text(stocks->input, "需6位数字");
        return;
    }
    for (int i = 0; i < stocks->watch_count; i++)
        if (!strcmp(stocks->watch[i], code)) {
            stock_cancel();
            stocks->selected = i;
            stocks->selected_bar = -1;
            memset(&stocks->data, 0, sizeof(stocks->data));
            stock_update_quote();
            stock_close_dialog();
            stock_rebuild_list();
            stocks->request = 1;
            return;
        }
    if (stocks->watch_count >= STOCK_MAX_WATCH) {
        label_text(stocks->status, "自选最多12个，请先删除一个");
        stock_close_dialog();
        return;
    }
    strcpy(stocks->watch[stocks->watch_count++], code);
    if (stock_watch_save()) {
        stocks->watch_count--;
        label_text(stocks->status, "自选保存失败，请检查存储空间");
        stock_close_dialog();
        return;
    }
    stocks->selected = stocks->watch_count - 1;
    stocks->selected_bar = -1;
    stocks->quote_request = 1;
    stock_close_dialog();
    stock_cancel();
    memset(&stocks->data, 0, sizeof(stocks->data));
    stock_update_quote();
    stock_rebuild_list();
    stocks->request = 1;
}
static void stock_close_dialog(void) {
    if (!stocks || !stocks->dialog)
        return;
    if (pressed_target) {
        lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        pressed_target = NULL;
    }
    lv_group_remove_all_objs(focus);
    lv_obj_delete(stocks->dialog);
    stocks->dialog = NULL;
    stocks->input = NULL;
    stock_focus();
}
static void stock_add(lv_event_t *event) {
    (void)event;
    if (!stocks || stocks->dialog)
        return;
    stocks->dialog = panel(app->root, 190, 12, 580, 336, STOCK_PAPER, 18);
    label(stocks->dialog, 20, 14, 530, "添加自选 · 选择市场并输入6位代码", &orb_font20, STOCK_INK);
    stocks->market_button = button(stocks->dialog, 20, 52, 142, 44, "上海 SH", 0xe0c59b);
    stocks->market = 0;
    lv_obj_add_event_cb(stocks->market_button, stock_toggle_market, LV_EVENT_CLICKED, NULL);
    stocks->input = lv_textarea_create(stocks->dialog);
    lv_obj_set_pos(stocks->input, 176, 52);
    lv_obj_set_size(stocks->input, 210, 44);
    lv_textarea_set_one_line(stocks->input, true);
    lv_textarea_set_max_length(stocks->input, 6);
    lv_textarea_set_accepted_chars(stocks->input, "0123456789");
    lv_textarea_set_placeholder_text(stocks->input, "例如 600000");
    lv_obj_set_style_text_font(stocks->input, &orb_font20, 0);
    lv_obj_set_style_bg_color(stocks->input, lv_color_hex(STOCK_CARD), 0);
    lv_obj_set_style_bg_opa(stocks->input, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(stocks->input, lv_color_hex(STOCK_INK), 0);
    lv_obj_set_style_pad_all(stocks->input, 7, 0);
    lv_obj_set_style_radius(stocks->input, 10, 0);
    lv_obj_set_style_bg_color(stocks->input, lv_color_hex(0xb18d61), LV_PART_CURSOR);
    lv_obj_set_style_bg_opa(stocks->input, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_t *save = button(stocks->dialog, 400, 52, 76, 44, "保存", 0xc9bb90),
             *cancel = button(stocks->dialog, 486, 52, 76, 44, "取消", 0xe0c59b);
    stock_style_button(stocks->market_button, 0xe0c59b);
    stock_style_button(save, 0xc9bb90);
    stock_style_button(cancel, 0xe0c59b);
    lv_obj_add_event_cb(save, stock_dialog_save, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(cancel, stock_dialog_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *keyboard = lv_keyboard_create(stocks->dialog);
    lv_obj_set_size(keyboard, 548, 208);
    lv_obj_align(keyboard, LV_ALIGN_TOP_LEFT, 16, 112);
    lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_NUMBER);
    lv_keyboard_set_textarea(keyboard, stocks->input);
    lv_obj_set_style_text_font(keyboard, &lv_font_montserrat_16, LV_PART_ITEMS);
    lv_obj_add_event_cb(keyboard, stock_dialog_save, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(keyboard, stock_dialog_cancel, LV_EVENT_CANCEL, NULL);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(STOCK_PAPER), 0);
    lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(keyboard, 2, 0);
    lv_obj_set_style_pad_row(keyboard, 6, 0);
    lv_obj_set_style_pad_column(keyboard, 6, 0);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(STOCK_CARD), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(keyboard, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(keyboard, lv_color_hex(STOCK_INK), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keyboard, lv_color_hex(0xb18d61), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_radius(keyboard, 8, LV_PART_ITEMS);
    lv_obj_set_style_border_width(keyboard, 0, LV_PART_ITEMS);
    lv_group_remove_all_objs(focus);
    lv_group_add_obj(focus, stocks->market_button);
    lv_group_add_obj(focus, stocks->input);
    lv_group_add_obj(focus, save);
    lv_group_add_obj(focus, cancel);
    lv_group_focus_obj(stocks->input);
}
static int stock_consume_line(const char *line) {
    if (stocks->complete)
        return -1;
    if (!strncmp(line, "ERROR\t", 6)) {
        label_text(stocks->status, line + 6);
        stocks->failed = 1;
        return -1;
    }
    if (!strncmp(line, "META\t", 5)) {
        char code[9], name[96];
        int interval;
        long fetched;
        int consumed = 0;
        if (stocks->pending.code[0] ||
            sscanf(line, "META\t%8[^\t]\t%d\t%95[^\t]\t%ld%n", code, &interval, name, &fetched,
                   &consumed) != 4 ||
            strcmp(code, stocks->watch[stocks->selected]) || interval != stocks->interval ||
            fetched < 0)
            return -1;
        double prev = 0;
        long provider = 0;
        if (interval == 1) {
            int extra = 0;
            if (line[consumed] != '\t' ||
                sscanf(line + consumed, "\t%lf\t%ld%n", &prev, &provider, &extra) != 2 ||
                line[consumed + extra] || !isfinite(prev) || prev < 0.0001 || prev > 1e9 ||
                provider < 946684800)
                return -1;
        } else if (line[consumed])
            return -1;
        memset(&stocks->pending, 0, sizeof(stocks->pending));
        strcpy(stocks->pending.code, code);
        strcpy(stocks->pending.name, name);
        stocks->pending.interval = interval;
        stocks->pending.fetched = fetched;
        stocks->pending.prev_close = prev;
        stocks->pending.provider_time = provider;
        return 0;
    }
    if (!strncmp(line, "BAR\t", 4)) {
        struct stock_data *d = &stocks->pending;
        if (!d->code[0] || d->count >= STOCK_MAX_BARS)
            return -1;
        struct stock_bar *b = &d->bars[d->count];
        int consumed = 0;
        if (sscanf(line, "BAR\t%19[^\t]\t%lf\t%lf\t%lf\t%lf\t%lf%n", b->date, &b->open, &b->close,
                   &b->high, &b->low, &b->volume, &consumed) != 6 ||
            line[consumed] || !stock_bar_valid(b) || b->open < 0.0001 || b->close < 0.0001 ||
            b->low < 0.0001 || b->high > 1e9 || b->volume > 1e18)
            return -1;
        int year, month, day, hour = 0, minute = 0;
        if (sscanf(b->date, "%d-%d-%d %d:%d", &year, &month, &day, &hour, &minute) < 3 ||
            year < 1990 || year > 2099 || month < 1 || month > 12 || hour < 0 || hour > 23 ||
            minute < 0 || minute > 59)
            return -1;
        const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        int maxday =
            days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
        if (day < 1 || day > maxday)
            return -1;
        time_t wall = time(NULL);
        struct tm local;
        if (wall > 1704067200 && localtime_r(&wall, &local)) {
            char today[11];
            strftime(today, sizeof(today), "%Y-%m-%d", &local);
            if (strncmp(b->date, today, 10) > 0)
                return -1;
        }
        if (stocks->interval == 1 &&
            (stock_minute_x(b->date) < 0 || (d->count && strncmp(d->bars[0].date, b->date, 10))))
            return -1;
        if (d->count && strcmp(d->bars[d->count - 1].date, b->date) >= 0)
            return -1;
        d->count++;
        return 0;
    }
    if (!strncmp(line, "END\t", 4)) {
        if (stocks->failed)
            return -1;
        char *end;
        long count = strtol(line + 4, &end, 10);
        if (*end || count < 1 || count != stocks->pending.count)
            return -1;
        stocks->complete = 1;
        return 0;
    }
    return -1;
}
static void stock_commit(void) {
    if (stocks->interval == 1 && stocks->data.count && stocks->pending.count &&
        strncmp(stocks->data.bars[0].date, stocks->pending.bars[0].date, 10))
        stocks->selected_bar = -1;
    if (stocks->refreshes < UINT32_MAX)
        stocks->refreshes++;
    stocks->data = stocks->pending;
    char b[160];
    snprintf(b, sizeof(b), "%s · %s", stocks->data.name, stocks->data.code + 2);
    label_text(stocks->name, b);
    stock_update_quote();
    lv_obj_invalidate(stocks->chart);
    if (stocks->interval == 1)
        snprintf(b, sizeof(b), "东方财富 · 分时 %.10s · 行情可能延迟", stocks->data.bars[0].date);
    else
        snprintf(b, sizeof(b), "东方财富 · 前复权 · %s",
                 stocks->data.bars[stocks->data.count - 1].date);
    label_text(stocks->status, b);
    stock_refresh_quotes(0);
}
static int stock_accept_result(int status) {
    if (stocks->complete && !stocks->failed && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        stock_commit();
        return 1;
    }
    stocks->failed = 1;
    label_text(stocks->status, "行情获取失败，保留旧数据；60秒后重试");
    return 0;
}
static void stock_start(uint64_t now) {
    stock_cancel();
    stocks->request = 0;
    stocks->next_fetch = now + 60000;
    if (!stocks->watch_count)
        return;
    label_text(stocks->status, stocks->data.count ? "正在更新… 当前显示上次数据" : "正在获取行情…");
    if (headless) {
        label_text(stocks->status, "预览环境未请求网络行情");
        return;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) {
        label_text(stocks->status, "行情任务创建失败");
        return;
    }
    int flags = fcntl(fds[0], F_GETFL);
    if (flags < 0 || fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fds[0]);
        close(fds[1]);
        label_text(stocks->status, "行情管道创建失败");
        return;
    }
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[1]);
        int nullfd = open("/dev/null", O_WRONLY);
        if (nullfd >= 0) {
            dup2(nullfd, STDERR_FILENO);
            close(nullfd);
        }
        char period[12];
        snprintf(period, sizeof(period), "%d", stocks->interval);
        execl("/usr/local/libexec/hw-orb-stock-fetch", "hw-orb-stock-fetch",
              stocks->watch[stocks->selected], period, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        label_text(stocks->status, "行情进程启动失败");
        return;
    }
    stocks->pid = child;
    stocks->fd = fds[0];
    stocks->began = milliseconds();
    stocks->used = 0;
    stocks->complete = 0;
    stocks->failed = 0;
    stocks->child_done = 0;
    memset(&stocks->pending, 0, sizeof(stocks->pending));
}
static int stock_timed_out(uint64_t now, uint64_t began) {
    return now >= began && now - began > 15000;
}
static void stock_drain(void) {
    if (stocks->fd >= 0) {
        char bytes[1024];
        ssize_t n = -1;
        int loops = 0;
        while (loops++ < 32 && (n = read(stocks->fd, bytes, sizeof(bytes))) > 0)
            for (ssize_t i = 0; i < n; i++) {
                if (bytes[i] == '\n') {
                    stocks->line[stocks->used] = 0;
                    if (stock_consume_line(stocks->line)) {
                        if (!stocks->failed)
                            label_text(stocks->status, "行情数据格式异常，保留上次数据");
                        stocks->failed = 1;
                    }
                    stocks->used = 0;
                } else if (bytes[i] != '\r') {
                    if (stocks->used < sizeof(stocks->line) - 1)
                        stocks->line[stocks->used++] = bytes[i];
                    else
                        stocks->failed = 1;
                }
            }
        if (n == 0) {
            close(stocks->fd);
            stocks->fd = -1;
            if (stocks->used)
                stocks->failed = 1;
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            close(stocks->fd);
            stocks->fd = -1;
            stocks->failed = 1;
        }
    }
}
static void stock_poll_at(uint64_t now) {
    if (!stocks)
        return;
    if (stocks->request ||
        (!stocks->pid && stocks->fd < 0 && stocks->watch_count && now >= stocks->next_fetch)) {
        stock_start(now);
        now = milliseconds();
    }
    stock_drain();
    if (stocks->pid) {
        int status;
        pid_t done = waitpid(stocks->pid, &status, WNOHANG);
        if (done == stocks->pid) {
            stocks->pid = 0;
            stocks->child_done = 1;
            stocks->child_status = status;
            stock_drain();
        } else if (stock_timed_out(now, stocks->began)) {
            stock_cancel();
            stocks->failed = 1;
            label_text(stocks->status, "行情请求超时，保留上次数据");
        }
    }
    if (stocks->child_done && stocks->fd < 0) {
        stocks->child_done = 0;
        stock_accept_result(stocks->child_status);
    }
    stock_quotes_tick(milliseconds());
    int animating = 0;
    now = milliseconds();
    for (int i = 0; i < 3; i++)
        animating |= stock_flip_frame(&stocks->index_flip[i], now);
    lv_timer_set_period(stocks->timer, animating ? 20 : 100);
}
static void stock_poll(lv_timer_t *timer) {
    (void)timer;
    stock_poll_at(milliseconds());
}
static int stock_self_test(void) {
    return !stock_valid_code("sh000001") || !stock_valid_code("sz300000") ||
           stock_valid_code("sh12x456") || stock_valid_code("sh123456\n") ||
           stock_valid_interval(120) || stock_timed_out(10, 11) || stock_timed_out(15011, 11) ||
           !stock_timed_out(15012, 11);
}
#include "stock-quotes.h"
static void stock_create(void) {
    stocks = calloc(1, sizeof(*stocks));
    if (!stocks)
        abort();
    stocks->fd = -1;
    stocks->quote_fd = -1;
    stocks->interval = 1;
    stocks->selected_bar = -1;
    lv_obj_set_style_bg_color(app->root, lv_color_hex(STOCK_PAPER), 0);
    lv_obj_add_event_cb(app->root, stock_frame_draw, LV_EVENT_DRAW_MAIN, NULL);
    app->back = button(app->root, 17, 15, 54, 26, "返回", STOCK_CARD);
    stock_style_button(app->back, STOCK_CARD);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)HOME);
    label(app->root, 84, 20, 125, "证券行情簿", &orb_font16, STOCK_MUTED);
    lv_obj_t *title = label(app->root, 220, 13, 484, "沪 深 行 情", &orb_font26, STOCK_INK);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    label(app->root, 728, 21, 216, "大 盘  ·  行 情 翻 牌", &orb_font16, STOCK_INK);
    label(app->root, 24, 55, 184, "自选电报", &orb_font20, STOCK_INK);
    label(app->root, 128, 59, 76, "日涨跌%", &orb_font16, STOCK_MUTED);
    stocks->name = label(app->root, 220, 52, 258, "股票行情", &orb_font20, STOCK_INK);
    lv_obj_set_height(stocks->name, 27);
    lv_label_set_long_mode(stocks->name, LV_LABEL_LONG_DOT);
    stocks->price = label(app->root, 481, 55, 223, "--", &orb_mono16, STOCK_INK);
    lv_obj_set_style_text_align(stocks->price, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_height(stocks->price, 21);
    lv_label_set_long_mode(stocks->price, LV_LABEL_LONG_DOT);
    stocks->list = panel(app->root, 22, 83, 180, 214, STOCK_PAPER, 0);
    lv_obj_add_flag(stocks->list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(stocks->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(stocks->list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(stocks->list, lv_color_hex(STOCK_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_width(stocks->list, 3, LV_PART_SCROLLBAR);
    stocks->add_button = button(app->root, 22, 304, 84, 27, "＋ 添加", STOCK_CARD);
    stocks->delete_button = button(app->root, 112, 304, 84, 27, "删除", STOCK_CARD);
    stock_style_button(stocks->add_button, STOCK_CARD);
    stock_style_button(stocks->delete_button, STOCK_CARD);
    lv_obj_add_event_cb(stocks->add_button, stock_add, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(stocks->delete_button, stock_remove, LV_EVENT_CLICKED, NULL);
    stocks->quote_note =
        label(app->root, 220, 83, 484, "轻触K线查看开高低收", &orb_font16, STOCK_MUTED);
    lv_obj_set_height(stocks->quote_note, 20);
    lv_label_set_long_mode(stocks->quote_note, LV_LABEL_LONG_DOT);
    const int periods[] = {1, 5, 60, 101};
    for (int i = 0; i < 4; i++) {
        stocks->period_buttons[i] =
            button(app->root, 220 + i * 61, 106, 55, 27, stock_period_text(periods[i]), STOCK_CARD);
        stock_style_button(stocks->period_buttons[i], i == 0 ? 0xd9bb8e : STOCK_CARD);
        lv_obj_add_event_cb(stocks->period_buttons[i], stock_period, LV_EVENT_CLICKED,
                            (void *)(intptr_t)periods[i]);
    }
    stocks->period_hint =
        label(app->root, 472, 112, 232, "相对昨收 · 午休压缩", &orb_font16, STOCK_MUTED);
    stocks->chart = panel(app->root, 220, 139, 484, 167, STOCK_PAPER, 0);
    lv_obj_add_event_cb(stocks->chart, stock_chart_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(stocks->chart, stock_chart_touch, LV_EVENT_PRESSING, NULL);
    for (int i = 0; i < 3; i++) {
        stocks->axis[i] = label(stocks->chart, 399, 0 + i * 60, 83, "", &orb_mono16, STOCK_MUTED);
        lv_obj_set_style_text_align(stocks->axis[i], LV_TEXT_ALIGN_RIGHT, 0);
    }
    stocks->time_axis[0] = label(stocks->chart, 7, 150, 70, "09:30", &orb_mono16, STOCK_MUTED);
    stocks->time_axis[1] =
        label(stocks->chart, 155, 150, 112, "11:30/13:00", &orb_mono16, STOCK_MUTED);
    stocks->time_axis[2] = label(stocks->chart, 339, 150, 60, "15:00", &orb_mono16, STOCK_MUTED);
    stocks->range = label(app->root, 220, 312, 484, "", &orb_mono16, STOCK_MUTED);
    lv_obj_set_height(stocks->range, 19);
    stocks->status = label(app->root, 220, 337, 490, "", &orb_font16, STOCK_MUTED);
    lv_obj_set_height(stocks->status, 20);
    lv_label_set_long_mode(stocks->status, LV_LABEL_LONG_DOT);
    stocks->quote_status = label(app->root, 17, 338, 194, "", &orb_font16, STOCK_MUTED);
    lv_obj_set_height(stocks->quote_status, 20);
    lv_label_set_long_mode(stocks->quote_status, LV_LABEL_LONG_DOT);
    const char *names[] = {"上证指数", "深证成指", "创业板指"};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *card = panel(app->root, 718, 51 + i * 94, 226, 85, STOCK_CARD, 5);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(STOCK_RULE), 0);
        label(card, 10, 5, 80, names[i], &orb_font16, STOCK_INK);
        stocks->index_stamp[i] = label(card, 100, 6, 116, "--/-- --:--", &orb_mono16, STOCK_MUTED);
        lv_obj_set_style_text_align(stocks->index_stamp[i], LV_TEXT_ALIGN_RIGHT, 0);
        stock_flip_create(card, &stocks->index_flip[i]);
        stocks->index_change[i] =
            label(card, 10, 67, 206, "暂无有效报价", &orb_font16, STOCK_MUTED);
        lv_obj_set_style_text_align(stocks->index_change[i], LV_TEXT_ALIGN_CENTER, 0);
    }
    label(app->root, 727, 337, 220, "东方财富 · 行情可能延迟", &orb_font16, STOCK_MUTED);
    stock_watch_load();
    stock_update_quote();
    stock_rebuild_list();
    stocks->request = 1;
    stocks->quote_request = 1;
    stocks->timer = lv_timer_create(stock_poll, 100, NULL);
    if (headless) {
        const char *path = getenv("HWORB_STOCK_PREVIEW");
        if (path && *path) {
            FILE *file = fopen(path, "r");
            if (file) {
                char line[512];
                unsigned lines = 0;
                while (lines++ < STOCK_MAX_BARS + 8 && fgets(line, sizeof(line), file)) {
                    size_t n = strcspn(line, "\r\n");
                    line[n] = 0;
                    if (!strncmp(line, "META\t", 5)) {
                        char code[9];
                        int period;
                        if (sscanf(line, "META\t%8[^\t]\t%d", code, &period) == 2 &&
                            stock_valid_code(code) && stock_valid_interval(period)) {
                            strcpy(stocks->watch[0], code);
                            stocks->watch_count = 1;
                            stocks->selected = 0;
                            stocks->interval = period;
                            stock_rebuild_list();
                            const int periods[] = {1, 5, 60, 101};
                            for (int j = 0; j < 4; j++)
                                lv_obj_set_style_bg_color(
                                    stocks->period_buttons[j],
                                    lv_color_hex(periods[j] == period ? 0xd9bb8e : STOCK_CARD), 0);
                            label_text(stocks->period_hint,
                                       period == 1 ? "相对昨收 · 午休压缩" : "红涨绿跌 · 开收变幅");
                        }
                    }
                    if (!strncmp(line, "META\t", 5) || !strncmp(line, "BAR\t", 4) ||
                        !strncmp(line, "END\t", 4))
                        stock_consume_line(line);
                }
                fclose(file);
                if (stocks->complete && !stocks->failed)
                    stock_commit();
                stocks->request = 0;
                stocks->next_fetch = milliseconds() + 60000;
            }
        }
        const char *watch = getenv("HWORB_STOCK_WATCH_PREVIEW");
        if (watch && strlen(watch) < 128) {
            char copy[128];
            strcpy(copy, watch);
            char *save = NULL;
            stocks->watch_count = 0;
            for (char *s = strtok_r(copy, ",", &save); s && stocks->watch_count < STOCK_MAX_WATCH;
                 s = strtok_r(NULL, ",", &save))
                if (stock_valid_code(s))
                    strcpy(stocks->watch[stocks->watch_count++], s);
            stocks->selected = 0;
            stock_rebuild_list();
        }
        const char *qp = getenv("HWORB_QUOTES_PREVIEW");
        if (qp && *qp) {
            FILE *f = fopen(qp, "rb");
            if (f) {
                size_t n = fread(stocks->quote_output, 1, QUOTE_OUTPUT_MAX + 1, f);
                fclose(f);
                struct quote_batch q;
                if (n <= QUOTE_OUTPUT_MAX && quote_parse_batch(stocks->quote_output, n, &q)) {
                    stocks->quotes = q;
                    stocks->quote_preview = 1;
                    stock_refresh_quotes(0);
                }
            }
        }
    }
}
static void stock_destroy(void) {
    if (!stocks)
        return;
    if (stocks->timer)
        lv_timer_delete(stocks->timer);
    stock_cancel();
    stock_quotes_cancel();
    memset(stocks, 0, sizeof(*stocks));
    free(stocks);
    stocks = NULL;
}
/* Run only after a headless STOCKS route has been created. Regression for
 * modal teardown while a newly saved selection has not rebuilt its row yet. */
static int stock_ui_self_test(void) {
    if (!headless || !stocks || stocks->watch_count != 1)
        return 1;
    int initial = stocks->watch_count;
    unsigned objects = object_count(app->root);
    stock_add(NULL);
    if (!stocks->dialog || !stocks->input)
        return 1;
    lv_textarea_set_text(stocks->input, "600000");
    stock_dialog_save(NULL);
    if (stocks->dialog || stocks->watch_count != initial + 1 || stocks->selected != initial ||
        strcmp(stocks->watch[stocks->selected], "sh600000") ||
        lv_obj_get_child_count(stocks->list) != (unsigned)stocks->watch_count)
        return 1;
    /* Saving the same code must only select it, with no duplicate row. */
    stock_add(NULL);
    lv_textarea_set_text(stocks->input, "600000");
    stock_dialog_save(NULL);
    if (stocks->dialog || stocks->watch_count != initial + 1)
        return 1;
    stock_remove(NULL);
    if (stocks->watch_count != initial || stocks->selected != 0 ||
        strcmp(stocks->watch[0], "sh000001"))
        return 1;
    stock_add(NULL);
    lv_textarea_set_text(stocks->input, "12");
    stock_dialog_save(NULL);
    if (!stocks->dialog || stocks->watch_count != initial)
        return 1;
    /* A hardware pressed target may be a dialog child when touch cancels it. */
    pressed_target = stocks->input;
    lv_obj_add_state(pressed_target, LV_STATE_PRESSED);
    stock_dialog_cancel(NULL);
    if (stocks->dialog || pressed_target || object_count(app->root) != objects)
        return 1;
    pressed_target = lv_obj_get_child(stocks->list, 0);
    lv_obj_add_state(pressed_target, LV_STATE_PRESSED);
    stock_rebuild_list();
    if (pressed_target || object_count(app->root) != objects)
        return 1;
    /* END is provisional until the child has exited cleanly. Trailing bytes
     * and bad dates/huge ratios must not overwrite an already displayed chart. */
    stocks->interval = 60;
    stocks->complete = stocks->failed = 0;
    memset(&stocks->pending, 0, sizeof(stocks->pending));
    if (stock_consume_line("META\tsh000001\t60\tTEST\t1700000000") ||
        stock_consume_line("BAR\t2020-01-01 10:30\t1\t2\t2\t1\t10") ||
        stock_consume_line("END\t1") || stocks->data.count || stock_consume_line("EXTRA") == 0)
        return 1;
    stocks->failed = 1;
    if (stock_accept_result(0) || stocks->data.count)
        return 1;
    stocks->failed = 0;
    if (!stock_accept_result(0) || stocks->data.count != 1)
        return 1;
    stocks->selected_bar = 0;
    struct stock_data saved = stocks->data;
    stocks->complete = 0;
    memset(&stocks->pending, 0, sizeof(stocks->pending));
    if (stock_consume_line("META\tsh000001\t60\tTEST\t1700000000") ||
        stock_consume_line("BAR\t2020-02-30\t1\t2\t2\t1\t10") == 0 ||
        stock_consume_line("BAR\t2020-01-01\t1e-308\t2\t2\t0.0001\t10") == 0 ||
        stock_consume_line("BAR\t2099-01-01\t1\t2\t2\t1\t10") == 0 ||
        memcmp(&saved, &stocks->data, sizeof(saved)))
        return 1;
    stock_quote_expected();
    if (stocks->quote_expected_count != 3)
        return 1;
    for (int i = 0; i < 3; i++) {
        struct quote_record *q = &stocks->quotes.quotes[i];
        strcpy(q->code, stock_index_codes[i]);
        strcpy(q->name, "TEST");
        q->last = 2;
        q->prev_close = 1;
        q->change = 1;
        q->pct = 100;
        q->provider_time = 1700000000;
        q->valid = 1;
    }
    stocks->quotes.count = 3;
    stock_refresh_quotes(0);
    stocks->quote_failed = 1;
    stock_refresh_quotes(0);
    if (stocks->selected_bar != 0 || stocks->data.count != 1 ||
        stocks->quotes.quotes[0].last != 2 || object_count(app->root) != objects)
        return 1;
    /* Whole-session line data does not use the 60-candle viewport. The x axis
     * remains fixed for an unfinished morning, and skips the lunch interval. */
    if (stock_minute_x("2020-01-01 09:30") != 0 || stock_minute_x("2020-01-01 09:31") != 1 ||
        stock_minute_x("2020-01-01 11:30") != 120 || stock_minute_x("2020-01-01 13:00") != 120 ||
        stock_minute_x("2020-01-01 15:00") != 240 || stock_minute_x("2020-01-01 12:00") != -1)
        return 1;
    stocks->interval = 1;
    stocks->complete = stocks->failed = 0;
    memset(&stocks->pending, 0, sizeof(stocks->pending));
    if (stock_consume_line("META\tsh000001\t1\tTEST\t1700000000\t100\t1700000000"))
        return 1;
    for (int i = 0; i <= 240; i++) {
        int m = i <= 120 ? 570 + i : 660 + i;
        char line[160];
        snprintf(line, sizeof(line), "BAR\t2020-01-01 %02d:%02d\t101\t101\t101\t101\t%d", m / 60,
                 m % 60, i);
        if (stock_consume_line(line))
            return 1;
    }
    if (stock_consume_line("BAR\t2020-01-02 09:30\t101\t101\t101\t101\t1") == 0 ||
        stock_consume_line("END\t241") || !stock_accept_result(0) || stocks->data.count != 241 ||
        stock_first_bar() != 0)
        return 1;
    stocks->selected_bar = 1;
    stock_update_quote();
    if (!strstr(lv_label_get_text(stocks->price), "+1.00%") ||
        !strstr(lv_label_get_text(stocks->range), "09:31"))
        return 1;
    /* A failed automatic request must keep the chart and its source date;
     * the next successful trading day's response clears yesterday's cursor. */
    saved = stocks->data;
    uint32_t successes = stocks->refreshes;
    stocks->complete = 0;
    stocks->failed = 1;
    if (stock_accept_result(1 << 8) || memcmp(&saved, &stocks->data, sizeof(saved)) ||
        stocks->refreshes != successes || stocks->selected_bar != 1)
        return 1;
    stocks->complete = stocks->failed = 0;
    memset(&stocks->pending, 0, sizeof(stocks->pending));
    if (stock_consume_line("META\tsh000001\t1\tTEST\t1700000000\t102\t1700000000") ||
        stock_consume_line("BAR\t2020-01-02 09:30\t103\t103\t103\t103\t10") ||
        stock_consume_line("BAR\t2020-01-02 09:31\t104\t104\t104\t104\t11") ||
        stock_consume_line("END\t2") || !stock_accept_result(0) ||
        stocks->refreshes != successes + 1 || stocks->selected_bar != -1 ||
        strncmp(stocks->data.bars[0].date, "2020-01-02", 10) ||
        !strstr(lv_label_get_text(stocks->range), "09:31"))
        return 1;
    stocks->selected_bar = 0;
    successes = stocks->refreshes;
    stocks->pending = stocks->data;
    if (!stock_accept_result(0) || stocks->selected_bar != 0 || stocks->refreshes != successes + 1)
        return 1;
    /* Exercise the actual scheduler with injected monotonic time: no fetch
     * before the deadline, requests at 60-second intervals, no fake successes. */
    stocks->request = 0;
    stocks->quote_request = 0;
    stocks->quote_next_fetch = UINT64_MAX;
    stocks->next_fetch = 1000;
    successes = stocks->refreshes;
    saved = stocks->data;
    stock_poll_at(999);
    if (stocks->next_fetch != 1000)
        return 1;
    stock_poll_at(1000);
    if (stocks->next_fetch != 61000)
        return 1;
    stock_poll_at(60999);
    if (stocks->next_fetch != 61000)
        return 1;
    stock_poll_at(61000);
    if (stocks->next_fetch != 121000 || stocks->refreshes != successes ||
        memcmp(&saved, &stocks->data, sizeof(saved)) || stocks->pid || stocks->fd >= 0)
        return 1;
    stocks->quote_next_fetch = 1000;
    uint32_t quote_successes = stocks->quote_refreshes;
    stock_quotes_tick(999);
    if (stocks->quote_next_fetch != 1000)
        return 1;
    stock_quotes_tick(1000);
    if (stocks->quote_next_fetch != 61000)
        return 1;
    stock_quotes_tick(60999);
    if (stocks->quote_next_fetch != 61000)
        return 1;
    stock_quotes_tick(61000);
    if (stocks->quote_next_fetch != 121000 || stocks->quote_refreshes != quote_successes ||
        stocks->quote_pid || stocks->quote_pending)
        return 1;
    struct quote_batch saved_quotes = stocks->quotes;
    stocks->quote_used = 0;
    if (stock_quotes_accept(0) || !stocks->quote_failed ||
        memcmp(&saved_quotes, &stocks->quotes, sizeof(saved_quotes)))
        return 1;
    strcpy(stocks->quote_output, "Q1\t3\nEND\t3\n");
    stocks->quote_used = strlen(stocks->quote_output);
    if (stock_quotes_accept(1) || memcmp(&saved_quotes, &stocks->quotes, sizeof(saved_quotes)) ||
        stocks->quote_refreshes != quote_successes)
        return 1;
    stocks->quote_used =
        (size_t)snprintf(stocks->quote_output, sizeof(stocks->quote_output), "Q1\t3\n");
    for (int i = 0; i < 3; i++)
        stocks->quote_used += (size_t)snprintf(
            stocks->quote_output + stocks->quote_used,
            sizeof(stocks->quote_output) - stocks->quote_used,
            "Q\t%s\tTEST\t1\t20100\t20000\t100\t5000\t1700000000\n", stock_index_codes[i]);
    stocks->quote_used +=
        (size_t)snprintf(stocks->quote_output + stocks->quote_used,
                         sizeof(stocks->quote_output) - stocks->quote_used, "END\t3\n");
    if (!stock_quotes_accept(1) || stocks->quote_failed ||
        stocks->quote_refreshes != quote_successes + 1 ||
        fabs(stocks->quotes.quotes[0].last - 2.01) > .0001)
        return 1;
    char state[512];
    int state_len = stock_debug_state(state, sizeof(state));
    if (state_len < 0 || state_len >= 500 || !strstr(state, "\"stock_refreshes\":") ||
        !strstr(state, "\"quote_refreshes\":"))
        return 1;
    /* Close a real waiting helper, not just a mock flag. No process/fd survives. */
    int fds[2];
    if (pipe2(fds, O_CLOEXEC))
        return 1;
    pid_t child = fork();
    if (child == 0) {
        close(fds[0]);
        close(fds[1]);
        for (;;)
            pause();
    }
    close(fds[1]);
    if (child < 0) {
        close(fds[0]);
        return 1;
    }
    stocks->quote_fd = fds[0];
    stocks->quote_pid = child;
    stocks->quote_pending = 1;
    stock_quotes_cancel();
    errno = 0;
    if (stocks->quote_fd != -1 || stocks->quote_pid || stocks->quote_pending ||
        waitpid(child, NULL, WNOHANG) != -1 || errno != ECHILD)
        return 1;
    stock_flip_set(&stocks->index_flip[0], "3.00", 100, 1);
    stock_flip_frame(&stocks->index_flip[0], 99);
    if (!stocks->index_flip[0].animating)
        return 1;
    stock_flip_frame(&stocks->index_flip[0], 400);
    if (stocks->index_flip[0].animating || strcmp(stocks->index_flip[0].value, "3.00"))
        return 1;
    stocks->selected_bar = -1;
    memset(&stocks->data, 0, sizeof(stocks->data));
    memset(&stocks->pending, 0, sizeof(stocks->pending));
    memset(&stocks->quotes, 0, sizeof(stocks->quotes));
    stocks->complete = stocks->failed = stocks->quote_failed = 0;
    stock_update_quote();
    stock_refresh_quotes(0);
    return object_count(app->root) != objects;
}
