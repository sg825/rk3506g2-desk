#ifndef HW_ORB_OFFLINE_INTENTS_H
#define HW_ORB_OFFLINE_INTENTS_H
/* SPDX-License-Identifier: MIT. Bounded local ASR commands, consumed only on
 * the LVGL main thread. An acknowledgement is not a remote-player execution
 * receipt: queued_pc means only that the authenticated Bluetooth queue owns it.
 */
#include <sys/socket.h>
#include <sys/un.h>
#include <stddef.h>
#include <limits.h>
#include <dirent.h>
#include <sys/prctl.h>

#define OFFLINE_INTENT_SOCKET "/run/hw-orb-desktop/intent.sock"
#define OFFLINE_VOICE_PROGRAM "/usr/local/libexec/hw-orb-offline-voice"
#define OFFLINE_INTENT_MAX 192
#define OFFLINE_INTENT_TTL 2000
enum offline_intent_kind { OI_NEXT, OI_PREVIOUS, OI_PLAY, OI_PAUSE, OI_VOLUME_UP, OI_VOLUME_DOWN };
static const char *const offline_intent_names[] = {"next",  "previous",  "play",
                                                   "pause", "volume_up", "volume_down"};
struct offline_intent {
    uint64_t id;
    enum offline_intent_kind kind;
    int armed;
};
struct offline_snapshot {
    int music, valid, available, stale, known, playing, next, previous, play, volume;
    double volume_pct;
};
struct offline_plan {
    const char *action;
    int64_t value;
    int noop;
};
struct offline_reply {
    int accepted;
    const char *reason;
};
struct offline_intent_state {
    uint64_t last_id, pending_at, pending_until;
    int pending_desired;
};
static struct offline_intent_state offline_intents;
static int offline_intent_fd = -1;
static dev_t offline_socket_dev;
static ino_t offline_socket_ino;
static pid_t offline_voice_pid;
static uint64_t offline_voice_checked, offline_voice_retry, offline_voice_stopping;
static int offline_voice_killed;

