/* SPDX-License-Identifier: MIT
 * Page-owned asynchronous weather job. No background service or disk cache.
 */
#include <limits.h>
static long flip_weather_age(const struct flip_clock *c, time_t wall) {
    if (!c->weather_has_data || wall < 1704067200)
        return -1;
    int64_t age = (int64_t)wall - c->weather_updated;
    return age < -300 ? -1 : age < 0 ? 0 : age > LONG_MAX ? LONG_MAX : (long)age;
}
static void flip_weather_render(struct flip_clock *c, time_t wall) {
    c->weather_age_s = flip_weather_age(c, wall);
    if (!c->weather_temp)
        return;
    char b[192], updated[32] = "--:--";
    if (c->weather_has_data) {
        int t = c->weather.temp_tenths;
        snprintf(b, sizeof(b), "%d", t >= 0 ? (t + 5) / 10 : (t - 5) / 10);
        label_text(c->weather_temp, b);
        label_text(c->weather_condition, weather_code_text(c->weather.code));
        snprintf(b, sizeof(b), "湿度 %d%%", c->weather.humidity);
        label_text(c->weather_humidity, b);
        int force = weather_beaufort(c->weather.wind_tenths_kmh);
        snprintf(b, sizeof(b), "风力 %d%s级", force, force >= 12 ? "+" : "");
        label_text(c->weather_wind, b);
        time_t stamp = (time_t)c->weather_updated;
        struct tm tm;
        localtime_r(&stamp, &tm);
        strftime(updated, sizeof(updated), "%H:%M", &tm);
        snprintf(b, sizeof(b), "%s · %s", updated,
                 c->weather_pending        ? "更新中"
                 : c->weather_failed       ? "更新失败，保留上次"
                 : c->weather_age_s < 0    ? "数据时间待校准"
                 : c->weather_age_s > 3600 ? "数据较旧"
                                           : "数据更新");
    } else {
        label_text(c->weather_temp, "--");
        label_text(c->weather_condition, c->weather_pending  ? "获取天气中"
                                         : c->weather_failed ? "天气未获取"
                                                             : "等待天气");
        label_text(c->weather_humidity, "湿度 --");
        label_text(c->weather_wind, "风力 --");
        snprintf(b, sizeof(b), "%s",
                 c->weather_failed ? "请检查网络，稍后自动重试" : "等待网络天气数据");
    }
    label_text(c->weather_stamp, b);
    label_text(c->weather_source,
               c->weather_preview ? "open-meteo.com · 预览数据" : "open-meteo.com · 天气预估");
    lv_obj_set_style_text_color(
        c->weather_stamp,
        lv_color_hex(c->weather_failed || c->weather_age_s > 3600 ? 0x9b5733 : 0x8a7050), 0);
    if (c->weather_icon)
        lv_obj_invalidate(c->weather_icon);
}
static void flip_weather_cancel(struct flip_clock *c) {
    if (c->weather_fd >= 0) {
        close(c->weather_fd);
        c->weather_fd = -1;
    }
    if (c->weather_pid > 0) {
        /* The helper only reads public weather; terminate its private process
         * group so an in-flight curl cannot survive closing this page. */
        kill(-c->weather_pid, SIGKILL);
        kill(c->weather_pid, SIGKILL);
        while (waitpid(c->weather_pid, NULL, 0) < 0 && errno == EINTR) {
        }
        c->weather_pid = 0;
    }
    c->weather_pending = 0;
}
static int flip_weather_accept(struct flip_clock *c, const char *s, size_t len, time_t wall) {
    struct weather_data w;
    if (!weather_parse_line(s, len, &w) ||
        (wall >= 1704067200 && w.unix_seconds > (int64_t)wall + 300) ||
        (c->weather_has_data && flip_weather_age(c, wall) >= 0 &&
         w.unix_seconds < c->weather_updated)) {
        c->weather_failed = 1;
        return 0;
    }
    c->weather = w;
    c->weather_updated = w.unix_seconds;
    c->weather_has_data = 1;
    c->weather_failed = 0;
    return 1;
}
static void flip_weather_start(struct flip_clock *c, uint64_t now) {
    if (headless || c->weather_pending)
        return;
    c->weather_used = 0;
    c->weather_eof = 0;
    c->weather_line[0] = 0;
    c->weather_started = now;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0) {
        c->weather_failed = 1;
        c->weather_next_fetch = now + 60000;
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > 2)
                close(nullfd);
        }
        execl("/usr/local/libexec/hw-orb-weather-fetch", "hw-orb-weather-fetch", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        c->weather_failed = 1;
        c->weather_next_fetch = now + 60000;
        return;
    }
    setpgid(pid, pid);
    c->weather_pid = pid;
    c->weather_fd = fds[0];
    int flags = fcntl(c->weather_fd, F_GETFL);
    if (flags < 0 || fcntl(c->weather_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        flip_weather_cancel(c);
        c->weather_failed = 1;
        c->weather_next_fetch = now + 60000;
        return;
    }
    c->weather_pending = 1;
}
static void flip_weather_complete(struct flip_clock *c, int status, uint64_t now, time_t wall) {
    c->weather_pending = 0;
    c->weather_pid = 0;
    if (c->weather_fd >= 0) {
        /* A child can write and exit between the earlier EAGAIN and waitpid.
         * Drain that final bounded line before closing the pipe. */
        while (c->weather_used < sizeof(c->weather_line) - 1) {
            ssize_t n = read(c->weather_fd, c->weather_line + c->weather_used,
                             sizeof(c->weather_line) - 1 - c->weather_used);
            if (n > 0) {
                c->weather_used += (size_t)n;
                continue;
            }
            if (n < 0 && errno == EINTR)
                continue;
            break;
        }
        c->weather_line[c->weather_used] = 0;
        close(c->weather_fd);
        c->weather_fd = -1;
    }
    int okay = c->weather_used < sizeof(c->weather_line) - 1 && WIFEXITED(status) &&
               WEXITSTATUS(status) == 0 &&
               flip_weather_accept(c, c->weather_line, c->weather_used, wall);
    if (!okay)
        c->weather_failed = 1;
    c->weather_next_fetch = now + (okay ? 600000 : 60000);
    flip_weather_render(c, wall);
}
static void flip_weather_tick(struct flip_clock *c, time_t wall, uint64_t now) {
    c->weather_age_s = flip_weather_age(c, wall);
    if (c->weather_pending) {
        if (c->weather_fd >= 0) {
            for (;;) {
                ssize_t n = read(c->weather_fd, c->weather_line + c->weather_used,
                                 sizeof(c->weather_line) - 1 - c->weather_used);
                if (n > 0) {
                    c->weather_used += (size_t)n;
                    c->weather_line[c->weather_used] = 0;
                    if (c->weather_used == sizeof(c->weather_line) - 1) {
                        flip_weather_cancel(c);
                        c->weather_failed = 1;
                        c->weather_next_fetch = now + 60000;
                        flip_weather_render(c, wall);
                        break;
                    }
                    continue;
                }
                if (n == 0) {
                    c->weather_eof = 1;
                    close(c->weather_fd);
                    c->weather_fd = -1;
                } else if (errno == EINTR)
                    continue;
                else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    c->weather_eof = 1;
                    close(c->weather_fd);
                    c->weather_fd = -1;
                }
                break;
            }
        }
        if (c->weather_pid > 0) {
            int status;
            pid_t done = waitpid(c->weather_pid, &status, WNOHANG);
            if (done == c->weather_pid)
                flip_weather_complete(c, status, now, wall);
            else if (done < 0 && errno != EINTR) {
                c->weather_pid = 0;
                flip_weather_cancel(c);
                c->weather_failed = 1;
                c->weather_next_fetch = now + 60000;
                flip_weather_render(c, wall);
            }
        }
        if (c->weather_pending && now >= c->weather_started && now - c->weather_started >= 20000) {
            flip_weather_cancel(c);
            c->weather_failed = 1;
            c->weather_next_fetch = now + 60000;
            flip_weather_render(c, wall);
        }
    } else if (!headless && now >= c->weather_next_fetch) {
        flip_weather_start(c, now);
        flip_weather_render(c, wall);
    }
    if (!headless && c->weather_next_fetch == UINT64_MAX && !c->weather_pending)
        return;
    if (now >= c->weather_last_render && now - c->weather_last_render >= 60000) {
        c->weather_last_render = now;
        flip_weather_render(c, wall);
    }
}
static void flip_weather_init(struct flip_clock *c, uint64_t now) {
    c->weather_fd = -1;
    c->weather_age_s = -1;
    c->weather_next_fetch = now;
    if (headless) {
        const char *path = getenv("HWORB_WEATHER_PREVIEW");
        if (path) {
            char line[256];
            int n = read_text(path, line, sizeof(line));
            c->weather_preview = 1;
            if (n > 0)
                flip_weather_accept(c, line, (size_t)n, time(NULL));
            else
                c->weather_failed = 1;
        }
    } else {
        double site[2];
        if (!weather_site(site) || access("/usr/local/libexec/hw-orb-weather-fetch", X_OK)) {
            c->weather_next_fetch = UINT64_MAX;
            label_text(c->weather_condition, "天气未配置");
            label_text(c->weather_stamp, "请先配置天气服务和位置");
            label_text(c->weather_source, "");
            c->weather_last_render = now;
            return;
        }
        flip_weather_start(c, now);
    }
    flip_weather_render(c, time(NULL));
}
static int flip_weather_self_test(void) {
    if (!headless || !app || !app->flip)
        return 1;
    if (app->flip->weather_pid || app->flip->weather_fd >= 0)
        return 1;
    struct flip_clock c = {0};
    c.weather_fd = -1;
    const char *valid = "W1\t1704067200\t241\t48\t136\t232\t2\t1\n";
    if (!flip_weather_accept(&c, valid, strlen(valid), 1704067260) || !c.weather_has_data ||
        c.weather.temp_tenths != 241)
        return 1;
    struct weather_data before = c.weather;
    if (flip_weather_accept(&c, "broken", 6, 1704067260) ||
        memcmp(&before, &c.weather, sizeof(before)) || !c.weather_failed)
        return 1;
    const char *future = "W1\t1704067801\t241\t48\t136\t232\t2\t1\n";
    if (flip_weather_accept(&c, future, strlen(future), 1704067200) ||
        memcmp(&before, &c.weather, sizeof(before)))
        return 1;
    flip_weather_render(&c, (time_t)c.weather_updated - 600);
    if (c.weather_age_s != -1)
        return 1;
    struct flip_clock future_cache = c;
    future_cache.weather_updated = 1704074200;
    future_cache.weather.unix_seconds = 1704074200;
    if (!flip_weather_accept(&future_cache, valid, strlen(valid), 1704067260) ||
        future_cache.weather_updated != 1704067200)
        return 1;
    flip_weather_render(&c, (time_t)c.weather_updated + 7200);
    if (c.weather_age_s != 7200)
        return 1;
    c.weather_pending = 1;
    c.weather_started = 2000;
    c.weather_next_fetch = UINT64_MAX;
    flip_weather_tick(&c, 1704067200, 1000);
    if (!c.weather_pending)
        return 1;
    flip_weather_tick(&c, 1704067200, 22000);
    if (c.weather_pending || !c.weather_failed || memcmp(&before, &c.weather, sizeof(before)))
        return 1;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) < 0)
        return 1;
    if (write(fds[1], valid, strlen(valid)) != (ssize_t)strlen(valid)) {
        close(fds[0]);
        close(fds[1]);
        return 1;
    }
    close(fds[1]);
    struct flip_clock drained = {0};
    drained.weather_fd = fds[0];
    drained.weather_pending = 1;
    flip_weather_complete(&drained, 0, 30000, 1704067260);
    if (!drained.weather_has_data || drained.weather_pending || drained.weather_fd != -1 ||
        drained.weather_failed)
        return 1;
    if (pipe2(fds, O_CLOEXEC) < 0)
        return 1;
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        close(fds[0]);
        close(fds[1]);
        for (;;)
            pause();
    }
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return 1;
    }
    setpgid(pid, pid);
    close(fds[1]);
    c.weather_fd = fds[0];
    c.weather_pid = pid;
    c.weather_pending = 1;
    flip_weather_cancel(&c);
    int status;
    errno = 0;
    return c.weather_pid || c.weather_fd != -1 || c.weather_pending ||
           waitpid(pid, &status, WNOHANG) != -1 || errno != ECHILD;
}
