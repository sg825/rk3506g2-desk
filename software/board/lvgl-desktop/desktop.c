/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "lvgl.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <malloc.h>
#include <poll.h>
#include <glob.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <ctype.h>
#include <math.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/gpio.h>
#include "wifi-control.h"
#include "rga-display.h"

#ifdef HWORB_CUSTOM_FONTS
LV_FONT_DECLARE(orb_font16);
LV_FONT_DECLARE(orb_font20);
LV_FONT_DECLARE(orb_font26);
LV_FONT_DECLARE(orb_clock72);
LV_FONT_DECLARE(orb_flip112);
LV_FONT_DECLARE(orb_number48);
LV_FONT_DECLARE(orb_mono16);
#else
/* Headless smoke tests can use fonts supplied by the external LVGL build.
 * Use a local CJK font for the Chinese UI and full-size clock digits. */
#define orb_font16 lv_font_montserrat_16
#define orb_font20 lv_font_montserrat_16
#define orb_font26 lv_font_montserrat_32
#define orb_clock72 lv_font_montserrat_32
#define orb_flip112 lv_font_montserrat_32
#define orb_number48 lv_font_montserrat_32
#define orb_mono16 lv_font_montserrat_16
#endif

#define WIDTH 360
#define HEIGHT 960
#define DRAW_ROWS 48
#define WHITE 0xf3f7fc
#define MUTED 0x9caec3
#define BLUE 0x68a9ff
#define TEAL 0x57dfbd
#define DARK 0x0c1422
#define SURFACE 0x162437
enum route {
    HOME,
    SETTINGS,
    CLEANER,
    WIFI,
    BLUETOOTH,
    WIFI_JOIN,
    FLIP_CLOCK,
    STOCKS,
    PC_MONITOR,
    SOUND,
    MUSIC,
    OTA,
    VOICE
};
#define HOME_APP_COUNT 8
struct flip_clock;
#define MAX_DEVICES 24
struct radio_device {
    char address[18], name[128], ssid_hex[65];
    int rssi, frequency, secure, rssi_known, auth;
};
struct radio_job {
    pid_t pid;
    int fd, kind, started, count, ansi;
    uint64_t began;
    char line[1024];
    size_t used;
    struct radio_device devices[MAX_DEVICES];
    char phase[96];
};
struct metrics {
    long total, available, rss, anon;
    size_t heap_used, heap_free;
};
struct application {
    enum route kind;
    lv_obj_t *root, *back, *slider, *brightness_label, *hint, *mem_value, *rss_label;
    lv_obj_t *action, *result, *note;
    lv_obj_t *list;
    lv_obj_t *password, *keyboard, *wifi_status;
    struct radio_job *radio;
    struct flip_clock *flip;
    lv_timer_t *clean_timer;
    int brightness_dirty;
    long released;
};
static lv_display_t *display;
static lv_group_t *focus;
static lv_obj_t *home, *home_buttons[HOME_APP_COUNT], *clock_label, *date_label, *home_memory,
    *home_sub;
static lv_obj_t *chrome[3];
static int landscape;
static lv_obj_t *usb_label, *pressed_target;
static struct application *app;
static uint8_t pixels[WIDTH * DRAW_ROWS * 4] __attribute__((aligned(64)));
static uint8_t *fbmem;
static size_t fbsize;
static unsigned fbstride;
static uint32_t *preview_pixels;
static int headless, alive = 1, gpiofd = -1, touchfd = -1, selected_home, brightness = 8;
static int next_route = -1, editing, clean_requested, menu_down, menu_long;
static int radio_requested;
static struct radio_device selected_wifi;
static uint64_t menu_since;
static uint32_t flushes, rendered_frames;
static unsigned long long rendered_pixels;
static unsigned routes_opened, routes_closed;
static FILE *logfile;
static struct {
    int id, x, y;
} touches[10];
static int current_slot;
static const char *state_path = "/run/hw-orb-desktop/state.json";
static void radio_cancel(void);
static void radio_start(void);
static void radio_poll(void);
static void create_radio(enum route kind);
static void create_wifi_join(void);
static void flip_create(void);
static void flip_destroy(void);
static void flip_activity(void);
static int flip_state(char *out, size_t capacity);
static int suite_timer_active(void);

