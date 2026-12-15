/* SPDX-License-Identifier: MIT
 * Bounded, on-demand voice assistant. Credentials never enter argv, status,
 * package resources, or logs. /run status is volatile; recordings/history are
 * anonymous RAM, erased when the app closes. Manual capture prevents echo.
 */
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <curl/curl.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../lvgl-desktop/quote-json.h"
#pragma GCC diagnostic pop

#define USER_MAX 2048
#define ANSWER_MAX 4096
#define INPUT_SAMPLES (24000u * 30u)
#define OUTPUT_SAMPLES (24000u * 45u)
#define MESSAGE_MAX (512u * 1024u)
#define HISTORY 4
struct shared {
    unsigned id;
    volatile sig_atomic_t stop;
    char phase[24], user[USER_MAX + 1], answer[ANSWER_MAX + 1], error[257];
    int level;
    unsigned recording_ms;
    size_t input_n, output_n;
    unsigned hist_n;
    char hu[HISTORY][USER_MAX + 1], ha[HISTORY][ANSWER_MAX + 1];
    int16_t input[INPUT_SAMPLES], output[OUTPUT_SAMPLES];
};
static struct shared *s;
static char run_dir[320] = "/run/hw-orb-voice", key_file[320] = "/etc/hw-orb-voice/api-key",
            model_file[320] = "/etc/hw-orb-voice/model";
