/* SPDX-License-Identifier: MIT - bounded, in-memory microphone visualizer. */
#include <math.h>
#define SOUND_BANDS 24
#define SOUND_WAVE 64
struct sound_app {
    lv_timer_t *timer;
    lv_obj_t *drawing, *level, *status, *mode_button, *gain_button;
    pid_t child;
    int fd, mode, gain, channel, rms, peak, zero_frames, clipped, error;
    unsigned sequence, frames;
    uint64_t began, last_data;
    int bands[SOUND_BANDS], wave[SOUND_WAVE], shown[SOUND_BANDS];
    char line[1024];
    size_t used;
    int discard;
};
static struct sound_app *sound;
static int sound_limit(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }
static void sound_line(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color,
                       int width) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = width;
    d.opa = LV_OPA_COVER;
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    d.round_start = d.round_end = 1;
    lv_draw_line(layer, &d);
}
static void sound_box(lv_layer_t *layer, int x, int y, int w, int h, uint32_t color, int radius,
                      int border) {
    if (w < 1 || h < 1)
        return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = radius;
    d.bg_color = lv_color_hex(color);
    d.bg_opa = border ? LV_OPA_TRANSP : LV_OPA_COVER;
    if (border) {
        d.border_color = lv_color_hex(color);
        d.border_width = border;
        d.border_opa = LV_OPA_COVER;
    }
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &a);
}
static void sound_draw(lv_event_t *event) {
    struct sound_app *s = lv_event_get_user_data(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t a;
    lv_obj_get_coords(s->drawing, &a);
    int ox = a.x1, oy = a.y1;
    int strength = sound_limit((s->rms + 750) * s->gain / 10, 0, 100);
    if (!s->last_data || s->zero_frames || s->error)
        strength = 0;
    /* The halo and ears move only from measured sound, never random inputs. */
    int halo = 150 + strength / 3;
    sound_box(layer, ox + 124 - halo / 2, oy + 108 - halo / 2, halo, halo, 0x1d5361,
              LV_RADIUS_CIRCLE, 2);
    sound_box(layer, ox + 54, oy + 38, 140, 140, 0x0d2835, LV_RADIUS_CIRCLE, 0);
    sound_line(layer, ox + 79, oy + 83, ox + 82, oy + 58 - strength / 8, 0x62e9d2, 5);
    sound_line(layer, ox + 82, oy + 58 - strength / 8, ox + 103, oy + 79, 0x62e9d2, 5);
    sound_line(layer, ox + 146, oy + 79, ox + 166, oy + 58 - strength / 8, 0x62e9d2, 5);
    sound_line(layer, ox + 166, oy + 58 - strength / 8, ox + 170, oy + 84, 0x62e9d2, 5);
    sound_box(layer, ox + 78, oy + 76, 94, 75, 0x62e9d2, 28, 0);
    sound_box(layer, ox + 96, oy + 99, 8, 11, 0x08232e, 4, 0);
    sound_box(layer, ox + 147, oy + 99, 8, 11, 0x08232e, 4, 0);
    sound_box(layer, ox + 85, oy + 118, 17, 5, 0xfba8bb, 2, 0);
    sound_box(layer, ox + 150, oy + 118, 17, 5, 0xfba8bb, 2, 0);
    sound_line(layer, ox + 118, oy + 120, ox + 125, oy + 127, 0x08232e, 3);
    sound_line(layer, ox + 125, oy + 127, ox + 132, oy + 120, 0x08232e, 3);
    sound_box(layer, ox + 117, oy + 139, 17, 26, 0x263f52, 8, 0);
    sound_line(layer, ox + 111, oy + 149, ox + 111, oy + 161, 0xebf7ff, 2);
    sound_line(layer, ox + 139, oy + 149, ox + 139, oy + 161, 0xebf7ff, 2);
    sound_line(layer, ox + 111, oy + 161, ox + 125, oy + 174, 0xebf7ff, 2);
    sound_line(layer, ox + 125, oy + 174, ox + 139, oy + 161, 0xebf7ff, 2);
    sound_line(layer, ox + 125, oy + 174, ox + 125, oy + 182, 0xebf7ff, 2);
    for (int y = 28; y <= 188; y += 40)
        sound_line(layer, ox + 268, oy + y, ox + 906, oy + y, 0x183044, 1);
    for (int x = 268; x <= 906; x += 80)
        sound_line(layer, ox + x, oy + 28, ox + x, oy + 188, 0x10283a, 1);
    if (!s->mode) {
        for (int i = 0; i < SOUND_BANDS; i++) {
            int h = sound_limit(s->shown[i] * s->gain * 148 / 1000, 0, 148);
            uint32_t color = i < 8 ? 0x50dfcc : i < 16 ? 0x5baff8 : 0xc688f3;
            sound_box(layer, ox + 274 + i * 26, oy + 188 - h, 16, h > 0 ? h : 2, color, 3, 0);
            if (h > 8)
                sound_box(layer, ox + 274 + i * 26, oy + 183 - h, 16, 2, 0xe9fcff, 1, 0);
        }
    } else {
        for (int i = 1; i < SOUND_WAVE; i++) {
            int y1 = sound_limit(s->wave[i - 1] * s->gain / 32, -74, 74),
                y2 = sound_limit(s->wave[i] * s->gain / 32, -74, 74);
            sound_line(layer, ox + 270 + (i - 1) * 10, oy + 108 - y1, ox + 270 + i * 10,
                       oy + 108 - y2, 0x62e9d2, 2);
        }
    }
}
static int sound_parse(struct sound_app *s, char *line) {
    if (!strncmp(line, "ERROR ", 6)) {
        s->error = 1;
        return 1;
    }
    if (strncmp(line, "AUDIO ", 6))
        return 0;
    long values[95];
    char *p = line + 6, *end;
    for (unsigned i = 0; i < 95; i++) {
        while (*p == ' ')
            p++;
        if (!*p)
            return 0;
        errno = 0;
        values[i] = strtol(p, &end, 10);
        if (errno || end == p)
            return 0;
        p = end;
    }
    while (*p == ' ' || *p == '\r')
        p++;
    if (*p)
        return 0;
    if (values[0] != 1 || values[1] < 1 || values[1] > 2147483647 || values[2] < 0 ||
        values[2] > 1 || values[3] < -1200 || values[3] > 100 || values[4] < -1200 ||
        values[4] > 100 || values[5] < 0 || values[6] < 0 || values[6] > 512)
        return 0;
    for (int i = 0; i < SOUND_BANDS; i++)
        if (values[7 + i] < 0 || values[7 + i] > 1000)
            return 0;
    for (int i = 0; i < SOUND_WAVE; i++)
        if (values[31 + i] < -65535 || values[31 + i] > 65535)
            return 0;
    s->sequence = (unsigned)values[1];
    s->channel = values[2];
    s->rms = values[3];
    s->peak = values[4];
    s->zero_frames = values[5];
    s->clipped = values[6];
    for (int i = 0; i < SOUND_BANDS; i++)
        s->bands[i] = values[7 + i];
    for (int i = 0; i < SOUND_WAVE; i++)
        s->wave[i] = values[31 + i];
    s->frames++;
    s->error = 0;
    s->last_data = milliseconds();
    return 1;
}
static int sound_self_test(void) {
    struct sound_app s = {0};
    char line[1024];
    int n = snprintf(line, sizeof(line), "AUDIO 1 1 0 -1200 -1200 1 0");
    for (int i = 0; i < 88; i++)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " 0");
    if (!sound_parse(&s, line) || s.frames != 1 || s.rms != -1200 || s.zero_frames != 1)
        return 1;
    char bad[] = "AUDIO 1 2 0 -1210 -1200 0 0";
    if (sound_parse(&s, bad) || s.frames != 1)
        return 2;
    n = snprintf(line, sizeof(line), "AUDIO 1 2 1 -320 -100 0 0");
    for (int i = 0; i < 24; i++)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %d", i * 40);
    for (int i = 0; i < 64; i++)
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %d", (i - 32) * 128);
    if (!sound_parse(&s, line) || s.channel != 1 || s.rms != -320 || s.bands[23] != 920 ||
        s.wave[0] != -4096)
        return 3;
    line[n - 1] = 'x';
    if (sound_parse(&s, line))
        return 4;
    char error[] = "ERROR OPEN -16";
    if (!sound_parse(&s, error) || !s.error)
        return 5;
    return 0;
}
static void sound_stop_capture(struct sound_app *s) {
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    if (s->child > 0) {
        pid_t pid = s->child;
        kill(pid, SIGTERM);
        for (int i = 0; i < 25; i++) {
            int r = waitpid(pid, NULL, WNOHANG);
            if (r == pid || r < 0) {
                s->child = 0;
                break;
            }
            usleep(5000);
        }
        if (s->child > 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
            }
            s->child = 0;
        }
    }
}
static void sound_start_capture(struct sound_app *s) {
    sound_stop_capture(s);
    s->error = 0;
    s->frames = 0;
    s->last_data = 0;
    s->zero_frames = 0;
    s->used = 0;
    s->discard = 0;
    s->began = milliseconds();
    if (headless)
        return;
    int pipes[2];
    if (pipe(pipes)) {
        s->error = 1;
        return;
    }
    s->child = fork();
    if (s->child == 0) {
        dup2(pipes[1], STDOUT_FILENO);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0);
            dup2(null, 2);
        }
        for (int f = 3; f < 256; f++)
            close(f);
        execl("/usr/local/libexec/hw-orb-audio-meter", "hw-orb-audio-meter", NULL);
        _exit(127);
    }
    close(pipes[1]);
    if (s->child < 0) {
        close(pipes[0]);
        s->child = 0;
        s->error = 1;
        return;
    }
    s->fd = pipes[0];
    fcntl(s->fd, F_SETFL, fcntl(s->fd, F_GETFL) | O_NONBLOCK);
    fcntl(s->fd, F_SETFD, FD_CLOEXEC);
}
static void sound_timer(lv_timer_t *timer) {
    struct sound_app *s = lv_timer_get_user_data(timer);
    char buffer[2048];
    int changed = 0;
    for (int pass = 0; s->fd >= 0 && pass < 8; pass++) {
        ssize_t n = read(s->fd, buffer, sizeof(buffer));
        if (n < 0) {
            if (errno != EAGAIN && errno != EINTR)
                s->error = 1;
            break;
        }
        if (!n) {
            close(s->fd);
            s->fd = -1;
            s->error = 1;
            break;
        }
        for (ssize_t i = 0; i < n; i++) {
            if (buffer[i] == '\n') {
                if (!s->discard) {
                    s->line[s->used] = 0;
                    int accepted = sound_parse(s, s->line);
                    changed |= accepted && (!s->zero_frames || s->zero_frames == 1 || s->error);
                }
                s->used = 0;
                s->discard = 0;
            } else if (!s->discard) {
                if (s->used + 1 < sizeof(s->line))
                    s->line[s->used++] = buffer[i];
                else {
                    s->discard = 1;
                    s->used = 0;
                }
            }
        }
    }
    if (s->child > 0 && waitpid(s->child, NULL, WNOHANG) == s->child) {
        s->child = 0;
        s->error = 1;
    }
    uint64_t now = milliseconds();
    int stale = !s->last_data || now - s->last_data > 1000;
    for (int i = 0; i < SOUND_BANDS; i++) {
        int target = stale || s->error ? 0 : s->bands[i];
        int level = target > s->shown[i] ? target : s->shown[i] - (s->shown[i] - target + 2) / 3;
        if (level != s->shown[i])
            changed = 1;
        s->shown[i] = level;
    }
    if (stale || s->error) {
        for (int i = 0; i < SOUND_WAVE; i++)
            if (s->wave[i])
                changed = 1;
        memset(s->wave, 0, sizeof(s->wave));
    }
    char line[160];
    if (s->error)
        snprintf(line, sizeof(line), "麦克风采集不可用 · 点击重试");
    else if (s->zero_frames >= 32)
        snprintf(line, sizeof(line), "采样持续为零 · 请检查麦克风供电和数据接线");
    else if (stale)
        snprintf(line, sizeof(line), "%s",
                 headless                ? "等待麦克风输入"
                 : now - s->began > 2000 ? "尚未收到采样 · 点击重试"
                                         : "正在打开麦克风…");
    else
        snprintf(line, sizeof(line), "MIC %s · 16kHz · %s", s->channel ? "R" : "L",
                 s->clipped ? "输入过载" : "实时采样");
    label_text(s->status, line);
    if (stale || s->error)
        snprintf(line, sizeof(line), "-- dBFS");
    else
        snprintf(line, sizeof(line), "%.1f dBFS", s->rms / 10.0);
    label_text(s->level, line);
    if (changed)
        lv_obj_invalidate(s->drawing);
}
static void sound_control(lv_event_t *event) {
    if (!sound)
        return;
    intptr_t action = (intptr_t)lv_event_get_user_data(event);
    if (action == 0) {
        sound->mode ^= 1;
        label_text(lv_obj_get_child(sound->mode_button, 0), sound->mode ? "切换频谱" : "切换波形");
    } else if (action == 1) {
        sound->gain = sound->gain == 4 ? 1 : sound->gain * 2;
        char b[40];
        snprintf(b, sizeof(b), "灵敏度 ×%d", sound->gain);
        label_text(lv_obj_get_child(sound->gain_button, 0), b);
    } else
        sound_start_capture(sound);
    lv_obj_invalidate(sound->drawing);
}
static void sound_create(void) {
    sound = calloc(1, sizeof(*sound));
    if (!sound)
        abort();
    sound->fd = -1;
    sound->gain = 2;
    sound->rms = sound->peak = -1200;
    lv_obj_set_style_bg_color(app->root, lv_color_hex(0x070f1c), 0);
    app->back = button(app->root, 20, 16, 80, 38, "返回", 0x172b3b);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)HOME);
    label(app->root, 124, 18, 300, "声光实验室", &orb_font26, 0xd6f9f4);
    sound->status = label(app->root, 412, 26, 528, "正在打开麦克风…", &orb_font16, MUTED);
    lv_obj_set_style_text_align(sound->status, LV_TEXT_ALIGN_RIGHT, 0);
    sound->drawing = panel(app->root, 16, 68, 928, 220, 0x091422, 20);
    lv_obj_remove_flag(sound->drawing, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(sound->drawing, sound_draw, LV_EVENT_DRAW_MAIN, sound);
    sound->level = label(app->root, 38, 269, 218, "-- dBFS", &orb_font20, TEAL);
    lv_obj_set_style_text_align(sound->level, LV_TEXT_ALIGN_CENTER, 0);
    label(app->root, 294, 277, 500,
          "60 Hz                         1 kHz                         7.5 kHz",
          &lv_font_montserrat_16, 0x738da4);
    sound->mode_button = button(app->root, 22, 310, 132, 36, "切换波形", 0x17334a);
    lv_obj_add_event_cb(sound->mode_button, sound_control, LV_EVENT_CLICKED, (void *)0);
    sound->gain_button = button(app->root, 168, 310, 142, 36, "灵敏度 ×2", 0x17334a);
    lv_obj_add_event_cb(sound->gain_button, sound_control, LV_EVENT_CLICKED, (void *)1);
    lv_obj_t *retry = button(app->root, 324, 310, 90, 36, "重试", 0x17334a);
    lv_obj_add_event_cb(retry, sound_control, LV_EVENT_CLICKED, (void *)2);
    label(app->root, 470, 319, 470, "仅实时分析，不保存录音 · 长按菜单返回", &orb_font16, 0x728b9f);
    lv_group_add_obj(focus, sound->mode_button);
    lv_group_add_obj(focus, sound->gain_button);
    lv_group_add_obj(focus, retry);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(sound->mode_button);
    sound_start_capture(sound);
    sound->timer = lv_timer_create(sound_timer, 40, sound);
}
static void sound_destroy(void) {
    if (!sound)
        return;
    if (sound->timer)
        lv_timer_delete(sound->timer);
    sound_stop_capture(sound);
    memset(sound, 0, sizeof(*sound));
    free(sound);
    sound = NULL;
}
