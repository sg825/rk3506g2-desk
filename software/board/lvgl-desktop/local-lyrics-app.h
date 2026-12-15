#ifndef HW_ORB_LOCAL_LYRICS_APP_H
#define HW_ORB_LOCAL_LYRICS_APP_H
/* SPDX-License-Identifier: MIT. A bounded active-song LRC cache. The renderer
 * keeps its existing pooled labels and receives only a twelve-line window.
 * Positive LRC offset advances text, matching the project's PC companion. */
#define LOCAL_LRC_BYTES 65536u
#define LOCAL_LRC_EVENTS 512u
#define LOCAL_LRC_WINDOW 12
enum local_lrc_state {
    LOCAL_LRC_NONE,
    LOCAL_LRC_READY,
    LOCAL_LRC_MISSING,
    LOCAL_LRC_INVALID,
    LOCAL_LRC_UNMAPPED
};
struct local_lrc_event {
    int64_t ms;
    uint32_t text;
    uint16_t bytes, order;
};
struct local_lyrics {
    char *text;
    struct local_lrc_event *events;
    unsigned count, capacity;
    enum local_lrc_state state;
    int window;
};
static void local_lyrics_clear(struct local_lyrics *l) {
    free(l->text);
    free(l->events);
    memset(l, 0, sizeof(*l));
    l->window = -1;
}
static int local_lrc_utf8(const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned c = p[i++], more = 0, min = 0;
        if (!c || c == 127 || (c < 32 && c != '\n' && c != '\r' && c != '\t'))
            return 0;
        if (c < 128)
            continue;
        if (c >= 0xc2 && c <= 0xdf) {
            more = 1;
            min = 0x80;
            c &= 31;
        } else if (c >= 0xe0 && c <= 0xef) {
            more = 2;
            min = 0x800;
            c &= 15;
        } else if (c >= 0xf0 && c <= 0xf4) {
            more = 3;
            min = 0x10000;
            c &= 7;
        } else
            return 0;
        if (more > n - i)
            return 0;
        while (more--) {
            unsigned next = p[i++];
            if ((next & 192) != 128)
                return 0;
            c = (c << 6) | (next & 63);
        }
        if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
            return 0;
    }
    return 1;
}
static int local_lrc_stamp(const char *start, const char *end, int64_t *ms) {
    const char *p = start;
    unsigned minute = 0, second = 0, fraction = 0, digits = 0;
    while (p < end && isdigit((unsigned char)*p)) {
        if (++digits > 3)
            return 0;
        minute = minute * 10 + (unsigned)(*p++ - '0');
    }
    if (!digits || minute > 720 || p == end || *p++ != ':' || end - p < 2 ||
        !isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1]))
        return 0;
    second = (unsigned)(p[0] - '0') * 10 + (unsigned)(p[1] - '0');
    p += 2;
    if (second > 59)
        return 0;
    if (p < end) {
        char separator = *p++;
        if (separator != '.' && separator != ':')
            return 0;
        digits = 0;
        while (p < end && isdigit((unsigned char)*p)) {
            if (++digits > 3)
                return 0;
            fraction = fraction * 10 + (unsigned)(*p++ - '0');
        }
        if (!digits)
            return 0;
        while (digits++ < 3)
            fraction *= 10;
    }
    if (p != end)
        return 0;
    *ms = (int64_t)minute * 60000 + second * 1000 + fraction;
    return 1;
}
static int local_lrc_add(struct local_lyrics *l, int64_t ms, uint32_t text, unsigned bytes) {
    if (l->count == LOCAL_LRC_EVENTS)
        return 0;
    if (l->count == l->capacity) {
        unsigned cap = l->capacity ? l->capacity * 2 : 32;
        if (cap > LOCAL_LRC_EVENTS)
            cap = LOCAL_LRC_EVENTS;
        void *next = realloc(l->events, cap * sizeof(*l->events));
        if (!next)
            return 0;
        l->events = next;
        l->capacity = cap;
    }
    l->events[l->count] = (struct local_lrc_event){ms, text, (uint16_t)bytes, (uint16_t)l->count};
    l->count++;
    return 1;
}
static int local_lrc_compare(const void *a, const void *b) {
    const struct local_lrc_event *x = a, *y = b;
    if (x->ms != y->ms)
        return x->ms < y->ms ? -1 : 1;
    return (int)x->order - (int)y->order;
}
static int local_lrc_parse(struct local_lyrics *l, const char *source, size_t bytes,
                           int64_t preview_start) {
    local_lyrics_clear(l);
    l->state = LOCAL_LRC_INVALID;
    if (!bytes || bytes > LOCAL_LRC_BYTES || preview_start < 0 || preview_start > 43200000 ||
        !local_lrc_utf8((const unsigned char *)source, bytes))
        return 0;
    l->text = malloc(bytes + 1);
    if (!l->text)
        return 0;
    memcpy(l->text, source, bytes);
    l->text[bytes] = 0;
    char *line = l->text;
    if (bytes >= 3 && !memcmp(line, "\xef\xbb\xbf", 3))
        line += 3;
    int64_t offset = 0;
    int any_words = 0;
    while (line < l->text + bytes) {
        char *next = memchr(line, '\n', (size_t)(l->text + bytes - line));
        if (next)
            *next++ = 0;
        else
            next = l->text + bytes;
        char *end = line + strlen(line);
        while (end > line && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
            *--end = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!strncasecmp(p, "[offset:", 8)) {
            char *number_end;
            errno = 0;
            long value = strtol(p + 8, &number_end, 10);
            if (!errno && number_end > p + 8 && *number_end == ']' && !number_end[1] &&
                value >= -86400000 && value <= 86400000)
                offset = (int64_t)value;
            line = next;
            continue;
        }
        int64_t stamps[64];
        unsigned count = 0;
        while (*p == '[') {
            char *close = strchr(p, ']');
            int64_t stamp;
            if (!close || !local_lrc_stamp(p + 1, close, &stamp))
                break;
            if (count == 64)
                goto invalid;
            stamps[count++] = stamp;
            p = close + 1;
        }
        if (count) {
            while (*p == ' ' || *p == '\t')
                p++;
            char *words_end = p + strlen(p);
            while (words_end > p && (words_end[-1] == ' ' || words_end[-1] == '\t'))
                *--words_end = 0;
            for (char *at = p; at < words_end; at++)
                if (*at == '\t' || *at == '\r')
                    *at = ' ';
            size_t length = (size_t)(words_end - p);
            if (length > 255) {
                length = 255;
                while (length && (((unsigned char)p[length] & 192) == 128))
                    length--;
            }
            if (length)
                any_words = 1;
            for (unsigned i = 0; i < count; i++)
                if (!local_lrc_add(l, stamps[i], (uint32_t)(p - l->text), (unsigned)length))
                    goto invalid;
        }
        line = next;
    }
    if (!l->count || !any_words)
        goto invalid;
    qsort(l->events, l->count, sizeof(*l->events), local_lrc_compare);
    unsigned used = 0;
    for (unsigned i = 0; i < l->count; i++) {
        struct local_lrc_event event = l->events[i];
        event.ms -= offset + preview_start;
        if (event.ms < 0)
            event.ms = 0;
        /* Last timestamp wins, including an intentional blank instrumental cue.
         * This also preserves the active line when a preview starts mid-song. */
        if (used && event.ms == l->events[used - 1].ms)
            l->events[used - 1] = event;
        else
            l->events[used++] = event;
    }
    l->count = used;
    l->state = LOCAL_LRC_READY;
    l->window = -1;
    return 1;
invalid:
    local_lyrics_clear(l);
    l->state = LOCAL_LRC_INVALID;
    return 0;
}
static int local_lrc_sidecar(const char *id, const char *relative) {
    if (strlen(id) != 64)
        return 0;
    for (int i = 0; i < 64; i++)
        if (!isdigit((unsigned char)id[i]) && (id[i] < 'a' || id[i] > 'f'))
            return 0;
    char expected[80];
    snprintf(expected, sizeof(expected), "tracks/%s.lrc", id);
    return !strcmp(expected, relative);
}
static void local_lyrics_load(struct local_lyrics *l, const char *id, const char *relative,
                              int preview, int mapped, int64_t start) {
    local_lyrics_clear(l);
    if (preview && !mapped) {
        l->state = LOCAL_LRC_UNMAPPED;
        return;
    }
    char derived[80], file[160];
    snprintf(derived, sizeof(derived), "tracks/%s.lrc", id);
    const char *name = relative[0] ? relative : derived;
    if (!local_lrc_sidecar(id, name)) {
        l->state = LOCAL_LRC_INVALID;
        return;
    }
    struct stat info;
    if (lstat("/var/lib/hw-orb-music", &info) || !S_ISDIR(info.st_mode) ||
        lstat("/var/lib/hw-orb-music/tracks", &info) || !S_ISDIR(info.st_mode)) {
        l->state = LOCAL_LRC_MISSING;
        return;
    }
    snprintf(file, sizeof(file), "/var/lib/hw-orb-music/%s", name);
    int fd = open(file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        l->state = LOCAL_LRC_MISSING;
        return;
    }
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 1 ||
        info.st_size > (off_t)LOCAL_LRC_BYTES) {
        close(fd);
        l->state = LOCAL_LRC_INVALID;
        return;
    }
    size_t size = (size_t)info.st_size, used = 0;
    char *text = malloc(size + 1);
    if (!text) {
        close(fd);
        l->state = LOCAL_LRC_INVALID;
        return;
    }
    while (used < size) {
        ssize_t n = read(fd, text + used, size - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        used += (size_t)n;
    }
    close(fd);
    text[used] = 0;
    if (used == size)
        local_lrc_parse(l, text, size, preview ? start : 0);
    else
        l->state = LOCAL_LRC_INVALID;
    free(text);
}
static void local_lyrics_window(struct local_lyrics *l, struct pc_apps *p, int64_t position) {
    if (l->state != LOCAL_LRC_READY || !l->count) {
        p->nlines = p->lyrics_cached = 0;
        return;
    }
    unsigned lo = 0, hi = l->count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (l->events[mid].ms <= position)
            lo = mid + 1;
        else
            hi = mid;
    }
    int current = (int)lo - 1, start = current > 4 ? current - 4 : 0;
    if (l->window != start) {
        unsigned count = l->count - (unsigned)start;
        if (count > LOCAL_LRC_WINDOW)
            count = LOCAL_LRC_WINDOW;
        for (unsigned i = 0; i < count; i++) {
            const struct local_lrc_event *e = &l->events[start + (int)i];
            p->lines[i].ms = e->ms;
            memcpy(p->lines[i].text, l->text + e->text, e->bytes);
            p->lines[i].text[e->bytes] = 0;
        }
        p->nlines = (int)count;
        l->window = start;
    }
    p->lyrics_cached = 1;
}
static const char *local_lyrics_message(const struct local_lyrics *l, int preview) {
    if (l->state == LOCAL_LRC_READY)
        return preview ? "官方试听 · 本地LRC歌词同步" : "本地完整歌曲 · LRC歌词同步";
    if (l->state == LOCAL_LRC_UNMAPPED)
        return "试听片段缺少歌词起点，暂不显示整曲歌词";
    if (l->state == LOCAL_LRC_INVALID)
        return "歌词格式或编码不支持，请使用UTF-8 LRC";
    return preview ? "官方试听片段 · 未提供同步歌词" : "未找到同名LRC歌词文件";
}
static int local_lyrics_self_test(void) {
    struct local_lyrics l = {0};
    struct pc_apps *p = calloc(1, sizeof(*p));
    if (!p)
        return 1;
    const char *text = "\xef\xbb\xbf[ti:原创测试]\r\n[offset:-50]\r\n[00:02.345][00:01.2]"
                       "第二行\r\n[00:00]起点\r\n[00:99]无效\r\n[00:03.000]旧行\r\n[00:03]新行\r\n";
    int ok = local_lrc_parse(&l, text, strlen(text), 0) && l.count == 4 && l.events[0].ms == 50 &&
             l.events[1].ms == 1250 && l.events[2].ms == 2395 && l.events[3].ms == 3050;
    local_lyrics_window(&l, p, 1500);
    if (p->nlines != 4 || strcmp(p->lines[1].text, "第二行") || strcmp(p->lines[3].text, "新行"))
        ok = 0;
    text = "[00:00]起点\n[00:10]片段起点\n[00:12]片段后续\n[offset:500]\n";
    if (!local_lrc_parse(&l, text, strlen(text), 10000) || l.count != 2 || l.events[0].ms != 0 ||
        l.events[1].ms != 1500)
        ok = 0;
    local_lyrics_window(&l, p, 0);
    if (strcmp(p->lines[0].text, "片段起点"))
        ok = 0;
    char fake_id[65], sidecar[80];
    memset(fake_id, 'a', 64);
    fake_id[64] = 0;
    snprintf(sidecar, sizeof(sidecar), "tracks/%s.lrc", fake_id);
    if (!local_lrc_sidecar(fake_id, sidecar) || local_lrc_sidecar(fake_id, "../a.lrc"))
        ok = 0;
    static const char invalid_utf8[] = "[00:00]\xc0\x80", embedded_nul[] = "[00:00]x\0hidden";
    if (local_lrc_parse(&l, invalid_utf8, sizeof(invalid_utf8) - 1, 0) ||
        local_lrc_parse(&l, embedded_nul, sizeof(embedded_nul) - 1, 0))
        ok = 0;
    local_lyrics_load(&l, fake_id, "", 1, 0, 0);
    if (l.state != LOCAL_LRC_UNMAPPED || l.text || l.events)
        ok = 0;
    char long_line[1024];
    memcpy(long_line, "[00:01]", 7);
    size_t long_used = 7;
    for (int i = 0; i < 150; i++) {
        memcpy(long_line + long_used, "\xe6\x98\x9f", 3);
        long_used += 3;
    }
    if (!local_lrc_parse(&l, long_line, long_used, 0) || l.events[0].bytes != 255 ||
        !local_lrc_utf8((const unsigned char *)l.text + l.events[0].text, l.events[0].bytes))
        ok = 0;
    char *many = malloc(20000);
    if (!many)
        ok = 0;
    else {
        size_t used = 0;
        for (int i = 0; i < 300; i++)
            used += (size_t)snprintf(many + used, 20000 - used, "[%02d:%02d]line%d\n", i / 60,
                                     i % 60, i);
        if (!local_lrc_parse(&l, many, used, 0) || l.count != 300)
            ok = 0;
        local_lyrics_window(&l, p, 299000);
        if (p->nlines > LOCAL_LRC_WINDOW || strcmp(p->lines[p->nlines - 1].text, "line299"))
            ok = 0;
        for (int i = 300; i < 513; i++)
            used += (size_t)snprintf(many + used, 20000 - used, "[%02d:%02d]line%d\n", i / 60,
                                     i % 60, i);
        if (local_lrc_parse(&l, many, used, 0) || l.text || l.events)
            ok = 0;
        free(many);
    }
    local_lyrics_clear(&l);
    free(p);
    return !ok;
}
#endif