static volatile sig_atomic_t running = 1;
static pid_t job;
static pid_t owner_pid;
static unsigned long long owner_start;
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void term(int sig) {
    (void)sig;
    running = 0;
}
static unsigned long long process_start(pid_t pid) {
    char name[64], b[2048];
    snprintf(name, sizeof name, "/proc/%ld/stat", (long)pid);
    int fd = open(name, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return 0;
    b[n] = 0;
    char *p = strrchr(b, ')');
    if (!p || p[1] != ' ')
        return 0;
    p += 2;
    for (int field = 3; field < 22; field++) {
        p = strchr(p, ' ');
        if (!p)
            return 0;
        p++;
    }
    char *end;
    unsigned long long value = strtoull(p, &end, 10);
    return end != p ? value : 0;
}
static int bind_owner(const char *argument) {
    char *end;
    long value = strtol(argument, &end, 10);
    if (value <= 1 || value > INT32_MAX || *end)
        return 0;
    unsigned long long start = process_start((pid_t)value);
    if (!start)
        return 0;
    owner_pid = (pid_t)value;
    owner_start = start;
    return 1;
}
static void child_term(int sig) {
    (void)sig;
    _exit(125);
}
static void phase(const char *v) {
    snprintf(s->phase, sizeof s->phase, "%s", v);
    s->level = 0;
}
static void fail(const char *v) {
    snprintf(s->error, sizeof s->error, "%s", v);
    phase("error");
}
static int path(char *out, size_t cap, const char *leaf) {
    int n = snprintf(out, cap, "%s/%s", run_dir, leaf);
    return n > 0 && (size_t)n < cap;
}
static int utf8(const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned c = p[i++], k = 0, min = 0;
        if (!c || c == 127 || (c < 32 && c != '\n' && c != '\t'))
            return 0;
        if (c < 128)
            continue;
        if (c >= 0xc2 && c <= 0xdf) {
            k = 1;
            min = 0x80;
            c &= 31;
        } else if (c >= 0xe0 && c <= 0xef) {
            k = 2;
            min = 0x800;
            c &= 15;
        } else if (c >= 0xf0 && c <= 0xf4) {
            k = 3;
            min = 0x10000;
            c &= 7;
        } else
            return 0;
        if (k > n - i)
            return 0;
        while (k--) {
            unsigned b = p[i++];
            if ((b & 192) != 128)
                return 0;
            c = (c << 6) | (b & 63);
        }
        if (c < min || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
            return 0;
    }
    return 1;
}
static size_t escaped(char *o, size_t cap, const char *v) {
    size_t u = 0;
    for (size_t i = 0; v[i]; i++) {
        unsigned char c = v[i];
        const char *e = c == '"'    ? "\\\""
                        : c == '\\' ? "\\\\"
                        : c == '\n' ? "\\n"
                        : c == '\r' ? "\\r"
                        : c == '\t' ? "\\t"
                                    : NULL;
        if (e) {
            if (u + 2 >= cap)
                return 0;
            o[u++] = e[0];
            o[u++] = e[1];
        } else if (c >= 32) {
            if (u + 1 >= cap)
                return 0;
            o[u++] = c;
        }
    }
    if (u >= cap)
        return 0;
    o[u] = 0;
    return u;
}
static void publish(void) {
    char temporary[360], final[360], u[USER_MAX * 2 + 1], a[ANSWER_MAX * 2 + 1], e[600], b[18000];
    escaped(u, sizeof u, s->user);
    escaped(a, sizeof a, s->answer);
    escaped(e, sizeof e, s->error);
    int n = snprintf(b, sizeof b,
                     "{\"phase\":\"%s\",\"id\":%u,\"user\":\"%s\",\"assistant\":\"%s\",\"error\":"
                     "\"%s\",\"level\":%d,\"recording_ms\":%u,\"history_turns\":%u,\"audio_"
                     "samples\":%zu,\"pid\":%ld}\n",
                     s->phase, s->id, u, a, e, s->level, s->recording_ms, s->hist_n, s->output_n,
                     (long)getpid());
    if (n < 0 || (size_t)n >= sizeof b || !path(temporary, sizeof temporary, "status.new") ||
        !path(final, sizeof final, "status.json"))
        return;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return;
    int ok = write(fd, b, n) == n;
    close(fd);
    if (ok)
        rename(temporary, final);
    else
        unlink(temporary);
}
static void clear_ram(void) {
    unsigned id = s->id + 1;
    OPENSSL_cleanse(s, sizeof *s);
    s->id = id;
    phase("idle");
}
static void forget_audio(void) {
    OPENSSL_cleanse(s->input, s->input_n * sizeof(int16_t));
    s->input_n = 0;
}
static void remember(void) {
    if (!s->user[0] || !s->answer[0])
        return;
    if (s->hist_n == HISTORY) {
        memmove(s->hu, s->hu + 1, sizeof s->hu - sizeof s->hu[0]);
        memmove(s->ha, s->ha + 1, sizeof s->ha - sizeof s->ha[0]);
        s->hist_n--;
    }
    snprintf(s->hu[s->hist_n], sizeof s->hu[0], "%s", s->user);
    snprintf(s->ha[s->hist_n], sizeof s->ha[0], "%s", s->answer);
    s->hist_n++;
}
static int playback(void) {
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, "hw:0,0", SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
    if (rc < 0) {
        fail("speaker_open");
        return 0;
    }
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, 48000, 0,
                            100000);
    if (rc < 0) {
        snd_pcm_close(pcm);
        fail("speaker_format");
        return 0;
    }
    phase("speaking");
    int16_t stereo[512 * 4];
    size_t pos = 0;
    uint64_t until = now_ms() + 5000 + s->output_n * 1000 / 24000;
    while (pos < s->output_n && now_ms() < until) {
        size_t n = s->output_n - pos;
        if (n > 512)
            n = 512;
        for (size_t i = 0; i < n; i++) {
            int v = s->output[pos + i] / 3;
            stereo[i * 4] = stereo[i * 4 + 1] = stereo[i * 4 + 2] = stereo[i * 4 + 3] = (int16_t)v;
        }
        size_t written = 0;
        while (written < n * 2 && now_ms() < until) {
            snd_pcm_sframes_t k = snd_pcm_writei(pcm, stereo + written * 2, n * 2 - written);
            if (k == -EAGAIN) {
                snd_pcm_wait(pcm, 100);
                continue;
            }
            if (k < 0) {
                if (snd_pcm_recover(pcm, k, 1) < 0) {
                    snd_pcm_drop(pcm);
                    snd_pcm_close(pcm);
                    fail("speaker_write");
                    return 0;
                }
                continue;
            }
            written += (size_t)k;
        }
        pos += n;
    }
    /* Some board PCM drivers finish the drain asynchronously and transition
     * to SETUP while the previous call still returned EAGAIN. Treat that as
     * completion instead of starting another drain and waiting until timeout. */
    int drained = 0;
    while (now_ms() < until) {
        snd_pcm_state_t state = snd_pcm_state(pcm);
        if (state == SND_PCM_STATE_SETUP) {
            drained = 1;
            break;
        }
        rc = snd_pcm_drain(pcm);
        if (!rc || snd_pcm_state(pcm) == SND_PCM_STATE_SETUP) {
            drained = 1;
            break;
        }
        if (rc != -EAGAIN)
            break;
        snd_pcm_wait(pcm, 50);
    }
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
    OPENSSL_cleanse(stereo, sizeof stereo);
    if (!drained || pos < s->output_n) {
        fail("speaker_timeout");
        return 0;
    }
    phase("done");
    return 1;
}
static void capture(void) {
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, "hw:0,1", SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (rc < 0) {
        fail("mic_open");
        return;
    }
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S32_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, 16000, 0,
                            128000);
    if (rc < 0) {
        snd_pcm_close(pcm);
        fail("mic_format");
        return;
    }
    if (snd_pcm_start(pcm) < 0) {
        snd_pcm_close(pcm);
        fail("mic_start");
        return;
    }
    phase("recording");
    s->input_n = 0;
    s->recording_ms = 0;
    int32_t b[320 * 2];
    uint64_t begin = now_ms();
    double sum = 0;
    uint64_t samples = 0;
    int any = 0;
    while (!s->stop && now_ms() - begin < 30000 && s->input_n + 480 <= INPUT_SAMPLES) {
        snd_pcm_sframes_t n = snd_pcm_readi(pcm, b, 320);
        if (n == -EAGAIN) {
            snd_pcm_wait(pcm, 80);
            continue;
        }
        if (n < 0) {
            if (snd_pcm_recover(pcm, n, 1) < 0) {
                fail("mic_read");
                break;
            }
            if (snd_pcm_state(pcm) == SND_PCM_STATE_PREPARED)
                snd_pcm_start(pcm);
            continue;
        }
        if (!n)
            continue;
        double e[2] = {0, 0};
        for (int i = 0; i < n; i++) {
            double x = (double)b[i * 2] / 2147483648.0, y = (double)b[i * 2 + 1] / 2147483648.0;
            e[0] += x * x;
            e[1] += y * y;
            any |= b[i * 2] != 0 || b[i * 2 + 1] != 0;
        }
        int ch = e[1] > e[0] ? 1 : 0;
        double energy = e[ch];
        sum += energy;
        samples += (unsigned)n;
        double rms = sqrt(energy / n);
        int level = (int)(rms * 400);
        s->level = level > 100 ? 100 : level;
        /* 16->24k interpolation; exact 3:2 mapping for even chunks, bounded. */
        for (int i = 0; i + 1 < n; i += 2) {
            int32_t x = b[i * 2 + ch] >> 16, y = b[(i + 1) * 2 + ch] >> 16,
                    z = i + 2 < n ? b[(i + 2) * 2 + ch] >> 16 : y;
            if (s->input_n + 3 > INPUT_SAMPLES)
                break;
            s->input[s->input_n++] = (int16_t)x;
            s->input[s->input_n++] = (int16_t)((x + 2 * y) / 3);
            s->input[s->input_n++] = (int16_t)((2 * y + z) / 3);
        }
        s->recording_ms = (unsigned)(now_ms() - begin);
    }
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
    OPENSSL_cleanse(b, sizeof b);
    if (!strcmp(s->phase, "error")) {
        forget_audio();
        return;
    }
    if (!any) {
        forget_audio();
        fail("mic_zero");
        return;
    }
    if (s->input_n < 2400 || samples == 0 || sqrt(sum / samples) < 0.0004) {
        forget_audio();
        fail("mic_quiet");
        return;
    }
    phase("captured");
}