static uint64_t milliseconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static uint32_t tick(void) { return (uint32_t)milliseconds(); }
static int read_text(const char *path, char *out, size_t capacity) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        out[0] = 0;
        return -1;
    }
    ssize_t n = read(fd, out, capacity - 1);
    close(fd);
    if (n < 0) {
        out[0] = 0;
        return -1;
    }
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r'))
        out[--n] = 0;
    return (int)n;
}
static long field(const char *text, const char *name) {
    const char *p = strstr(text, name);
    return p ? strtol(p + strlen(name), NULL, 10) : 0;
}
static struct metrics memory_metrics(void) {
    struct metrics m = {0};
    char b[8192];
    if (read_text("/proc/meminfo", b, sizeof(b)) > 0) {
        m.total = field(b, "MemTotal:");
        m.available = field(b, "MemAvailable:");
    }
    if (read_text("/proc/self/status", b, sizeof(b)) > 0) {
        m.rss = field(b, "VmRSS:");
        m.anon = field(b, "RssAnon:");
    }
    struct mallinfo mi = mallinfo();
    m.heap_used = (unsigned)mi.uordblks;
    m.heap_free = (unsigned)mi.fordblks;
    return m;
}
static void log_event(const char *event, long value) {
    if (!logfile)
        return;
    if (ftell(logfile) > 65536) {
        fflush(logfile);
        if (!ftruncate(fileno(logfile), 0))
            rewind(logfile);
    }
    fprintf(logfile, "%llu %s %ld\n", (unsigned long long)milliseconds(), event, value);
    fflush(logfile);
}
static unsigned object_count(lv_obj_t *root) {
    unsigned count = 1;
    for (unsigned i = 0; i < lv_obj_get_child_count(root); i++)
        count += object_count(lv_obj_get_child(root, i));
    return count;
}
static void write_state(void) {
    if (headless)
        return;
    struct metrics m = memory_metrics();
    char b[2048];
    struct orb_rga_stats rga;
    orb_rga_get_stats(&rga);
    int n =
        snprintf(b, sizeof(b),
                 "{\"pid\":%ld,\"heartbeat_ms\":%llu,\"route\":%d,\"brightness\":%d,\"objects\":%u,"
                 "\"opened\":%u,\"closed\":%u,\"app_timer\":%s,\"rss_kib\":%ld,\"anon_kib\":%ld,"
                 "\"heap_used\":%zu,\"heap_free\":%zu,\"available_kib\":%ld,\"released_kib\":%ld,"
                 "\"flushes\":%u,\"frames\":%u,\"pixels\":%llu,\"rga_ready\":%s,\"rga_jobs\":%llu,"
                 "\"rga_pixels\":%llu,\"rga_fallbacks\":%llu,\"rga_errors\":%llu,\"rga_time_us\":%"
                 "llu,\"radio_active\":%s,\"radio_count\":%d}\n",
                 (long)getpid(), (unsigned long long)milliseconds(), app ? app->kind : HOME,
                 brightness, object_count(lv_screen_active()), routes_opened, routes_closed,
                 suite_timer_active() ? "true" : "false", m.rss, m.anon, m.heap_used, m.heap_free,
                 m.available, app ? app->released : 0, flushes, rendered_frames, rendered_pixels,
                 rga.ready ? "true" : "false", rga.jobs, rga.pixels, rga.fallbacks, rga.errors,
                 rga.total_us, app && app->radio && app->radio->pid > 0 ? "true" : "false",
                 app && app->radio ? app->radio->count : 0);
    if (n < 0 || (size_t)n >= sizeof(b) - 256)
        return;
    if (n > 2 && (size_t)n < sizeof(b))
        n -= 2;
    n += flip_state(b + n, sizeof(b) - n);
    const char *temporary = "/run/hw-orb-desktop/state.json.new";
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd >= 0) {
        int ok = write(fd, b, n) == n;
        close(fd);
        if (ok)
            rename(temporary, state_path);
        else
            unlink(temporary);
    }
}
static void label_text(lv_obj_t *label, const char *text) {
    if (strcmp(lv_label_get_text(label), text))
        lv_label_set_text(label, text);
}
static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius) {
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}
static lv_obj_t *label(lv_obj_t *parent, int x, int y, int w, const char *text,
                       const lv_font_t *font, uint32_t color) {
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_width(obj, w);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_line_space(obj, 5, 0);
    lv_label_set_text(obj, text);
    return obj;
}
static void route_event(lv_event_t *event) {
    int dest = (int)(intptr_t)lv_event_get_user_data(event);
    if (dest == SETTINGS)
        selected_home = 0;
    else if (dest == CLEANER)
        selected_home = 1;
    else if (dest >= FLIP_CLOCK && dest <= MUSIC)
        selected_home = dest - FLIP_CLOCK + 2;
    else if (dest == VOICE)
        selected_home = 7;
    next_route = dest;
}
static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
                        uint32_t color) {
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, 20, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x305473), LV_STATE_PRESSED);
    lv_obj_set_style_outline_color(obj, lv_color_hex(0x9ddcfb), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(obj, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(obj, 4, LV_STATE_FOCUSED);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    if (text) {
        lv_obj_t *t = label(obj, 0, 0, w, text, &orb_font20, WHITE);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(t);
    }
    return obj;
}
static void app_header(const char *name, int back_route) {
    app->back = button(app->root, 20, 60, 44, 44, NULL, SURFACE);
    lv_obj_t *arrow = label(app->back, 0, 0, 44, LV_SYMBOL_LEFT, &lv_font_montserrat_16, WHITE);
    lv_obj_center(arrow);
    lv_obj_set_style_text_align(arrow, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_event_cb(app->back, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)back_route);
    label(app->root, 80, 64, 260, name, &orb_font26, WHITE);
}
static void save_brightness(void) {
    if (headless)
        return;
    const char *temp = "/etc/hw-orb-desktop.conf.new";
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    char b[48];
    int n = snprintf(b, sizeof(b), "brightness=%d\n", brightness);
    int ok = write(fd, b, n) == n && fsync(fd) == 0;
    close(fd);
    if (ok)
        rename(temp, "/etc/hw-orb-desktop.conf");
    else
        unlink(temp);
}
static int set_brightness(int value) {
    if (value < 1)
        value = 1;
    if (value > 12)
        value = 12;
    if (!headless) {
        int fd = open("/sys/class/backlight/backlight/brightness", O_WRONLY);
        if (fd < 0)
            return -1;
        char b[16];
        int n = snprintf(b, sizeof(b), "%d", value);
        int ok = write(fd, b, n) == n;
        close(fd);
        if (!ok)
            return -1;
    }
    brightness = value;
    return 0;
}
static void brightness_event(lv_event_t *event) {
    if (!app || app->kind != SETTINGS)
        return;
    int value = lv_slider_get_value(lv_event_get_target(event));
    if (set_brightness(value)) {
        label_text(app->hint, "亮度设置失败，请检查背光接口");
        return;
    }
    char b[32];
    snprintf(b, sizeof(b), "%d%%", brightness * 100 / 12);
    label_text(app->brightness_label, b);
    app->brightness_dirty = 1;
    log_event("BRIGHTNESS", brightness);
}
static int valid_address(const char *s) {
    if (strlen(s) != 17)
        return 0;
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? s[i] != ':' : !isxdigit((unsigned char)s[i]))
            return 0;
    return 1;
}
static void safe_name(char *out, size_t capacity, const char *in, int escapes) {
    unsigned char raw[256];
    size_t used = 0;
    for (size_t i = 0; in[i] && used < sizeof(raw) - 1; i++) {
        unsigned char c = in[i];
        if (escapes && c == '\\' && in[i + 1] == 'x' && isxdigit((unsigned char)in[i + 2]) &&
            isxdigit((unsigned char)in[i + 3])) {
            char h[3] = {in[i + 2], in[i + 3], 0};
            c = strtoul(h, NULL, 16);
            i += 3;
        } else if (escapes && c == '\\' && in[i + 1] == '\\')
            i++;
        raw[used++] = c < 32 ? ' ' : c;
    }
    raw[used] = 0;
    size_t n = 0;
    for (size_t i = 0; i < used;) {
        unsigned c = raw[i], len = c < 128                  ? 1
                                   : c >= 0xc2 && c <= 0xdf ? 2
                                   : c >= 0xe0 && c <= 0xef ? 3
                                   : c >= 0xf0 && c <= 0xf4 ? 4
                                                            : 0;
        int valid = len && i + len <= used;
        for (unsigned k = 1; valid && k < len; k++)
            if ((raw[i + k] & 192) != 128)
                valid = 0;
        if (!valid) {
            if (n + 1 < capacity)
                out[n++] = '?';
            i++;
            continue;
        }
        if (n + len >= capacity)
            break;
        memcpy(out + n, raw + i, len);
        n += len;
        i += len;
    }
    out[n] = 0;
}
static struct radio_device *device_slot(struct radio_job *job, const char *address, int add) {
    for (int i = 0; i < job->count; i++)
        if (!strcasecmp(job->devices[i].address, address))
            return &job->devices[i];
    if (!add || job->count >= MAX_DEVICES)
        return NULL;
    struct radio_device *d = &job->devices[job->count++];
    memset(d, 0, sizeof(*d));
    snprintf(d->address, sizeof(d->address), "%s", address);
    d->rssi = -127;
    return d;
}
static void parse_radio_line(struct radio_job *job, char *line) {
    if (job->kind == WIFI_JOIN) {
        if (!strncmp(line, "JOIN_", 5))
            snprintf(job->phase, sizeof(job->phase), "%s", line);
        return;
    }
    if (!strcmp(line, "SCAN_READY") || strstr(line, "Discovery started") ||
        strstr(line, "Discovering: yes"))
        job->started = 1;
    if (job->kind == WIFI) {
        if (strncmp(line, "WIFI\t", 5))
            return;
        char *parts[5], *p = line + 5;
        for (int i = 0; i < 4; i++) {
            parts[i] = p;
            p = strchr(p, '\t');
            if (!p)
                return;
            *p++ = 0;
        }
        parts[4] = p;
        if (!valid_address(parts[0]))
            return;
        struct radio_device *d = device_slot(job, parts[0], 1);
        if (!d)
            return;
        d->frequency = atoi(parts[1]);
        d->rssi = atoi(parts[2]);
        d->rssi_known = 1;
        d->secure = strstr(parts[3], "WPA") || strstr(parts[3], "WEP");
        d->auth = strstr(parts[3], "PSK") ? 1
                  : strstr(parts[3], "WPA") || strstr(parts[3], "WEP") || strstr(parts[3], "OWE")
                      ? 2
                      : 0;
        size_t used = 0;
        for (size_t i = 0; parts[4][i] && used < 64; i++) {
            unsigned char c = parts[4][i];
            if (c == '\\' && parts[4][i + 1]) {
                if (parts[4][i + 1] == 'x' && isxdigit((unsigned char)parts[4][i + 2]) &&
                    isxdigit((unsigned char)parts[4][i + 3])) {
                    char h[] = {parts[4][i + 2], parts[4][i + 3], 0};
                    c = strtoul(h, NULL, 16);
                    i += 3;
                } else {
                    c = parts[4][++i];
                    if (c == 'n')
                        c = '\n';
                    else if (c == 'r')
                        c = '\r';
                    else if (c == 't')
                        c = '\t';
                    else if (c == 'e')
                        c = 27;
                }
            }
            snprintf(d->ssid_hex + used, 3, "%02x", c);
            used += 2;
        }
        safe_name(d->name, sizeof(d->name), parts[4], 1);
        return;
    }
    char *p = strstr(line, "Device ");
    if (!p)
        return;
    int fresh = strstr(line, "[NEW]") != NULL, changed = strstr(line, "[CHG]") != NULL;
    p += 7;
    if (strlen(p) < 17)
        return;
    char address[18];
    memcpy(address, p, 17);
    address[17] = 0;
    if (!valid_address(address))
        return;
    char *value = p + 17;
    while (*value == ' ')
        value++;
    int signal = changed && !strncmp(value, "RSSI:", 5);
    struct radio_device *d = device_slot(job, address, fresh || signal);
    if (!d)
        return;
    if (signal) {
        char *negative = strchr(value, '(');
        d->rssi = negative ? atoi(negative + 1) : (int32_t)strtoul(value + 5, NULL, 0);
        d->rssi_known = 1;
    } else if (changed && !strncmp(value, "Name:", 5)) {
        value += 5;
        while (*value == ' ')
            value++;
        safe_name(d->name, sizeof(d->name), value, 0);
    } else if (fresh || (!changed && p == line + 7))
        safe_name(d->name, sizeof(d->name), value, 0);
}
static void consume_radio(struct radio_job *job, const char *data, size_t bytes) {
    for (size_t i = 0; i < bytes; i++) {
        unsigned char c = data[i];
        if (job->ansi) {
            if (job->ansi == 1 && c == '[')
                job->ansi = 2;
            else if (job->ansi == 2 && c >= 64 && c <= 126)
                job->ansi = 0;
            else if (job->ansi == 1)
                job->ansi = 0;
            continue;
        }
        if (c == 27) {
            job->ansi = 1;
            continue;
        }
        if (c == '\n' || c == '\r') {
            if (job->used) {
                job->line[job->used] = 0;
                parse_radio_line(job, job->line);
                job->used = 0;
            }
        } else if (c >= 32 || c == '\t') {
            if (job->used < sizeof(job->line) - 1)
                job->line[job->used++] = c;
        }
    }
}
static int stronger_device(const void *a, const void *b) {
    const struct radio_device *x = a, *y = b;
    return y->rssi - x->rssi;
}
static void choose_wifi(lv_event_t *event) {
    selected_wifi = *(struct radio_device *)lv_event_get_user_data(event);
    next_route = WIFI_JOIN;
}
static void radio_results(void) {
    struct radio_job *job = app->radio;
    lv_group_remove_all_objs(focus);
    lv_group_add_obj(focus, app->action);
    lv_obj_clean(app->list);
    qsort(job->devices, job->count, sizeof(job->devices[0]), stronger_device);
    for (int i = 0; i < job->count; i++) {
        struct radio_device *d = &job->devices[i];
        lv_obj_t *row = button(app->list, 2, i * 76 + 4, 304, 66, NULL, SURFACE);
        lv_obj_set_style_outline_width(row, 1, LV_STATE_FOCUSED);
        lv_obj_set_style_outline_pad(row, 1, LV_STATE_FOCUSED);
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        if (job->kind == WIFI)
            lv_obj_add_event_cb(row, choose_wifi, LV_EVENT_CLICKED, d);
        const char *name = d->name[0] ? d->name : job->kind == WIFI ? "隐藏网络" : "未命名设备";
        lv_obj_t *title = label(row, 14, 8, 276, name, &orb_font16, WHITE);
        lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
        char detail[128];
        if (job->kind == WIFI)
            snprintf(detail, sizeof(detail), "%s · %ddBm · %s", d->secure ? "加密" : "开放",
                     d->rssi, d->frequency >= 4900 ? "5GHz" : "2.4GHz");
        else if (d->rssi_known)
            snprintf(detail, sizeof(detail), "%s  %ddBm", d->address, d->rssi);
        else
            snprintf(detail, sizeof(detail), "%s", d->address);
        label(row, 14, 36, 278, detail, &orb_font16, MUTED);
        lv_group_add_obj(focus, row);
    }
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->action);
    char status[160];
    if (job->count)
        snprintf(status, sizeof(status), "已发现 %d 个%s", job->count,
                 job->kind == WIFI ? "网络" : "设备");
    else
        snprintf(status, sizeof(status), "%s",
                 job->kind == WIFI ? "未发现网络，请重新搜索"
                                   : "未发现设备，请让对方进入可发现模式");
    label_text(app->result, status);
}
static void radio_cancel(void) {
    if (!app || !app->radio)
        return;
    struct radio_job *job = app->radio;
    if (job->pid > 0) {
        kill(-job->pid, SIGTERM);
        kill(job->pid, SIGTERM);
        int status, done = 0;
        for (int i = 0; i < 50; i++) {
            if (waitpid(job->pid, &status, WNOHANG) == job->pid) {
                done = 1;
                break;
            }
            usleep(10000);
        }
        if (!done) {
            kill(-job->pid, SIGKILL);
            kill(job->pid, SIGKILL);
            waitpid(job->pid, &status, 0);
        }
    }
    if (job->fd >= 0)
        close(job->fd);
    free(job);
    app->radio = NULL;
}
static void radio_start(void) {
    if (!app || (app->kind != WIFI && app->kind != BLUETOOTH && app->kind != WIFI_JOIN))
        return;
    if (app->kind == WIFI_JOIN && (selected_wifi.auth == 2 || !selected_wifi.ssid_hex[0]))
        return;
    radio_cancel();
    lv_group_remove_all_objs(focus);
    if (app->list)
        lv_obj_clean(app->list);
    lv_group_add_obj(focus, app->action);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->action);
    app->radio = calloc(1, sizeof(*app->radio));
    if (!app->radio)
        abort();
    struct radio_job *job = app->radio;
    job->fd = -1;
    job->kind = app->kind;
    job->began = milliseconds();
    /* Fictional radios and TEST-NET-1 addresses only. */
    if (headless) {
        if (job->kind == WIFI_JOIN) {
            snprintf(job->phase, sizeof(job->phase), "JOIN_OK 192.0.2.1");
            label_text(app->result, "已连接并保存\nIP  192.0.2.1");
            return;
        }
        const char *address[] = {"02:00:00:00:00:01", "02:00:00:00:00:02"};
        const char *names[] = {"示例网络", "测试耳机"};
        struct radio_device *d = device_slot(job, address[0], 1);
        snprintf(d->name, sizeof(d->name), "%s", names[job->kind == BLUETOOTH]);
        d->rssi = -52;
        d->rssi_known = 1;
        d->frequency = 2412;
        d->secure = d->auth = 1;
        snprintf(d->ssid_hex, sizeof(d->ssid_hex), "54657374");
        d = device_slot(job, address[1], 1);
        snprintf(d->name, sizeof(d->name), "%s", job->kind == WIFI ? "Guest" : "示例设备");
        d->rssi = -71;
        d->rssi_known = 1;
        radio_results();
        return;
    }
    int pipes[2];
    if (pipe(pipes)) {
        label_text(app->result, "无法创建搜索通道");
        return;
    }
    int input_pipe[2] = {-1, -1};
    if (job->kind == WIFI_JOIN && pipe(input_pipe)) {
        close(pipes[0]);
        close(pipes[1]);
        label_text(app->result, "无法创建连接通道");
        return;
    }
    job->pid = fork();
    if (job->pid == 0) {
        setpgid(0, 0);
        close(pipes[0]);
        dup2(pipes[1], STDOUT_FILENO);
        close(pipes[1]);
        if (job->kind == WIFI_JOIN) {
            close(input_pipe[1]);
            dup2(input_pipe[0], STDIN_FILENO);
            close(input_pipe[0]);
        }
        int err = open("/run/hw-orb-desktop/radio-error.txt", O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (err >= 0) {
            dup2(err, STDERR_FILENO);
            close(err);
        }
        if (job->kind == WIFI_JOIN)
            execl("/usr/local/libexec/hw-orb-wifi-connect", "hw-orb-wifi-connect", NULL);
        else
            execl("/usr/local/libexec/hw-orb-radio-scan", "hw-orb-radio-scan",
                  job->kind == WIFI ? "wifi" : "bluetooth", NULL);
        _exit(127);
    }
    close(pipes[1]);
    if (input_pipe[0] >= 0)
        close(input_pipe[0]);
    if (job->pid < 0) {
        close(pipes[0]);
        if (input_pipe[1] >= 0)
            close(input_pipe[1]);
        job->pid = 0;
        label_text(app->result, "无法启动搜索任务");
        return;
    }
    if (job->kind == WIFI_JOIN) {
        char input[160];
        int n =
            snprintf(input, sizeof(input), "%s\n%d\n%s\n", selected_wifi.ssid_hex,
                     selected_wifi.auth, app->password ? lv_textarea_get_text(app->password) : "");
        ssize_t written = write(input_pipe[1], input, n);
        (void)written;
        close(input_pipe[1]);
        explicit_bzero(input, sizeof(input));
        if (app->password)
            lv_textarea_set_text(app->password, "");
        if (app->keyboard)
            lv_obj_add_flag(app->keyboard, LV_OBJ_FLAG_HIDDEN);
    }
    setpgid(job->pid, job->pid);
    job->fd = pipes[0];
    fcntl(job->fd, F_SETFL, O_NONBLOCK);
    lv_obj_add_state(app->action, LV_STATE_DISABLED);
    label_text(lv_obj_get_child(app->action, 0), job->kind == WIFI_JOIN ? "连接中…" : "搜索中…");
    label_text(app->result, job->kind == WIFI_JOIN ? "正在连接，请稍候…"
                            : job->kind == WIFI    ? "正在搜索附近的Wi-Fi网络…"
                                                   : "正在搜索附近的蓝牙设备…");
    log_event("RADIO_START", job->kind);
}
static void join_status(struct radio_job *job) {
    const char *s = job->phase;
    char text[160];
    if (!strncmp(s, "JOIN_OK ", 8)) {
        snprintf(text, sizeof(text), "已连接并保存\nIP  %s", s + 8);
        label_text(app->result, text);
    } else if (!strcmp(s, "JOIN_SAVED"))
        label_text(app->result, "认证成功，配置已保存\n正在获取IP地址…");
    else if (!strcmp(s, "JOIN_DHCP"))
        label_text(app->result, "Wi-Fi已连接并保存\n暂未获得IP，请检查路由器DHCP");
    else if (!strcmp(s, "JOIN_ERR_AUTH"))
        label_text(app->result, "连接失败：密码不正确或热点无响应\n请检查密码后重试");
    else if (!strcmp(s, "JOIN_ERR_PASSWORD"))
        label_text(app->result, "请输入8至63位密码\n已保存的网络可留空重连");
    else if (!strcmp(s, "JOIN_ERR_SAVE"))
        label_text(app->result, "保存失败，请重试");
    else if (!strncmp(s, "JOIN_ERR_", 9))
        label_text(app->result, "连接失败，请检查Wi-Fi服务后重试");
}
static void radio_poll(void) {
    if (!app || !app->radio || app->radio->pid <= 0)
        return;
    struct radio_job *job = app->radio;
    char data[4096];
    ssize_t n;
    while ((n = read(job->fd, data, sizeof(data))) > 0)
        consume_radio(job, data, n);
    if (job->kind == WIFI_JOIN)
        join_status(job);
    int status;
    pid_t result = waitpid(job->pid, &status, WNOHANG);
    if (result == job->pid) {
        while ((n = read(job->fd, data, sizeof(data))) > 0)
            consume_radio(job, data, n);
        if (job->used) {
            job->line[job->used] = 0;
            parse_radio_line(job, job->line);
            job->used = 0;
        }
        close(job->fd);
        job->fd = -1;
        job->pid = 0;
        lv_obj_remove_state(app->action, LV_STATE_DISABLED);
        label_text(lv_obj_get_child(app->action, 0),
                   job->kind == WIFI_JOIN ? "重新连接" : "重新搜索");
        if (job->kind == WIFI_JOIN) {
            if (!job->phase[0])
                snprintf(job->phase, sizeof(job->phase), "JOIN_ERR_SERVICE");
            join_status(job);
            if (app->keyboard)
                lv_obj_remove_flag(app->keyboard, LV_OBJ_FLAG_HIDDEN);
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && job->started)
            radio_results();
        else
            label_text(app->result, WIFEXITED(status) && WEXITSTATUS(status) == 2
                                        ? "未检测到可用的无线模块"
                                        : "搜索失败，请点击重新搜索");
        log_event("RADIO_FOUND", job->count);
        write_state();
    } else if (milliseconds() - job->began > (job->kind == WIFI_JOIN ? 65000 : 20000)) {
        radio_cancel();
        lv_obj_remove_state(app->action, LV_STATE_DISABLED);
        label_text(lv_obj_get_child(app->action, 0),
                   app->kind == WIFI_JOIN ? "重新连接" : "重新搜索");
        if (app->keyboard)
            lv_obj_remove_flag(app->keyboard, LV_OBJ_FLAG_HIDDEN);
        label_text(app->result, "操作超时，请重试");
        write_state();
    }
}
static void radio_event(lv_event_t *event) {
    (void)event;
    radio_requested = 1;
}
static void create_radio(enum route kind) {
    app_header(kind == WIFI ? "Wi-Fi" : "蓝牙", SETTINGS);
    app->wifi_status = label(app->root, 24, 120, 312,
                             kind == WIFI ? "点击热点输入密码并连接" : "搜索附近设备，不会自动配对",
                             &orb_font16, MUTED);
    app->action =
        button(app->root, 20, 180, 320, 56, "开始搜索", kind == WIFI ? 0x285a9a : 0x167d70);
    lv_obj_add_event_cb(app->action, radio_event, LV_EVENT_CLICKED, NULL);
    app->result = label(app->root, 24, 252, 312, "准备搜索…", &orb_font16, MUTED);
    app->list = panel(app->root, 20, 308, 320, 524, DARK, 0);
    lv_obj_add_flag(app->list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(app->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(app->list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(app->list, lv_color_hex(BLUE), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(app->list, 150, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(app->list, 3, LV_PART_SCROLLBAR);
    lv_group_add_obj(focus, app->action);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->action);
    radio_requested = 1;
}
static void password_event(lv_event_t *event) {
    if (!app || !app->password)
        return;
    if (lv_event_get_code(event) == LV_EVENT_CLICKED && app->keyboard &&
        (!app->radio || app->radio->pid <= 0))
        lv_obj_remove_flag(app->keyboard, LV_OBJ_FLAG_HIDDEN);
}
static void password_visible(lv_event_t *event) {
    (void)event;
    if (!app || !app->password)
        return;
    lv_textarea_set_password_mode(app->password, !lv_textarea_get_password_mode(app->password));
}
static void keyboard_event(lv_event_t *event) {
    if (lv_event_get_code(event) == LV_EVENT_READY)
        radio_requested = 1;
}
static void create_wifi_join(void) {
    app_header("连接Wi-Fi", WIFI);
    lv_obj_t *name =
        label(app->root, 24, 124, 312, selected_wifi.name[0] ? selected_wifi.name : "隐藏网络",
              &orb_font16, WHITE);
    lv_obj_set_height(name, 48);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    label(app->root, 24, 176, 312,
          selected_wifi.auth ? "已保存网络可留空重连" : "开放网络，无需密码", &orb_font16, MUTED);
    if (selected_wifi.auth == 1) {
        app->password = lv_textarea_create(app->root);
        lv_obj_remove_style_all(app->password);
        lv_obj_set_pos(app->password, 20, 210);
        lv_obj_set_size(app->password, 320, 60);
        lv_obj_set_style_bg_color(app->password, lv_color_hex(SURFACE), 0);
        lv_obj_set_style_bg_opa(app->password, 255, 0);
        lv_obj_set_style_radius(app->password, 14, 0);
        lv_obj_set_style_pad_all(app->password, 16, 0);
        lv_obj_set_style_text_color(app->password, lv_color_hex(WHITE), 0);
        lv_obj_set_style_text_font(app->password, &orb_font16, 0);
        lv_obj_set_style_bg_color(app->password, lv_color_hex(BLUE), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(app->password, 255, LV_PART_CURSOR);
        lv_textarea_set_one_line(app->password, true);
        lv_textarea_set_max_length(app->password, 64);
        lv_textarea_set_password_mode(app->password, true);
        lv_textarea_set_password_show_time(app->password, 0);
        lv_textarea_set_password_bullet(app->password, "•");
        lv_textarea_set_placeholder_text(app->password, "请输入Wi-Fi密码");
        lv_obj_add_event_cb(app->password, password_event, LV_EVENT_CLICKED, NULL);
        lv_obj_t *show = button(app->root, 20, 285, 146, 42, "显示 / 隐藏", SURFACE);
        lv_obj_add_event_cb(show, password_visible, LV_EVENT_CLICKED, NULL);
        lv_group_add_obj(focus, show);
        app->keyboard = lv_keyboard_create(app->root);
        lv_obj_align(app->keyboard, LV_ALIGN_TOP_LEFT, 20, 520);
        lv_obj_set_size(app->keyboard, 320, 310);
        lv_obj_set_style_bg_color(app->keyboard, lv_color_hex(DARK), 0);
        lv_obj_set_style_bg_opa(app->keyboard, 255, 0);
        lv_obj_set_style_pad_all(app->keyboard, 2, 0);
        lv_obj_set_style_pad_row(app->keyboard, 6, 0);
        lv_obj_set_style_pad_column(app->keyboard, 3, 0);
        lv_obj_set_style_bg_color(app->keyboard, lv_color_hex(0x263d55), LV_PART_ITEMS);
        lv_obj_set_style_bg_opa(app->keyboard, 255, LV_PART_ITEMS);
        lv_obj_set_style_text_color(app->keyboard, lv_color_hex(WHITE), LV_PART_ITEMS);
        lv_obj_set_style_text_font(app->keyboard, &lv_font_montserrat_16, LV_PART_ITEMS);
        lv_obj_set_style_radius(app->keyboard, 7, LV_PART_ITEMS);
        lv_obj_set_style_border_width(app->keyboard, 0, LV_PART_ITEMS);
        lv_obj_set_style_bg_color(app->keyboard, lv_color_hex(BLUE),
                                  LV_PART_ITEMS | LV_STATE_PRESSED);
        lv_keyboard_set_textarea(app->keyboard, app->password);
        lv_keyboard_set_popovers(app->keyboard, false);
        lv_obj_add_event_cb(app->keyboard, keyboard_event, LV_EVENT_READY, NULL);
    }
    app->action = button(app->root, 20, 345, 320, 56, "连接并保存", 0x285a9a);
    lv_obj_add_event_cb(app->action, radio_event, LV_EVENT_CLICKED, NULL);
    app->result =
        label(app->root, 24, 420, 312, "成功连接后，下次开机自动重连", &orb_font16, MUTED);
    if (selected_wifi.auth == 2 || !selected_wifi.ssid_hex[0]) {
        lv_obj_add_state(app->action, LV_STATE_DISABLED);
        label_text(app->result, selected_wifi.auth == 2
                                    ? "此网络使用的认证方式暂不支持\n请选择WPA/WPA2个人热点"
                                    : "隐藏网络需要手动SSID，暂不支持");
    }
    lv_group_add_obj(focus, app->action);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->action);
}
static lv_obj_t *wireless_row(int y, const char *title, const char *subtitle, const char *symbol,
                              int route) {
    lv_obj_t *row = button(app->root, 20, y, 320, 70, NULL, SURFACE);
    label(row, 16, 18, 40, symbol, &lv_font_montserrat_32, route == WIFI ? BLUE : TEAL);
    label(row, 68, 7, 216, title, &orb_font20, WHITE);
    label(row, 68, 37, 216, subtitle, &orb_font16, MUTED);
    label(row, 287, 27, 20, LV_SYMBOL_RIGHT, &lv_font_montserrat_16, MUTED);
    lv_obj_add_event_cb(row, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)route);
    lv_group_add_obj(focus, row);
    return row;
}
static void create_settings(void) {
    app_header("设置", HOME);
    label(app->root, 24, 126, 312, "无线与连接", &orb_font16, MUTED);
    lv_obj_t *first = wireless_row(158, "Wi-Fi", "搜索附近的网络", LV_SYMBOL_WIFI, WIFI);
    wireless_row(240, "蓝牙", "搜索附近的设备", LV_SYMBOL_BLUETOOTH, BLUETOOTH);
    wireless_row(322, "无线升级", "浏览器上传应用升级包", LV_SYMBOL_DOWNLOAD, OTA);
    label(app->root, 24, 412, 312, "显示与亮度", &orb_font16, MUTED);
    lv_obj_t *card = panel(app->root, 20, 444, 320, 166, SURFACE, 24);
    label(card, 20, 20, 170, "屏幕亮度", &orb_font20, WHITE);
    char b[128];
    snprintf(b, sizeof(b), "%d%%", brightness * 100 / 12);
    app->brightness_label = label(card, 232, 22, 68, b, &orb_font20, BLUE);
    lv_obj_set_style_text_align(app->brightness_label, LV_TEXT_ALIGN_RIGHT, 0);
    app->slider = lv_slider_create(card);
    lv_obj_remove_style_all(app->slider);
    lv_obj_set_pos(app->slider, 24, 94);
    lv_obj_set_size(app->slider, 272, 10);
    lv_slider_set_range(app->slider, 1, 12);
    lv_slider_set_value(app->slider, brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(app->slider, lv_color_hex(0x293e58), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(app->slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(app->slider, 8, LV_PART_MAIN);
    lv_obj_set_style_bg_color(app->slider, lv_color_hex(BLUE), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(app->slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(app->slider, 8, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(app->slider, lv_color_hex(WHITE), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(app->slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_radius(app->slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(app->slider, 9, LV_PART_KNOB);
    lv_obj_set_style_outline_width(app->slider, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(app->slider, lv_color_hex(BLUE), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(app->slider, 14, LV_STATE_FOCUSED);
    lv_obj_add_event_cb(app->slider, brightness_event, LV_EVENT_VALUE_CHANGED, NULL);
    app->hint = label(card, 20, 135, 286, "短按菜单编辑，上下调整亮度", &orb_font16, MUTED);
    label(app->root, 24, 632, 312, "关于设备", &orb_font16, MUTED);
    card = panel(app->root, 20, 660, 320, 130, SURFACE, 24);
    label(card, 20, 16, 280, "RK3506G2  /  Linux\n360 × 960  /  GT911触摸\n轻量桌面  /  LVGL 9.2.2",
          &orb_font16, MUTED);
    if (headless)
        snprintf(b, sizeof(b), "eMMC  4bit / 50MHz");
    else {
        char text[2048];
        unsigned hz = 0;
        read_text("/sys/kernel/debug/mmc0/ios", text, sizeof(text));
        char *p = strstr(text, "actual clock:");
        if (p)
            hz = strtoul(p + 13, NULL, 10);
        snprintf(b, sizeof(b), "eMMC  4bit / %.0fMHz", hz / 1e6);
    }
    label(card, 20, 99, 280, b, &orb_font16, TEAL);
    app->rss_label = label(app->root, 24, 798, 312, "", &orb_font16, MUTED);
    lv_group_add_obj(focus, app->slider);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(first);
}
static void perform_clean(lv_timer_t *timer) {
    if (!app || app->kind != CLEANER)
        return;
    lv_timer_delete(timer);
    app->clean_timer = NULL;
    struct metrics before = memory_metrics();
    lv_image_cache_drop(NULL);
    malloc_trim(0);
    struct metrics after = memory_metrics();
    app->released = before.rss > after.rss ? before.rss - after.rss : 0;
    char b[96];
    if (app->released)
        snprintf(b, sizeof(b), "已归还 %ld KiB", app->released);
    else
        snprintf(b, sizeof(b), "当前无需额外回收");
    label_text(app->result, b);
    label_text(app->note, "退出应用时已自动回收页面内存\n当前使用中的资源会继续保留");
    lv_obj_remove_state(app->action, LV_STATE_DISABLED);
    log_event("CLEAN_RELEASED_KIB", app->released);
    write_state();
}
static void clean_event(lv_event_t *event) {
    (void)event;
    clean_requested = 1;
}
static void begin_clean(void) {
    clean_requested = 0;
    if (!app || app->kind != CLEANER || app->clean_timer)
        return;
    label_text(app->result, "正在整理可回收内存…");
    lv_obj_add_state(app->action, LV_STATE_DISABLED);
    app->clean_timer = lv_timer_create(perform_clean, 80, NULL);
}
static void create_cleaner(void) {
    app_header("清理内存", HOME);
    lv_obj_t *arc = lv_arc_create(app->root);
    lv_obj_remove_style_all(arc);
    lv_obj_set_pos(arc, 72, 161);
    lv_obj_set_size(arc, 216, 216);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 100);
    struct metrics m = memory_metrics();
    int percent = m.total ? m.available * 100 / m.total : 0;
    lv_arc_set_value(arc, percent);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 9, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x263c50), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 9, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(TEAL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    label(app->root, 115, 225, 140, "系统可用", &orb_font16, MUTED);
    app->mem_value = label(app->root, 84, 258, 192, "", &orb_font26, WHITE);
    lv_obj_set_style_text_align(app->mem_value, LV_TEXT_ALIGN_CENTER, 0);
    label(app->root, 143, 303, 80, "MiB", &orb_font16, MUTED);
    app->result = label(app->root, 24, 421, 312, "让空闲资源回到系统", &orb_font20, WHITE);
    lv_obj_set_style_text_align(app->result, LV_TEXT_ALIGN_CENTER, 0);
    app->note = label(app->root, 28, 473, 304, "退出应用时自动释放页面资源\n这里继续整理可回收内存",
                      &orb_font16, MUTED);
    lv_obj_set_style_text_align(app->note, LV_TEXT_ALIGN_CENTER, 0);
    app->action = button(app->root, 40, 591, 280, 66, "立即清理", 0x167d70);
    lv_obj_add_event_cb(app->action, clean_event, LV_EVENT_CLICKED, NULL);
    app->rss_label = label(app->root, 28, 711, 304, "", &orb_font16, MUTED);
    label(app->root, 28, 816, 304, "如无可回收页，会显示无需清理", &orb_font16, MUTED);
    lv_group_add_obj(focus, app->action);
    lv_group_add_obj(focus, app->back);
    lv_group_focus_obj(app->action);
}
#include "flip-clock.h"
#include "pc-apps.h"
#include "stock-app.h"
#include "sound-app.h"
#include "ota-app.h"
#include "voice-app.h"
#include "offline-intents.h"
static int suite_timer_active(void) {
    return (app && (app->clean_timer || app->flip)) || (pcui && pcui->timer) ||
           (stocks && stocks->timer) || (sound && sound->timer) || (ota && ota->timer) ||
           (voice && voice->timer);
}
static int flip_state(char *out, size_t capacity) {
    struct flip_clock *c = app ? app->flip : NULL;
    int n =
        snprintf(out, capacity,
                 ",\"landscape\":%s,\"clock_timer\":%s,\"clock_dimmed\":%s,\"clock_offset\":[%d,%d]"
                 ",\"clock_flips\":%u,\"clock_text\":\"%s\",\"clock_weather_has_data\":%s,\"clock_"
                 "weather_pending\":%s,\"clock_weather_failed\":%s,\"clock_weather_age_s\":%ld,"
                 "\"clock_weather_updated\":%lld,\"clock_temperature_tenths\":%d",
                 landscape ? "true" : "false", c && c->timer ? "true" : "false",
                 c && c->dimmed ? "true" : "false", c ? c->offset_x : 0, c ? c->offset_y : 0,
                 c ? c->flips : 0, c ? c->text : "", c && c->weather_has_data ? "true" : "false",
                 c && c->weather_pending ? "true" : "false",
                 c && c->weather_failed ? "true" : "false", c ? (long)c->weather_age_s : 0,
                 c ? (long long)c->weather_updated : 0, c ? c->weather.temp_tenths : 0);
    if (n < 0 || (size_t)n + 3 >= capacity)
        return snprintf(out, capacity, ",\"state_overflow\":true}\n");
    int extra = stock_debug_state(out + n, capacity - (size_t)n);
    if (extra < 0 || (size_t)extra + 3 >= capacity - (size_t)n)
        return snprintf(out, capacity, ",\"state_overflow\":true}\n");
    n += extra;
    n += snprintf(out + n, capacity - (size_t)n, "}\n");
    return n;
}
static void close_app(void) {
    if (!app)
        return;
    lv_group_remove_all_objs(focus);
    pressed_target = NULL;
    editing = 0;
    clean_requested = 0;
    radio_requested = 0;
    radio_cancel();
    flip_destroy();
    pc_destroy();
    stock_destroy();
    sound_destroy();
    ota_destroy();
    voice_destroy();
    if (app->clean_timer)
        lv_timer_delete(app->clean_timer);
    if (app->brightness_dirty)
        save_brightness();
    lv_obj_delete(app->root);
    free(app);
    app = NULL;
    routes_closed++;
    lv_image_cache_drop(NULL);
    malloc_trim(0);
    log_event("APP_EXIT", routes_closed);
}
static void show_route(enum route route) {
    close_app();
    lv_group_remove_all_objs(focus);
    pressed_target = NULL;
    editing = 0;
    landscape = (route >= FLIP_CLOCK && route <= MUSIC) || route == VOICE;
    lv_display_set_resolution(display, landscape ? HEIGHT : WIDTH, landscape ? WIDTH : HEIGHT);
    for (int i = 0; i < 10; i++)
        touches[i].id = -1;
    for (int i = 0; i < 3; i++)
        if (chrome[i]) {
            if (landscape)
                lv_obj_add_flag(chrome[i], LV_OBJ_FLAG_HIDDEN);
            else
                lv_obj_remove_flag(chrome[i], LV_OBJ_FLAG_HIDDEN);
        }
    if (route == HOME) {
        lv_obj_remove_flag(home, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < HOME_APP_COUNT; i++)
            lv_group_add_obj(focus, home_buttons[i]);
        lv_group_focus_obj(home_buttons[selected_home]);
    } else {
        lv_obj_add_flag(home, LV_OBJ_FLAG_HIDDEN);
        app = calloc(1, sizeof(*app));
        if (!app)
            abort();
        app->kind = route;
        app->root = panel(lv_screen_active(), 0, landscape ? 0 : 46, landscape ? HEIGHT : WIDTH,
                          landscape ? WIDTH : 850, landscape ? 0x000000 : DARK, 0);
        if (route == FLIP_CLOCK)
            flip_create();
        else if (route == STOCKS)
            stock_create();
        else if (route == SOUND)
            sound_create();
        else if (route == PC_MONITOR || route == MUSIC)
            pc_create(route);
        else if (route == VOICE)
            voice_create();
        else if (route == SETTINGS)
            create_settings();
        else if (route == CLEANER)
            create_cleaner();
        else if (route == WIFI_JOIN)
            create_wifi_join();
        else if (route == OTA)
            ota_create();
        else
            create_radio(route);
        routes_opened++;
        log_event("APP_ENTER", route);
    }
    write_state();
}
static void request_home(lv_event_t *event) {
    (void)event;
    next_route = HOME;
}
static void build_home(void) {
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_style_all(screen);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x09101d), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    home = panel(screen, 0, 46, WIDTH, 850, 0x0a1526, 0);
    lv_obj_set_style_bg_grad_color(home, lv_color_hex(0x093332), 0);
    lv_obj_set_style_bg_grad_dir(home, LV_GRAD_DIR_VER, 0);
    lv_obj_t *glow = panel(home, 174, 32, 252, 252, 0x3561aa, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(glow, 35, 0);
    glow = panel(home, -125, 405, 328, 328, 0x28a68d, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(glow, 22, 0);
    clock_label = label(home, 0, 42, WIDTH, "--:--", &orb_clock72, WHITE);
    lv_obj_set_style_text_align(clock_label, LV_TEXT_ALIGN_CENTER, 0);
    date_label = label(home, 0, 145, WIDTH, "", &orb_font16, 0xc2d3df);
    lv_obj_set_style_text_align(date_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *card = panel(home, 26, 223, 308, 113, 0x173b46, 26);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x32535f), 0);
    label(card, 20, 16, 200, "可用内存", &orb_font16, 0xb3c9d7);
    home_memory = label(card, 20, 48, 266, "", &orb_font26, WHITE);
    label(card, 228, 21, 52, LV_SYMBOL_OK, &lv_font_montserrat_32, TEAL);
    const char *names[] = {"设置",     "清理内存", "翻页时钟", "股票看盘",
                           "电脑监控", "声音动效", "黑胶音乐", "语音助手"};
    const char *icons[] = {LV_SYMBOL_SETTINGS, LV_SYMBOL_TRASH, LV_SYMBOL_REFRESH, LV_SYMBOL_LIST,
                           LV_SYMBOL_CHARGE,   LV_SYMBOL_AUDIO, LV_SYMBOL_PLAY,    LV_SYMBOL_CALL};
    const int routes[] = {SETTINGS, CLEANER, FLIP_CLOCK, STOCKS, PC_MONITOR, SOUND, MUSIC, VOICE};
    uint32_t colors[] = {0x3c70e5, 0x1d9e8d, 0x9b6036, 0x276a51,
                         0x416d8e, 0x784dba, 0x8f5737, 0x4b8276};
    for (int i = 0; i < HOME_APP_COUNT; i++) {
        int col = i % 3, row = i / 3;
        lv_obj_t *btn = button(home, 32 + col * 110, 380 + row * 120, 76, 76, NULL, colors[i]);
        home_buttons[i] = btn;
        lv_obj_set_style_radius(btn, 23, 0);
        lv_obj_set_style_bg_grad_color(btn,
                                       lv_color_hex(i == 0   ? 0x75a8ff
                                                    : i == 1 ? 0x35cba5
                                                    : i == 2 ? 0xdb9a59
                                                    : i == 3 ? 0x43ad7d
                                                    : i == 4 ? 0x55b9d4
                                                    : i == 5 ? 0xb181e0
                                                             : 0xc79763),
                                       0);
        lv_obj_set_style_bg_grad_dir(btn, LV_GRAD_DIR_VER, 0);
        lv_obj_t *icon = label(btn, 0, 0, 76, icons[i], &lv_font_montserrat_32, WHITE);
        lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(icon);
        lv_obj_add_event_cb(btn, route_event, LV_EVENT_CLICKED, (void *)(intptr_t)routes[i]);
        lv_obj_t *name =
            label(home, 18 + col * 110, 465 + row * 120, 104, names[i], &orb_font20, WHITE);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    }
    home_sub = label(home, 20, 798, 320, "上 / 下选择，菜单键打开", &orb_font16, 0x93b0bc);
    lv_obj_set_style_text_align(home_sub, LV_TEXT_ALIGN_CENTER, 0);
    chrome[0] = label(screen, 22, 14, 200, "HW ORB", &lv_font_montserrat_16, 0xc9d6e3);
    chrome[1] = usb_label = label(screen, 248, 12, 94, "USB供电", &orb_font16, 0xc9d6e3);
    lv_obj_set_style_text_align(usb_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_t *nav = chrome[2] = button(screen, 90, 905, 180, 45, NULL, 0x09101d);
    lv_obj_set_style_bg_opa(nav, LV_OPA_TRANSP, 0);
    lv_obj_set_style_outline_width(nav, 0, LV_STATE_FOCUSED);
    lv_obj_t *pill = panel(nav, 42, 19, 96, 4, 0x9db5c3, 3);
    lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(nav, request_home, LV_EVENT_CLICKED, NULL);
    show_route(HOME);
}
static void update_clock(void) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char b[96];
    if (tm.tm_year + 1900 < 2024) {
        label_text(clock_label, "--:--");
        label_text(date_label, "等待时间同步");
        return;
    }
    strftime(b, sizeof(b), "%H:%M", &tm);
    label_text(clock_label, b);
    const char *days[] = {"日", "一", "二", "三", "四", "五", "六"};
    snprintf(b, sizeof(b), "%d月%d日  星期%s", tm.tm_mon + 1, tm.tm_mday, days[tm.tm_wday]);
    label_text(date_label, b);
}
static void update_metrics(lv_timer_t *timer) {
    (void)timer;
    struct metrics m = memory_metrics();
    char b[192];
    update_clock();
    snprintf(b, sizeof(b), "%.1f MiB", m.available / 1024.0);
    label_text(home_memory, b);
    if (app) {
        if (app->kind == WIFI && !headless) {
            char status[2048], ip[48] = {0};
            if (wifi_command("STATUS", status, sizeof(status), 100) > 0 &&
                strstr(status, "wpa_state=COMPLETED")) {
                snprintf(b, sizeof(b), "Wi-Fi已连接%s%s\n点击热点可切换网络",
                         wifi_ipv4(ip, sizeof(ip)) ? " · " : "", ip);
            } else
                snprintf(b, sizeof(b), "未连接 · 点击热点输入密码\n已保存的网络会自动重连");
            label_text(app->wifi_status, b);
            lv_obj_set_height(app->wifi_status, 50);
            lv_label_set_long_mode(app->wifi_status, LV_LABEL_LONG_DOT);
        }
        if (app->mem_value) {
            snprintf(b, sizeof(b), "%.1f", m.available / 1024.0);
            label_text(app->mem_value, b);
        }
        snprintf(b, sizeof(b), "桌面进程 RSS  %.2f MiB\n匿名内存  %.2f MiB", m.rss / 1024.0,
                 m.anon / 1024.0);
        if (app->rss_label)
            label_text(app->rss_label, b);
    }
    write_state();
}
static void flush_complete(lv_display_t *disp, const lv_area_t *area) {
    flushes++;
    rendered_pixels += (unsigned)lv_area_get_width(area) * (unsigned)lv_area_get_height(area);
    if (lv_display_flush_is_last(disp))
        rendered_frames++;
    lv_display_flush_ready(disp);
}
static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *map) {
    unsigned stride = lv_display_get_buf_active(disp)->header.stride;
    if (!headless && orb_rga_flush(map, stride, area->x1, area->y1, lv_area_get_width(area),
                                   lv_area_get_height(area), landscape)) {
        flush_complete(disp, area);
        return;
    }
    if (landscape) {
        if (area->x1 < 0 || area->x2 >= HEIGHT || area->y1 < 0 || area->y2 >= WIDTH)
            abort();
        for (int y = area->y1; y <= area->y2; y++) {
            const uint32_t *row = (const uint32_t *)(map + (y - area->y1) * stride);
            for (int x = area->x1; x <= area->x2; x++) {
                if (fbmem)
                    *(uint32_t *)(fbmem + x * fbstride + (WIDTH - 1 - y + 60) * 4) =
                        row[x - area->x1];
                else
                    preview_pixels[x * WIDTH + WIDTH - 1 - y] = row[x - area->x1];
            }
        }
        flush_complete(disp, area);
        return;
    }
    for (int y = area->y1; y <= area->y2; y++) {
        const uint8_t *row = map + (y - area->y1) * stride;
        if (area->x1 < 0 || area->x2 >= WIDTH || (unsigned)y >= HEIGHT)
            abort();
        if (fbmem)
            memcpy(fbmem + y * fbstride + (area->x1 + 60) * 4, row, lv_area_get_width(area) * 4);
        else
            memcpy(preview_pixels + y * WIDTH + area->x1, row, lv_area_get_width(area) * 4);
    }
    flush_complete(disp, area);
}
static int find_touch(void) {
    glob_t g;
    int chosen = -1;
    if (glob("/dev/input/event*", 0, NULL, &g))
        return -1;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char name[128] = {0};
        int fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        if (strstr(name, "Goodix")) {
            chosen = fd;
            break;
        }
        close(fd);
    }
    globfree(&g);
    return chosen;
}
static void read_touch_events(void) {
    if (touchfd < 0)
        return;
    struct input_event events[64];
    ssize_t n;
    while ((n = read(touchfd, events, sizeof(events))) > 0) {
        for (unsigned i = 0; i < (unsigned)n / sizeof(events[0]); i++) {
            struct input_event *e = &events[i];
            if (e->type == EV_SYN && e->code == SYN_DROPPED) {
                for (int j = 0; j < 10; j++)
                    touches[j].id = -1;
            }
            if (e->type != EV_ABS)
                continue;
            if (e->code == ABS_MT_SLOT) {
                if (e->value >= 0 && e->value < 10)
                    current_slot = e->value;
            } else if (e->code == ABS_MT_TRACKING_ID)
                touches[current_slot].id = e->value;
            else if (e->code == ABS_MT_POSITION_X)
                touches[current_slot].x = e->value;
            else if (e->code == ABS_MT_POSITION_Y)
                touches[current_slot].y = e->value;
        }
    }
}
static void touch_read(lv_indev_t *input, lv_indev_data_t *data) {
    static lv_point_t last;
    (void)input;
    data->state = LV_INDEV_STATE_RELEASED;
    for (int i = 0; i < 10; i++)
        if (touches[i].id >= 0) {
            last.x = touches[i].x;
            last.y = touches[i].y;
            data->state = LV_INDEV_STATE_PRESSED;
            break;
        }
    data->point = landscape ? (lv_point_t){last.y, WIDTH - 1 - last.x} : last;
    if (landscape && data->state == LV_INDEV_STATE_PRESSED)
        flip_activity();
}
static int open_gpio(void) {
    int fd = open("/dev/gpiochip1", O_RDONLY);
    if (fd < 0)
        return -1;
    struct gpiochip_info info;
    if (ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, &info) || strcmp(info.label, "gpio1")) {
        close(fd);
        return -1;
    }
    struct gpiohandle_request r = {0};
    r.lines = 3;
    r.flags = GPIOHANDLE_REQUEST_INPUT | GPIOHANDLE_REQUEST_ACTIVE_LOW;
    for (int i = 0; i < 3; i++)
        r.lineoffsets[i] = i;
    snprintf(r.consumer_label, sizeof(r.consumer_label), "hw-orb-desktop");
    int ret = ioctl(fd, GPIO_GET_LINEHANDLE_IOCTL, &r);
    close(fd);
    return ret ? -1 : r.fd;
}
static void navigate(int direction) {
    if (music_navigate(direction))
        return;
    if (menu_down)
        return;
    if (editing && app && app->slider) {
        lv_slider_set_value(app->slider, brightness + direction, LV_ANIM_OFF);
        lv_obj_send_event(app->slider, LV_EVENT_VALUE_CHANGED, NULL);
    } else {
        if (direction < 0)
            lv_group_focus_prev(focus);
        else
            lv_group_focus_next(focus);
        if (!app)
            for (int i = 0; i < HOME_APP_COUNT; i++)
                if (lv_group_get_focused(focus) == home_buttons[i])
                    selected_home = i;
    }
}
static void menu_key(int down) {
    if (down) {
        menu_down = 1;
        menu_long = 0;
        menu_since = milliseconds();
        pressed_target = lv_group_get_focused(focus);
        if (pressed_target)
            lv_obj_add_state(pressed_target, LV_STATE_PRESSED);
    } else {
        menu_down = 0;
        if (pressed_target)
            lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        lv_obj_t *target = pressed_target;
        pressed_target = NULL;
        if (menu_long || !target)
            return;
        if (music_menu(target))
            return;
        if (app && target == app->slider) {
            editing = !editing;
            if (editing)
                lv_obj_add_state(target, LV_STATE_EDITED);
            else
                lv_obj_remove_state(target, LV_STATE_EDITED);
            label_text(app->hint,
                       editing ? "调整中：上下改变，菜单完成" : "短按菜单编辑，上下调整亮度");
        } else
            lv_obj_send_event(target, LV_EVENT_CLICKED, NULL);
    }
}
static void poll_gpio(void) {
    static unsigned candidate, stable;
    static uint64_t changed[3], held[3], repeat[3];
    struct gpiohandle_data data;
    if (ioctl(gpiofd, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data))
        return;
    unsigned raw = 0;
    for (int i = 0; i < 3; i++)
        if (data.values[i])
            raw |= 1u << i;
    uint64_t now = milliseconds();
    for (int i = 0; i < 3; i++) {
        unsigned bit = 1u << i;
        if ((candidate ^ raw) & bit) {
            candidate ^= bit;
            changed[i] = now;
        }
        if (((candidate ^ stable) & bit) && now - changed[i] >= 20) {
            stable ^= bit;
            held[i] = now;
            repeat[i] = 500;
            int down = !!(stable & bit);
            log_event("KEY", i * 10 + down);
            if (down && landscape)
                flip_activity();
            if (!i)
                menu_key(down);
            else if (down)
                navigate(i == 1 ? -1 : 1);
        }
        if (i && (stable & bit) && now - held[i] >= repeat[i]) {
            navigate(i == 1 ? -1 : 1);
            repeat[i] += 100;
        }
    }
    if (menu_down && !menu_long && now - menu_since >= 900) {
        menu_long = 1;
        if (pressed_target)
            lv_obj_remove_state(pressed_target, LV_STATE_PRESSED);
        pressed_target = NULL;
        next_route = HOME;
        log_event("HOME_LONG", 0);
    }
}
static void process_requests(void) {
    if (next_route >= 0) {
        int dest = next_route;
        next_route = -1;
        show_route(dest);
        update_metrics(NULL);
    }
    offline_intents_poll();
    offline_voice_sync(milliseconds());
    if (clean_requested)
        begin_clean();
    if (radio_requested) {
        radio_requested = 0;
        radio_start();
    }
    radio_poll();
}
static void stop_signal(int sig) {
    (void)sig;
    alive = 0;
}
static int setup_framebuffer(void) {
    int fd = open("/dev/fb0", O_RDWR);
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f))
        return -1;
    if (v.xres != 420 || v.yres != 960 || v.bits_per_pixel != 32 || v.red.offset != 16 ||
        v.green.offset != 8 || v.blue.offset != 0 || f.line_length < 1680 ||
        f.smem_len < f.line_length * 960) {
        close(fd);
        return -1;
    }
    fbstride = f.line_length;
    fbsize = f.smem_len;
    fbmem = mmap(NULL, fbsize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (fbmem == MAP_FAILED) {
        fbmem = NULL;
        return -1;
    }
    for (int y = 0; y < HEIGHT; y++)
        memset(fbmem + y * fbstride, 0, 60 * 4);
    return 0;
}
static void pump(unsigned ms) {
    uint64_t end = milliseconds() + ms;
    do {
        lv_timer_handler();
        process_requests();
        usleep(1000);
    } while (milliseconds() < end);
}
static void save_preview(const char *path) {
    lv_refr_now(display);
    FILE *file = fopen(path, "wb");
    if (!file)
        abort();
    fwrite(preview_pixels, 4, WIDTH * HEIGHT, file);
    fclose(file);
}
static int parser_test(void) {
    struct radio_job job = {.kind = WIFI};
    /* Locally administered, sequential fixture addresses. */
    const char *wifi = "SCAN_READY\nWIFI\t02:00:00:00:00:01\t2412\t-43\t[WPA2-PSK-CCMP][ESS]"
                       "\t\\xe6\\xb5\\x8b\\xe8\\xaf\\x95\n";
    for (size_t i = 0; i < strlen(wifi); i++)
        consume_radio(&job, wifi + i, 1);
    if (job.count != 1 || !job.started || strcmp(job.devices[0].name, "测试") ||
        job.devices[0].rssi != -43 || !job.devices[0].secure)
        return 1;
    memset(&job, 0, sizeof(job));
    job.kind = BLUETOOTH;
    const char *bt =
        "Device 02:00:00:00:00:03 Cached\r\nDiscovery started\r\n\033[0;92m[NEW]\033[0m Device "
        "02:00:00:00:00:01 MockHeadset\r\n[CHG] Device 02:00:00:00:00:01 RSSI: 0xffffffb2 (-78)\n";
    for (size_t i = 0; i < strlen(bt); i++)
        consume_radio(&job, bt + i, 1);
    return job.count != 1 || !job.started || strcmp(job.devices[0].name, "MockHeadset") ||
           job.devices[0].rssi != -78;
}
static unsigned timer_count(void) {
    unsigned n = 0;
    lv_timer_t *t = NULL;
    while ((t = lv_timer_get_next(t)))
        n++;
    return n;
}
static int clock_test(void) {
    int saved = brightness;
    unsigned timers = timer_count();
    set_brightness(9);
    show_route(FLIP_CLOCK);
    if (!landscape || lv_display_get_horizontal_resolution(display) != 960 || brightness != 6)
        return 1;
    if (flip_weather_self_test())
        return 1;
    struct flip_clock *c = app->flip;
    lv_timer_pause(c->timer);
    struct tm local = {.tm_year = 126,
                       .tm_mon = 10,
                       .tm_mday = 6,
                       .tm_hour = 12,
                       .tm_min = 59,
                       .tm_sec = 59,
                       .tm_isdst = -1};
    time_t wall = mktime(&local);
    uint64_t now = milliseconds() + 1000;
    c->initialized = 0;
    c->last_activity = now;
    c->next_shift = now + 60000;
    flip_tick_at(c, wall, now);
    if (strcmp(c->text, "125959"))
        return 1;
    flip_tick_at(c, wall + 1, now + 1000);
    if (strcmp(c->text, "130000"))
        return 1;
    flip_tick_at(c, wall + 1, now + 1000 + FLIP_DURATION);
    for (int i = 0; i < 6; i++)
        if (c->digits[i].animating || c->digits[i].value != c->text[i])
            return 1;
    local.tm_hour = 23;
    local.tm_min = 59;
    local.tm_sec = 59;
    wall = mktime(&local);
    flip_tick_at(c, wall, now + 2000);
    flip_tick_at(c, wall + 1, now + 3000);
    if (strcmp(c->text, "000000"))
        return 1;
    for (unsigned i = 1; i <= 30; i++) {
        flip_tick_at(c, wall + i * 60, now + i * 60000);
        if (abs(c->offset_x) > 8 || abs(c->offset_y) > 8)
            return 1;
    }
    if (!c->dimmed || brightness != 2)
        return 1;
    flip_activity();
    if (c->dimmed || brightness != 6)
        return 1;
    flip_tick_at(c, 0, milliseconds());
    if (strcmp(c->text, "------"))
        return 1;
    show_route(HOME);
    pump(10);
    if (landscape || brightness != 9 || timer_count() != timers ||
        lv_display_get_horizontal_resolution(display) != 360)
        return 1;
    /* A user's low brightness must never be raised by the protection policy. */
    set_brightness(1);
    show_route(FLIP_CLOCK);
    c = app->flip;
    lv_timer_pause(c->timer);
    flip_tick_at(c, time(NULL), c->last_activity + FLIP_IDLE_MS + 1);
    if (!c->dimmed || brightness != 1)
        return 1;
    show_route(HOME);
    if (brightness != 1 || timer_count() != timers)
        return 1;
    set_brightness(saved);
    return 0;
}
static int self_test(void) {
    if (parser_test() || pc_self_test() || stock_self_test() || sound_self_test() ||
        ota_self_test() || voice_self_test() || local_music_self_test() ||
        local_lyrics_self_test()) {
        fprintf(stderr, "radio/PC/stock/OTA/voice/local-music parser test failed\n");
        return 1;
    }
    show_route(HOME);
    pump(30);
    unsigned home_objects = object_count(lv_screen_active());
    if (clock_test()) {
        fprintf(stderr, "clock rollover/orientation/idle test failed\n");
        return 1;
    }
    show_route(STOCKS);
    if (stock_ui_self_test()) {
        fprintf(stderr, "stock modal/save focus regression failed\n");
        return 1;
    }
    show_route(HOME);
    show_route(MUSIC);
    if (music_ui_self_test()) {
        fprintf(stderr, "music pause/lyrics/capability/seek regression failed\n");
        return 1;
    }
    show_route(HOME);
    show_route(MUSIC);
    if (local_music_ui_self_test()) {
        fprintf(stderr, "local-music playback/modal lifecycle regression failed\n");
        return 1;
    }
    show_route(HOME);
    show_route(MUSIC);
    if (local_music_lyrics_ui_self_test()) {
        fprintf(stderr, "local-music lyric parsing/window/seek regression failed\n");
        return 1;
    }
    show_route(HOME);
    show_route(VOICE);
    if (voice_ui_self_test()) {
        fprintf(stderr, "voice controls/keyboard lifecycle regression failed\n");
        return 1;
    }
    show_route(HOME);
    snprintf(selected_wifi.name, sizeof(selected_wifi.name), "测试网络");
    snprintf(selected_wifi.ssid_hex, sizeof(selected_wifi.ssid_hex), "54657374");
    selected_wifi.auth = 1;
    for (int route = SETTINGS; route <= VOICE; route++) {
        show_route(route);
        pump(5);
        show_route(HOME);
        pump(5);
    }
    unsigned ota_timers = timer_count();
    malloc_trim(0);
    struct metrics ota_before = memory_metrics();
    for (int i = 0; i < 25; i++) {
        show_route(OTA);
        pump(2);
        if (!ota || !ota->timer || ota->command_pid || landscape)
            return 1;
        lv_obj_send_event(ota->open, LV_EVENT_CLICKED, NULL);
        lv_obj_send_event(ota->close, LV_EVENT_CLICKED, NULL);
        ota_poll(NULL);
        if (ota->command_pid)
            return 1;
        show_route(HOME);
        pump(2);
        if (ota || timer_count() != ota_timers || object_count(lv_screen_active()) != home_objects)
            return 1;
    }
    malloc_trim(0);
    struct metrics ota_after = memory_metrics();
    if (ota_after.heap_used != ota_before.heap_used) {
        fprintf(stderr, "OTA page lifecycle heap changed\n");
        return 1;
    }
    /* Exercise offline parsing/dispatch as a separate phase before the
     * overall 100-cycle resource baseline, with every page destroyed. */
    if (offline_intents_self_test()) {
        fprintf(stderr, "offline intent parser/TTL/plan regression failed\n");
        return 1;
    }
    show_route(MUSIC);
    if (offline_intents_ui_self_test()) {
        fprintf(stderr, "offline intent local dispatch/idempotence/replay regression failed\n");
        return 1;
    }
    show_route(HOME);
    routes_opened = routes_closed = 0;
    malloc_trim(0);
    struct metrics first = memory_metrics();
    unsigned timers = timer_count();
    int saved = brightness;
    for (int i = 0; i < 100; i++) {
        show_route(SETTINGS);
        pump(1);
        show_route(HOME);
        pump(1);
        show_route(CLEANER);
        begin_clean();
        pump(100);
        show_route(HOME);
        pump(1);
        show_route(WIFI);
        pump(2);
        show_route(HOME);
        pump(1);
        show_route(BLUETOOTH);
        pump(2);
        show_route(HOME);
        pump(1);
        show_route(WIFI_JOIN);
        lv_textarea_set_text(app->password, "00000000");
        radio_requested = 1;
        pump(2);
        show_route(HOME);
        pump(1);
        show_route(FLIP_CLOCK);
        flip_tick_at(app->flip, time(NULL) + 1, milliseconds());
        pump(2);
        show_route(HOME);
        pump(1);
        for (int route = STOCKS; route <= MUSIC; route++) {
            show_route(route);
            pump(2);
            show_route(HOME);
            pump(1);
        }
        show_route(VOICE);
        pump(2);
        show_route(HOME);
        pump(1);
        if (app || pcui || stocks || sound || voice || landscape || brightness != saved ||
            timer_count() != timers || object_count(lv_screen_active()) != home_objects) {
            fprintf(stderr, "object/timer lifecycle failed at round%d\n", i);
            return 1;
        }
    }
    malloc_trim(0);
    struct metrics last = memory_metrics();
    printf("{\"cycles\":100,\"ota_cycles\":25,\"ota_heap_delta\":%ld,\"apps_opened\":%u,\"apps_"
           "closed\":%u,\"home_objects\":%u,\"heap_before\":%zu,\"heap_after\":%zu,\"heap_delta\":%"
           "ld,\"app_live\":false}\n",
           (long)ota_after.heap_used - (long)ota_before.heap_used, routes_opened, routes_closed,
           home_objects, first.heap_used, last.heap_used,
           (long)last.heap_used - (long)first.heap_used);
    return last.heap_used > first.heap_used + 16384 ? 1 : 0;
}
int main(int argc, char **argv) {
    /* Avoid a permanent first-warning stdio buffer on the memory-limited board. */
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    int selftest = 0, preview_route = 0;
    const char *preview_file = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--self-test"))
            headless = selftest = 1;
        else if (!strcmp(argv[i], "--preview") && i + 2 < argc) {
            headless = 1;
            preview_file = argv[++i];
            char *end;
            const char *route = argv[++i];
            long parsed = strtol(route, &end, 10);
            if (!*route || *end || parsed < HOME || parsed > VOICE)
                return 2;
            preview_route = (int)parsed;
        } else {
            fputs("Usage: hw-orb-desktop [--self-test | --preview PATH ROUTE]\n", stderr);
            return 2;
        }
    }
    setenv("TZ", "CST-8", 0);
    tzset();
    for (int i = 0; i < 10; i++)
        touches[i].id = -1;
    if (headless) {
        preview_pixels = calloc(WIDTH * HEIGHT, 4);
        if (!preview_pixels)
            return 1;
    } else {
        mkdir("/run/hw-orb-desktop", 0700);
        logfile = fopen("/var/log/hw-orb-desktop.log", "a");
        if (setup_framebuffer()) {
            fprintf(stderr, "Framebuffer is not the validated420x960XR24 mode\n");
            return 1;
        }
        gpiofd = open_gpio();
        if (gpiofd < 0) {
            perror("three button GPIO");
            return 1;
        }
        touchfd = find_touch();
        char b[128];
        if (read_text("/sys/class/backlight/backlight/brightness", b, sizeof(b)) > 0)
            brightness = atoi(b);
        if (read_text("/etc/hw-orb-desktop.conf", b, sizeof(b)) > 0) {
            char *p = strstr(b, "brightness=");
            if (p)
                set_brightness(atoi(p + 11));
        }
        signal(SIGTERM, stop_signal);
        signal(SIGINT, stop_signal);
    }
    lv_init();
    lv_tick_set_cb(tick);
    display = lv_display_create(WIDTH, HEIGHT);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    uint8_t *draw_pixels = headless ? NULL : orb_rga_open(sizeof(pixels), 420, HEIGHT, fbstride);
    if (!headless) {
        struct orb_rga_stats s;
        orb_rga_get_stats(&s);
        log_event("RGA_READY", s.ready);
        if (!s.ready)
            fprintf(stderr, "RGA unavailable; CPU fallback: %s\n", s.error);
    }
    lv_display_set_flush_cb(display, flush);
    lv_display_set_buffers(display, draw_pixels ? draw_pixels : pixels, NULL, sizeof(pixels),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    focus = lv_group_create();
    lv_group_set_wrap(focus, true);
    if (!headless && touchfd >= 0) {
        lv_indev_t *in = lv_indev_create();
        lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(in, touch_read);
    }
    build_home();
    lv_timer_t *metrics_timer = lv_timer_create(update_metrics, 1000, NULL);
    update_metrics(NULL);
    if (preview_file) {
        if (preview_route == WIFI_JOIN) {
            snprintf(selected_wifi.name, sizeof(selected_wifi.name), "Test Wi-Fi / 测试网络");
            snprintf(selected_wifi.ssid_hex, sizeof(selected_wifi.ssid_hex), "54657374");
            selected_wifi.auth = 1;
        }
        show_route((enum route)preview_route);
        update_metrics(NULL);
        pump(35);
        save_preview(preview_file);
        return 0;
    }
    if (selftest)
        return self_test();
    offline_intents_init();
    log_event("START_LVGL_9_2_2", 0);
    while (alive) {
        read_touch_events();
        poll_gpio();
        lv_timer_handler();
        process_requests();
        struct pollfd p = {touchfd, POLLIN, 0};
        poll(touchfd >= 0 ? &p : NULL, touchfd >= 0 ? 1 : 0, 5);
    }
    offline_intents_close();
    close_app();
    lv_timer_delete(metrics_timer);
    lv_group_delete(focus);
    lv_display_delete(display);
    lv_deinit();
    orb_rga_close();
    if (gpiofd >= 0)
        close(gpiofd);
    if (touchfd >= 0)
        close(touchfd);
    if (fbmem)
        munmap(fbmem, fbsize);
    if (logfile)
        fclose(logfile);
    return 0;
}
