/* SPDX-License-Identifier: MIT
 * Signed application bundles; immutable releases and durable boot rollback.
 * No archive extraction, package scripts, kernel or user-config writes.
 */
#define _GNU_SOURCE
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <signal.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#define MAX_MANIFEST 16384
#define MAX_FILES 128
#define MAX_PACKAGE (64ULL * 1024 * 1024)
#define MAX_SEQUENCE 9007199254740991ULL
#define ID_LEN 96
#define VERSION_LEN 48
#define PATH_LEN 160
static const char *required[] = {"bin/hw-orb-desktop",          "libexec/hw-orb-audio-meter",
                                 "libexec/hw-orb-quotes-fetch", "libexec/hw-orb-radio-scan",
                                 "libexec/hw-orb-stock-fetch",  "libexec/hw-orb-weather-fetch",
                                 "libexec/hw-orb-wifi-connect"};
struct entry {
    char path[PATH_LEN + 1], hex[65];
    unsigned char digest[32];
    uint64_t size;
    mode_t mode;
};
struct manifest {
    char version[VERSION_LEN + 1], id[ID_LEN + 1];
    uint64_t sequence, total;
    int count;
    struct entry files[MAX_FILES];
};
struct transaction {
    char old[ID_LEN + 1], next[ID_LEN + 1], previous[ID_LEN + 1];
    uint64_t sequence;
};
static char prefix[PATH_MAX], base[PATH_MAX], run_dir[PATH_MAX], keyfile[PATH_MAX],
    service_path[PATH_MAX], statefile[PATH_MAX], pidfile[PATH_MAX];
static const char *error_code = "internal", *error_text = "Update could not be completed";
static void failure(const char *c, const char *m) {
    error_code = c;
    error_text = m;
}
static int pathcat(char *out, size_t n, const char *a, const char *b) {
    size_t x = strlen(a), y = strlen(b);
    if (x + y + 2 > n)
        return -1;
    memcpy(out, a, x);
    out[x] = '/';
    memcpy(out + x + 1, b, y + 1);
    return 0;
}
static int rootpath(char *out, size_t n, const char *s) {
    int k = snprintf(out, n, "%s%s", prefix, s);
    return k > 0 && (size_t)k < n ? 0 : -1;
}
static uint64_t monotonic_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static int write_all(int fd, const void *v, size_t n) {
    const unsigned char *p = v;
    while (n) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}
