/* SPDX-License-Identifier: MIT */
#define JSMN_STATIC
#define JSMN_STRICT
#include <jsmn.h>
#define PC_JSON_SIZE 24576
#define PC_LYRICS 100
struct pc_lyric {
    int64_t ms;
    char text[256];
};
struct local_music;
struct pc_apps {
    lv_timer_t *timer;
    lv_obj_t *status, *clock, *values[3], *temps[2], *fans[2], *gauges[2], *ram_detail, *ram_bar,
        *graph;
    lv_obj_t *title, *artist, *lyrics[6], *lyric_focus[2], *vinyl, *seek, *volume, *elapsed,
        *duration_text, *remaining_text, *play, *previous, *next;
    lv_obj_t *lyric_view, *music_hint, *volume_label;
    char json[PC_JSON_SIZE];
    jsmntok_t tokens[2048];
    int ntokens;
    char name[128], media_title[256], media_artist[192], lyric_status[192];
    struct pc_lyric lines[PC_LYRICS];
    int nlines, lyric_index;
    double cpu, gpu, used, total, cpu_temp, gpu_temp, cpu_fan, gpu_fan, fan;
    float history[2][120];
    unsigned history_pos, history_count;
    int valid, media_available, playing, position_known, stale, route;
    int64_t position, duration;
    uint64_t received, seq, last_read, last_labels, last_history;
    double reel_angle;
    uint64_t animation_at;
    uint64_t drawn_seq;
    int drawn_stale;
    char track_id[192], shown_track[192], seek_track[192], audio_source[80];
    int can_seek, can_control, can_volume, audio_available, lyrics_cached, seek_drag, volume_drag,
        music_edit, lyric_ready, playing_known;
    int can_play, can_previous, can_next;
    int displayed_position_valid, lyrics_synced, lyric_scrolling;
    double volume_pct, audio_level, audio_bands[24], shown_bands[24], shown_level;
    int64_t shown_lyric_ms, next_lyric_ms, seek_duration, displayed_position;
    uint64_t lyric_animation_at, last_music_draw, last_music_open, seek_hold, volume_hold;
    int64_t lyric_last_position;
    uint64_t lyric_last_update;
    struct local_music *local;
    lv_obj_t *local_button, *offline_status;
};
static struct pc_apps *pcui;
static int local_music_active(struct pc_apps *p);
static int local_music_command(const char *action, int64_t value);
static int pc_skip(struct pc_apps *p, int i) {
    int end = p->tokens[i].end;
    while (++i < p->ntokens && p->tokens[i].start < end) {
    }
    return i;
}
static int pc_equal(struct pc_apps *p, int i, const char *s) {
    return i >= 0 && i < p->ntokens && (int)strlen(s) == p->tokens[i].end - p->tokens[i].start &&
           !memcmp(p->json + p->tokens[i].start, s, strlen(s));
}
static int pc_key(struct pc_apps *p, int object, const char *key) {
    if (object < 0 || p->tokens[object].type != JSMN_OBJECT)
        return -1;
    int end = p->tokens[object].end;
    for (int i = object + 1; i + 1 < p->ntokens && p->tokens[i].start < end;) {
        if (pc_equal(p, i, key))
            return i + 1;
        i = pc_skip(p, i + 1);
    }
    return -1;
}
static double pc_number(struct pc_apps *p, int i) {
    if (i < 0 || p->tokens[i].type != JSMN_PRIMITIVE || pc_equal(p, i, "null"))
        return NAN;
    int n = p->tokens[i].end - p->tokens[i].start;
    if (n < 1 || n > 30)
        return NAN;
    char text[32], *end;
    memcpy(text, p->json + p->tokens[i].start, n);
    text[n] = 0;
    double v = strtod(text, &end);
    return *end || !isfinite(v) ? NAN : v;
}
static unsigned pc_hex4(const char *s) {
    unsigned n = 0;
    for (int i = 0; i < 4; i++) {
        unsigned c = (unsigned char)s[i];
        n = n * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    return n;
}
static void pc_string(struct pc_apps *p, int i, char *out, size_t capacity) {
    size_t n = 0;
    out[0] = 0;
    if (i < 0 || p->tokens[i].type != JSMN_STRING)
        return;
    const unsigned char *s = (const unsigned char *)p->json + p->tokens[i].start,
                        *end = (const unsigned char *)p->json + p->tokens[i].end;
    while (s < end && n + 1 < capacity) {
        unsigned c = *s++;
        unsigned char bytes[4];
        int len = 1;
        if (c == '\\' && s < end) {
            c = *s++;
            if (c == 'u' && end - s >= 4) {
                c = pc_hex4((const char *)s);
                s += 4;
                if (c >= 0xd800 && c <= 0xdbff && end - s >= 6 && s[0] == '\\' && s[1] == 'u') {
                    unsigned lo = pc_hex4((const char *)s + 2);
                    if (lo >= 0xdc00 && lo <= 0xdfff) {
                        c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
                        s += 6;
                    }
                }
                if (c >= 0xd800 && c <= 0xdfff)
                    c = '?';
            } else if (c == 'n' || c == 'r' || c == 't' || c == 'b' || c == 'f')
                c = ' ';
            if (c < 32)
                c = ' ';
            if (c < 128)
                bytes[0] = c;
            else if (c < 2048) {
                bytes[0] = 0xc0 | (c >> 6);
                bytes[1] = 0x80 | (c & 63);
                len = 2;
            } else if (c < 65536) {
                bytes[0] = 0xe0 | (c >> 12);
                bytes[1] = 0x80 | ((c >> 6) & 63);
                bytes[2] = 0x80 | (c & 63);
                len = 3;
            } else {
                bytes[0] = 0xf0 | (c >> 18);
                bytes[1] = 0x80 | ((c >> 12) & 63);
                bytes[2] = 0x80 | ((c >> 6) & 63);
                bytes[3] = 0x80 | (c & 63);
                len = 4;
            }
        } else {
            len = c < 128                  ? 1
                  : c >= 0xc2 && c <= 0xdf ? 2
                  : c >= 0xe0 && c <= 0xef ? 3
                  : c >= 0xf0 && c <= 0xf4 ? 4
                                           : 0;
            if (!len || end - s < len - 1) {
                bytes[0] = '?';
                len = 1;
            } else {
                bytes[0] = c < 32 ? ' ' : c;
                for (int j = 1; j < len; j++)
                    bytes[j] = *s++;
            }
        }
        if (n + len >= capacity)
            break;
        memcpy(out + n, bytes, len);
        n += len;
    }
    out[n] = 0;
}
static double pc_metric(struct pc_apps *p, int obj, const char *name, double lo, double hi) {
    double n = pc_number(p, pc_key(p, obj, name));
    return n < lo || n > hi ? NAN : n;
}
static int pc_parse(struct pc_apps *p) {
    jsmn_parser parser;
    jsmn_init(&parser);
    p->ntokens = jsmn_parse(&parser, p->json, strlen(p->json), p->tokens, 2048);
    if (p->ntokens < 3 || p->tokens[0].type != JSMN_OBJECT)
        return -1;
    int packet = pc_key(p, 0, "packet");
    double stamp = pc_number(p, pc_key(p, 0, "received_monotonic_ms"));
    if (packet < 0 || !isfinite(stamp) || stamp < 0 || stamp > 9007199254740991.0 ||
        pc_number(p, pc_key(p, packet, "v")) != 1)
        return -1;
    p->received = (uint64_t)stamp;
    p->valid = 1;
    double seq = pc_number(p, pc_key(p, packet, "seq"));
    p->seq = isfinite(seq) && seq >= 0 && seq <= 9007199254740991.0 ? (uint64_t)seq : 0;
    pc_string(p, pc_key(p, packet, "pc_name"), p->name, sizeof(p->name));
    p->cpu = pc_metric(p, packet, "cpu_pct", 0, 100);
    p->gpu = pc_metric(p, packet, "gpu_pct", 0, 100);
    p->used = pc_metric(p, packet, "ram_used_mb", 0, 1e8);
    p->total = pc_metric(p, packet, "ram_total_mb", 1, 1e8);
    if (p->used > p->total)
        p->used = NAN;
    p->cpu_temp = pc_metric(p, packet, "cpu_temp_c", -50, 180);
    p->gpu_temp = pc_metric(p, packet, "gpu_temp_c", -50, 180);
    p->fan = pc_metric(p, packet, "fan_rpm", 0, 100000);
    p->cpu_fan = pc_metric(p, packet, "cpu_fan_rpm", 0, 100000);
    p->gpu_fan = pc_metric(p, packet, "gpu_fan_rpm", 0, 100000);
    int media = pc_key(p, packet, "media");
    p->media_available = pc_equal(p, pc_key(p, media, "available"), "true");
    p->playing = pc_equal(p, pc_key(p, media, "playing"), "true");
    p->position_known = pc_equal(p, pc_key(p, media, "position_known"), "true");
    pc_string(p, pc_key(p, media, "title"), p->media_title, sizeof(p->media_title));
    pc_string(p, pc_key(p, media, "artist"), p->media_artist, sizeof(p->media_artist));
    pc_string(p, pc_key(p, media, "lyrics_status"), p->lyric_status, sizeof(p->lyric_status));
    pc_string(p, pc_key(p, media, "track_id"), p->track_id, sizeof(p->track_id));
    if (!p->track_id[0])
        snprintf(p->track_id, sizeof(p->track_id), "%.120s|%.60s", p->media_title, p->media_artist);
    p->can_seek = pc_equal(p, pc_key(p, media, "can_seek"), "true");
    p->can_control = pc_equal(p, pc_key(p, media, "can_control"), "true");
    p->can_volume = pc_equal(p, pc_key(p, media, "can_volume"), "true");
    p->playing_known = pc_equal(p, pc_key(p, media, "playing_known"), "true") ||
                       pc_equal(p, pc_key(p, media, "playback_known"), "true");
    int playcap = pc_key(p, media, "can_play_pause"), prevcap = pc_key(p, media, "can_previous"),
        nextcap = pc_key(p, media, "can_next");
    p->can_play = playcap < 0 ? p->can_control : pc_equal(p, playcap, "true");
    p->can_previous = prevcap < 0 ? p->can_control : pc_equal(p, prevcap, "true");
    p->can_next = nextcap < 0 ? p->can_control : pc_equal(p, nextcap, "true");
    p->lyrics_cached = pc_equal(p, pc_key(p, media, "lyrics_cached"), "true");
    p->volume_pct = pc_metric(p, media, "volume_pct", 0, 100);
    p->audio_available = pc_equal(p, pc_key(p, media, "audio_available"), "true");
    p->audio_level = pc_metric(p, media, "audio_level", 0, 1);
    if (!isfinite(p->audio_level))
        p->audio_level = 0;
    pc_string(p, pc_key(p, media, "audio_source"), p->audio_source, sizeof(p->audio_source));
    memset(p->audio_bands, 0, sizeof(p->audio_bands));
    int bands = pc_key(p, media, "audio_bands");
    if (bands >= 0 && p->tokens[bands].type == JSMN_ARRAY) {
        int at = bands + 1;
        for (int i = 0; i < 24 && at < p->ntokens && p->tokens[at].start < p->tokens[bands].end;
             i++, at = pc_skip(p, at)) {
            double b = pc_number(p, at);
            p->audio_bands[i] = isfinite(b) && b >= 0 && b <= 1 ? b : 0;
        }
    }
    double pos = pc_number(p, pc_key(p, media, "position_ms")),
           dur = pc_number(p, pc_key(p, media, "duration_ms"));
    p->position = isfinite(pos) && pos >= 0 && pos < 1e10 ? (int64_t)pos : 0;
    p->duration = isfinite(dur) && dur >= 0 && dur < 1e10 ? (int64_t)dur : 0;
    p->nlines = 0;
    int lyrics = pc_key(p, media, "lyrics");
    if (lyrics >= 0 && p->tokens[lyrics].type == JSMN_ARRAY)
        for (int i = lyrics + 1;
             i < p->ntokens && p->tokens[i].start < p->tokens[lyrics].end && p->nlines < PC_LYRICS;
             i = pc_skip(p, i)) {
            double ms = pc_number(p, pc_key(p, i, "ms"));
            if (!isfinite(ms) || ms < 0 || ms > 1e10)
                continue;
            if (p->nlines && ms < p->lines[p->nlines - 1].ms)
                continue;
            struct pc_lyric *l = &p->lines[p->nlines];
            l->ms = (int64_t)ms;
            pc_string(p, pc_key(p, i, "text"), l->text, sizeof(l->text));
            if (l->text[0])
                p->nlines++;
        }
    return 0;
}
static void pc_read_state(struct pc_apps *p) {
    if (local_music_active(p))
        return;
    const char *path = "/run/hw-orb-link/state.json";
    if (headless) {
        path = getenv("HWORB_LINK_PREVIEW");
        if (!path)
            return;
    }
    int n = read_text(path, p->json, sizeof(p->json));
    if (n <= 0 || n >= PC_JSON_SIZE - 1)
        return;
    if (pc_parse(p) == 0 && headless)
        p->received = milliseconds();
}
static void pc_line(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t color, int width) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = lv_color_hex(color);
    d.width = width;
    d.opa = 255;
    d.p1 = (lv_point_precise_t){x1, y1};
    d.p2 = (lv_point_precise_t){x2, y2};
    lv_draw_line(layer, &d);
}
static void pc_circle(lv_layer_t *layer, int x, int y, int r, uint32_t color, int width) {
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = (lv_point_t){x, y};
    d.radius = r;
    d.width = width;
    d.color = lv_color_hex(color);
    d.opa = 255;
    d.start_angle = 0;
    d.end_angle = 360;
    lv_draw_arc(layer, &d);
}
/* Native vector HUD: no bitmap backgrounds, full-screen layers or idle animation. */
#define PC_RED 0xff514c
#define PC_BLUE 0x28baff
static void pc_arc(lv_layer_t *layer, int x, int y, int r, int from, int to, uint32_t color,
                   int width) {
    if (to <= from)
        return;
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center = (lv_point_t){x, y};
    d.radius = r;
    d.width = width;
    d.color = lv_color_hex(color);
    d.opa = 255;
    d.start_angle = from;
    d.end_angle = to;
    lv_draw_arc(layer, &d);
}
static void pc_rect(lv_layer_t *layer, int x, int y, int w, int h, uint32_t color) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = 255;
    lv_area_t area = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(layer, &d, &area);
}
static void pc_hud_frame(lv_event_t *e) {
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *layer = lv_event_get_layer(e);
    for (int y = 72; y < 312; y += 6)
        pc_line(layer, a.x1 + 16, a.y1 + y, a.x1 + 944, a.y1 + y, 0x0c1119, 1);
    const int edge[][2] = {{16, 27},  {28, 14},  {330, 14}, {350, 27}, {610, 27},
                           {630, 14}, {932, 14}, {944, 27}, {944, 54}, {932, 66},
                           {28, 66},  {16, 54},  {16, 27}};
    for (unsigned i = 1; i < sizeof(edge) / sizeof(*edge); i++)
        pc_line(layer, a.x1 + edge[i - 1][0], a.y1 + edge[i - 1][1], a.x1 + edge[i][0],
                a.y1 + edge[i][1], 0x34414f, 1);
    pc_line(layer, a.x1 + 351, a.y1 + 29, a.x1 + 609, a.y1 + 29, 0x612d32, 2);
    pc_line(layer, a.x1 + 130, a.y1 + 60, a.x1 + 266, a.y1 + 60, PC_RED, 2);
    pc_line(layer, a.x1 + 784, a.y1 + 60, a.x1 + 922, a.y1 + 60, PC_BLUE, 2);
    pc_line(layer, a.x1 + 16, a.y1 + 319, a.x1 + 338, a.y1 + 319, 0x34414f, 1);
    pc_line(layer, a.x1 + 338, a.y1 + 319, a.x1 + 350, a.y1 + 326, 0x34414f, 1);
    pc_line(layer, a.x1 + 350, a.y1 + 326, a.x1 + 610, a.y1 + 326, 0x612d32, 1);
    pc_line(layer, a.x1 + 610, a.y1 + 326, a.x1 + 622, a.y1 + 319, 0x34414f, 1);
    pc_line(layer, a.x1 + 622, a.y1 + 319, a.x1 + 944, a.y1 + 319, 0x34414f, 1);
    for (int x = 24; x <= 936; x += 912) {
        pc_circle(layer, a.x1 + x, a.y1 + 40, 3, 0x65707b, 1);
        pc_line(layer, a.x1 + x - 1, a.y1 + 39, a.x1 + x + 1, a.y1 + 41, 0x65707b, 1);
    }
}
static void pc_gauge_draw(lv_event_t *e) {
    if (!pcui)
        return;
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *layer = lv_event_get_layer(e);
    int cx = a.x1 + 118, cy = a.y1 + 114;
    uint32_t accent = index ? PC_BLUE : PC_RED;
    double value = index ? pcui->gpu : pcui->cpu;
    int valid = !pcui->stale && isfinite(value);
    pc_arc(layer, cx, cy, 114, 133, 407, 0x18212d, 6);
    pc_arc(layer, cx, cy, 114, 133, 407, 0x4d5967, 1);
    pc_arc(layer, cx, cy, 110, 135, 405, 0x080d14, 2);
    pc_arc(layer, cx, cy, 98, 135, 405, index ? 0x112c40 : 0x351c25, 8);
    if (valid && value > 0)
        pc_arc(layer, cx, cy, 98, 135, 135 + (int)(270 * value / 100), accent, 8);
    pc_arc(layer, cx, cy, 85, 135, 405, 0x243140, 1);
    for (int i = 0; i <= 40; i++) {
        double angle = (135 + i * 6.75) * .01745329252;
        int outer = 106, inner = i % 5 ? 102 : 100;
        uint32_t color = valid && value > 0 && i <= value * .4 ? accent : 0x35404e;
        pc_line(layer, cx + (int)(inner * cos(angle)), cy + (int)(inner * sin(angle)),
                cx + (int)(outer * cos(angle)), cy + (int)(outer * sin(angle)), color,
                i % 5 ? 1 : 2);
    }
    /* Needle marker is bounded to the measured value, never a decorative sweep. */
    if (valid) {
        double angle = (135 + value * 2.7) * .01745329252;
        pc_line(layer, cx + (int)(87 * cos(angle)), cy + (int)(87 * sin(angle)),
                cx + (int)(98 * cos(angle)), cy + (int)(98 * sin(angle)), 0xf1f5fc, 2);
    }
    pc_line(layer, cx - 29, cy + 88, cx + 29, cy + 88, index ? 0x24668b : 0x8c363b, 2);
}
static void pc_ram_draw(lv_event_t *e) {
    if (!pcui)
        return;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *layer = lv_event_get_layer(e);
    double percent = !pcui->stale && isfinite(pcui->used) && isfinite(pcui->total)
                         ? pcui->used * 100 / pcui->total
                         : 0;
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    for (int i = 0; i < 24; i++) {
        int x1 = i * w / 24, x2 = (i + 1) * w / 24;
        uint32_t color = (i + 1) * 100 <= percent * 24 ? (i < 18 ? PC_BLUE : PC_RED) : 0x24313e;
        pc_rect(layer, a.x1 + x1, a.y1, x2 - x1 - 2, h, color);
    }
}
static void pc_graph_draw(lv_event_t *e) {
    if (!pcui)
        return;
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_layer_t *layer = lv_event_get_layer(e);
    int w = lv_area_get_width(&a) - 1, h = lv_area_get_height(&a) - 1;
    for (int y = 0; y <= 2; y++)
        pc_line(layer, a.x1, a.y1 + y * h / 2, a.x2, a.y1 + y * h / 2, 0x22303f, 1);
    for (int x = 0; x <= 4; x++)
        pc_line(layer, a.x1 + x * w / 4, a.y1, a.x1 + x * w / 4, a.y2, 0x172330, 1);
    for (int series = 0; series < 2; series++)
        for (unsigned i = 1; i < pcui->history_count; i++) {
            unsigned start = (pcui->history_pos + 120 - pcui->history_count) % 120;
            float x = pcui->history[series][(start + i - 1) % 120],
                  y = pcui->history[series][(start + i) % 120];
            if (!isfinite(x) || !isfinite(y))
                continue;
            unsigned slot = 120 - pcui->history_count + i;
            pc_line(layer, a.x1 + (slot - 1) * w / 119, a.y2 - (int)(x * h / 100),
                    a.x1 + slot * w / 119, a.y2 - (int)(y * h / 100), series ? PC_BLUE : PC_RED, 2);
        }
}
static uint64_t pc_last_command;
static void pc_send_command(const char *action, int64_t value) {
    if (local_music_command(action, value))
        return;
    if (headless)
        return;
    uint64_t now = milliseconds();
    if (!strcmp(action, "music_open") && now >= pc_last_command && now - pc_last_command < 200)
        return;
    uint64_t id = now > pc_last_command ? now : pc_last_command + 1;
    char b[192];
    int n;
    const char *track = pcui ? pcui->seek_track : "";
    int valid_track = strlen(track) == 16;
    for (int i = 0; valid_track && i < 16; i++)
        if (!isxdigit((unsigned char)track[i]))
            valid_track = 0;
    if (!strcmp(action, "seek") && valid_track)
        n = snprintf(b, sizeof(b),
                     "{\"id\":%llu,\"action\":\"seek\",\"position_ms\":%lld,\"track_id\":\"%s\"}\n",
                     (unsigned long long)id, (long long)value, track);
    else if (!strcmp(action, "seek"))
        n = snprintf(b, sizeof(b), "{\"id\":%llu,\"action\":\"seek\",\"position_ms\":%lld}\n",
                     (unsigned long long)id, (long long)value);
    else if (!strcmp(action, "volume"))
        n = snprintf(b, sizeof(b), "{\"id\":%llu,\"action\":\"volume\",\"volume_pct\":%lld}\n",
                     (unsigned long long)id, (long long)value);
    else
        n = snprintf(b, sizeof(b), "{\"id\":%llu,\"action\":\"%s\"}\n", (unsigned long long)id,
                     action);
    int fd = open("/run/hw-orb-link/command.json.new", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return;
    int ok = write(fd, b, n) == n;
    close(fd);
    if (ok && rename("/run/hw-orb-link/command.json.new", "/run/hw-orb-link/command.json") == 0)
        pc_last_command = id;
}
static void pc_command(lv_event_t *event) {
    if (!pcui || pcui->stale || !pcui->media_available)
        return;
    const char *action = lv_event_get_user_data(event);
    if ((!strcmp(action, "play_pause") && !pcui->can_play) ||
        (!strcmp(action, "previous") && !pcui->can_previous) ||
        (!strcmp(action, "next") && !pcui->can_next))
        return;
    pc_send_command(action, 0);
}
static void pc_value(lv_obj_t *obj, double number, const char *format) {
    char b[96];
    if (!isfinite(number))
        snprintf(b, sizeof(b), "--");
    else
        snprintf(b, sizeof(b), format, number);
    label_text(obj, b);
}
static int64_t pc_position(struct pc_apps *p, uint64_t now) {
    int64_t position = p->position;
    if (p->playing && p->position_known && !p->stale && now >= p->received)
        position += (int64_t)(now - p->received);
    if (p->duration > 0 && position > p->duration)
        position = p->duration;
    return position;
}
#include "local-music-app.h"
#include "music-app.h"
static void pc_update_labels(struct pc_apps *p, uint64_t now) {
    char b[256];
    time_t wall = time(NULL);
    struct tm tm;
    localtime_r(&wall, &tm);
    if (tm.tm_year < 124)
        snprintf(b, sizeof(b), "--:--:--");
    else
        strftime(b, sizeof(b), "%H:%M:%S", &tm);
    label_text(p->clock, b);
    if (p->stale)
        snprintf(b, sizeof(b), "蓝牙数据未连接 · 请启动电脑端 HW Orb Link");
    else
        snprintf(b, sizeof(b), "蓝牙已连接 · %.100s%s", p->name, headless ? " · 预览数据" : "");
    if (p->route == PC_MONITOR)
        label_text(p->status, b);
    if (p->route == PC_MONITOR) {
        pc_value(p->values[0], p->stale ? NAN : p->cpu, "%.0f%%");
        pc_value(p->values[1], p->stale ? NAN : p->gpu, "%.0f%%");
        double percent =
            !p->stale && isfinite(p->used) && isfinite(p->total) ? p->used * 100 / p->total : NAN;
        pc_value(p->values[2], percent, "%.0f%%");
        for (int i = 0; i < 2; i++) {
            pc_value(p->temps[i], p->stale ? NAN : (i ? p->gpu_temp : p->cpu_temp), "%.0f°C");
            pc_value(p->fans[i], p->stale ? NAN : (i ? p->gpu_fan : p->cpu_fan), "%.0f");
        }
        if (!p->stale && isfinite(p->used) && isfinite(p->total))
            snprintf(b, sizeof(b), "%.1f / %.1f GB", p->used / 1024, p->total / 1024);
        else
            snprintf(b, sizeof(b), "内存数据未提供");
        label_text(p->ram_detail, b);
        if (p->drawn_seq != p->seq || p->drawn_stale != p->stale) {
            for (int i = 0; i < 2; i++)
                lv_obj_invalidate(p->gauges[i]);
            lv_obj_invalidate(p->ram_bar);
            p->drawn_seq = p->seq;
            p->drawn_stale = p->stale;
        }
    } else {
        music_update(p, now);
    }
}
static void pc_tick(lv_timer_t *timer) {
    struct pc_apps *p = lv_timer_get_user_data(timer);
    uint64_t now = milliseconds();
    if (p->route == MUSIC)
        local_music_tick(p, now);
    if (now - p->last_read >= (p->route == MUSIC ? 80 : 500)) {
        pc_read_state(p);
        now = milliseconds();
        p->last_read = now;
    }
    p->stale = !p->valid || now < p->received || now - p->received > 5000;
    if (now - p->last_labels >= (p->route == MUSIC ? 80 : 200)) {
        pc_update_labels(p, now);
        p->last_labels = now;
    }
    if (p->route == PC_MONITOR) {
        if (now - p->last_history >= 1000) {
            p->history[0][p->history_pos] = p->stale ? NAN : p->cpu;
            p->history[1][p->history_pos] = p->stale ? NAN : p->gpu;
            p->history_pos = (p->history_pos + 1) % 120;
            if (p->history_count < 120)
                p->history_count++;
            p->last_history = now;
            lv_obj_invalidate(p->graph);
        }
    } else
        music_tick(p, now);
    p->animation_at = now;
}
static lv_obj_t *pc_hud_card(int x, int y, int width, int height, const char *title,
                             uint32_t accent) {
    lv_obj_t *card = panel(app->root, x, y, width, height, 0x0c141f, 5);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_color(card, lv_color_hex(0x394554), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_t *stripe = panel(card, 1, 12, 2, 20, accent, 0);
    lv_obj_remove_flag(stripe, LV_OBJ_FLAG_CLICKABLE);
    label(card, 12, 8, width - 24, title, &orb_font16, 0x9aa9b9);
    return card;
}
static void pc_build_hud(struct pc_apps *p) {
    for (int i = 0; i < 2; i++) {
        lv_obj_t *g = panel(app->root, 16 + i * 236, 72, 236, 238, 0, 0);
        p->gauges[i] = g;
        lv_obj_set_style_bg_opa(g, 0, 0);
        lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(g, pc_gauge_draw, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)i);
        lv_obj_t *t = label(g, 40, 45, 156, i ? "GPU" : "CPU", &orb_font26, i ? PC_BLUE : PC_RED);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        p->values[i] = label(g, 29, 79, 178, "--", &orb_number48, 0xf1f5fa);
        lv_obj_set_style_text_align(p->values[i], LV_TEXT_ALIGN_CENTER, 0);
        t = label(g, 30, 143, 176, i ? "GRAPHICS / 显卡" : "PROCESSOR / 处理器", &orb_font16,
                  0x8494a6);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        label(g, 40, 191, 40, "0", &lv_font_montserrat_16, 0x627389);
        t = label(g, 157, 191, 40, "100", &lv_font_montserrat_16, 0x627389);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_RIGHT, 0);
        t = label(g, 68, 214, 100, "负载 / %", &orb_font16, 0x697a8f);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_t *temperature = pc_hud_card(500, 80, 214, 108, "TEMPERATURE / 温度", PC_RED);
    lv_obj_t *fan = pc_hud_card(728, 80, 216, 108, "FAN SPEED / 风扇", PC_BLUE);
    for (int i = 0; i < 2; i++) {
        uint32_t accent = i ? PC_BLUE : PC_RED;
        label(temperature, 14, 41 + i * 35, 50, i ? "GPU" : "CPU", &orb_font16, accent);
        p->temps[i] = label(temperature, 76, 29 + i * 35, 122, "--", &orb_font26, 0xe6eef8);
        lv_obj_set_style_text_align(p->temps[i], LV_TEXT_ALIGN_RIGHT, 0);
        label(fan, 14, 41 + i * 35, 50, i ? "GPU" : "CPU", &orb_font16, accent);
        p->fans[i] = label(fan, 64, 29 + i * 35, 94, "--", &orb_font26, 0xe6eef8);
        lv_obj_set_style_text_align(p->fans[i], LV_TEXT_ALIGN_RIGHT, 0);
        label(fan, 166, 41 + i * 35, 44, "RPM", &lv_font_montserrat_16, 0x657b90);
    }
    lv_obj_t *ram = pc_hud_card(500, 200, 214, 106, "RAM / 内存", PC_BLUE);
    p->values[2] = label(ram, 119, 2, 82, "--", &orb_font26, 0xe6eef8);
    lv_obj_set_style_text_align(p->values[2], LV_TEXT_ALIGN_RIGHT, 0);
    p->ram_detail = label(ram, 12, 43, 190, "", &orb_font16, 0xa9b9ca);
    p->ram_bar = panel(ram, 12, 76, 190, 14, 0, 0);
    lv_obj_set_style_bg_opa(p->ram_bar, 0, 0);
    lv_obj_remove_flag(p->ram_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p->ram_bar, pc_ram_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_t *history = pc_hud_card(728, 200, 216, 106, "", PC_RED);
    label(history, 12, 8, 40, "CPU", &orb_font16, PC_RED);
    label(history, 60, 8, 42, "GPU", &orb_font16, PC_BLUE);
    label(history, 144, 8, 62, "120s", &lv_font_montserrat_16, 0x7e91a6);
    p->graph = panel(history, 12, 37, 190, 54, 0, 0);
    lv_obj_set_style_bg_opa(p->graph, 0, 0);
    lv_obj_remove_flag(p->graph, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p->graph, pc_graph_draw, LV_EVENT_DRAW_MAIN, NULL);
    p->status = label(app->root, 36, 332, 664, "", &orb_font16, 0x8aa1b9);
    lv_obj_set_height(p->status, 23);
    lv_label_set_long_mode(p->status, LV_LABEL_LONG_DOT);
    label(app->root, 742, 332, 196, "BLUETOOTH / 1Hz", &lv_font_montserrat_16, 0x5484a0);
}
static void pc_create(enum route route) {
    pcui = calloc(1, sizeof(*pcui));
    if (!pcui)
        abort();
    struct pc_apps *p = pcui;
    p->route = route;
    p->stale = 1;
    p->lyric_index = -1;
    p->animation_at = milliseconds();
    p->cpu = p->gpu = p->used = p->total = p->cpu_temp = p->gpu_temp = p->cpu_fan = p->gpu_fan =
        p->fan = NAN;
    uint32_t bg = route == MUSIC ? 0x171a18 : 0x080d14;
    lv_obj_set_style_bg_color(app->root, lv_color_hex(bg), 0);
    if (route == PC_MONITOR)
        lv_obj_add_event_cb(app->root, pc_hud_frame, LV_EVENT_DRAW_MAIN, NULL);
    app->back = button(app->root, 36, 30, 72, 34, "返回", route == MUSIC ? 0x39362c : 0x1b3445);
    lv_obj_set_style_radius(app->back, 10, 0);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)HOME);
    lv_group_add_obj(focus, app->back);
    p->clock =
        label(app->root, 782, 33, 144, "", &orb_font20, route == MUSIC ? 0xcab78c : 0x7be2e7);
    lv_obj_set_style_text_align(p->clock, LV_TEXT_ALIGN_RIGHT, 0);
    if (route == PC_MONITOR) {
        lv_obj_set_pos(app->back, 36, 27);
        lv_obj_set_size(app->back, 72, 32);
        lv_obj_set_style_radius(app->back, 3, 0);
        lv_obj_set_style_bg_color(app->back, lv_color_hex(0x212832), 0);
        lv_obj_set_pos(p->clock, 782, 32);
        lv_obj_set_style_text_color(p->clock, lv_color_hex(0xa9d9f3), 0);
        label(app->root, 130, 32, 230, "电脑性能监控", &orb_font20, 0x9eaec0);
        lv_obj_t *heading = label(app->root, 359, 30, 242, "PERF HUD", &orb_font26, PC_RED);
        lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
        pc_build_hud(p);
    } else {
        music_create(p);
    }
    lv_group_focus_obj(app->back);
    pc_read_state(p);
    p->stale = !p->valid || milliseconds() < p->received || milliseconds() - p->received > 5000;
    pc_update_labels(p, milliseconds());
    if (route == MUSIC)
        music_tick(p, milliseconds());
    p->timer = lv_timer_create(pc_tick, route == PC_MONITOR ? 200 : 40, p);
}
static void pc_destroy(void) {
    if (!pcui)
        return;
    if (pcui->route == MUSIC) {
        local_music_destroy(pcui);
        pc_send_command("music_close", 0);
    }
    if (pcui->timer)
        lv_timer_delete(pcui->timer);
    memset(pcui, 0, sizeof(*pcui));
    free(pcui);
    pcui = NULL;
}
static int pc_self_test(void) {
    struct pc_apps *p = calloc(1, sizeof(*p));
    if (!p)
        return 1;
    snprintf(p->json, sizeof(p->json),
             "{\"received_monotonic_ms\":1000,\"packet\":{\"v\":1,\"seq\":2,\"cpu_pct\":25,\"gpu_"
             "pct\":null,\"cpu_temp_c\":999,\"ram_total_mb\":16384,\"pc_name\":\"PC\",\"media\":{"
             "\"available\":true,\"playing\":true,\"position_known\":true,\"title\":"
             "\"\\u6d4b\\u8bd5\",\"position_ms\":2000,\"duration_ms\":10000,\"lyrics\":[{\"ms\":"
             "1000,\"text\":\"first\"},{\"ms\":3000,\"text\":\"second\"}]}}}");
    int fail = pc_parse(p) || p->cpu != 25 || isfinite(p->gpu) || isfinite(p->cpu_temp) ||
               strcmp(p->media_title, "测试") || p->nlines != 2 || pc_position(p, 2000) != 3000;
    p->stale = 1;
    if (pc_position(p, 99999) != 2000)
        fail = 1;
    strcpy(p->json, "{\"packet\":{}");
    if (pc_parse(p) == 0)
        fail = 1;
    free(p);
    return fail;
}
