/* SPDX-License-Identifier: MIT
 * On-demand, paired LAN upload window. Packages are authenticated separately
 * by the stable Ed25519 installer. This transport is HTTP, not TLS.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <limits.h>
#include <poll.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#define RUN "/run/hw-orb-ota"
#define BASE "/var/lib/hw-orb-ota"
#define INSTALLER "/usr/local/sbin/hw-orb-ota"
#define WEB "/usr/share/hw-orb-ota/index.html"

#define PORT 8787
#define MAX_PACKAGE (64u * 1024u * 1024u)
#define WINDOW_MS 600000u
static volatile sig_atomic_t stopping;
static char address[INET_ADDRSTRLEN], authority[64], origin[80], code[9];
static uint64_t expires;
static pid_t worker;
static int repairing;
static int bad_codes;
static char *page;
static size_t page_size;
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void stop_signal(int x) {
    (void)x;
    stopping = 1;
}
static int write_all(int fd, const void *v, size_t n) {
    const char *p = v;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        p += w;
        n -= w;
    }
    return 0;
}
static int read_small(const char *path, char *b, size_t cap) {
    int f = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (f < 0)
        return -1;
    ssize_t n = read(f, b, cap - 1);
    char extra;
    int more = n >= 0 ? read(f, &extra, 1) : -1;
    close(f);
    if (n < 0 || more != 0)
        return -1;
    b[n] = 0;
    return (int)n;
}
static int atomic_text(const char *path, const char *text) {
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.http-new", path) >= (int)sizeof(tmp))
        return -1;
    int f = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (f < 0)
        return -1;
    int ok = write_all(f, text, strlen(text)) == 0 && fsync(f) == 0;
    close(f);
    if (!ok || rename(tmp, path)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
static int window_state(int active) {
    char b[512];
    if (active)
        snprintf(b, sizeof(b),
                 "{\"active\":true,\"code\":\"%s\",\"url\":\"%s\",\"expires_monotonic_ms\":%llu}\n",
                 code, origin, (unsigned long long)expires);
    else
        strcpy(b, "{\"active\":false,\"code\":\"\",\"url\":\"\",\"expires_monotonic_ms\":0}\n");
    return atomic_text(RUN "/window.json", b);
}
static void transfer_status(const char *phase, const char *error, const char *message,
                            int percent) {
    char b[640];
    snprintf(b, sizeof(b),
             "{\"phase\":\"%s\",\"error\":\"%s\",\"message\":\"%s\",\"version\":\"\",\"current\":"
             "\"\",\"previous\":\"\",\"progress\":%d}\n",
             phase, error, message, percent);
    atomic_text(RUN "/status.json", b);
}
static int wifi_address(void) {
    struct ifaddrs *list;
    if (getifaddrs(&list))
        return -1;
    int ok = -1;
    for (struct ifaddrs *i = list; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "wlan0")) {
            struct sockaddr_in *a = (struct sockaddr_in *)i->ifa_addr;
            if (a->sin_addr.s_addr != INADDR_ANY &&
                inet_ntop(AF_INET, &a->sin_addr, address, sizeof(address))) {
                ok = 0;
                break;
            }
        }
    freeifaddrs(list);
    return ok;
}
static int random_code(void) {
    uint32_t n;
    int f = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return -1;
    do {
        ssize_t r = read(f, &n, sizeof(n));
        if (r != (ssize_t)sizeof(n)) {
            close(f);
            return -1;
        }
    } while (n >= 4200000000u);
    close(f);
    snprintf(code, sizeof(code), "%08u", n % 100000000u);
    return 0;
}
static void respond(int fd, int status, const char *type, const char *body, size_t n) {
    char b[768];
    const char *reason = status == 200   ? "OK"
                         : status == 202 ? "Accepted"
                         : status == 400 ? "Bad Request"
                         : status == 403 ? "Forbidden"
                         : status == 404 ? "Not Found"
                         : status == 409 ? "Conflict"
                         : status == 413 ? "Payload Too Large"
                         : status == 408 ? "Request Timeout"
                                         : "Error";
    int k = snprintf(
        b, sizeof(b),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: "
        "close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: "
        "DENY\r\nContent-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-inline'; "
        "style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'\r\n\r\n",
        status, reason, type, n);
    write_all(fd, b, (size_t)k);
    write_all(fd, body, n);
}
static void answer(int fd, int status, const char *message) {
    char b[256];
    snprintf(b, sizeof(b), "{\"message\":\"%s\"}", message);
    respond(fd, status, "application/json; charset=utf-8", b, strlen(b));
}
struct request {
    char method[8], path[80], host[80], auth[32], source[128], type[80];
    uint64_t size;
    int has_length;
};
static int decimal(const char *s, uint64_t *out) {
    if (!*s)
        return 0;
    uint64_t n = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > (UINT64_MAX - 9) / 10)
            return 0;
        n = n * 10 + (unsigned)(*s - '0');
    }
    *out = n;
    return 1;
}
static int header_read(int fd, struct request *r) {
    char buf[8192];
    size_t n = 0;
    uint64_t deadline = now_ms() + 4000;
    while (n < sizeof(buf) - 1) {
        int left = deadline > now_ms() ? (int)(deadline - now_ms()) : 0;
        if (left <= 0)
            return -1;
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, left) <= 0)
            return -1;
        ssize_t count = recv(fd, buf + n, 1, 0);
        if (count != 1)
            return -1;
        if (!buf[n])
            return -1;
        n++;
        if (n >= 4 && !memcmp(buf + n - 4, "\r\n\r\n", 4))
            break;
    }
    if (n >= sizeof(buf) - 1)
        return -1;
    buf[n] = 0;
    memset(r, 0, sizeof(*r));
    char *save, *line = strtok_r(buf, "\r\n", &save), proto[16], extra;
    if (!line || sscanf(line, "%7s %79s %15s %c", r->method, r->path, proto, &extra) != 3 ||
        (strcmp(proto, "HTTP/1.1") && strcmp(proto, "HTTP/1.0")))
        return -1;
    int host = 0, auth = 0, orig = 0, ctype = 0;
    while ((line = strtok_r(NULL, "\r\n", &save))) {
        if (*line == ' ' || *line == '\t')
            return -1;
        char *colon = strchr(line, ':');
        if (!colon)
            return -1;
        *colon++ = 0;
        for (char *k = line; *k; k++)
            if (!((*k >= 'A' && *k <= 'Z') || (*k >= 'a' && *k <= 'z') ||
                  (*k >= '0' && *k <= '9') || *k == '-'))
                return -1;
        while (*colon == ' ' || *colon == '\t')
            colon++;
        char *end = colon + strlen(colon);
        while (end > colon && (end[-1] == ' ' || end[-1] == '\t'))
            *--end = 0;
        for (char *k = colon; *k; k++)
            if ((unsigned char)*k < 32 || *k == 127)
                return -1;
        if (!strcasecmp(line, "Host")) {
            if (host++ || strlen(colon) >= sizeof(r->host))
                return -1;
            strcpy(r->host, colon);
        } else if (!strcasecmp(line, "Content-Length")) {
            if (r->has_length++ || !decimal(colon, &r->size))
                return -1;
        } else if (!strcasecmp(line, "Transfer-Encoding") || !strcasecmp(line, "Expect"))
            return -1;
        else if (!strcasecmp(line, "X-OTA-Code")) {
            if (auth++ || strlen(colon) >= sizeof(r->auth))
                return -1;
            strcpy(r->auth, colon);
        } else if (!strcasecmp(line, "Origin")) {
            if (orig++ || strlen(colon) >= sizeof(r->source))
                return -1;
            strcpy(r->source, colon);
        } else if (!strcasecmp(line, "Content-Type")) {
            if (ctype++ || strlen(colon) >= sizeof(r->type))
                return -1;
            strcpy(r->type, colon);
        }
    }
    return host == 1 ? 0 : -1;
}
static int authorized(const struct request *r) {
    if (strlen(r->auth) != 8 || now_ms() >= expires)
        return 0;
    unsigned diff = 0;
    for (int i = 0; i < 8; i++)
        diff |= (unsigned char)r->auth[i] ^ (unsigned char)code[i];
    return diff == 0;
}
static int install_lock(void) {
    int f = open(RUN "/install.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (f < 0)
        return -1;
    if (flock(f, LOCK_EX | LOCK_NB)) {
        close(f);
        return -1;
    }
    return f;
}
static int safe_unlink(const char *path) {
    struct stat s;
    if (lstat(path, &s)) {
        return errno == ENOENT ? 0 : -1;
    }
    if (!S_ISREG(s.st_mode))
        return -1;
    return unlink(path);
}
static void spawn_installer(const char *action) {
    repairing = !strcmp(action, "repair");
    worker = fork();
    if (worker == 0) {
        for (int f = 3; f < 1024; f++)
            close(f);
        if (!strcmp(action, "install"))
            execl(INSTALLER, INSTALLER, "install", BASE "/incoming.upload", (char *)NULL);
        else
            execl(INSTALLER, INSTALLER, action, (char *)NULL);
        _exit(127);
    }
    if (worker < 0) {
        worker = 0;
        transfer_status("failed", "worker_start", "Unable to start updater", 0);
    }
}
static void worker_finished(int status) {
    worker = 0;
    safe_unlink(BASE "/incoming.upload");
    if ((!WIFEXITED(status) || WEXITSTATUS(status) != 0) && !repairing) {
        spawn_installer("repair");
        return;
    }
    if (repairing && (!WIFEXITED(status) || WEXITSTATUS(status) != 0))
        transfer_status("failed", "recovery_failed",
                        "Automatic recovery needs attention; keep power connected", 0);
    repairing = 0;
}
static void send_status(int fd) {
    char raw[4096], version[64], body[4400];
    int n = read_small(RUN "/status.json", raw, sizeof(raw));
    if (n <= 0 || raw[0] != '{')
        strcpy(raw, "{\"phase\":\"idle\",\"progress\":0,\"message\":\"Ready\"}");
    int f = open(BASE "/current/version.txt", O_RDONLY | O_CLOEXEC);
    int k = f < 0 ? -1 : (int)read(f, version, sizeof(version) - 1);
    if (f >= 0)
        close(f);
    if (k <= 0)
        strcpy(version, "unknown");
    else {
        version[k] = 0;
        for (int i = 0; version[i]; i++)
            if (!((version[i] >= 'a' && version[i] <= 'z') ||
                  (version[i] >= 'A' && version[i] <= 'Z') ||
                  (version[i] >= '0' && version[i] <= '9') || strchr("._-", version[i]))) {
                version[i] = 0;
                break;
            }
    }
    n = snprintf(body, sizeof(body), "{\"device_version\":\"%s\",\"busy\":%s,\"status\":%s}",
                 version, worker > 0 ? "true" : "false", raw);
    respond(fd, 200, "application/json; charset=utf-8", body, (size_t)n);
}
static void upload(int fd, const struct request *r) {
    if (!r->has_length || r->size < 76 || r->size > MAX_PACKAGE) {
        answer(fd, 413, "Upgrade file must be 76 bytes to 64 MiB");
        return;
    }
    if (strcmp(r->type, "application/octet-stream")) {
        answer(fd, 400, "Send the .hwota file as application/octet-stream");
        return;
    }
    int lock = install_lock();
    if (worker || lock < 0) {
        if (lock >= 0)
            close(lock);
        answer(fd, 409, "An upgrade is already running");
        return;
    }
    struct statvfs space;
    if (statvfs(BASE, &space) ||
        ((uint64_t)space.f_bavail * space.f_frsize) < r->size * 2 + 16 * 1024 * 1024) {
        close(lock);
        answer(fd, 409, "Insufficient free storage");
        return;
    }
    if (safe_unlink(BASE "/incoming.part") || safe_unlink(BASE "/incoming.upload")) {
        close(lock);
        answer(fd, 409, "Staging path unavailable");
        return;
    }
    int out =
        open(BASE "/incoming.part", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out < 0) {
        close(lock);
        answer(fd, 409, "Unable to create staging file");
        return;
    }
    transfer_status("receiving", "", "Receiving signed application package", 0);
    uint64_t got = 0, start = now_ms();
    int last = -1, error = 0;
    char buf[32768];
    while (got < r->size && !stopping) {
        if (now_ms() - start > 300000 || now_ms() >= expires) {
            error = 1;
            break;
        }
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 10000) <= 0) {
            error = 1;
            break;
        }
        size_t want = r->size - got < sizeof(buf) ? (size_t)(r->size - got) : sizeof(buf);
        ssize_t n = recv(fd, buf, want, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0 || write_all(out, buf, (size_t)n)) {
            error = 1;
            break;
        }
        got += (size_t)n;
        int percent = (int)(got * 100 / r->size);
        if (percent != last) {
            transfer_status("receiving", "", "Receiving signed application package", percent);
            last = percent;
        }
    }
    if (stopping || got != r->size || fsync(out))
        error = 1;
    close(out);
    if (!error && rename(BASE "/incoming.part", BASE "/incoming.upload"))
        error = 1;
    if (!error) {
        int d = open(BASE, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d < 0 || fsync(d))
            error = 1;
        if (d >= 0)
            close(d);
    }
    close(lock);
    if (error) {
        safe_unlink(BASE "/incoming.part");
        transfer_status("failed", "upload_interrupted",
                        "Upload incomplete; current application unchanged", 0);
        answer(fd, 408, "Upload interrupted; current application unchanged");
        return;
    }
    transfer_status("verifying", "", "Upload complete; checking package signature", 0);
    spawn_installer("install");
    answer(fd, worker > 0 ? 202 : 409,
           worker > 0 ? "Upload received; verification and startup check in progress"
                      : "Updater could not start");
}
static void handle(int fd) {
    struct timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct request r;
    if (header_read(fd, &r)) {
        answer(fd, 400, "Invalid HTTP request");
        return;
    }
    if (strcmp(r.host, authority) || (r.source[0] && strcmp(r.source, origin))) {
        answer(fd, 403, "Host or origin rejected");
        return;
    }
    if (!strcmp(r.method, "GET") && !strcmp(r.path, "/") && !r.size) {
        respond(fd, 200, "text/html; charset=utf-8", page, page_size);
        return;
    }
    int status_get = !strcmp(r.method, "GET") && !strcmp(r.path, "/api/status");
    int post = !strcmp(r.method, "POST");
    if (!status_get &&
        !(post && (!strcmp(r.path, "/api/upload") || !strcmp(r.path, "/api/rollback")))) {
        answer(fd, 404, "Unknown endpoint");
        return;
    }
    if (!authorized(&r)) {
        if (++bad_codes >= 5)
            stopping = 1;
        answer(fd, 403, "Pairing code incorrect or expired");
        return;
    }
    if (status_get) {
        if (r.size) {
            answer(fd, 400, "GET request body not allowed");
            return;
        }
        send_status(fd);
        return;
    }
    if (!strcmp(r.path, "/api/upload")) {
        upload(fd, &r);
        return;
    }
    if (!r.has_length || r.size) {
        answer(fd, 400, "Rollback request must have an empty body");
        return;
    }
    int lock = install_lock();
    if (worker || lock < 0) {
        if (lock >= 0)
            close(lock);
        answer(fd, 409, "An upgrade is already running");
        return;
    }
    close(lock);
    spawn_installer("rollback");
    answer(fd, worker > 0 ? 202 : 409, "Rollback requested");
}
static int serve(int ready_fd) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop_signal);
    signal(SIGINT, stop_signal);
    if (wifi_address() || random_code())
        return 1;
    snprintf(authority, sizeof(authority), "%s:%d", address, PORT);
    snprintf(origin, sizeof(origin), "http://%s", authority);
    expires = now_ms() + WINDOW_MS;
    int web = open(WEB, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    if (web < 0 || fstat(web, &st) || !S_ISREG(st.st_mode) || st.st_size < 1 ||
        st.st_size > 65536) {
        if (web >= 0)
            close(web);
        return 1;
    }
    page = malloc((size_t)st.st_size);
    if (!page) {
        close(web);
        return 1;
    }
    ssize_t readn = read(web, page, (size_t)st.st_size);
    close(web);
    if (readn != st.st_size)
        return 1;
    page_size = (size_t)readn;
    int sock = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0)
        return 1;
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    inet_pton(AF_INET, address, &local.sin_addr);
    if (bind(sock, (struct sockaddr *)&local, sizeof(local)) || listen(sock, 4)) {
        close(sock);
        return 1;
    }
    char pid[40];
    snprintf(pid, sizeof(pid), "%ld\n", (long)getpid());
    if (atomic_text(RUN "/http.pid", pid) || window_state(1)) {
        close(sock);
        return 1;
    }
    if (ready_fd >= 0) {
        write_all(ready_fd, "1", 1);
        close(ready_fd);
    }
    while (!stopping && now_ms() < expires) {
        if (worker > 0) {
            int s;
            pid_t done = waitpid(worker, &s, WNOHANG);
            if (done == worker)
                worker_finished(s);
        }
        struct pollfd p = {sock, POLLIN, 0};
        if (poll(&p, 1, 250) > 0 && (p.revents & POLLIN)) {
            int fd = accept4(sock, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0) {
                handle(fd);
                close(fd);
            }
        }
    }
    close(sock);
    window_state(0);
    unlink(RUN "/http.pid");
    while (worker > 0) {
        int s;
        pid_t w;
        do {
            w = waitpid(worker, &s, 0);
        } while (w < 0 && errno == EINTR);
        if (w > 0)
            worker_finished(s);
        else
            worker = 0;
    }
    free(page);
    return 0;
}
int main(int argc, char **argv) {
    umask(077);
    if (geteuid() != 0 || argc != 2)
        return 2;
    mkdir(RUN, 0700);
    if (!strcmp(argv[1], "--close")) {
        char b[32], proc[64], exe[PATH_MAX], self[PATH_MAX];
        if (read_small(RUN "/http.pid", b, sizeof(b)) < 0)
            return 0;
        char *end;
        long n = strtol(b, &end, 10);
        if (n <= 1 || (*end && strcmp(end, "\n")))
            return 1;
        snprintf(proc, sizeof(proc), "/proc/%ld/exe", n);
        ssize_t a = readlink(proc, exe, sizeof(exe) - 1),
                c = readlink("/proc/self/exe", self, sizeof(self) - 1);
        if (a > 0 && c > 0) {
            exe[a] = self[c] = 0;
            if (!strcmp(exe, self))
                return kill((pid_t)n, SIGTERM) ? 1 : 0;
        }
        return 0;
    }
    if (strcmp(argv[1], "--open"))
        return 2;
    int lock = open(RUN "/server.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0)
        return 1;
    if (flock(lock, LOCK_EX | LOCK_NB)) {
        close(lock);
        return errno == EWOULDBLOCK ? 0 : 1;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC)) {
        close(lock);
        return 1;
    }
    pid_t child = fork();
    if (child < 0)
        return 1;
    if (child > 0) {
        close(p[1]);
        close(lock);
        struct pollfd w = {p[0], POLLIN, 0};
        char ok = 0;
        int yes = poll(&w, 1, 5000) > 0 && read(p[0], &ok, 1) == 1 && ok == '1';
        close(p[0]);
        return yes ? 0 : 1;
    }
    close(p[0]);
    setsid();
    for (int f = 3; f < 1024; f++)
        if (f != lock && f != p[1])
            close(f);
    int null = open("/dev/null", O_RDWR);
    for (int i = 0; i < 3; i++)
        dup2(null, i);
    if (null > 2)
        close(null);
    int rc = serve(p[1]);
    if (rc)
        window_state(0);
    close(lock);
    _exit(rc);
}
