#ifndef HW_ORB_LOCAL_MUSIC_APP_H
#define HW_ORB_LOCAL_MUSIC_APP_H
/* SPDX-License-Identifier: MIT. On-demand local playback, no shell commands,
 * downloaded audio or permanent service. Track files live outside OTA slots. */
#include <dirent.h>
#include <sys/prctl.h>
#include "local-lyrics-app.h"
#define LOCAL_TRACKS 50
#define LOCAL_BASE "/var/lib/hw-orb-music/"
struct local_track {
    char id[65], path[90], title[256], artist[192], lyric_path[90];
    int64_t duration, preview_start;
    int preview, preview_mapped;
};
struct local_music {
    struct local_track tracks[LOCAL_TRACKS];
    int count, selected, active, playing, volume;
    pid_t pid;
    int64_t position;
    uint64_t began;
    lv_obj_t *modal, *close, *pc_mode, *rows[LOCAL_TRACKS];
    char error[160];
    struct local_lyrics lyrics;
};
static void music_update(struct pc_apps *p, uint64_t now);
static int local_music_active(struct pc_apps *p) {
    return p && p->route == MUSIC && p->local && p->local->active;
}
static int local_music_safe_dirs(void) {
    struct stat s;
    return !lstat("/var/lib/hw-orb-music", &s) && S_ISDIR(s.st_mode) &&
           !lstat("/var/lib/hw-orb-music/tracks", &s) && S_ISDIR(s.st_mode);
}
static int local_track_path(const char *id, const char *path) {
    if (strlen(id) != 64 || strncmp(path, "tracks/", 7) || strncmp(path + 7, id, 64))
        return 0;
    for (int i = 0; i < 64; i++)
        if (!isdigit((unsigned char)id[i]) && (id[i] < 'a' || id[i] > 'f'))
            return 0;
    const char *ext = path + 71;
    return !strcmp(ext, ".mp3") || !strcmp(ext, ".m4a") || !strcmp(ext, ".flac") ||
           !strcmp(ext, ".wav");
}
static int local_music_parse(struct local_music *l, const char *json) {
    size_t n = strlen(json);
    if (!n || n >= PC_JSON_SIZE)
        return 0;
    struct pc_apps *p = calloc(1, sizeof(*p));
    if (!p)
        return 0;
    memcpy(p->json, json, n + 1);
    jsmn_parser parser;
    jsmn_init(&parser);
    p->ntokens = jsmn_parse(&parser, p->json, n, p->tokens, 2048);
    int ok =
        p->ntokens > 0 && p->tokens[0].type == JSMN_OBJECT && pc_number(p, pc_key(p, 0, "v")) == 1;
    if (ok)
        for (size_t at = (size_t)p->tokens[0].end; at < n; at++)
            if (!isspace((unsigned char)json[at]))
                ok = 0;
    int tracks = ok ? pc_key(p, 0, "tracks") : -1;
    l->count = 0;
    if (tracks < 0 || p->tokens[tracks].type != JSMN_ARRAY)
        ok = 0;
    if (ok)
        for (int at = tracks + 1; at < p->ntokens && p->tokens[at].start < p->tokens[tracks].end;
             at = pc_skip(p, at)) {
            if (l->count == LOCAL_TRACKS) {
                ok = 0;
                break;
            }
            struct local_track t = {0};
            if (p->tokens[at].type != JSMN_OBJECT)
                continue;
            pc_string(p, pc_key(p, at, "id"), t.id, sizeof(t.id));
            pc_string(p, pc_key(p, at, "path"), t.path, sizeof(t.path));
            pc_string(p, pc_key(p, at, "title"), t.title, sizeof(t.title));
            pc_string(p, pc_key(p, at, "artist"), t.artist, sizeof(t.artist));
            double duration = pc_number(p, pc_key(p, at, "duration_ms"));
            if (!local_track_path(t.id, t.path) || !t.title[0] || !isfinite(duration) ||
                duration < 100 || duration > 43200000)
                continue;
            int duplicate = 0;
            for (int i = 0; i < l->count; i++)
                if (!strcmp(l->tracks[i].id, t.id))
                    duplicate = 1;
            if (duplicate)
                continue;
            t.duration = (int64_t)duration;
            t.preview = pc_equal(p, pc_key(p, at, "is_preview"), "true");
            pc_string(p, pc_key(p, at, "lyric_path"), t.lyric_path, sizeof(t.lyric_path));
            if (t.lyric_path[0] && !local_lrc_sidecar(t.id, t.lyric_path))
                t.lyric_path[0] = 0;
            double start = pc_number(p, pc_key(p, at, "preview_start_ms"));
            if (isfinite(start) && start >= 0 && start <= 43200000 && floor(start) == start) {
                t.preview_start = (int64_t)start;
                t.preview_mapped = 1;
            }
            l->tracks[l->count++] = t;
        }
    free(p);
    if (!ok)
        l->count = 0;
    return ok;
}
static struct local_music *local_music_ensure(struct pc_apps *p) {
    if (!p->local) {
        p->local = calloc(1, sizeof(*p->local));
        if (p->local) {
            p->local->selected = -1;
            p->local->volume = 38;
        }
    }
    return p->local;
}
static int64_t local_music_position(struct local_music *l, uint64_t now) {
    int64_t pos = l->position;
    if (l->playing && now >= l->began)
        pos += (int64_t)(now - l->began);
    if (l->selected >= 0 && pos > l->tracks[l->selected].duration)
        pos = l->tracks[l->selected].duration;
    return pos;
}
static void local_music_stop(struct local_music *l) {
    if (l->pid > 0) {
        kill(l->pid, SIGTERM);
        uint64_t until = milliseconds() + 250;
        while (milliseconds() < until) {
            pid_t r = waitpid(l->pid, NULL, WNOHANG);
            if (r == l->pid || (r < 0 && errno == ECHILD)) {
                l->pid = 0;
                break;
            }
            usleep(5000);
        }
        if (l->pid > 0) {
            kill(l->pid, SIGKILL);
            while (waitpid(l->pid, NULL, 0) < 0 && errno == EINTR) {
            }
            l->pid = 0;
        }
    }
}
static void local_music_apply(struct pc_apps *p, uint64_t now) {
    struct local_music *l = p->local;
    if (!l || !l->active || l->selected < 0)
        return;
    struct local_track *t = &l->tracks[l->selected];
    p->valid = p->media_available = p->playing_known = p->position_known = p->can_seek =
        p->can_play = p->can_control = p->can_volume = 1;
    p->can_previous = p->can_next = l->count > 1;
    p->stale = 0;
    p->playing = l->playing;
    p->position = local_music_position(l, now);
    p->received = now;
    p->duration = t->duration;
    p->volume_pct = l->volume;
    snprintf(p->track_id, sizeof(p->track_id), "local-%s", t->id);
    snprintf(p->media_title, sizeof(p->media_title), "%s", t->title);
    snprintf(p->media_artist, sizeof(p->media_artist), "%.130s%s", t->artist,
             t->preview ? " · 官方试听" : " · 本地音乐");
    snprintf(p->lyric_status, sizeof(p->lyric_status), "%s",
             local_lyrics_message(&l->lyrics, t->preview));
    local_lyrics_window(&l->lyrics, p, p->position);
    p->audio_available = 0;
    p->audio_level = 0;
    memset(p->audio_bands, 0, sizeof(p->audio_bands));
}
static void local_music_launch(struct pc_apps *p, int64_t position) {
    struct local_music *l = p->local;
    if (!l || l->selected < 0 || l->selected >= l->count)
        return;
    local_music_stop(l);
    struct local_track *t = &l->tracks[l->selected];
    if (position < 0)
        position = 0;
    if (position > t->duration)
        position = t->duration;
    l->position = position;
    l->began = milliseconds();
    l->playing = 0;
    l->error[0] = 0;
    if (position == t->duration) {
        local_music_apply(p, l->began);
        return;
    }
    if (headless) {
        l->playing = 1;
        local_music_apply(p, l->began);
        return;
    }
    char file[128];
    snprintf(file, sizeof(file), LOCAL_BASE "%s", t->path);
    struct stat info;
    int input = local_music_safe_dirs() ? open(file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    if (input < 0 || fstat(input, &info) || !S_ISREG(info.st_mode) || info.st_size < 16 ||
        info.st_size > 200 * 1024 * 1024) {
        if (input >= 0)
            close(input);
        snprintf(l->error, sizeof(l->error), "歌曲文件不存在或无法读取");
        local_music_apply(p, l->began);
        return;
    }
    char seek[48], gain[48];
    snprintf(seek, sizeof(seek), "%.3f", position / 1000.0);
    snprintf(gain, sizeof(gain), "volume=%.4f", l->volume * .004);
    pid_t owner = getpid(), pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != owner)
            _exit(125);
        int null = open("/dev/null", O_RDWR);
        if (null < 0)
            _exit(126);
        dup2(null, 0);
        dup2(null, 1);
        dup2(null, 2);
        if (null > 2 && null != input)
            close(null);
        int flags = fcntl(input, F_GETFD);
        if (flags < 0 || fcntl(input, F_SETFD, flags & ~FD_CLOEXEC) < 0)
            _exit(126);
        char descriptor[48];
        snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", input);
        DIR *dir = opendir("/proc/self/fd");
        if (!dir)
            _exit(126);
        int keep = dirfd(dir);
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            char *end;
            long fd = strtol(entry->d_name, &end, 10);
            if (!*end && fd > 2 && fd != input && fd != keep)
                close((int)fd);
        }
        closedir(dir);
        execl("/usr/bin/ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-re",
              "-ss", seek, "-i", descriptor, "-vn", "-sn", "-dn", "-ac", "2", "-ar", "48000", "-af",
              gain, "-f", "alsa", "hw:0,0", (char *)NULL);
        _exit(127);
    }
    close(input);
    if (pid < 0) {
        snprintf(l->error, sizeof(l->error), "无法启动本地播放");
        local_music_apply(p, l->began);
        return;
    }
    l->pid = pid;
    l->playing = 1;
    local_music_apply(p, l->began);
}
static void local_music_select(struct pc_apps *p, int selected) {
    struct local_music *l = p->local;
    if (!l || selected < 0 || selected >= l->count)
        return;
    if (!l->active)
        pc_send_command("music_close", 0);
    l->active = 1;
    l->selected = selected;
    p->shown_track[0] = 0;
    p->displayed_position_valid = 0;
    struct local_track *t = &l->tracks[selected];
    local_lyrics_clear(&l->lyrics);
    p->nlines = p->lyrics_cached = p->lyric_ready = 0;
    if (!headless)
        local_lyrics_load(&l->lyrics, t->id, t->lyric_path, t->preview, t->preview_mapped,
                          t->preview_start);
    else if (t->preview && !t->preview_mapped)
        l->lyrics.state = LOCAL_LRC_UNMAPPED;
    local_music_launch(p, 0);
}
static void local_music_tick(struct pc_apps *p, uint64_t now) {
    struct local_music *l = p->local;
    if (!l || !l->active)
        return;
    if (l->pid > 0) {
        int status;
        pid_t result = waitpid(l->pid, &status, WNOHANG);
        if (result < 0 && errno == ECHILD) {
            l->pid = 0;
            l->playing = 0;
            snprintf(l->error, sizeof(l->error), "播放进程已结束，请重新播放");
        } else if (result == l->pid) {
            l->pid = 0;
            l->position = local_music_position(l, now);
            l->playing = 0;
            if (!WIFEXITED(status) || WEXITSTATUS(status))
                snprintf(l->error, sizeof(l->error), "播放失败，请检查音频输出或文件");
            else
                l->position = l->tracks[l->selected].duration;
        }
    }
    if (headless && l->playing && local_music_position(l, now) >= l->tracks[l->selected].duration) {
        l->position = l->tracks[l->selected].duration;
        l->playing = 0;
    }
    local_music_apply(p, now);
}
static int local_music_command(const char *action, int64_t value) {
    struct pc_apps *p = pcui;
    if (!local_music_active(p))
        return 0;
    struct local_music *l = p->local;
    uint64_t now = milliseconds();
    if (!strcmp(action, "play_pause")) {
        if (l->playing) {
            l->position = local_music_position(l, now);
            local_music_stop(l);
            l->playing = 0;
        } else
            local_music_launch(p, l->position >= l->tracks[l->selected].duration ? 0 : l->position);
    } else if (!strcmp(action, "next"))
        local_music_select(p, (l->selected + 1) % l->count);
    else if (!strcmp(action, "previous"))
        local_music_select(p, (l->selected + l->count - 1) % l->count);
    else if (!strcmp(action, "seek")) {
        int playing = l->playing;
        if (value < 0)
            value = 0;
        if (value > l->tracks[l->selected].duration)
            value = l->tracks[l->selected].duration;
        l->position = value;
        l->began = now;
        if (playing)
            local_music_launch(p, value);
    } else if (!strcmp(action, "volume")) {
        int playing = l->playing;
        int64_t at = local_music_position(l, now);
        l->volume = value < 0 ? 0 : value > 100 ? 100 : (int)value;
        if (playing)
            local_music_launch(p, at);
    }
    local_music_apply(p, milliseconds());
    return 1;
}
static void local_music_status(struct pc_apps *p, char *out, size_t capacity) {
    struct local_music *l = p->local;
    snprintf(out, capacity, "%s", l->error[0] ? l->error : p->lyric_status);
}
static void local_music_modal_close(struct pc_apps *p) {
    struct local_music *l = p->local;
    if (!l || !l->modal)
        return;
    pressed_target = NULL;
    lv_group_remove_all_objs(focus);
    lv_obj_delete(l->modal);
    l->modal = l->close = l->pc_mode = NULL;
    memset(l->rows, 0, sizeof(l->rows));
    lv_group_add_obj(focus, app->back);
    lv_group_add_obj(focus, p->local_button);
    lv_group_add_obj(focus, p->previous);
    lv_group_add_obj(focus, p->play);
    lv_group_add_obj(focus, p->next);
    lv_group_add_obj(focus, p->seek);
    lv_group_add_obj(focus, p->volume);
    lv_group_focus_obj(p->local_button);
}
static void local_music_pc_mode(struct pc_apps *p) {
    struct local_music *l = p->local;
    if (l) {
        local_music_stop(l);
        local_lyrics_clear(&l->lyrics);
        l->active = l->playing = 0;
        l->error[0] = 0;
    }
    p->nlines = p->lyrics_cached = p->lyric_ready = 0;
    p->lyric_status[0] = 0;
    p->valid = 0;
    p->received = 0;
    p->stale = 1;
    p->media_available = p->playing = p->position_known = 0;
    p->shown_track[0] = 0;
    p->displayed_position_valid = 0;
    pc_read_state(p);
    pc_send_command("music_open", 0);
}
static void local_music_modal_action(lv_event_t *event) {
    if (!pcui || !pcui->local)
        return;
    int action = (int)(intptr_t)lv_event_get_user_data(event);
    if (action == -2) {
        local_music_pc_mode(pcui);
        local_music_modal_close(pcui);
    } else if (action == -1)
        local_music_modal_close(pcui);
    else {
        local_music_select(pcui, action);
        local_music_modal_close(pcui);
    }
}
static void local_music_load(struct local_music *l) {
    l->count = 0;
    if (!local_music_safe_dirs())
        return;
    int fd = open(LOCAL_BASE "index.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_size < 1 || s.st_size >= PC_JSON_SIZE) {
        close(fd);
        return;
    }
    char *json = malloc((size_t)s.st_size + 1);
    if (!json) {
        close(fd);
        return;
    }
    size_t used = 0;
    while (used < (size_t)s.st_size) {
        ssize_t n = read(fd, json + used, (size_t)s.st_size - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        used += (size_t)n;
    }
    close(fd);
    json[used] = 0;
    if (used == (size_t)s.st_size)
        local_music_parse(l, json);
    free(json);
}
static void local_music_open(lv_event_t *event) {
    (void)event;
    struct pc_apps *p = pcui;
    if (!p || p->route != MUSIC)
        return;
    struct local_music *l = local_music_ensure(p);
    if (!l || l->modal)
        return;
    if (!headless && !l->active)
        local_music_load(l);
    lv_group_remove_all_objs(focus);
    pressed_target = NULL;
    l->modal = panel(app->root, 26, 42, 908, 306, 0x2d241a, 10);
    lv_obj_set_style_border_width(l->modal, 1, 0);
    lv_obj_set_style_border_color(l->modal, lv_color_hex(0x9d7947), 0);
    label(l->modal, 20, 12, 500, "本地曲库 · 点击歌曲播放", &orb_font20, 0xf5dfb6);
    l->pc_mode = button(l->modal, 632, 8, 148, 36, "电脑同步", 0x56412a);
    lv_obj_add_event_cb(l->pc_mode, local_music_modal_action, LV_EVENT_CLICKED,
                        (void *)(intptr_t)-2);
    l->close = button(l->modal, 790, 8, 96, 36, "关闭", 0x56412a);
    lv_obj_add_event_cb(l->close, local_music_modal_action, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
    lv_obj_t *list = panel(l->modal, 16, 54, 876, 234, 0x241d15, 5);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    if (!l->count)
        label(list, 16, 20, 820, "还没有可播放的本地歌曲，请先导入音频文件。", &orb_font20,
              0xc3a77e);
    for (int i = 0; i < l->count; i++) {
        char text[512];
        snprintf(text, sizeof(text), "%.220s  /  %.150s  ·  %s%lld秒", l->tracks[i].title,
                 l->tracks[i].artist, l->tracks[i].preview ? "试听 " : "",
                 (long long)(l->tracks[i].duration / 1000));
        l->rows[i] = button(list, 8, 6 + i * 44, 840, 38, text, 0x483522);
        lv_obj_add_event_cb(l->rows[i], local_music_modal_action, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_group_add_obj(focus, l->rows[i]);
    }
    lv_group_add_obj(focus, l->pc_mode);
    lv_group_add_obj(focus, l->close);
    lv_group_focus_obj(l->count ? l->rows[0] : l->close);
}
static void local_music_add_button(struct pc_apps *p) {
    p->local_button = button(app->root, 572, 9, 158, 32, "本地曲库", 0x4c3925);
    lv_obj_set_style_radius(p->local_button, 5, 0);
    lv_obj_add_event_cb(p->local_button, local_music_open, LV_EVENT_CLICKED, NULL);
    lv_group_add_obj(focus, p->local_button);
}
static void local_music_destroy(struct pc_apps *p) {
    if (!p || !p->local)
        return;
    local_music_stop(p->local);
    local_lyrics_clear(&p->local->lyrics);
    local_music_modal_close(p);
    memset(p->local, 0, sizeof(*p->local));
    free(p->local);
    p->local = NULL;
}
static int local_music_self_test(void) {
    struct local_music *l = calloc(1, sizeof(*l));
    if (!l)
        return 1;
    char id[65], json[2048];
    memset(id, 'a', 64);
    id[64] = 0;
    snprintf(json, sizeof(json),
             "{\"v\":1,\"tracks\":[{\"id\":\"%s\",\"path\":\"tracks/"
             "%s.m4a\",\"title\":\"测试歌曲\",\"artist\":\"测试歌手\",\"duration_ms\":30000,\"is_"
             "preview\":true}]}",
             id, id);
    int ok = local_music_parse(l, json) && l->count == 1 && l->tracks[0].preview &&
             !l->tracks[0].preview_mapped && l->tracks[0].duration == 30000;
    snprintf(json, sizeof(json),
             "{\"v\":1,\"tracks\":[{\"id\":\"%s\",\"path\":\"tracks/"
             "%s.mp3\",\"title\":\"原创测试\",\"duration_ms\":180000,\"is_preview\":false,\"lyric_"
             "path\":\"tracks/%s.lrc\",\"preview_start_ms\":10000}]}",
             id, id, id);
    if (!local_music_parse(l, json) || l->count != 1 || l->tracks[0].preview ||
        !l->tracks[0].preview_mapped || l->tracks[0].preview_start != 10000 ||
        !local_lrc_sidecar(id, l->tracks[0].lyric_path))
        ok = 0;
    snprintf(json, sizeof(json),
             "{\"v\":1,\"tracks\":[{\"id\":\"%s\",\"path\":\"tracks/"
             "%s.mp3\",\"title\":\"原创测试\",\"duration_ms\":180000,\"is_preview\":true,\"lyric_"
             "path\":\"../outside.lrc\",\"preview_start_ms\":1.5}]}",
             id, id);
    if (!local_music_parse(l, json) || l->count != 1 || l->tracks[0].preview_mapped ||
        l->tracks[0].lyric_path[0])
        ok = 0;
    if (local_track_path(id, "tracks/../../etc/passwd") ||
        local_track_path(id, "tracks/a.m4a;echo") ||
        local_music_parse(l, "{\"v\":1,\"tracks\":[]}trailing"))
        ok = 0;
    free(l);
    return !ok;
}
static int local_music_ui_self_test(void) {
    if (!headless || !pcui || pcui->route != MUSIC)
        return 1;
    struct pc_apps *p = pcui;
    struct local_music *l = local_music_ensure(p);
    if (!l)
        return 2;
    l->count = 2;
    for (int i = 0; i < 2; i++) {
        memset(l->tracks[i].id, 'a' + i, 64);
        l->tracks[i].id[64] = 0;
        char fake_id[65];
        memcpy(fake_id, l->tracks[i].id, sizeof fake_id);
        snprintf(l->tracks[i].path, sizeof(l->tracks[i].path), "tracks/%s.m4a", fake_id);
        snprintf(l->tracks[i].title, sizeof(l->tracks[i].title), "试听歌曲%d", i + 1);
        l->tracks[i].duration = 30000;
        l->tracks[i].preview = 1;
    }
    unsigned objects = object_count(app->root);
    for (int i = 0; i < 20; i++) {
        local_music_open(NULL);
        if (!l->modal || lv_group_get_obj_count(focus) != 4)
            return 3;
        local_music_modal_close(p);
        if (l->modal || object_count(app->root) != objects || lv_group_get_obj_count(focus) != 7)
            return 4;
    }
    local_music_select(p, 0);
    if (!l->active || !l->playing || l->pid || !p->position_known || p->duration != 30000)
        return 5;
    local_music_command("seek", 8000);
    local_music_command("play_pause", 0);
    if (l->playing || l->position < 8000 || l->pid)
        return 6;
    local_music_command("volume", 65);
    local_music_command("play_pause", 0);
    if (!l->playing || l->volume != 65)
        return 7;
    local_music_command("seek", 30000);
    if (l->playing || l->position != 30000)
        return 11;
    local_music_command("volume", 40);
    if (l->playing || l->position != 30000)
        return 12;
    local_music_command("play_pause", 0);
    if (!l->playing || l->position)
        return 13;
    local_music_command("next", 0);
    if (l->selected != 1)
        return 8;
    local_music_command("previous", 0);
    if (l->selected)
        return 9;
    local_music_pc_mode(p);
    if (l->active || l->playing || l->pid)
        return 10;
    local_music_destroy(p);
    return p->local || object_count(app->root) != objects;
}
static int local_music_lyrics_ui_self_test(void) {
    if (!headless || !pcui || pcui->route != MUSIC)
        return 1;
    struct pc_apps *p = pcui;
    struct local_music *l = local_music_ensure(p);
    if (!l)
        return 2;
    l->count = 1;
    memset(l->tracks[0].id, 'c', 64);
    l->tracks[0].id[64] = 0;
    snprintf(l->tracks[0].path, sizeof(l->tracks[0].path), "tracks/%s.m4a", l->tracks[0].id);
    snprintf(l->tracks[0].title, sizeof(l->tracks[0].title), "原创歌词测试");
    l->tracks[0].duration = 60000;
    l->tracks[0].preview = 0;
    local_music_select(p, 0);
    const char *text = "[00:00]测试行 A\n[00:01]测试行 B\n[00:05]测试行 C\n";
    if (!local_lrc_parse(&l->lyrics, text, strlen(text), 0))
        return 3;
    local_music_command("seek", 1500);
    local_music_command("play_pause", 0);
    music_update(p, milliseconds());
    if (p->nlines != 3 || !p->lyrics_cached || l->playing ||
        strcmp(lv_label_get_text(p->lyric_focus[0]), "测试行 B"))
        return 4;
    int64_t paused = local_music_position(l, milliseconds() + 5000);
    if (paused != l->position)
        return 5;
    local_music_command("seek", 0);
    music_update(p, milliseconds());
    if (strcmp(lv_label_get_text(p->lyric_focus[0]), "测试行 A"))
        return 6;
    local_music_command("seek", 5500);
    music_update(p, milliseconds());
    if (strcmp(lv_label_get_text(p->lyric_focus[0]), "测试行 C"))
        return 7;
    l->tracks[0].preview = 1;
    l->tracks[0].preview_mapped = 0;
    local_music_select(p, 0);
    music_update(p, milliseconds());
    if (p->nlines || p->lyrics_cached || l->lyrics.state != LOCAL_LRC_UNMAPPED || l->lyrics.text ||
        l->lyrics.events)
        return 8;
    local_music_pc_mode(p);
    if (l->lyrics.text || l->lyrics.events || p->nlines || p->lyrics_cached)
        return 9;
    local_music_destroy(p);
    return p->local != NULL;
}
#endif