static int read_all(int fd, void *v, size_t n) {
    unsigned char *p = v;
    while (n) {
        ssize_t k = read(fd, p, n);
        if (k < 0 && errno == EINTR)
            continue;
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}
static int sync_dir(const char *p) {
    int fd = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    int r = fsync(fd);
    close(fd);
    return r;
}
static int ensure_dir(const char *p) {
    if (mkdir(p, 0700) && errno != EEXIST)
        return -1;
    struct stat s;
    if (lstat(p, &s) || !S_ISDIR(s.st_mode))
        return -1;
    return 0;
}
static int safe_word(const char *s, size_t max) {
    size_t n = strlen(s);
    if (!n || n > max || !strcmp(s, ".") || !strcmp(s, ".."))
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '.' && s[i] != '_' && s[i] != '-')
            return 0;
    return 1;
}
static int number(const char *s, uint64_t *v) {
    if (!*s || (*s == '0' && s[1]))
        return -1;
    uint64_t n = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > (UINT64_MAX - (unsigned)(*s - '0')) / 10)
            return -1;
        n = n * 10 + (unsigned)(*s - '0');
    }
    *v = n;
    return 0;
}
static int load_small(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    struct stat s;
    int ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_size > 0 && (uint64_t)s.st_size < cap;
    if (!ok || read_all(fd, out, (size_t)s.st_size)) {
        close(fd);
        return -1;
    }
    close(fd);
    out[s.st_size] = 0;
    return (int)s.st_size;
}
static int atomic_file(const char *dir, const char *name, const void *data, size_t n, mode_t mode) {
    char dest[PATH_MAX], temp[PATH_MAX];
    if (pathcat(dest, sizeof(dest), dir, name))
        return -1;
    if (snprintf(temp, sizeof(temp), "%s/.%s.XXXXXX", dir, name) >= (int)sizeof(temp))
        return -1;
    int fd = mkostemp(temp, O_CLOEXEC);
    if (fd < 0)
        return -1;
    int ok = !write_all(fd, data, n) && !fchmod(fd, mode) && !fsync(fd);
    if (close(fd))
        ok = 0;
    if (!ok || rename(temp, dest)) {
        unlink(temp);
        return -1;
    }
    return sync_dir(dir);
}
static int read_link(const char *name, char *id, size_t cap) {
    char p[PATH_MAX], v[PATH_MAX];
    if (pathcat(p, sizeof(p), base, name))
        return -1;
    ssize_t n = readlink(p, v, sizeof(v) - 1);
    if (n < 0)
        return -1;
    v[n] = 0;
    if (strncmp(v, "releases/", 9) || !safe_word(v + 9, ID_LEN) || strlen(v + 9) >= cap)
        return -1;
    strcpy(id, v + 9);
    return 0;
}
static int link_id(const char *name, const char *id) {
    char p[PATH_MAX], tmp[PATH_MAX], target[ID_LEN + 16];
    if (!safe_word(id, ID_LEN) || pathcat(p, sizeof(p), base, name))
        return -1;
    if (snprintf(tmp, sizeof(tmp), "%s/.%s.XXXXXX", base, name) >= (int)sizeof(tmp))
        return -1;
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0)
        return -1;
    close(fd);
    if (unlink(tmp))
        return -1;
    snprintf(target, sizeof(target), "releases/%s", id);
    if (symlink(target, tmp))
        return -1;
    if (rename(tmp, p)) {
        unlink(tmp);
        return -1;
    }
    return sync_dir(base);
}
static int delete_marker(const char *name) {
    char p[PATH_MAX];
    if (pathcat(p, sizeof(p), base, name))
        return -1;
    if (unlink(p) && errno != ENOENT)
        return -1;
    return sync_dir(base);
}
static void status(const char *phase, int progress, const char *code, const char *msg,
                   const char *version) {
    char cur[ID_LEN + 1] = "", prev[ID_LEN + 1] = "", b[1024];
    read_link("current", cur, sizeof(cur));
    read_link("previous", prev, sizeof(prev));
    int n = snprintf(b, sizeof(b),
                     "{\"phase\":\"%s\",\"error\":\"%s\",\"message\":\"%s\",\"version\":\"%s\","
                     "\"current\":\"%s\",\"previous\":\"%s\",\"progress\":%d}\n",
                     phase, code ? code : "", msg ? msg : "", version ? version : "", cur, prev,
                     progress);
    if (n > 0 && (size_t)n < sizeof(b))
        atomic_file(run_dir, "status.json", b, (size_t)n, 0600);
}
static void checkpoint(const char *name) {
#ifdef OTA_TEST
    const char *f = getenv("OTA_TEST_FAIL_AT");
    if (f && !strcmp(f, name))
        _exit(93);
#else
    (void)name;
#endif
}
static int allowed_path(const char *p, mode_t mode) {
    size_t n = strlen(p);
    if (!n || n > PATH_LEN || p[0] == '/' || p[n - 1] == '/' || strstr(p, "//"))
        return 0;
    char b[PATH_LEN + 1];
    strcpy(b, p);
    char *save = NULL;
    int count = 0;
    for (char *s = strtok_r(b, "/", &save); s; s = strtok_r(NULL, "/", &save))
        if (!safe_word(s, 64) || s[0] == '.' || ++count > 8)
            return 0;
    for (unsigned i = 0; i < sizeof(required) / sizeof(*required); i++)
        if (!strcmp(p, required[i]))
            return mode == 0755;
    /* Optional in new releases, absent from signed factory/legacy releases. */
    if (!strcmp(p, "libexec/hw-orb-voice"))
        return mode == 0755;
    return !strncmp(p, "share/", 6) && mode == 0644;
}
static int parse_manifest(const unsigned char *raw, size_t len, struct manifest *m) {
    if (len < 80 || len > MAX_MANIFEST || raw[len - 1] != '\n' || memchr(raw, 0, len) ||
        memchr(raw, '\r', len))
        return -1;
    for (size_t i = 0; i < len; i++)
        if ((raw[i] < 32 && raw[i] != '\t' && raw[i] != '\n') || raw[i] > 126)
            return -1;
    char *copy = malloc(len + 1);
    if (!copy)
        return -1;
    memcpy(copy, raw, len);
    copy[len] = 0;
    char *cursor = copy, *line;
    int row = 0, ok = 0;
    unsigned have = 0;
    memset(m, 0, sizeof(*m));
    while ((line = strsep(&cursor, "\n")) != NULL) {
        if (!*line) {
            if (!cursor)
                break;
            goto done;
        }
        if (row == 0) {
            if (strcmp(line, "HWORB-OTA-V1"))
                goto done;
        } else if (row == 1) {
            if (strcmp(line, "board=hw-orb-rk3506g2"))
                goto done;
        } else if (row == 2) {
            if (strcmp(line, "abi=armv7-linux-gnueabihf"))
                goto done;
        } else if (row == 3) {
            if (strncmp(line, "version=", 8) || !safe_word(line + 8, VERSION_LEN))
                goto done;
            strcpy(m->version, line + 8);
        } else if (row == 4) {
            if (strncmp(line, "sequence=", 9) || number(line + 9, &m->sequence) ||
                m->sequence > MAX_SEQUENCE)
                goto done;
        } else {
            if (strncmp(line, "file\t", 5) || m->count >= MAX_FILES)
                goto done;
            char *s = line + 5, *fields[4];
            for (int j = 0; j < 4; j++) {
                fields[j] = strsep(&s, "\t");
                if (!fields[j] || !*fields[j])
                    goto done;
            }
            if (s)
                goto done;
            struct entry *e = &m->files[m->count];
            uint64_t mode;
            if (number(fields[1], &e->size) || !e->size || e->size > MAX_PACKAGE ||
                number(fields[3], &mode) || (mode != 493 && mode != 420) ||
                !allowed_path(fields[0], (mode_t)mode) || strlen(fields[2]) != 64)
                goto done;
            strcpy(e->path, fields[0]);
            e->mode = (mode_t)mode;
            strcpy(e->hex, fields[2]);
            for (int j = 0; j < 64; j++)
                if (!isdigit((unsigned char)e->hex[j]) && (e->hex[j] < 'a' || e->hex[j] > 'f'))
                    goto done;
            for (int j = 0; j < 32; j++) {
                char x[3] = {e->hex[j * 2], e->hex[j * 2 + 1], 0};
                e->digest[j] = (unsigned char)strtoul(x, NULL, 16);
            }
            if (m->count && strcmp(m->files[m->count - 1].path, e->path) >= 0)
                goto done;
            if (m->total > MAX_PACKAGE - e->size)
                goto done;
            m->total += e->size;
            for (unsigned j = 0; j < sizeof(required) / sizeof(*required); j++)
                if (!strcmp(e->path, required[j]))
                    have |= 1u << j;
            m->count++;
        }
        row++;
    }
    ok = row >= 12 && have == 127;
done:
    free(copy);
    return ok ? 0 : -1;
}
static int verify_signature(const unsigned char *raw, size_t n, const unsigned char *sig) {
    int fd = open(keyfile, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_size > 8192) {
        close(fd);
        return -1;
    }
    FILE *f = fdopen(fd, "r");
    if (!f) {
        close(fd);
        return -1;
    }
    EVP_PKEY *key = PEM_read_PUBKEY(f, NULL, NULL, NULL);
    fclose(f);
    if (!key)
        return -1;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = ctx && EVP_PKEY_base_id(key) == EVP_PKEY_ED25519 &&
             EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1 &&
             EVP_DigestVerify(ctx, sig, 64, raw, n) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    return ok ? 0 : -1;
}
static int read_highest(uint64_t *v) {
    char p[PATH_MAX], b[64];
    pathcat(p, sizeof(p), base, "highest-sequence");
    int n = load_small(p, b, sizeof(b));
    if (n < 2 || b[n - 1] != '\n')
        return -1;
    b[n - 1] = 0;
    return number(b, v) || *v > MAX_SEQUENCE ? -1 : 0;
}
static int set_highest(uint64_t value) {
    uint64_t old;
    if (read_highest(&old))
        return -1;
    if (value <= old)
        return 0;
    char b[64];
    int n = snprintf(b, sizeof(b), "%llu\n", (unsigned long long)value);
    return atomic_file(base, "highest-sequence", b, (size_t)n, 0600);
}
static int release_path(char *out, size_t n, const char *id) {
    char r[PATH_MAX];
    return !safe_word(id, ID_LEN) || pathcat(r, sizeof(r), base, "releases") ||
                   pathcat(out, n, r, id)
               ? -1
               : 0;
}
static int open_beneath(const char *dir, const char *name) {
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;
    char copy[PATH_LEN + 1];
    if (strlen(name) > PATH_LEN) {
        close(fd);
        return -1;
    }
    strcpy(copy, name);
    char *rest = copy, *part;
    while ((part = strsep(&rest, "/"))) {
        if (!safe_word(part, 64)) {
            close(fd);
            return -1;
        }
        int next = openat(fd, part, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (rest ? O_DIRECTORY : 0));
        close(fd);
        if (next < 0)
            return -1;
        fd = next;
    }
    return fd;
}
static int verify_release_files(const char *dir, const char *version, uint64_t sequence) {
    char p[PATH_MAX];
    unsigned char *raw = malloc(MAX_MANIFEST + 1);
    struct manifest *m = malloc(sizeof(*m));
    int result = -1;
    if (!raw || !m)
        goto done;
    pathcat(p, sizeof(p), dir, "bundle.manifest");
    int len = load_small(p, (char *)raw, MAX_MANIFEST + 1);
    if (len < 0)
        goto done;
    unsigned char sig[64];
    int fd = open_beneath(dir, "bundle.sig");
    struct stat s;
    if (fd < 0)
        goto done;
    int ok = !fstat(fd, &s) && S_ISREG(s.st_mode) && s.st_size == 64 && !read_all(fd, sig, 64);
    close(fd);
    if (!ok || verify_signature(raw, (size_t)len, sig) || parse_manifest(raw, (size_t)len, m) ||
        strcmp(m->version, version) || m->sequence != sequence)
        goto done;
    for (int i = 0; i < m->count; i++) {
        struct entry *e = &m->files[i];
        fd = open_beneath(dir, e->path);
        if (fd < 0)
            goto done;
        if (fstat(fd, &s) || !S_ISREG(s.st_mode) || (uint64_t)s.st_size != e->size ||
            (s.st_mode & 0777) != e->mode) {
            close(fd);
            goto done;
        }
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
        unsigned char buf[32768], digest[32];
        unsigned int dn = 0;
        uint64_t remain = e->size;
        while (ok && remain) {
            size_t z = remain > sizeof(buf) ? sizeof(buf) : (size_t)remain;
            if (read_all(fd, buf, z) || EVP_DigestUpdate(ctx, buf, z) != 1)
                ok = 0;
            remain -= z;
        }
        close(fd);
        if (!ok || EVP_DigestFinal_ex(ctx, digest, &dn) != 1 || dn != 32 ||
            CRYPTO_memcmp(e->digest, digest, 32))
            ok = 0;
        EVP_MD_CTX_free(ctx);
        if (!ok)
            goto done;
    }
    result = 0;
done:
    free(m);
    free(raw);
    return result;
}
static int release_info(const char *id, char *version, uint64_t *sequence) {
    char dir[PATH_MAX], p[PATH_MAX], b[128];
    struct stat s;
    if (release_path(dir, sizeof(dir), id) || lstat(dir, &s) || !S_ISDIR(s.st_mode))
        return -1;
    for (unsigned i = 0; i < sizeof(required) / sizeof(*required); i++) {
        pathcat(p, sizeof(p), dir, required[i]);
        if (lstat(p, &s) || !S_ISREG(s.st_mode) || (s.st_mode & 0111) != 0111 || s.st_size <= 0)
            return -1;
    }
    pathcat(p, sizeof(p), dir, "version.txt");
    int n = load_small(p, b, sizeof(b));
    if (n < 2 || b[n - 1] != '\n')
        return -1;
    b[n - 1] = 0;
    if (!safe_word(b, VERSION_LEN))
        return -1;
    char v[VERSION_LEN + 1];
    strcpy(v, b);
    if (version)
        strcpy(version, b);
    pathcat(p, sizeof(p), dir, "sequence.txt");
    n = load_small(p, b, sizeof(b));
    if (n < 2 || b[n - 1] != '\n')
        return -1;
    b[n - 1] = 0;
    uint64_t seq;
    if (number(b, &seq) || seq > MAX_SEQUENCE || verify_release_files(dir, v, seq))
        return -1;
    if (sequence)
        *sequence = seq;
    return 0;
}
static int store_pending(const struct transaction *t) {
    char b[512];
    int n = snprintf(b, sizeof(b), "P1\nold=%s\nnew=%s\nprevious=%s\nsequence=%llu\n", t->old,
                     t->next, t->previous[0] ? t->previous : "-", (unsigned long long)t->sequence);
    return atomic_file(base, "pending", b, (size_t)n, 0600);
}
static int read_pending(struct transaction *t) {
    char p[PATH_MAX], b[512];
    struct stat st;
    pathcat(p, sizeof(p), base, "pending");
    if (lstat(p, &st))
        return errno == ENOENT ? 1 : -1;
    if (!S_ISREG(st.st_mode))
        return -1;
    int n = load_small(p, b, sizeof(b));
    if (n < 0)
        return -1;
    char old[ID_LEN + 1], next[ID_LEN + 1], prev[ID_LEN + 1], seq[32];
    int consumed = 0;
    if (sscanf(b, "P1\nold=%96[^\n]\nnew=%96[^\n]\nprevious=%96[^\n]\nsequence=%31[^\n]\n%n", old,
               next, prev, seq, &consumed) != 4 ||
        consumed != n || !safe_word(old, ID_LEN) || !safe_word(next, ID_LEN) ||
        (!safe_word(prev, ID_LEN) && strcmp(prev, "-")) || number(seq, &t->sequence) ||
        t->sequence > MAX_SEQUENCE)
        return -1;
    strcpy(t->old, old);
    strcpy(t->next, next);
    strcpy(t->previous, strcmp(prev, "-") ? prev : "");
    return 0;
}
static int same_executable(pid_t pid, const char *id) {
    char exe[64], dir[PATH_MAX], expected[PATH_MAX];
    struct stat a, b;
    if (pid <= 1 || release_path(dir, sizeof(dir), id) ||
        pathcat(expected, sizeof(expected), dir, "bin/hw-orb-desktop"))
        return 0;
    snprintf(exe, sizeof(exe), "/proc/%ld/exe", (long)pid);
    return !stat(exe, &a) && !stat(expected, &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
static pid_t desktop_pid(void) {
    char b[64];
    int n = load_small(pidfile, b, sizeof(b));
    if (n < 1)
        return 0;
    while (n && isspace((unsigned char)b[n - 1]))
        b[--n] = 0;
    uint64_t v;
    return number(b, &v) || v > INT_MAX || v <= 1 ? 0 : (pid_t)v;
}
static int run_service(const char *action) {
#ifdef OTA_TEST
    if (!strcmp(action, "stop")) {
        pid_t p = desktop_pid();
        char id[ID_LEN + 1];
        if (p && !read_link("current", id, sizeof(id)) && same_executable(p, id))
            kill(p, SIGTERM);
        unlink(pidfile);
        return 0;
    }
    char id[ID_LEN + 1], dir[PATH_MAX], exe[PATH_MAX];
    if (read_link("current", id, sizeof(id)) || release_path(dir, sizeof(dir), id) ||
        pathcat(exe, sizeof(exe), dir, "bin/hw-orb-desktop"))
        return -1;
    pid_t p = fork();
    if (p < 0)
        return -1;
    if (!p) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
        }
        execl(exe, exe, (char *)NULL);
        _exit(127);
    }
    char b[64];
    int n = snprintf(b, sizeof(b), "%ld\n", (long)p);
    int fd = open(pidfile, O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    int r = write_all(fd, b, (size_t)n);
    close(fd);
    return r;
#else
    pid_t child = fork();
    if (child < 0)
        return -1;
    if (!child) {
        execl(service_path, service_path, action, (char *)NULL);
        _exit(127);
    }
    int result;
    while (waitpid(child, &result, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(result) && WEXITSTATUS(result) == 0 ? 0 : -1;
#endif
}
static int stop_desktop(const char *id, int force) {
    pid_t pid = desktop_pid();
    if (pid && !same_executable(pid, id)) {
        char exe[64];
        struct stat s;
        snprintf(exe, sizeof(exe), "/proc/%ld/exe", (long)pid);
        if (stat(exe, &s) && errno == ENOENT)
            pid = 0;
        else {
            failure("pid_mismatch", "Desktop process does not match current release");
            return -1;
        }
    }
    int result = run_service("stop");
    if (!pid)
        return result;
    for (int i = 0; i < 50; i++) {
        if (!same_executable(pid, id)) {
            waitpid(pid, NULL, WNOHANG);
            return 0;
        }
        usleep(100000);
    }
    if (force && same_executable(pid, id)) {
        kill(pid, SIGKILL);
        for (int i = 0; i < 20; i++) {
            if (!same_executable(pid, id)) {
                waitpid(pid, NULL, WNOHANG);
                return 0;
            }
            usleep(100000);
        }
    }
    failure("stop_failed", "Desktop did not stop; active version was retained");
    return -1;
}
static int json_uint(const char *b, const char *key, uint64_t *out) {
    char field[80];
    snprintf(field, sizeof(field), "\"%s\":", key);
    const char *p = strstr(b, field);
    if (!p)
        return -1;
    p += strlen(field);
    while (*p == ' ')
        p++;
    if (!isdigit((unsigned char)*p))
        return -1;
    char n[32];
    size_t z = 0;
    while (isdigit((unsigned char)*p)) {
        if (z >= sizeof(n) - 1)
            return -1;
        n[z++] = *p++;
    }
    n[z] = 0;
    if (*p != ',' && *p != '}' && *p != ' ' && *p != '\n')
        return -1;
    return number(n, out);
}
static int healthy(const char *id, uint64_t started) {
    uint64_t last = 0;
    pid_t lastpid = 0;
    int advances = 0;
    uint64_t until = monotonic_ms() + 30000;
#ifdef OTA_TEST
    until = monotonic_ms() + 5000;
#endif
    while (monotonic_ms() < until) {
        pid_t pid = desktop_pid();
        char b[4096];
        uint64_t statepid, hb, frames;
        if (pid && same_executable(pid, id) && load_small(statefile, b, sizeof(b)) > 0 &&
            !json_uint(b, "pid", &statepid) && !json_uint(b, "heartbeat_ms", &hb) &&
            !json_uint(b, "frames", &frames) && statepid == (uint64_t)pid && frames &&
            hb >= started && hb <= monotonic_ms() + 1000) {
            if (lastpid != pid) {
                lastpid = pid;
                last = hb;
                advances = 0;
            } else if (hb > last) {
                last = hb;
                advances++;
                if (advances >= 3)
                    return 0;
            }
        } else {
            lastpid = 0;
            last = 0;
            advances = 0;
        }
#ifdef OTA_TEST
        usleep(100000);
#else
        sleep(1);
#endif
    }
    failure("health_failed", "New application did not become healthy");
    return -1;
}
static int restore_transaction(const struct transaction *t, int start) {
    char version[VERSION_LEN + 1];
    if (release_info(t->old, version, NULL)) {
        failure("rollback_missing", "Known good release is missing or invalid");
        return -1;
    }
    char current[ID_LEN + 1];
    if (start) {
        if (read_link("current", current, sizeof(current)) || stop_desktop(current, 1))
            return -1;
    }
    if (link_id("current", t->old) ||
        (t->previous[0] ? link_id("previous", t->previous) : delete_marker("previous"))) {
        failure("recovery_io", "Could not durably restore known good release");
        return -1;
    }
    if (start) {
        unlink(statefile);
        uint64_t began = monotonic_ms();
        if (run_service("start") || healthy(t->old, began)) {
            failure("rollback_health_failed",
                    "Old release restored but health confirmation failed");
            return -1;
        }
    }
    if (delete_marker("pending")) {
        failure("recovery_io", "Recovery marker could not be cleared");
        return -1;
    }
    status("rolled_back", 100, "", "Previous application restored", version);
    return 0;
}
static int activate(const char *id, uint64_t sequence, const char *version) {
    struct transaction t = {.sequence = sequence};
    if (read_link("current", t.old, sizeof(t.old)) || release_info(t.old, NULL, NULL)) {
        failure("current_invalid", "Active release metadata is invalid");
        return -1;
    }
    if (!strcmp(t.old, id)) {
        failure("already_current", "This release is already active");
        return -1;
    }
    strcpy(t.next, id);
    if (read_link("previous", t.previous, sizeof(t.previous))) {
        char p[PATH_MAX];
        struct stat s;
        pathcat(p, sizeof(p), base, "previous");
        if (!lstat(p, &s) || errno != ENOENT) {
            failure("previous_invalid", "Rollback pointer is invalid");
            return -1;
        }
        t.previous[0] = 0;
    }
    if (t.previous[0] && release_info(t.previous, NULL, NULL)) {
        failure("previous_invalid", "Rollback release is invalid");
        return -1;
    }
    if (store_pending(&t)) {
        failure("pending_io", "Could not persist recovery transaction");
        return -1;
    }
    checkpoint("pending");
    status("switching", 80, "", "Stopping current application", version);
    if (stop_desktop(t.old, 0)) {
        if (!restore_transaction(&t, 1))
            failure("stop_rollback", "Application stop failed; old release restarted");
        return -1;
    }
    checkpoint("stopped");
    if (link_id("current", id)) {
        failure("switch_io", "Could not switch application pointer");
        restore_transaction(&t, 1);
        return -1;
    }
    checkpoint("switched");
    unlink(statefile);
    uint64_t began = monotonic_ms();
    int launched = run_service("start");
    checkpoint("started");
    status("checking", 90, "", "Checking new application health", version);
    if (launched || healthy(id, began)) {
        int recovered = restore_transaction(&t, 1);
        if (!recovered) {
            failure("health_rollback", "New release failed health checks; old release restored");
            status("rolled_back", 100, error_code, error_text, NULL);
        }
        return -1;
    }
    if (link_id("previous", t.old)) {
        failure("commit_io", "Could not persist rollback pointer");
        restore_transaction(&t, 1);
        return -1;
    }
    checkpoint("previous");
    if (set_highest(sequence)) {
        failure("commit_io", "Could not persist accepted sequence");
        restore_transaction(&t, 1);
        return -1;
    }
    checkpoint("highest");
    if (delete_marker("pending")) {
        failure("commit_io", "Could not confirm release transaction");
        restore_transaction(&t, 1);
        return -1;
    }
    checkpoint("confirmed");
    status("success", 100, "", "Application update confirmed", version);
    return 0;
}
static int make_parents(const char *stage, const char *relative) {
    char p[PATH_MAX];
    if (pathcat(p, sizeof(p), stage, relative))
        return -1;
    for (char *s = p + strlen(stage) + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            if (ensure_dir(p))
                return -1;
            *s = '/';
        }
    return 0;
}
static int sync_tree_dirs(const char *dir) {
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    struct dirent *e;
    int ok = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char p[PATH_MAX];
        struct stat s;
        if (pathcat(p, sizeof(p), dir, e->d_name) || lstat(p, &s)) {
            ok = -1;
            break;
        }
        if (S_ISDIR(s.st_mode) && sync_tree_dirs(p)) {
            ok = -1;
            break;
        }
    }
    closedir(d);
    return ok ? ok : sync_dir(dir);
}
static int remove_stage(const char *dir) {
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    struct dirent *e;
    int r = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char p[PATH_MAX];
        struct stat s;
        if (pathcat(p, sizeof(p), dir, e->d_name) || lstat(p, &s)) {
            r = -1;
            break;
        }
        if (S_ISDIR(s.st_mode)) {
            if (remove_stage(p))
                r = -1;
        } else if (unlink(p))
            r = -1;
    }
    closedir(d);
    if (rmdir(dir))
        r = -1;
    return r;
}
static int app_elf_ok(const char *dir) {
    char p[PATH_MAX];
    unsigned char h[52];
    pathcat(p, sizeof(p), dir, "bin/hw-orb-desktop");
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    int ok = !read_all(fd, h, sizeof(h));
    close(fd);
    if (!ok || memcmp(h, "\177ELF", 4) || h[5] != 1)
        return 0;
#ifdef OTA_TEST
    return (h[4] == 2 && h[18] == 62 && h[19] == 0) || (h[4] == 1 && h[18] == 40 && h[19] == 0);
#else
    return h[4] == 1 && h[18] == 40 && h[19] == 0;
#endif
}
static int install(const char *package) {
    char stage[PATH_MAX] = "", releases[PATH_MAX], dest[PATH_MAX];
    int fd = -1, result = -1;
    struct manifest *m = calloc(1, sizeof(*m));
    unsigned char *raw = NULL;
    unsigned char header[76];
    if (!m) {
        failure("memory", "Insufficient memory");
        goto done;
    }
    status("verifying", 2, "", "Verifying signed package", NULL);
    fd = open(package, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 76 ||
        (uint64_t)st.st_size > MAX_PACKAGE || read_all(fd, header, 76)) {
        failure("package_format", "Invalid or incomplete package");
        goto done;
    }
    uint32_t n = (uint32_t)header[8] | ((uint32_t)header[9] << 8) | ((uint32_t)header[10] << 16) |
                 ((uint32_t)header[11] << 24);
    if (memcmp(header, "HWORBOTA", 8) || !n || n > MAX_MANIFEST) {
        failure("package_format", "Unknown package header");
        goto done;
    }
    raw = malloc(n);
    if (!raw || read_all(fd, raw, n)) {
        failure("package_format", "Incomplete signed manifest");
        goto done;
    }
    if (verify_signature(raw, n, header + 12)) {
        failure("signature", "Signature verification failed");
        goto done;
    }
    if (parse_manifest(raw, n, m) || m->total + 76 + n != (uint64_t)st.st_size) {
        failure("manifest", "Package manifest or payload length is invalid");
        goto done;
    }
    uint64_t high;
    if (read_highest(&high)) {
        failure("sequence_state", "Accepted sequence metadata is invalid");
        goto done;
    }
    if (m->sequence <= high) {
        failure("replay", "Package sequence is not newer than the accepted release");
        goto done;
    }
    unsigned char digest[32];
    unsigned int dlen = 0;
    if (EVP_Digest(raw, n, digest, &dlen, EVP_sha256(), NULL) != 1 || dlen != 32) {
        failure("crypto", "Manifest digest failed");
        goto done;
    }
    char tag[17];
    for (int i = 0; i < 8; i++)
        snprintf(tag + i * 2, 3, "%02x", digest[i]);
    snprintf(m->id, sizeof(m->id), "r%llu-%s", (unsigned long long)m->sequence, tag);
    pathcat(releases, sizeof(releases), base, "releases");
    if (ensure_dir(releases) || release_path(dest, sizeof(dest), m->id)) {
        failure("storage", "Release directory unavailable");
        goto done;
    }
    if (!lstat(dest, &st) || errno != ENOENT) {
        failure("release_exists", "Release directory already exists; use a newer sequence");
        goto done;
    }
    struct statvfs space;
    int space_error = statvfs(base, &space);
#ifdef OTA_TEST
    if (getenv("OTA_TEST_LOW_SPACE"))
        space.f_bavail = 0;
#endif
    if (space_error || !space.f_frsize ||
        space.f_bavail < ((m->total + 8 * 1024 * 1024 + space.f_frsize - 1) / space.f_frsize)) {
        failure("no_space", "Insufficient storage; existing releases retained");
        goto done;
    }
    if (snprintf(stage, sizeof(stage), "%s/.stage-XXXXXX", releases) >= (int)sizeof(stage) ||
        !mkdtemp(stage)) {
        stage[0] = 0;
        failure("staging", "Could not create an isolated staging directory");
        goto done;
    }
    uint64_t copied = 0;
    unsigned char buffer[32768];
    for (int i = 0; i < m->count; i++) {
        struct entry *e = &m->files[i];
        char p[PATH_MAX];
        if (make_parents(stage, e->path) || pathcat(p, sizeof(p), stage, e->path)) {
            failure("staging", "Could not create bundle directory");
            goto done;
        }
        int out = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        if (out < 0 || !ctx || EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) != 1) {
            if (out >= 0)
                close(out);
            EVP_MD_CTX_free(ctx);
            failure("staging", "Could not create staged file");
            goto done;
        }
        uint64_t remain = e->size;
        int ok = 1;
        while (remain) {
            size_t amount = remain > sizeof(buffer) ? sizeof(buffer) : (size_t)remain;
            if (read_all(fd, buffer, amount) || write_all(out, buffer, amount) ||
                EVP_DigestUpdate(ctx, buffer, amount) != 1) {
                ok = 0;
                break;
            }
            remain -= amount;
            copied += amount;
        }
        if (!ok || EVP_DigestFinal_ex(ctx, digest, &dlen) != 1 || dlen != 32 ||
            CRYPTO_memcmp(digest, e->digest, 32) || fchmod(out, e->mode) || fsync(out))
            ok = 0;
        EVP_MD_CTX_free(ctx);
        if (close(out))
            ok = 0;
        if (!ok) {
            failure("payload_hash", "Payload is truncated, damaged or cannot be written");
            goto done;
        }
        status("staging", 5 + (int)(copied * 65 / m->total), "",
               "Writing verified application files", m->version);
    }
    unsigned char tail;
    if (read(fd, &tail, 1) != 0) {
        failure("package_format", "Unexpected trailing payload");
        goto done;
    }
    if (!app_elf_ok(stage)) {
        failure("architecture", "Application executable has the wrong architecture");
        goto done;
    }
    char b[96];
    int len = snprintf(b, sizeof(b), "%s\n", m->version);
    if (atomic_file(stage, "version.txt", b, (size_t)len, 0644)) {
        failure("staging", "Could not persist version metadata");
        goto done;
    }
    len = snprintf(b, sizeof(b), "%llu\n", (unsigned long long)m->sequence);
    if (atomic_file(stage, "sequence.txt", b, (size_t)len, 0644) ||
        atomic_file(stage, "bundle.manifest", raw, n, 0644) ||
        atomic_file(stage, "bundle.sig", header + 12, 64, 0644) || sync_tree_dirs(stage) ||
        rename(stage, dest) || sync_dir(releases)) {
        failure("staging", "Could not make staged release durable");
        goto done;
    }
    stage[0] = 0;
    checkpoint("staged");
    result = activate(m->id, m->sequence, m->version);
done:
    if (fd >= 0)
        close(fd);
    if (stage[0])
        remove_stage(stage);
    if (result)
        status((!strcmp(error_code, "health_rollback") || !strcmp(error_code, "stop_rollback"))
                   ? "rolled_back"
                   : "failed",
               0, error_code, error_text, m ? m->version : NULL);
    free(raw);
    free(m);
    return result;
}
static int recover(int repair) {
    struct transaction t;
    int r = read_pending(&t);
    if (r == 1)
        return 0;
    if (r) {
        failure("pending_invalid", "Recovery transaction is invalid; no pointer changed");
        return -1;
    }
    if (release_info(t.old, NULL, NULL)) {
        failure("rollback_missing", "Recovery release is unavailable");
        return -1;
    }
    return restore_transaction(&t, repair);
}
static int rollback(void) {
    char id[ID_LEN + 1], v[VERSION_LEN + 1];
    uint64_t seq;
    if (read_link("previous", id, sizeof(id)) || release_info(id, v, &seq)) {
        failure("no_previous", "No verified previous release is available");
        return -1;
    }
    return activate(id, seq, v);
}
int main(int argc, char **argv) {
    umask(077);
    signal(SIGPIPE, SIG_IGN);
#ifdef OTA_TEST
    const char *test = getenv("OTA_TEST_ROOT");
    if (!test || test[0] != '/' || strlen(test) >= sizeof(prefix) - 64) {
        fputs("OTA_TEST_ROOT required\n", stderr);
        return 2;
    }
    strcpy(prefix, test);
#endif
    rootpath(base, sizeof(base), "/var/lib/hw-orb-ota");
    rootpath(run_dir, sizeof(run_dir), "/run/hw-orb-ota");
    rootpath(keyfile, sizeof(keyfile), "/etc/hw-orb-ota/public.pem");
    rootpath(service_path, sizeof(service_path), "/etc/init.d/S99display");
    rootpath(statefile, sizeof(statefile), "/run/hw-orb-desktop/state.json");
    rootpath(pidfile, sizeof(pidfile), "/run/hw-orb-desktop/desktop.pid");
    if (argc < 2 || argc > 3 ||
        (strcmp(argv[1], "install") && strcmp(argv[1], "recover") && strcmp(argv[1], "repair") &&
         strcmp(argv[1], "rollback"))) {
        fputs("Usage: hw-orb-ota install PACKAGE | recover | repair | rollback\n", stderr);
        return 2;
    }
    if ((!strcmp(argv[1], "install") && argc != 3) || (strcmp(argv[1], "install") && argc != 2))
        return 2;
    if (ensure_dir(base) || ensure_dir(run_dir)) {
        fputs("OTA directories unavailable\n", stderr);
        return 1;
    }
    char lockpath[PATH_MAX];
    pathcat(lockpath, sizeof(lockpath), run_dir, "install.lock");
    int lock = open(lockpath, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
        if (lock >= 0)
            close(lock);
        fputs("Another update is in progress\n", stderr);
        return 3;
    }
    int result;
    if (!strcmp(argv[1], "recover") || !strcmp(argv[1], "repair"))
        result = recover(!strcmp(argv[1], "repair"));
    else {
        struct transaction t;
        if (read_pending(&t) != 1) {
            failure("pending_recovery",
                    "An interrupted update needs recovery before another operation");
            result = -1;
        } else
            result = !strcmp(argv[1], "install") ? install(argv[2]) : rollback();
    }
    if (result) {
        if (strcmp(argv[1], "install"))
            status("failed", 0, error_code, error_text, NULL);
        fprintf(stderr, "%s: %s\n", error_code, error_text);
    }
    close(lock);
    return result ? 1 : 0;
}