struct ws {
    CURL *curl;
    curl_socket_t socket;
    uint64_t deadline;
};
#ifdef VOICE_TEST
static int mock_socket = -1;
#endif
static int waitio(struct ws *w, short events) {
    int ms = (int)(w->deadline - now_ms());
    if (ms <= 0)
        return 0;
    if (ms > 200)
        ms = 200;
    struct pollfd p = {w->socket, events, 0};
    int r = poll(&p, 1, ms);
    return r >= 0 && !(p.revents & (POLLERR | POLLHUP | POLLNVAL));
}
static int transfer(struct ws *w, void *data, size_t n, int send) {
#ifdef VOICE_TEST
    if (mock_socket >= 0) {
        size_t used = 0;
        while (used < n) {
            ssize_t k = send ? write(mock_socket, (char *)data + used, n - used)
                             : read(mock_socket, (char *)data + used, n - used);
            if (k < 0 && errno == EINTR)
                continue;
            if (k <= 0)
                return 0;
            used += (size_t)k;
        }
        return 1;
    }
#endif
    size_t done = 0;
    while (done < n && now_ms() < w->deadline) {
        size_t k = 0;
        CURLcode rc = send ? curl_easy_send(w->curl, (char *)data + done, n - done, &k)
                           : curl_easy_recv(w->curl, (char *)data + done, n - done, &k);
        if (rc == CURLE_AGAIN) {
            if (!waitio(w, send ? POLLOUT : POLLIN))
                return 0;
            continue;
        }
        if (rc != CURLE_OK || !k)
            return 0;
        done += k;
    }
    return done == n;
}
static int sendframe(struct ws *w, unsigned opcode, const void *data, size_t n) {
    if (n > MESSAGE_MAX)
        return 0;
    unsigned char h[14], mask[4];
    if (RAND_bytes(mask, 4) != 1)
        return 0;
    size_t z = 0;
    h[z++] = 0x80 | opcode;
    if (n < 126)
        h[z++] = 0x80 | n;
    else if (n <= 65535) {
        h[z++] = 0xfe;
        h[z++] = n >> 8;
        h[z++] = n;
    } else {
        h[z++] = 0xff;
        for (int i = 7; i >= 0; i--)
            h[z++] = (uint64_t)n >> (i * 8);
    }
    memcpy(h + z, mask, 4);
    z += 4;
    unsigned char *b = malloc(n ? n : 1);
    if (!b)
        return 0;
    for (size_t i = 0; i < n; i++)
        b[i] = ((const unsigned char *)data)[i] ^ mask[i % 4];
    int ok = transfer(w, h, z, 1) && (!n || transfer(w, b, n, 1));
    OPENSSL_cleanse(b, n);
    free(b);
    return ok;
}
static int sendjson(struct ws *w, const char *json) { return sendframe(w, 1, json, strlen(json)); }
static int recvmsg_ws(struct ws *w, char *out, size_t cap) {
    size_t used = 0;
    int fragmented = 0;
    for (;;) {
        unsigned char h[10];
        if (!transfer(w, h, 2, 0))
            return -1;
        unsigned op = h[0] & 15, fin = h[0] >> 7;
        uint64_t n = h[1] & 127;
        if ((h[0] & 0x70) || (h[1] & 0x80))
            return -1;
        if (n == 126) {
            if (!transfer(w, h + 2, 2, 0))
                return -1;
            n = ((uint64_t)h[2] << 8) | h[3];
            if (n < 126)
                return -1;
        } else if (n == 127) {
            if (!transfer(w, h + 2, 8, 0) || (h[2] & 128))
                return -1;
            n = 0;
            for (int i = 2; i < 10; i++)
                n = (n << 8) | h[i];
            if (n <= 65535)
                return -1;
        }
        if (op >= 8) {
            if (!fin || n > 125)
                return -1;
            unsigned char control[125];
            if (n && !transfer(w, control, n, 0))
                return -1;
            if (op == 8)
                return -1;
            if (op == 9) {
                if (!sendframe(w, 10, control, n))
                    return -1;
            } else if (op != 10)
                return -1;
            continue;
        }
        if (op != 0 && op != 1)
            return -1;
        if ((!fragmented && op != 1) || (fragmented && op != 0))
            return -1;
        if (n >= cap - used || n > MESSAGE_MAX)
            return -1;
        if (n && !transfer(w, out + used, n, 0))
            return -1;
        used += (size_t)n;
        fragmented = !fin;
        if (fin) {
            out[used] = 0;
            return (int)used;
        }
    }
}
static int read_secret(char *out, size_t cap) {
    int fd = open(key_file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (st.st_mode & 077) || st.st_uid != geteuid() ||
        st.st_size < 20 || st.st_size > 512) {
        close(fd);
        return 0;
    }
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    if (n < 20 || (size_t)n >= cap)
        return 0;
    while (n && strchr("\r\n", out[n - 1]))
        n--;
    out[n] = 0;
    if (strncmp(out, "sk-", 3))
        return 0;
    for (ssize_t i = 0; i < n; i++)
        if (!(isalnum((unsigned char)out[i]) || out[i] == '-' || out[i] == '_'))
            return 0;
    return 1;
}
static void model_name(char *out, size_t cap) {
    out[0] = 0;
    int fd = open(model_file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return;
    char b[100];
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0)
        return;
    while (n && strchr("\r\n", b[n - 1]))
        n--;
    b[n] = 0;
    if (!n || (size_t)n >= cap)
        return;
    for (ssize_t i = 0; i < n; i++)
        if (!(isalnum((unsigned char)b[i]) || strchr("-._", b[i])))
            return;
    snprintf(out, cap, "%s", b);
}
static int connect_ws(struct ws *w) {
    char key[600] = {0}, model[100], url[256], randomkey[32], expected[64], request[1800],
         response[8192];
    unsigned char random[16], digest[20];
    unsigned digest_n = 0;
    if (!read_secret(key, sizeof key)) {
        OPENSSL_cleanse(key, sizeof key);
        fail("key_missing");
        return 0;
    }
    model_name(model, sizeof model);
    if (!model[0]) {
        OPENSSL_cleanse(key, sizeof key);
        fail("api_model");
        return 0;
    }
    snprintf(url, sizeof url, "https://api.openai.com/v1/realtime?model=%s", model);
    w->curl = curl_easy_init();
    if (!w->curl) {
        OPENSSL_cleanse(key, sizeof key);
        fail("memory");
        return 0;
    }
    curl_easy_setopt(w->curl, CURLOPT_URL, url);
    curl_easy_setopt(w->curl, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(w->curl, CURLOPT_CONNECTTIMEOUT_MS, 12000L);
    curl_easy_setopt(w->curl, CURLOPT_TIMEOUT_MS, 15000L);
    curl_easy_setopt(w->curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(w->curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(w->curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(w->curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    CURLcode rc = curl_easy_perform(w->curl);
    if (rc != CURLE_OK) {
        OPENSSL_cleanse(key, sizeof key);
        fail(rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE
                 ? "tls_certificate"
             : rc == CURLE_COULDNT_RESOLVE_HOST ? "network_dns"
             : rc == CURLE_OPERATION_TIMEDOUT   ? "network_timeout"
                                                : "network_connect");
        return 0;
    }
    if (curl_easy_getinfo(w->curl, CURLINFO_ACTIVESOCKET, &w->socket) != CURLE_OK ||
        RAND_bytes(random, sizeof random) != 1) {
        OPENSSL_cleanse(key, sizeof key);
        fail("network_connect");
        return 0;
    }
    EVP_EncodeBlock((unsigned char *)randomkey, random, sizeof random);
    char challenge[100];
    snprintf(challenge, sizeof challenge, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", randomkey);
    EVP_Digest(challenge, strlen(challenge), digest, &digest_n, EVP_sha1(), NULL);
    EVP_EncodeBlock((unsigned char *)expected, digest, digest_n);
    int n = snprintf(
        request, sizeof request,
        "GET /v1/realtime?model=%s HTTP/1.1\r\nHost: api.openai.com\r\nUpgrade: "
        "websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: "
        "13\r\nAuthorization: Bearer %s\r\nUser-Agent: HWOrb-Voice/1\r\n\r\n",
        model, randomkey, key);
    OPENSSL_cleanse(key, sizeof key);
    w->deadline = now_ms() + 15000;
    int ok = n > 0 && (size_t)n < sizeof request && transfer(w, request, n, 1);
    OPENSSL_cleanse(request, sizeof request);
    if (!ok) {
        fail("network_timeout");
        return 0;
    }
    size_t used = 0;
    while (used + 1 < sizeof response) {
        if (!transfer(w, response + used, 1, 0)) {
            fail("network_timeout");
            return 0;
        }
        used++;
        if (used >= 4 && !memcmp(response + used - 4, "\r\n\r\n", 4))
            break;
    }
    response[used] = 0;
    int status = 0;
    if (sscanf(response, "HTTP/1.1 %d", &status) != 1 || status != 101) {
        fail(status == 401   ? "api_auth"
             : status == 403 ? "api_region_or_permission"
             : status == 429 ? "api_quota"
             : status == 404 ? "api_model"
                             : "api_handshake");
        return 0;
    }
    int accept = 0, upgrade = 0, connection = 0;
    for (char *p = strstr(response, "\r\n"); p && p[2];) {
        p += 2;
        char *end = strstr(p, "\r\n");
        if (!end)
            break;
        char *colon = memchr(p, ':', (size_t)(end - p));
        if (colon) {
            size_t k = colon - p;
            char *v = colon + 1;
            while (v < end && (*v == ' ' || *v == '\t'))
                v++;
            if (k == 20 && !strncasecmp(p, "Sec-WebSocket-Accept", 20) &&
                end - v == (int)strlen(expected) && !memcmp(v, expected, strlen(expected)))
                accept = 1;
            if (k == 7 && !strncasecmp(p, "Upgrade", 7) && end - v == 9 &&
                !strncasecmp(v, "websocket", 9))
                upgrade = 1;
            if (k == 10 && !strncasecmp(p, "Connection", 10)) {
                char save = *end;
                *end = 0;
                if (strcasestr(v, "upgrade"))
                    connection = 1;
                *end = save;
            }
        }
        p = end;
    }
    if (!accept || !upgrade || !connection) {
        fail("api_handshake");
        return 0;
    }
    return 1;
}
static int parse(struct qj_parser *p, const char *json, size_t n) {
    memset(p, 0, sizeof *p);
    p->s = json;
    p->length = n;
    if (qj_value(p, 0) != 0)
        return 0;
    qj_space(p);
    return p->pos == n && p->t[0].type == '{';
}
static int getstr(struct qj_parser *p, int obj, const char *key, char *out, size_t n) {
    return qj_string(p, qj_member(p, obj, key), out, n);
}
static int text_item(struct ws *w, const char *role, const char *type, const char *text) {
    char escaped_text[ANSWER_MAX * 2 + 1], json[ANSWER_MAX * 2 + 300];
    if (!escaped(escaped_text, sizeof escaped_text, text) && text[0])
        return 0;
    int n = snprintf(json, sizeof json,
                     "{\"type\":\"conversation.item.create\",\"item\":{\"type\":\"message\","
                     "\"role\":\"%s\",\"content\":[{\"type\":\"%s\",\"text\":\"%s\"}]}}",
                     role, type, escaped_text);
    return n > 0 && (size_t)n < sizeof json && sendjson(w, json);
}
static int decode_audio(const char *b, size_t n) {
    if (!n)
        return 1;
    if (n % 4 || n > MESSAGE_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!(isalnum((unsigned char)b[i]) || b[i] == '+' || b[i] == '/' ||
              (b[i] == '=' && i >= n - 2)))
            return 0;
    size_t size = n / 4 * 3;
    if (size > OUTPUT_SAMPLES * 2 - s->output_n * 2 + 2)
        return 0;
    unsigned char *raw = malloc(size + 1);
    if (!raw)
        return 0;
    int k = EVP_DecodeBlock(raw, (const unsigned char *)b, (int)n);
    if (k < 0) {
        free(raw);
        return 0;
    }
    if (n && b[n - 1] == '=')
        k--;
    if (n > 1 && b[n - 2] == '=')
        k--;
    if (k % 2 || (size_t)k / 2 > OUTPUT_SAMPLES - s->output_n) {
        free(raw);
        return 0;
    }
    for (int i = 0; i < k; i += 2)
        s->output[s->output_n++] = (int16_t)((unsigned)raw[i] | ((unsigned)raw[i + 1] << 8));
    OPENSSL_cleanse(raw, size);
    free(raw);
    return 1;
}
static int api_event(const char *json, size_t n, int *updated, int *done) {
    struct qj_parser p;
    if (!parse(&p, json, n)) {
        fail("api_protocol");
        return 0;
    }
    char type[100];
    if (!getstr(&p, 0, "type", type, sizeof type)) {
        fail("api_protocol");
        return 0;
    }
    if (!strcmp(type, "session.updated"))
        *updated = 1;
    else if (!strcmp(type, "error")) {
        int e = qj_member(&p, 0, "error");
        char code[100] = {0};
        getstr(&p, e, "code", code, sizeof code);
        fail(!strcmp(code, "invalid_api_key")                      ? "api_auth"
             : strstr(code, "quota") || strstr(code, "rate_limit") ? "api_quota"
             : strstr(code, "model")                               ? "api_model"
                                                                   : "api_request");
        return 0;
    } else if (!strcmp(type, "conversation.item.input_audio_transcription.completed")) {
        char t[USER_MAX + 1];
        if (getstr(&p, 0, "transcript", t, sizeof t) && utf8((unsigned char *)t, strlen(t)))
            snprintf(s->user, sizeof s->user, "%s", t);
    } else if (!strcmp(type, "response.output_audio.delta") ||
               !strcmp(type, "response.audio.delta")) {
        int t = qj_member(&p, 0, "delta");
        if (t < 0 || p.t[t].type != '"') {
            fail("api_protocol");
            return 0;
        }
        size_t len = p.t[t].end - p.t[t].start - 2;
        const char *b = json + p.t[t].start + 1;
        if (!decode_audio(b, len)) {
            fail("answer_limit");
            return 0;
        }
    } else if (!strcmp(type, "response.output_audio_transcript.delta") ||
               !strcmp(type, "response.audio_transcript.delta") ||
               !strcmp(type, "response.output_text.delta")) {
        char d[ANSWER_MAX + 1];
        if (!getstr(&p, 0, "delta", d, sizeof d)) {
            fail("answer_limit");
            return 0;
        }
        size_t old = strlen(s->answer), k = strlen(d);
        if (k > ANSWER_MAX - old || !utf8((unsigned char *)d, k)) {
            fail("answer_limit");
            return 0;
        }
        memcpy(s->answer + old, d, k + 1);
    } else if (!strcmp(type, "response.done")) {
        int r = qj_member(&p, 0, "response");
        char status[32];
        if (!getstr(&p, r, "status", status, sizeof status) || strcmp(status, "completed")) {
            fail("api_response_failed");
            return 0;
        }
        *done = 1;
    }
    return 1;
}
static int send_audio(struct ws *w) {
    unsigned char raw[4800];
    char base64[6401], json[6550];
    for (size_t p = 0; p < s->input_n;) {
        size_t n = s->input_n - p;
        if (n > 2400)
            n = 2400;
        for (size_t i = 0; i < n; i++) {
            uint16_t v = (uint16_t)s->input[p + i];
            raw[i * 2] = v;
            raw[i * 2 + 1] = v >> 8;
        }
        int b = EVP_EncodeBlock((unsigned char *)base64, raw, (int)n * 2);
        base64[b] = 0;
        snprintf(json, sizeof json, "{\"type\":\"input_audio_buffer.append\",\"audio\":\"%s\"}",
                 base64);
        if (!sendjson(w, json))
            return 0;
        p += n;
    }
    OPENSSL_cleanse(raw, sizeof raw);
    return sendjson(w, "{\"type\":\"input_audio_buffer.commit\"}");
}
static void converse(void) {
    phase("connecting");
    s->answer[0] = 0;
    s->error[0] = 0;
    OPENSSL_cleanse(s->output, s->output_n * 2);
    s->output_n = 0;
    struct ws w = {0};
    int ok = connect_ws(&w);
    char *message = NULL;
    if (!ok)
        goto end;
    message = malloc(MESSAGE_MAX + 1);
    if (!message) {
        fail("memory");
        goto end;
    }
    const char *session =
        "{\"type\":\"session.update\",\"session\":{\"type\":\"realtime\",\"output_modalities\":["
        "\"audio\"],\"instructions\":"
        "\"你是小伴，一个中文桌面语音助手。用自然、温暖、简短的中文回答，通常两三句话，不超过150个"
        "汉字。不要声称已操作硬件或查询实时数据。声音由人工智能生成。\",\"max_output_tokens\":512,"
        "\"audio\":{\"input\":{\"format\":{\"type\":\"audio/"
        "pcm\",\"rate\":24000},\"transcription\":{\"model\":\"gpt-4o-mini-transcribe\","
        "\"language\":\"zh\"},\"turn_detection\":null},\"output\":{\"format\":{\"type\":\"audio/"
        "pcm\",\"rate\":24000},\"voice\":\"marin\"}}}}";
    w.deadline = now_ms() + 20000;
    if (!sendjson(&w, session)) {
        fail("network_timeout");
        goto end;
    }
    int updated = 0, done = 0;
    while (!updated) {
        int n = recvmsg_ws(&w, message, MESSAGE_MAX + 1);
        if (n < 0) {
            fail("network_timeout");
            goto end;
        }
        if (!api_event(message, n, &updated, &done))
            goto end;
    }
    for (unsigned i = 0; i < s->hist_n; i++)
        if (!text_item(&w, "user", "input_text", s->hu[i]) ||
            !text_item(&w, "assistant", "output_text", s->ha[i])) {
            fail("network_send");
            goto end;
        }
    if (s->input_n) {
        if (!send_audio(&w)) {
            fail("network_send");
            goto end;
        }
    } else if (!text_item(&w, "user", "input_text", s->user)) {
        fail("network_send");
        goto end;
    }
    if (!sendjson(&w, "{\"type\":\"response.create\"}")) {
        fail("network_send");
        goto end;
    }
    phase("thinking");
    w.deadline = now_ms() + 65000;
    while (!done) {
        int n = recvmsg_ws(&w, message, MESSAGE_MAX + 1);
        if (n < 0) {
            fail("network_timeout");
            goto end;
        }
        if (!api_event(message, n, &updated, &done))
            goto end;
    }
    /* Input transcription is independent of output generation and can arrive
     * shortly after response.done. A bounded grace period preserves its text. */
    if (s->input_n && !s->user[0]) {
        w.deadline = now_ms() + 1200;
        while (!s->user[0] && now_ms() < w.deadline) {
            int n = recvmsg_ws(&w, message, MESSAGE_MAX + 1);
            if (n < 0)
                break;
            if (!api_event(message, n, &updated, &done))
                goto end;
        }
    }
    if (!s->answer[0] && !s->output_n) {
        fail("answer_empty");
        goto end;
    }
    if (!s->user[0])
        snprintf(s->user, sizeof s->user, "（语音输入）");
    remember();
    ok = 1;
end:
    if (w.curl)
        curl_easy_cleanup(w.curl);
    if (message) {
        OPENSSL_cleanse(message, MESSAGE_MAX + 1);
        free(message);
    }
    forget_audio();
    if (!strcmp(s->phase, "error"))
        return;
    if (ok && s->output_n)
        playback();
    else if (ok)
        phase("done");
}
static int read_wav(const char *filename) {
    int fd = open(filename, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return 0;
    struct stat st;
    unsigned char h[44];
    int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= 44 &&
             st.st_size <= (off_t)(44 + INPUT_SAMPLES * 2) && read(fd, h, sizeof h) == sizeof h;
    if (!ok || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || h[16] != 16 || h[17] ||
        h[18] || h[19] || h[20] != 1 || h[21] || h[22] != 1 || h[23] || h[24] != 0xc0 ||
        h[25] != 0x5d || h[26] || h[27] || h[34] != 16 || h[35] || memcmp(h + 36, "data", 4)) {
        close(fd);
        return 0;
    }
    uint32_t bytes =
        h[40] | ((uint32_t)h[41] << 8) | ((uint32_t)h[42] << 16) | ((uint32_t)h[43] << 24);
    if ((off_t)bytes != st.st_size - 44 || bytes % 2 || bytes < 4800) {
        close(fd);
        return 0;
    }
    unsigned char b[4096];
    s->input_n = 0;
    while (bytes) {
        size_t n = bytes > sizeof b ? sizeof b : bytes;
        if (read(fd, b, n) != (ssize_t)n) {
            close(fd);
            forget_audio();
            return 0;
        }
        for (size_t i = 0; i < n; i += 2)
            s->input[s->input_n++] = (int16_t)((unsigned)b[i] | ((unsigned)b[i + 1] << 8));
        bytes -= n;
    }
    close(fd);
    OPENSSL_cleanse(b, sizeof b);
    return 1;
}
static void stop_job(void) {
    if (job > 0) {
        kill(job, SIGTERM);
        uint64_t end = now_ms() + 250;
        while (now_ms() < end) {
            if (waitpid(job, NULL, WNOHANG) == job) {
                job = 0;
                return;
            }
            usleep(10000);
        }
        kill(job, SIGKILL);
        while (waitpid(job, NULL, 0) < 0 && errno == EINTR) {
        }
        job = 0;
    }
}
static int launch(int operation) {
    job = fork();
    if (job < 0) {
        job = 0;
        fail("worker_start");
        return 0;
    }
    if (!job) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        signal(SIGTERM, child_term);
        signal(SIGINT, child_term);
        if (getppid() == 1)
            _exit(125);
        if (operation == 1)
            capture();
        else if (operation == 2)
            converse();
        else
            playback();
        _exit(0);
    }
    return 1;
}
static int address(struct sockaddr_un *u) {
    memset(u, 0, sizeof *u);
    u->sun_family = AF_UNIX;
    return path(u->sun_path, sizeof u->sun_path, "command.sock");
}
static int client(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_un u;
    if (!address(&u) || connect(fd, (struct sockaddr *)&u, sizeof u)) {
        close(fd);
        return 0;
    }
    size_t n = strlen(cmd);
    int ok = send(fd, cmd, n, MSG_NOSIGNAL) == (ssize_t)n;
    char result[8];
    struct pollfd p = {fd, POLLIN, 0};
    if (ok && poll(&p, 1, 500) > 0) {
        ssize_t k = recv(fd, result, sizeof result, 0);
        ok = k == 2 && !memcmp(result, "OK", 2);
    } else
        ok = 0;
    close(fd);
    return ok;
}
static void daemon_main(void) {
    struct rlimit core = {0, 0};
    setrlimit(RLIMIT_CORE, &core);
    prctl(PR_SET_DUMPABLE, 0);
    umask(077);
    mkdir(run_dir, 0700);
    struct stat dir;
    if (lstat(run_dir, &dir) || !S_ISDIR(dir.st_mode) || dir.st_uid != geteuid() ||
        (dir.st_mode & 077))
        _exit(1);
    char lock[360], sockpath[360];
    path(lock, sizeof lock, "daemon.lock");
    int lockfd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lockfd < 0 || flock(lockfd, LOCK_EX | LOCK_NB))
        _exit(1);
    s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED)
        _exit(1);
    phase("idle");
    s->id = 1;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un u;
    if (fd < 0 || !address(&u))
        _exit(1);
    path(sockpath, sizeof sockpath, "command.sock");
    unlink(sockpath);
    if (bind(fd, (struct sockaddr *)&u, sizeof u) || listen(fd, 4))
        _exit(1);
    signal(SIGTERM, term);
    signal(SIGINT, term);
    signal(SIGPIPE, SIG_IGN);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    publish();
    uint64_t last = 0, idle = now_ms();
    while (running) {
        if (owner_pid && process_start(owner_pid) != owner_start)
            break;
        if (job > 0) {
            int status;
            pid_t p = waitpid(job, &status, WNOHANG);
            if (p == job) {
                job = 0;
                if (!WIFEXITED(status) || WEXITSTATUS(status)) {
                    fail("worker_failed");
                    forget_audio();
                } else if (!strcmp(s->phase, "captured"))
                    launch(2);
            }
        }
        if (now_ms() - last >= 100) {
            publish();
            last = now_ms();
        }
        if (!owner_pid && !job && now_ms() - idle > 30 * 60 * 1000)
            break;
        struct pollfd pp = {fd, POLLIN, 0};
        if (poll(&pp, 1, 60) <= 0)
            continue;
        int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (c < 0)
            continue;
        struct pollfd ready = {c, POLLIN, 0};
        struct ucred cred;
        socklen_t len = sizeof cred;
        char command[USER_MAX + 32];
        ssize_t n = poll(&ready, 1, 100) > 0 ? recv(c, command, sizeof command - 1, MSG_TRUNC) : -1;
        int ok = n > 0 && n < (ssize_t)sizeof command &&
                 getsockopt(c, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.uid == geteuid();
        if (ok) {
            command[n] = 0;
            idle = now_ms();
            if (!strncmp(command, "open ", 5)) {
                ok = bind_owner(command + 5);
            } else if (!strcmp(command, "close")) {
                stop_job();
                clear_ram();
                running = 0;
            } else if (!strcmp(command, "cancel")) {
                stop_job();
                forget_audio();
                s->stop = 0;
                s->error[0] = 0;
                phase("idle");
            } else if (!strcmp(command, "clear")) {
                stop_job();
                clear_ram();
            } else if (!strcmp(command, "stop")) {
                if (job > 0 && !strcmp(s->phase, "recording"))
                    s->stop = 1;
            } else if (!strcmp(command, "start")) {
                stop_job();
                forget_audio();
                s->stop = 0;
                s->user[0] = s->answer[0] = s->error[0] = 0;
                s->id++;
                phase("recording");
                launch(1);
            } else if (!strcmp(command, "replay")) {
                stop_job();
                s->error[0] = 0;
                if (s->output_n) {
                    phase("speaking");
                    launch(3);
                } else
                    fail("answer_empty");
            } else if (!strncmp(command, "text ", 5) && strlen(command + 5) <= USER_MAX &&
                       utf8((unsigned char *)command + 5, strlen(command + 5)) && command[5]) {
                stop_job();
                forget_audio();
                s->stop = 0;
                s->id++;
                memcpy(s->user, command + 5, strlen(command + 5) + 1);
                s->answer[0] = s->error[0] = 0;
                phase("connecting");
                launch(2);
            } else if (!strncmp(command, "testwav ", 8) && command[8]) {
                stop_job();
                forget_audio();
                s->id++;
                s->user[0] = s->answer[0] = s->error[0] = 0;
                if (read_wav(command + 8)) {
                    phase("connecting");
                    launch(2);
                } else
                    fail("test_wav_format");
            } else if (strcmp(command, "open"))
                ok = 0;
        }
        publish();
        send(c, ok ? "OK" : "NO", 2, MSG_NOSIGNAL);
        close(c);
    }
    stop_job();
    clear_ram();
    publish();
    close(fd);
    unlink(sockpath);
    curl_global_cleanup();
    OPENSSL_cleanse(s, sizeof *s);
    munmap(s, sizeof *s);
    close(lockfd);
    _exit(0);
}
static int selftest(void) {
    int cases = 0;
    char out[128];
    escaped(out, sizeof out, "a\"b\\c\n");
    if (strcmp(out, "a\\\"b\\\\c\\n"))
        return 1;
    cases++;
    if (!utf8((const unsigned char *)"你好", 6) || utf8((const unsigned char *)"\xc0\x80", 2) ||
        utf8((const unsigned char *)"\xed\xa0\x80", 3))
        return 2;
    cases++;
    s = calloc(1, sizeof *s);
    if (!s)
        return 3;
    int updated = 0, done = 0;
    const char *t =
        "{\"type\":\"response.output_audio_transcript.delta\",\"delta\":\"你好\\n世界\"}";
    if (!api_event(t, strlen(t), &updated, &done) || strcmp(s->answer, "你好\n世界"))
        return 4;
    cases++;
    if (!decode_audio("AAD/fwCA", 8) || s->output_n != 3 || s->output[1] != 32767 ||
        s->output[2] != -32768)
        return 5;
    cases++;
    if (decode_audio("bad", 3) || decode_audio("!!!!", 4))
        return 6;
    cases++;
    t = "{\"type\":\"response.done\",\"response\":{\"status\":\"completed\"}}";
    if (!api_event(t, strlen(t), &updated, &done) || !done)
        return 7;
    cases++;
    t = "{\"type\":\"error\",\"error\":{\"code\":\"invalid_api_key\",\"message\":\"not "
        "published\"}}";
    if (api_event(t, strlen(t), &updated, &done) || strcmp(s->error, "api_auth"))
        return 8;
    cases++;
    for (unsigned i = 0; i < 7; i++) {
        snprintf(s->user, sizeof s->user, "u%u", i);
        snprintf(s->answer, sizeof s->answer, "a%u", i);
        remember();
    }
    if (s->hist_n != 4 || strcmp(s->hu[0], "u3") || strcmp(s->ha[3], "a6"))
        return 9;
    cases++;
    clear_ram();
    if (s->hist_n || s->output_n || s->user[0] || s->answer[0])
        return 10;
    cases++;
#ifdef VOICE_TEST
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets))
        return 11;
    mock_socket = sockets[0];
    struct ws w = {0};
    unsigned char frames[] = {0x01, 2, 'h', 'e', 0x89, 1, 'p', 0x80, 3, 'l', 'l', 'o'};
    if (write(sockets[1], frames, sizeof frames) != sizeof frames)
        return 12;
    char msg[32];
    if (recvmsg_ws(&w, msg, sizeof msg) != 5 || strcmp(msg, "hello"))
        return 12;
    cases++;
    unsigned char pong[7];
    if (read(sockets[1], pong, sizeof pong) != sizeof pong || (pong[0] & 15) != 10 ||
        (pong[1] & 127) != 1 || (pong[6] ^ pong[2]) != 'p')
        return 13;
    cases++;
    unsigned char masked[] = {0x81, 0x80};
    if (write(sockets[1], masked, sizeof masked) != sizeof masked ||
        recvmsg_ws(&w, msg, sizeof msg) >= 0)
        return 14;
    cases++;
    unsigned char oversized[] = {0x81, 126, 0, 33};
    if (write(sockets[1], oversized, sizeof oversized) != sizeof oversized ||
        recvmsg_ws(&w, msg, sizeof msg) >= 0)
        return 15;
    cases++;
    unsigned char noncanonical[] = {0x81, 126, 0, 1};
    if (write(sockets[1], noncanonical, sizeof noncanonical) != sizeof noncanonical ||
        recvmsg_ws(&w, msg, sizeof msg) >= 0)
        return 16;
    cases++;
    close(sockets[0]);
    close(sockets[1]);
    mock_socket = -1;
#endif
    free(s);
    printf("{\"passed\":true,\"cases\":%d,\"no_network\":true}\n", cases);
    return 0;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return selftest();
    if (argc < 2 || argc > 3)
        return 2;
    const char *arg = argv[1];
    char command[USER_MAX + 32];
    int opening = !strcmp(arg, "open");
    if (!strcmp(arg, "text")) {
        if (argc != 2)
            return 2;
        memcpy(command, "text ", 5);
        size_t n = fread(command + 5, 1, USER_MAX + 1, stdin);
        if (ferror(stdin) || !n || n > USER_MAX || !utf8((unsigned char *)command + 5, n))
            return 2;
        command[n + 5] = 0;
    } else if (!strcmp(arg, "--test-audio")) {
        if (argc != 3 || strlen(argv[2]) > 240)
            return 2;
        snprintf(command, sizeof command, "testwav %s", argv[2]);
    } else if (opening && argc == 3) {
        if (!bind_owner(argv[2]))
            return 2;
        snprintf(command, sizeof command, "open %ld", (long)owner_pid);
    } else {
        if (argc != 2 || (!strcmp(arg, "open") + !strcmp(arg, "close") + !strcmp(arg, "start") +
                          !strcmp(arg, "stop") + !strcmp(arg, "cancel") + !strcmp(arg, "clear") +
                          !strcmp(arg, "replay")) != 1)
            return 2;
        snprintf(command, sizeof command, "%s", arg);
    }
    if (client(command))
        return 0;
    if (!strcmp(command, "close"))
        return 0;
    if (!opening)
        return 1;
    pid_t p = fork();
    if (p < 0)
        return 1;
    if (!p) {
        if (setsid() < 0)
            _exit(1);
        pid_t q = fork();
        if (q < 0)
            _exit(1);
        if (q)
            _exit(0);
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) {
            dup2(null, 0);
            dup2(null, 1);
            dup2(null, 2);
            if (null > 2)
                close(null);
        }
        for (int fd = 3; fd < 1024; fd++)
            close(fd);
        daemon_main();
    }
    while (waitpid(p, NULL, 0) < 0 && errno == EINTR) {
    }
    uint64_t until = now_ms() + 700;
    do {
        if (client(command))
            return 0;
        usleep(20000);
    } while (now_ms() < until);
    return 1;
}