static void offline_json_space(const char *s, size_t n, size_t *p) {
    while (*p < n && (s[*p] == ' ' || s[*p] == '\n' || s[*p] == '\r' || s[*p] == '\t'))
        ++*p;
}
static int offline_json_string(const char *s, size_t n, size_t *p, char *out, size_t capacity) {
    offline_json_space(s, n, p);
    if (*p >= n || s[(*p)++] != '"')
        return 0;
    size_t used = 0;
    while (*p < n && s[*p] != '"') {
        unsigned char c = (unsigned char)s[(*p)++];
        if (c < 32 || c >= 127 || c == '\\' || used + 1 >= capacity)
            return 0;
        out[used++] = (char)c;
    }
    if (*p >= n)
        return 0;
    ++*p;
    out[used] = 0;
    return 1;
}
static int offline_json_uint(const char *s, size_t n, size_t *p, uint64_t *value) {
    offline_json_space(s, n, p);
    if (*p >= n || s[*p] < '0' || s[*p] > '9')
        return 0;
    size_t start = *p;
    uint64_t result = 0;
    while (*p < n && s[*p] >= '0' && s[*p] <= '9') {
        unsigned digit = (unsigned)(s[(*p)++] - '0');
        if (result > (UINT64_MAX - digit) / 10)
            return 0;
        result = result * 10 + digit;
    }
    if (*p - start > 1 && s[start] == '0')
        return 0;
    *value = result;
    return 1;
}
static int offline_intent_parse(const char *s, size_t n, struct offline_intent *out) {
    if (!s || !out || !n || n > OFFLINE_INTENT_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!s[i] || (unsigned char)s[i] >= 127)
            return 0;
    size_t p = 0;
    unsigned fields = 0;
    struct offline_intent result = {0};
    offline_json_space(s, n, &p);
    if (p >= n || s[p++] != '{')
        return 0;
    for (int i = 0; i < 3; i++) {
        char key[16], word[24];
        uint64_t number;
        unsigned bit;
        if (!offline_json_string(s, n, &p, key, sizeof(key)))
            return 0;
        offline_json_space(s, n, &p);
        if (p >= n || s[p++] != ':')
            return 0;
        if (!strcmp(key, "id")) {
            bit = 1;
            if (!offline_json_uint(s, n, &p, &result.id))
                return 0;
        } else if (!strcmp(key, "armed")) {
            bit = 2;
            if (!offline_json_uint(s, n, &p, &number) || number > 1)
                return 0;
            result.armed = (int)number;
        } else if (!strcmp(key, "intent")) {
            bit = 4;
            if (!offline_json_string(s, n, &p, word, sizeof(word)))
                return 0;
            unsigned k;
            for (k = 0; k < sizeof(offline_intent_names) / sizeof(offline_intent_names[0]); k++)
                if (!strcmp(word, offline_intent_names[k]))
                    break;
            if (k == sizeof(offline_intent_names) / sizeof(offline_intent_names[0]))
                return 0;
            result.kind = (enum offline_intent_kind)k;
        } else
            return 0;
        if (fields & bit)
            return 0;
        fields |= bit;
        offline_json_space(s, n, &p);
        if (p >= n || s[p++] != (i == 2 ? '}' : ','))
            return 0;
    }
    offline_json_space(s, n, &p);
    if (p != n || fields != 7 || !result.id)
        return 0;
    *out = result;
    return 1;
}
static const char *offline_intent_fresh(const struct offline_intent *request, uint64_t now,
                                        uint64_t last) {
    if (request->id > now)
        return "future";
    if (now - request->id > OFFLINE_INTENT_TTL)
        return "expired";
    if (request->id <= last)
        return "replay";
    return NULL;
}
static const char *offline_intent_plan(const struct offline_snapshot *s,
                                       enum offline_intent_kind kind, struct offline_plan *plan) {
    memset(plan, 0, sizeof(*plan));
    if (!s->music)
        return "route_not_music";
    if (!s->valid || !s->available)
        return "media_unavailable";
    if (s->stale)
        return "state_stale";
    if (kind == OI_NEXT || kind == OI_PREVIOUS) {
        if (!(kind == OI_NEXT ? s->next : s->previous))
            return "unsupported";
        plan->action = kind == OI_NEXT ? "next" : "previous";
    } else if (kind == OI_PLAY || kind == OI_PAUSE) {
        if (!s->known)
            return "playback_unknown";
        if (!!s->playing == (kind == OI_PLAY)) {
            plan->noop = 1;
            return NULL;
        }
        if (!s->play)
            return "unsupported";
        plan->action = "play_pause";
    } else {
        if (!s->volume || !isfinite(s->volume_pct) || s->volume_pct < 0 || s->volume_pct > 100)
            return "volume_unknown";
        int current = (int)lround(s->volume_pct),
            target = current + (kind == OI_VOLUME_UP ? 10 : -10);
        if (target < 0)
            target = 0;
        if (target > 100)
            target = 100;
        if (target == current) {
            plan->noop = 1;
            return NULL;
        }
        plan->action = "volume";
        plan->value = target;
    }
    return NULL;
}
static struct offline_reply offline_intent_apply(const struct offline_intent *request,
                                                 uint64_t now) {
    const char *reason = offline_intent_fresh(request, now, offline_intents.last_id);
    if (reason)
        return (struct offline_reply){0, reason};
    /* A well-formed but rejected event cannot become actionable after navigation. */
    offline_intents.last_id = request->id;
    struct pc_apps *p = pcui;
    int music = app && app->kind == MUSIC && p && p->route == MUSIC;
    int local = music && local_music_active(p);
    if (music && !headless) {
        if (local)
            local_music_tick(p, now);
        else
            pc_read_state(p);
    }
    struct offline_snapshot state = {.music = music};
    if (music)
        state = (struct offline_snapshot){.music = 1,
                                          .valid = p->valid,
                                          .available = p->media_available,
                                          .stale = p->stale || now < p->received ||
                                                   now - p->received > OFFLINE_INTENT_TTL,
                                          .known = p->playing_known,
                                          .playing = p->playing,
                                          .next = p->can_next,
                                          .previous = p->can_previous,
                                          .play = p->can_play,
                                          .volume = p->can_volume,
                                          .volume_pct = p->volume_pct};
    if (offline_intents.pending_until &&
        (local || !music || now >= offline_intents.pending_until ||
         (state.known && p->received > offline_intents.pending_at &&
          !!state.playing == offline_intents.pending_desired)))
        offline_intents.pending_until = 0;
    /* PC state may lag a successful queued toggle; do not toggle twice while
     * waiting for the desired state. A contrary request is rejected explicitly. */
    if (music && !local && offline_intents.pending_until &&
        (request->kind == OI_PLAY || request->kind == OI_PAUSE)) {
        if (!state.valid || !state.available)
            return (struct offline_reply){0, "media_unavailable"};
        if (state.stale)
            return (struct offline_reply){0, "state_stale"};
        if (!state.known)
            return (struct offline_reply){0, "playback_unknown"};
        if ((request->kind == OI_PLAY) != offline_intents.pending_desired)
            return (struct offline_reply){0, "playback_pending"};
        return (struct offline_reply){1, "already_pending"};
    }
    struct offline_plan plan;
    reason = offline_intent_plan(&state, request->kind, &plan);
    if (reason)
        return (struct offline_reply){0, reason};
    if (plan.noop)
        return (struct offline_reply){1, "already_satisfied"};
    uint64_t previous = pc_last_command;
    /* pc_send_command's monotonically increasing ID must remain <= the real
     * clock for the Bluetooth receiver's replay/future check. */
    if (!local && now <= previous)
        return (struct offline_reply){0, "command_busy"};
    pc_send_command(plan.action, plan.value);
    if (!local && pc_last_command == previous)
        return (struct offline_reply){0, "transport_unavailable"};
    if (!local && (request->kind == OI_PLAY || request->kind == OI_PAUSE)) {
        offline_intents.pending_at = now;
        offline_intents.pending_until = now + OFFLINE_INTENT_TTL;
        offline_intents.pending_desired = request->kind == OI_PLAY;
    }
    log_event("OFFLINE_INTENT", request->kind);
    return (struct offline_reply){1, local ? "applied_local" : "queued_pc"};
}
static void offline_intents_poll(void) {
    if (offline_intent_fd < 0)
        return;
    /* Bound work per UI frame, including malformed datagrams. */
    for (int i = 0; i < 4; i++) {
        char input[OFFLINE_INTENT_MAX + 1], ack[160];
        struct sockaddr_un peer;
        memset(&peer, 0, sizeof(peer));
        socklen_t length = sizeof(peer);
        ssize_t n = recvfrom(offline_intent_fd, input, sizeof(input), MSG_DONTWAIT | MSG_TRUNC,
                             (struct sockaddr *)&peer, &length);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        struct offline_intent request = {0};
        struct offline_reply result = {0, "invalid_request"};
        if (n > 0 && n <= OFFLINE_INTENT_MAX && offline_intent_parse(input, (size_t)n, &request))
            result = offline_intent_apply(&request, milliseconds());
        int used = snprintf(ack, sizeof(ack), "{\"id\":%llu,\"accepted\":%s,\"reason\":\"%s\"}\n",
                            (unsigned long long)request.id, result.accepted ? "true" : "false",
                            result.reason);
        if (used > 0 && (size_t)used < sizeof(ack) &&
            length > offsetof(struct sockaddr_un, sun_path) && length <= sizeof(peer) &&
            peer.sun_family == AF_UNIX)
            (void)sendto(offline_intent_fd, ack, (size_t)used, MSG_DONTWAIT | MSG_NOSIGNAL,
                         (struct sockaddr *)&peer, length);
    }
}
static void offline_intents_init(void) {
    if (headless)
        return;
    struct stat info;
    if (mkdir("/run/hw-orb-desktop", 0700) && errno != EEXIST)
        return;
    if (lstat("/run/hw-orb-desktop", &info) || !S_ISDIR(info.st_mode) || info.st_uid != geteuid() ||
        chmod("/run/hw-orb-desktop", 0700))
        return;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", OFFLINE_INTENT_SOCKET);
    if (!lstat(OFFLINE_INTENT_SOCKET, &info)) {
        if (!S_ISSOCK(info.st_mode) || info.st_uid != geteuid())
            return;
        int probe = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (probe < 0)
            return;
        int connected = connect(probe, (struct sockaddr *)&address, sizeof(address)), error = errno;
        close(probe);
        if (!connected || error != ECONNREFUSED)
            return;
        if (unlink(OFFLINE_INTENT_SOCKET))
            return;
    } else if (errno != ENOENT)
        return;
    mode_t oldmask = umask(077);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    int bound = fd >= 0 ? bind(fd, (struct sockaddr *)&address, sizeof(address)) : -1;
    umask(oldmask);
    if (fd < 0 || bound) {
        if (fd >= 0)
            close(fd);
        return;
    }
    if (chmod(OFFLINE_INTENT_SOCKET, 0600) || lstat(OFFLINE_INTENT_SOCKET, &info)) {
        close(fd);
        unlink(OFFLINE_INTENT_SOCKET);
        return;
    }
    offline_intent_fd = fd;
    offline_socket_dev = info.st_dev;
    offline_socket_ino = info.st_ino;
}
static void offline_voice_indicator(void) {
    if (!pcui || !app || app->kind != MUSIC || pcui->route != MUSIC)
        return;
    if (!pcui->offline_status)
        pcui->offline_status =
            label(app->root, 346, 14, 218, "VOICE LOADING", &orb_font16, 0xc5a77d);
    const char *caption = "VOICE LOADING";
    char status[1400];
    if (access(OFFLINE_VOICE_PROGRAM, X_OK))
        caption = "VOICE OFF";
    else if (read_text("/run/hw-orb-desktop/offline-voice-status.json", status, sizeof(status)) >
             0) {
        char *pid = strstr(status, "\"pid\":");
        if (pid && strtol(pid + 6, NULL, 10) == offline_voice_pid) {
            if (strstr(status, "\"phase\":\"listening\""))
                caption =
                    strstr(status, "\"vad_warming_up\":true") ? "VOICE CALIBRATING" : "VOICE READY";
            else if (strstr(status, "\"phase\":\"decoding\""))
                caption = "VOICE THINKING";
            else if (strstr(status, "\"phase\":\"error\""))
                caption = "VOICE ERROR";
        }
    }
    if (strcmp(lv_label_get_text(pcui->offline_status), caption))
        lv_label_set_text(pcui->offline_status, caption);
}
static void offline_voice_sync(uint64_t now) {
    if (headless || now - offline_voice_checked < 100)
        return;
    offline_voice_checked = now;
    offline_voice_indicator();
    int wanted = offline_intent_fd >= 0 && app && app->kind == MUSIC;
    if (offline_voice_pid > 0) {
        pid_t done = waitpid(offline_voice_pid, NULL, WNOHANG);
        if (done == offline_voice_pid || (done < 0 && errno == ECHILD)) {
            offline_voice_retry = offline_voice_stopping ? now : now + 5000;
            offline_voice_pid = 0;
            offline_voice_stopping = 0;
            offline_voice_killed = 0;
        } else if (!wanted && !offline_voice_stopping) {
            (void)kill(offline_voice_pid, SIGTERM);
            offline_voice_stopping = now;
        } else if (offline_voice_stopping && !offline_voice_killed &&
                   now - offline_voice_stopping >= 750) {
            (void)kill(offline_voice_pid, SIGKILL);
            offline_voice_killed = 1;
        }
    }
    if (!wanted) {
        offline_intents.pending_until = 0;
        return;
    }
    if (offline_voice_pid > 0 || now < offline_voice_retry || access(OFFLINE_VOICE_PROGRAM, X_OK))
        return;
    pid_t owner = getpid(), child = fork();
    if (child < 0) {
        offline_voice_retry = now + 5000;
        return;
    }
    if (!child) {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != owner)
            _exit(125);
        int null = open("/dev/null", O_RDWR);
        if (null < 0)
            _exit(126);
        dup2(null, 0);
        dup2(null, 1);
        dup2(null, 2);
        if (null > 2)
            close(null);
        DIR *dir = opendir("/proc/self/fd");
        if (!dir)
            _exit(126);
        int keep = dirfd(dir);
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            char *end;
            long n = strtol(entry->d_name, &end, 10);
            if (!*end && n > 2 && n != keep)
                close((int)n);
        }
        closedir(dir);
        execl(OFFLINE_VOICE_PROGRAM, "hw-orb-offline-voice", (char *)NULL);
        _exit(127);
    }
    offline_voice_pid = child;
    offline_voice_stopping = 0;
    offline_voice_killed = 0;
}
static void offline_intents_close(void) {
    if (offline_voice_pid > 0) {
        (void)kill(offline_voice_pid, SIGTERM);
        uint64_t until = milliseconds() + 750;
        while (milliseconds() < until) {
            pid_t done = waitpid(offline_voice_pid, NULL, WNOHANG);
            if (done == offline_voice_pid || (done < 0 && errno == ECHILD)) {
                offline_voice_pid = 0;
                break;
            }
            usleep(5000);
        }
        if (offline_voice_pid > 0) {
            (void)kill(offline_voice_pid, SIGKILL);
            while (waitpid(offline_voice_pid, NULL, 0) < 0 && errno == EINTR) {
            }
            offline_voice_pid = 0;
        }
    }
    if (offline_intent_fd >= 0) {
        close(offline_intent_fd);
        offline_intent_fd = -1;
        struct stat info;
        if (!lstat(OFFLINE_INTENT_SOCKET, &info) && info.st_dev == offline_socket_dev &&
            info.st_ino == offline_socket_ino)
            unlink(OFFLINE_INTENT_SOCKET);
    }
}
static int offline_intents_self_test(void) {
    struct offline_intent request;
    const char *valid = "{\"id\":10000,\"intent\":\"next\",\"armed\":0}";
    if (!offline_intent_parse(valid, strlen(valid), &request) || request.id != 10000 ||
        request.kind != OI_NEXT || request.armed)
        return 1;
    const char *invalid[] = {"{\"id\":10000,\"intent\":\"shell\",\"armed\":0}",
                             "{\"id\":10000,\"intent\":\"next\",\"armed\":2}",
                             "{\"id\":10000,\"intent\":\"next\"}",
                             "{\"id\":10000,\"intent\":\"next\",\"intent\":\"pause\"}",
                             "{\"id\":010000,\"intent\":\"next\",\"armed\":0}",
                             "{\"id\":18446744073709551616,\"intent\":\"next\",\"armed\":0}",
                             "{\"id\":10000 \"intent\":\"next\",\"armed\":0}",
                             "{\"id\":10000,\"intent\":\"next\",\"armed\":0}x"};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
        if (offline_intent_parse(invalid[i], strlen(invalid[i]), &request))
            return 2;
    for (size_t i = 0; i < strlen(valid); i++)
        if (offline_intent_parse(valid, i, &request))
            return 3;
    if (!offline_intent_parse(valid, strlen(valid), &request))
        return 4;
    if (offline_intent_fresh(&request, 10000, 9999) || !offline_intent_fresh(&request, 9999, 0) ||
        !offline_intent_fresh(&request, 12001, 0) ||
        !offline_intent_fresh(&request, 10000, 10000) || offline_intent_fresh(&request, 12000, 0))
        return 5;
    struct offline_snapshot state = {.music = 1,
                                     .valid = 1,
                                     .available = 1,
                                     .known = 1,
                                     .playing = 1,
                                     .next = 1,
                                     .previous = 1,
                                     .play = 1,
                                     .volume = 1,
                                     .volume_pct = 95};
    struct offline_plan plan;
    if (offline_intent_plan(&state, OI_PAUSE, &plan) || !plan.action ||
        strcmp(plan.action, "play_pause") || plan.noop)
        return 6;
    state.playing = 0;
    if (offline_intent_plan(&state, OI_PAUSE, &plan) || !plan.noop || plan.action)
        return 7;
    if (offline_intent_plan(&state, OI_PLAY, &plan) || strcmp(plan.action, "play_pause"))
        return 8;
    state.known = 0;
    if (!offline_intent_plan(&state, OI_PAUSE, &plan))
        return 9;
    state.known = 1;
    state.stale = 1;
    if (!offline_intent_plan(&state, OI_NEXT, &plan))
        return 10;
    state.stale = 0;
    state.music = 0;
    if (!offline_intent_plan(&state, OI_NEXT, &plan))
        return 11;
    state.music = 1;
    if (offline_intent_plan(&state, OI_VOLUME_UP, &plan) || plan.value != 100 ||
        strcmp(plan.action, "volume"))
        return 12;
    state.volume_pct = 0;
    if (offline_intent_plan(&state, OI_VOLUME_DOWN, &plan) || !plan.noop)
        return 13;
    state.volume_pct = NAN;
    if (!offline_intent_plan(&state, OI_VOLUME_UP, &plan))
        return 14;
    state.next = 0;
    if (!offline_intent_plan(&state, OI_NEXT, &plan))
        return 15;
    return 0;
}
static int offline_intents_ui_self_test(void) {
    if (!headless || !pcui || pcui->route != MUSIC)
        return 1;
    struct pc_apps *p = pcui;
    struct local_music *l = local_music_ensure(p);
    if (!l)
        return 2;
    l->count = 2;
    for (int i = 0; i < 2; i++) {
        memset(&l->tracks[i], 0, sizeof(l->tracks[i]));
        memset(l->tracks[i].id, 'a' + i, 64);
        l->tracks[i].duration = 30000;
        snprintf(l->tracks[i].title, sizeof(l->tracks[i].title), "Offline test%d", i);
    }
    local_music_select(p, 0);
    struct offline_intent_state saved = offline_intents;
    memset(&offline_intents, 0, sizeof(offline_intents));
    uint64_t now = milliseconds();
    struct offline_intent request = {.id = now, .kind = OI_PAUSE};
    struct offline_reply reply = offline_intent_apply(&request, now);
    int failed = !reply.accepted || l->playing;
    request.id = ++now;
    reply = offline_intent_apply(&request, now);
    failed |= !reply.accepted || l->playing || strcmp(reply.reason, "already_satisfied");
    request.id = ++now;
    request.kind = OI_PLAY;
    reply = offline_intent_apply(&request, now);
    failed |= !reply.accepted || !l->playing;
    request.id = ++now;
    request.kind = OI_NEXT;
    reply = offline_intent_apply(&request, now);
    failed |= !reply.accepted || l->selected != 1;
    reply = offline_intent_apply(&request, now);
    failed |= reply.accepted || l->selected != 1 || strcmp(reply.reason, "replay");
    request.id = ++now;
    request.kind = OI_PREVIOUS;
    reply = offline_intent_apply(&request, now);
    failed |= !reply.accepted || l->selected != 0;
    /* Simulate a PC packet which has not yet reflected the pending pause. */
    l->active = 0;
    p->valid = p->media_available = p->playing_known = p->playing = 1;
    p->stale = 0;
    p->received = now - 2;
    offline_intents.pending_at = now - 1;
    offline_intents.pending_until = now + 2000;
    offline_intents.pending_desired = 0;
    request.id = ++now;
    request.kind = OI_PAUSE;
    reply = offline_intent_apply(&request, now);
    failed |= !reply.accepted || strcmp(reply.reason, "already_pending");
    request.id = ++now;
    request.kind = OI_PLAY;
    reply = offline_intent_apply(&request, now);
    failed |= reply.accepted || strcmp(reply.reason, "playback_pending");
    request.id = ++now;
    request.kind = OI_PAUSE;
    p->playing_known = 0;
    reply = offline_intent_apply(&request, now);
    failed |= reply.accepted || strcmp(reply.reason, "playback_unknown");
    p->playing_known = 1;
    p->stale = 1;
    request.id = ++now;
    reply = offline_intent_apply(&request, now);
    failed |= reply.accepted || strcmp(reply.reason, "state_stale");
    l->active = 1;
    local_music_apply(p, milliseconds());
    offline_intents = saved;
    return failed ? 3 : 0;
}
#endif
