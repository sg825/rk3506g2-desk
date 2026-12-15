/* SPDX-License-Identifier: MIT
 * Low-memory OTA control page. The privileged service owns the upgrade window
 * and transaction; leaving this page never interrupts a running installation.
 */
#include <jsmn.h>
#include <dirent.h>
struct ota_json {
    const char *text;
    jsmntok_t token[64];
    int count;
};
struct ota_page {
    lv_timer_t *timer;
    lv_obj_t *version, *url, *code, *expiry, *open, *close, *phase, *detail, *bar, *percent;
    pid_t command_pid;
    uint64_t command_began;
    int command_open, url_mono;
    char local_error[128];
};
static struct ota_page *ota;

static int ota_json_parse(struct ota_json *j, const char *text) {
    memset(j, 0, sizeof(*j));
    j->text = text;
    size_t length = strlen(text);
    if (!length || length >= 2048)
        return 0;
    jsmn_parser p;
    jsmn_init(&p);
    j->count = jsmn_parse(&p, text, length, j->token, 64);
    if (j->count < 1 || j->token[0].type != JSMN_OBJECT)
        return 0;
    for (int i = 0; i < j->token[0].start; i++)
        if (!isspace((unsigned char)text[i]))
            return 0;
    for (size_t i = (size_t)j->token[0].end; i < length; i++)
        if (!isspace((unsigned char)text[i]))
            return 0;
    return 1;
}
static int ota_json_skip(struct ota_json *j, int at) {
    int end = j->token[at].end;
    while (++at < j->count && j->token[at].start < end) {
    }
    return at;
}
static int ota_json_key(struct ota_json *j, const char *name) {
    int result = -1;
    for (int i = 1; i + 1 < j->count && j->token[i].start < j->token[0].end;) {
        jsmntok_t *t = &j->token[i];
        if (t->type != JSMN_STRING)
            return -1;
        if ((int)strlen(name) == t->end - t->start &&
            !memcmp(j->text + t->start, name, strlen(name))) {
            if (result >= 0)
                return -1;
            result = i + 1;
        }
        i = ota_json_skip(j, i + 1);
    }
    return result;
}
static int ota_json_raw(struct ota_json *j, int at, const char *value) {
    return at >= 0 && j->token[at].type == JSMN_PRIMITIVE &&
           j->token[at].end - j->token[at].start == (int)strlen(value) &&
           !memcmp(j->text + j->token[at].start, value, strlen(value));
}
static int ota_json_u64(struct ota_json *j, int at, uint64_t *value) {
    if (at < 0 || j->token[at].type != JSMN_PRIMITIVE)
        return 0;
    int n = j->token[at].end - j->token[at].start;
    if (n < 1 || n > 20)
        return 0;
    char b[24];
    memcpy(b, j->text + j->token[at].start, n);
    b[n] = 0;
    for (int i = 0; i < n; i++)
        if (!isdigit((unsigned char)b[i]))
            return 0;
    errno = 0;
    char *end;
    unsigned long long v = strtoull(b, &end, 10);
    if (errno || *end)
        return 0;
    *value = (uint64_t)v;
    return 1;
}
static int ota_hex(char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}
static int ota_json_string(struct ota_json *j, int at, char *out, size_t capacity) {
    if (capacity)
        out[0] = 0;
    if (at < 0 || !capacity || j->token[at].type != JSMN_STRING)
        return 0;
    size_t used = 0;
    int end = j->token[at].end;
    for (int p = j->token[at].start; p < end; p++) {
        unsigned ch = (unsigned char)j->text[p];
        if (ch == '\\') {
            if (++p >= end)
                return 0;
            ch = (unsigned char)j->text[p];
            if (ch == 'u') {
                unsigned u = 0;
                if (p + 4 >= end)
                    return 0;
                for (int k = 0; k < 4; k++) {
                    int h = ota_hex(j->text[++p]);
                    if (h < 0)
                        return 0;
                    u = u * 16 + (unsigned)h;
                }
                if (u < 32 || u == 127 || (u >= 0xd800 && u <= 0xdfff))
                    return 0;
                if (u > 0x7ff) {
                    if (used + 3 >= capacity)
                        return 0;
                    out[used++] = (char)(0xe0 | (u >> 12));
                    out[used++] = (char)(0x80 | ((u >> 6) & 63));
                    out[used++] = (char)(0x80 | (u & 63));
                    continue;
                }
                if (u > 0x7f) {
                    if (used + 2 >= capacity)
                        return 0;
                    out[used++] = (char)(0xc0 | (u >> 6));
                    out[used++] = (char)(0x80 | (u & 63));
                    continue;
                }
                ch = u;
            } else if (ch == 'n' || ch == 'r' || ch == 't')
                ch = ' ';
            else if (ch != '"' && ch != '\\' && ch != '/')
                return 0;
        }
        if (ch < 32 || ch == 127 || used + 1 >= capacity)
            return 0;
        out[used++] = (char)ch;
    }
    out[used] = 0;
    return 1;
}
static int ota_window_parse(const char *text, uint64_t now, char *url, size_t url_capacity,
                            char code[9], unsigned *remaining) {
    struct ota_json j;
    url[0] = code[0] = 0;
    *remaining = 0;
    if (!ota_json_parse(&j, text) || !ota_json_raw(&j, ota_json_key(&j, "active"), "true"))
        return 0;
    uint64_t expires = 0;
    if (!ota_json_u64(&j, ota_json_key(&j, "expires_monotonic_ms"), &expires) || expires <= now ||
        expires - now > 610000)
        return 0;
    if (!ota_json_string(&j, ota_json_key(&j, "code"), code, 9) || strlen(code) != 8)
        return 0;
    for (int i = 0; i < 8; i++)
        if (!isdigit((unsigned char)code[i]))
            return 0;
    if (!ota_json_string(&j, ota_json_key(&j, "url"), url, url_capacity))
        return 0;
    unsigned a, b, c, d, port;
    int consumed = 0;
    if (sscanf(url, "http://%u.%u.%u.%u:%u%n", &a, &b, &c, &d, &port, &consumed) != 5 ||
        url[consumed] || a > 255 || b > 255 || c > 255 || d > 255 || port != 8787)
        return 0;
    *remaining = (unsigned)((expires - now + 999) / 1000);
    return 1;
}
static const char *ota_phase_name(const char *phase) {
    if (!strcmp(phase, "receiving"))
        return "正在接收升级包";
    if (!strcmp(phase, "verifying"))
        return "正在校验签名和完整性";
    if (!strcmp(phase, "staging"))
        return "正在写入独立版本目录";
    if (!strcmp(phase, "switching") || !strcmp(phase, "activating"))
        return "正在切换到新版本";
    if (!strcmp(phase, "checking"))
        return "正在检查新版本启动";
    if (!strcmp(phase, "success"))
        return "升级成功";
    if (!strcmp(phase, "rolled_back") || !strcmp(phase, "rollback"))
        return "已恢复上一版本";
    if (!strcmp(phase, "failed") || !strcmp(phase, "error"))
        return "升级未完成，保留可用版本";
    return "等待上传升级包";
}
static int ota_phase_busy(const char *phase) {
    return !strcmp(phase, "receiving") || !strcmp(phase, "verifying") ||
           !strcmp(phase, "staging") || !strcmp(phase, "switching") ||
           !strcmp(phase, "activating") || !strcmp(phase, "checking");
}
static void ota_poll(lv_timer_t *timer) {
    (void)timer;
    if (!ota)
        return;
    char b[2048] = {0}, url[96] = {0}, code[9] = {0}, phase[32] = {0}, detail[384] = {0};
    unsigned remaining = 0;
    uint64_t progress = 0;
    if (ota->command_pid > 0) {
        int status = 0;
        pid_t done = waitpid(ota->command_pid, &status, WNOHANG);
        if (done == ota->command_pid) {
            ota->command_pid = 0;
            if (!WIFEXITED(status) || WEXITSTATUS(status))
                snprintf(ota->local_error, sizeof(ota->local_error),
                         "操作未完成，请确认已连接Wi-Fi后重试");
        } else if (done < 0 && errno != EINTR) {
            ota->command_pid = 0;
            snprintf(ota->local_error, sizeof(ota->local_error), "无法确认升级窗口状态，请重试");
        } else if (milliseconds() - ota->command_began > 10000) {
            kill(ota->command_pid, SIGKILL);
            while (waitpid(ota->command_pid, NULL, 0) < 0 && errno == EINTR) {
            }
            ota->command_pid = 0;
            snprintf(ota->local_error, sizeof(ota->local_error), "开启或关闭超时，请重试");
        }
    }
    int active = 0;
    if (!headless && read_text("/run/hw-orb-ota/window.json", b, sizeof(b)) > 0)
        active = ota_window_parse(b, milliseconds(), url, sizeof(url), code, &remaining);
    if (ota->url_mono != active) {
        ota->url_mono = active;
        lv_obj_set_style_text_font(ota->url, active ? &orb_mono16 : &orb_font16, 0);
    }
    if (active) {
        label_text(ota->url, url);
        char spaced[16];
        snprintf(spaced, sizeof(spaced), "%.4s %.4s", code, code + 4);
        label_text(ota->code, spaced);
        snprintf(b, sizeof(b), "窗口剩余 %u分%02u秒", remaining / 60, remaining % 60);
        label_text(ota->expiry, b);
    } else {
        label_text(ota->url, "开启后显示局域网地址");
        label_text(ota->code, "---- ----");
        label_text(ota->expiry, "默认关闭 · 每次开放10分钟");
    }
    if (!headless && read_text("/run/hw-orb-ota/status.json", b, sizeof(b)) > 0) {
        struct ota_json j;
        if (ota_json_parse(&j, b)) {
            ota_json_string(&j, ota_json_key(&j, "phase"), phase, sizeof(phase));
            ota_json_string(&j, ota_json_key(&j, "message"), detail, sizeof(detail));
            ota_json_u64(&j, ota_json_key(&j, "progress"), &progress);
        }
    }
    if (progress > 100)
        progress = 100;
    int busy = ota_phase_busy(phase);
    if (ota->command_pid > 0)
        label_text(ota->phase, ota->command_open ? "正在开启无线升级…" : "正在关闭升级窗口…");
    else if (ota->local_error[0])
        label_text(ota->phase, "请检查连接后重试");
    else if (!phase[0] && !active)
        label_text(ota->phase, "无线升级窗口未开启");
    else
        label_text(ota->phase, ota_phase_name(phase));
    label_text(ota->detail, ota->local_error[0] ? ota->local_error
                            : detail[0]
                                ? detail
                                : "新版启动检查通过后才完成升级\n应用、界面和资源可无线更新");
    lv_bar_set_value(ota->bar, (int)progress, LV_ANIM_OFF);
    snprintf(b, sizeof(b), "%u%%", (unsigned)progress);
    label_text(ota->percent, b);
    if (active || busy || ota->command_pid)
        lv_obj_add_state(ota->open, LV_STATE_DISABLED);
    else
        lv_obj_remove_state(ota->open, LV_STATE_DISABLED);
    if (!active || busy || ota->command_pid)
        lv_obj_add_state(ota->close, LV_STATE_DISABLED);
    else
        lv_obj_remove_state(ota->close, LV_STATE_DISABLED);
}
static void ota_command(lv_event_t *event) {
    if (!ota || ota->command_pid > 0 || headless)
        return;
    ota->local_error[0] = 0;
    ota->command_open = (int)(intptr_t)lv_event_get_user_data(event);
    pid_t child = fork();
    if (child == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > 2)
                close(fd);
        }
        /* A daemonized network window must not retain our GPIO/input/log fds. */
        DIR *dir = opendir("/proc/self/fd");
        if (!dir)
            _exit(126);
        int keep = dirfd(dir);
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            char *end;
            long n = strtol(ent->d_name, &end, 10);
            if (!*end && n > 2 && n != keep)
                close((int)n);
        }
        closedir(dir);
        execl("/usr/local/sbin/hw-orb-ota-http", "hw-orb-ota-http",
              ota->command_open ? "--open" : "--close", (char *)NULL);
        _exit(127);
    }
    if (child < 0)
        snprintf(ota->local_error, sizeof(ota->local_error), "暂时无法启动升级服务，请重试");
    else {
        ota->command_pid = child;
        ota->command_began = milliseconds();
    }
    ota_poll(NULL);
}
static void ota_create(void) {
    ota = calloc(1, sizeof(*ota));
    if (!ota)
        abort();
    app_header("无线升级", SETTINGS);
    char b[128], version[80] = {0};
    if (!headless)
        read_text("/var/lib/hw-orb-ota/current/version.txt", version, sizeof(version));
    snprintf(b, sizeof(b), "当前版本  %s", version[0] ? version : "尚未初始化OTA");
    ota->version = label(app->root, 24, 126, 312, b, &orb_font16, MUTED);
    lv_label_set_long_mode(ota->version, LV_LABEL_LONG_DOT);
    lv_obj_set_height(ota->version, 22);
    lv_obj_t *card = panel(app->root, 20, 165, 320, 190, SURFACE, 24);
    label(card, 16, 16, 288, "升级地址（电脑连接同一Wi-Fi）", &orb_font16, MUTED);
    ota->url = label(card, 16, 50, 288, "", &orb_font16, BLUE);
    label(card, 16, 84, 288, "屏幕配对码", &orb_font16, MUTED);
    ota->code = label(card, 16, 108, 288, "", &orb_number48, TEAL);
    lv_obj_set_style_text_align(ota->code, LV_TEXT_ALIGN_CENTER, 0);
    ota->expiry = label(card, 16, 163, 288, "", &orb_font16, MUTED);
    lv_obj_set_style_text_align(ota->expiry, LV_TEXT_ALIGN_CENTER, 0);
    ota->open = button(app->root, 20, 374, 320, 56, "开启无线升级", 0x285a9a);
    lv_obj_add_event_cb(ota->open, ota_command, LV_EVENT_CLICKED, (void *)(intptr_t)1);
    ota->close = button(app->root, 20, 444, 320, 48, "关闭升级窗口", SURFACE);
    lv_obj_add_event_cb(ota->close, ota_command, LV_EVENT_CLICKED, NULL);
    card = panel(app->root, 20, 516, 320, 148, SURFACE, 24);
    ota->phase = label(card, 16, 16, 288, "", &orb_font16, WHITE);
    ota->detail = label(card, 16, 48, 288, "", &orb_font16, MUTED);
    lv_label_set_long_mode(ota->detail, LV_LABEL_LONG_DOT);
    lv_obj_set_height(ota->detail, 60);
    ota->bar = lv_bar_create(card);
    lv_obj_remove_style_all(ota->bar);
    lv_obj_set_pos(ota->bar, 16, 124);
    lv_obj_set_size(ota->bar, 232, 7);
    lv_bar_set_range(ota->bar, 0, 100);
    lv_obj_set_style_bg_color(ota->bar, lv_color_hex(0x293e58), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(ota->bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(ota->bar, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(ota->bar, lv_color_hex(TEAL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(ota->bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(ota->bar, 4, LV_PART_INDICATOR);
    ota->percent = label(card, 250, 115, 54, "0%", &orb_mono16, MUTED);
    lv_obj_set_style_text_align(ota->percent, LV_TEXT_ALIGN_RIGHT, 0);
    label(app->root, 24, 688, 312,
          "1  在电脑浏览器输入升级地址\n2  输入屏幕配对码，选择升级包\n3  上传后保持供电，等待完成",
          &orb_font16, MUTED);
    label(app->root, 24, 778, 312, "离开此页不关闭10分钟升级窗口\n升级成功后界面会自动重新启动",
          &orb_font16, 0x8197ac);
    lv_group_add_obj(focus, ota->open);
    lv_group_add_obj(focus, ota->close);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(ota->open);
    ota->timer = lv_timer_create(ota_poll, 500, NULL);
    ota_poll(NULL);
}
static void ota_destroy(void) {
    if (!ota)
        return;
    if (ota->timer)
        lv_timer_delete(ota->timer);
    if (ota->command_pid > 0) {
        kill(ota->command_pid, SIGKILL);
        while (waitpid(ota->command_pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }
    memset(ota, 0, sizeof(*ota));
    free(ota);
    ota = NULL;
}
static int ota_self_test(void) {
    char url[96], code[9];
    unsigned seconds;
    /* Synthetic TEST-NET-1 URL and an all-zero parser fixture. */
    const char *good = "{\"active\":true,\"code\":\"00000000\",\"url\":\"http://"
                       "192.0.2.1:8787\",\"expires_monotonic_ms\":610000}";
    if (!ota_window_parse(good, 10000, url, sizeof(url), code, &seconds) || seconds != 600 ||
        strcmp(code, "00000000"))
        return 1;
    if (ota_window_parse(good, 610000, url, sizeof(url), code, &seconds) ||
        !ota_window_parse(good, 0, url, sizeof(url), code, &seconds))
        return 1;
    if (ota_window_parse("{\"active\":true,\"code\":\"12\",\"url\":\"http://"
                         "192.0.2.1:8787\",\"expires_monotonic_ms\":610000}",
                         10000, url, sizeof(url), code, &seconds))
        return 1;
    if (ota_window_parse("{\"active\":true,\"code\":\"00000000\",\"url\":\"http://"
                         "192.0.2.256:8787\",\"expires_monotonic_ms\":610000}",
                         10000, url, sizeof(url), code, &seconds))
        return 1;
    if (ota_window_parse("{\"active\":true,\"active\":false,\"code\":\"00000000\",\"url\":\"http://"
                         "192.0.2.1:8787\",\"expires_monotonic_ms\":610000}",
                         10000, url, sizeof(url), code, &seconds))
        return 1;
    struct ota_json j;
    char text[32];
    uint64_t n;
    if (!ota_json_parse(&j, "{\"message\":\"\\u6d4b\\u8bd5\",\"progress\":25}") ||
        !ota_json_string(&j, ota_json_key(&j, "message"), text, sizeof(text)) ||
        strcmp(text, "测试") || !ota_json_u64(&j, ota_json_key(&j, "progress"), &n) || n != 25)
        return 1;
    if (ota_json_parse(&j, "{} trailing") || !ota_phase_busy("switching") ||
        ota_phase_busy("rolled_back") ||
        strcmp(ota_phase_name("failed"), "升级未完成，保留可用版本"))
        return 1;
    return 0;
}
