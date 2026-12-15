/* SPDX-License-Identifier: MIT
 * Local-only bilingual keyword -> bounded music intents. No cloud, sockets to
 * the network, saved microphone recordings, shell commands, or LVGL calls.
 */
#define _GNU_SOURCE
#include <sherpa-onnx/c-api/c-api.h>
#include <alsa/asoundlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/prctl.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <poll.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>

#define RUN "/run/hw-orb-desktop"
#define N 320
#define SAMPLE_RATE 16000
#define CAPTURE_RATE 48000
#define CAPTURE_N (N * 3)
#define PHRASE_SAMPLES (SAMPLE_RATE * 5)
#define PRE_SAMPLES (SAMPLE_RATE * 3 / 10)
#define TAIL_SAMPLES (SAMPLE_RATE * 3 / 5)
#define QUEUE_CAP 2
static volatile sig_atomic_t alive = 1;
static const SherpaOnnxKeywordSpotter *spotter;
static const SherpaOnnxOnlineStream *stream;
static unsigned events, accepted, phrase_count;
static uint64_t started, last_event, last_publish, decode_us, dispatch_us, event_clock_ms,
    decode_audio_us;
static const char *capture_device;
static int ipc = -1, dry_run, standalone, channel = -1;
static char client_path[108], last_intent[40], last_reason[160] = "starting", phase[40] = "loading";
static double gain = 8.0, level_db = -120;
static float keyword_threshold = .25f, keyword_score = 1.5f;
static int segmented_mode, phrase_emitted;
typedef struct {
    float samples[PHRASE_SAMPLES];
    unsigned count;
    uint64_t start_sample;
} Phrase;
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    Phrase slots[QUEUE_CAP];
    unsigned head, count, dropped, enqueued;
    unsigned frames, xruns, zero_frames, valid_frames;
    uint64_t captured_samples;
    double audio_seconds, noise_db, threshold_db;
    int done, failed, vad_active;
    char error[96];
} CaptureQueue;
static CaptureQueue queue = {.mutex = PTHREAD_MUTEX_INITIALIZER,
                             .cond = PTHREAD_COND_INITIALIZER,
                             .noise_db = -85,
                             .threshold_db = -58};
static Phrase capture_phrase, decode_phrase;
static atomic_int capture_stop, capture_failed, capture_cancelled;
static uint64_t mono_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}
static uint64_t ms(void) { return mono_us() / 1000; }
static void stop(int sig) {
    (void)sig;
    alive = 0;
}
static const char *intent(const char *tag) {
    static const char *tags[] = {"NEXT", "PREVIOUS", "PLAY", "PAUSE", "VOLUME_UP", "VOLUME_DOWN"};
    static const char *acts[] = {"next", "previous", "play", "pause", "volume_up", "volume_down"};
    for (unsigned i = 0; i < 6; i++)
        if (!strcmp(tags[i], tag))
            return acts[i];
    return NULL;
}
static int route_music(void) {
    char b[8192];
    int f = open(RUN "/state.json", O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return 0;
    ssize_t n = read(f, b, sizeof(b) - 1);
    close(f);
    if (n < 1)
        return 0;
    b[n] = 0;
    char *p = strstr(b, "\"route\":");
    return p && strtol(p + 8, NULL, 10) == 10;
}
static void publish(void) {
    uint64_t now = ms();
    last_publish = now;
    if (dry_run)
        return;
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    unsigned frames, xruns, zeros, pending, dropped, enqueued, valid;
    int selected, active;
    double db, audio, noise, threshold;
    pthread_mutex_lock(&queue.mutex);
    frames = queue.frames;
    xruns = queue.xruns;
    zeros = queue.zero_frames;
    pending = queue.count;
    dropped = queue.dropped;
    enqueued = queue.enqueued;
    valid = queue.valid_frames;
    selected = channel;
    active = queue.vad_active;
    db = level_db;
    audio = queue.audio_seconds;
    noise = queue.noise_db;
    threshold = queue.threshold_db;
    pthread_mutex_unlock(&queue.mutex);
    char b[1536];
    int n = snprintf(
        b, sizeof b,
        "{\"phase\":\"%s\",\"pid\":%ld,\"heartbeat_ms\":%llu,\"events\":%u,\"accepted\":%u,\"last_"
        "intent\":\"%s\",\"last_reason\":\"%s\",\"frames\":%u,\"xruns\":%u,\"zero_frames\":%u,"
        "\"channel\":%d,\"level_dbfs\":%.1f,\"decode_ms\":%.1f,\"dispatch_ms\":%.1f,\"audio_"
        "seconds\":%.3f,\"decode_audio_seconds\":%.3f,\"max_rss_kib\":%ld,\"vad_active\":%s,\"vad_"
        "warming_up\":%s,\"vad_queue\":%u,\"vad_dropped\":%u,\"vad_enqueued\":%u,\"phrase_count\":%"
        "u,\"noise_dbfs\":%.1f,\"vad_threshold_dbfs\":%.1f,\"offline\":true}\n",
        phase, (long)getpid(), (unsigned long long)now, events, accepted, last_intent, last_reason,
        frames, xruns, zeros, selected, db, decode_us / 1000.0, dispatch_us / 1000.0, audio,
        decode_audio_us / 1000000.0, usage.ru_maxrss, active ? "true" : "false",
        segmented_mode && valid < 25 ? "true" : "false", pending, dropped, enqueued, phrase_count,
        noise, threshold);
    int f = open(RUN "/offline-voice-status.new",
                 O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (f >= 0) {
        int ok = n > 0 && n < (int)sizeof b && write(f, b, n) == n;
        close(f);
        if (ok)
            rename(RUN "/offline-voice-status.new", RUN "/offline-voice-status.json");
    }
}
static int connect_ipc(void) {
    ipc = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (ipc < 0)
        return 0;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(client_path, sizeof client_path, RUN "/asr-%ld.sock", (long)getpid());
    snprintf(a.sun_path, sizeof a.sun_path, "%s", client_path);
    unlink(client_path);
    if (bind(ipc, (struct sockaddr *)&a, sizeof a) < 0)
        return 0;
    chmod(client_path, 0600);
    return 1;
}
static void dispatch(const char *tag) {
    const char *action = intent(tag);
    if (!action)
        return;
    uint64_t now = ms();
    if (last_event && (event_clock_ms <= last_event || event_clock_ms - last_event < 1500))
        return;
    last_event = event_clock_ms;
    events++;
    snprintf(last_intent, sizeof last_intent, "%s", action);
    if (dry_run) {
        snprintf(last_reason, sizeof last_reason, "dry_run");
        printf("{\"keyword\":\"%s\",\"intent\":\"%s\",\"dry_run\":true}\n", tag, action);
        return;
    }
    char b[192];
    int n = snprintf(b, sizeof b, "{\"id\":%llu,\"intent\":\"%s\",\"armed\":0}",
                     (unsigned long long)now, action);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, RUN "/intent.sock");
    if (ipc < 0) {
        snprintf(last_reason, sizeof last_reason, "desktop_unavailable");
        return;
    }
    char old[192];
    while (recv(ipc, old, sizeof old, MSG_DONTWAIT) > 0) {
    }
    if (sendto(ipc, b, n, 0, (struct sockaddr *)&a, sizeof a) != n) {
        snprintf(last_reason, sizeof last_reason, "desktop_unavailable");
        return;
    }
    uint64_t deadline = ms() + 250;
    struct pollfd p = {.fd = ipc, .events = POLLIN};
    while (alive) {
        uint64_t current = ms();
        if (current >= deadline || poll(&p, 1, (int)(deadline - current)) <= 0)
            break;
        ssize_t got = recv(ipc, b, sizeof b - 1, 0);
        if (got <= 0)
            continue;
        b[got] = 0;
        char *id = strstr(b, "\"id\":");
        char *end = NULL;
        unsigned long long value = id ? strtoull(id + 5, &end, 10) : 0;
        if (!id || !end || (*end != ',' && *end != '}') || value != now)
            continue;
        if (strstr(b, "\"accepted\":true")) {
            accepted++;
            snprintf(last_reason, sizeof last_reason, "accepted");
        } else
            snprintf(last_reason, sizeof last_reason, "desktop_rejected");
        return;
    }
    snprintf(last_reason, sizeof last_reason, "ack_timeout");
}
static void feed(const float *samples, int count, int rate, uint64_t source_ms, int final) {
    uint64_t began = mono_us(), previous_dispatch = dispatch_us;
    event_clock_ms = source_ms;
    decode_audio_us += (uint64_t)count * 1000000 / rate;
    SherpaOnnxOnlineStreamAcceptWaveform(stream, rate, samples, count);
    if (final)
        SherpaOnnxOnlineStreamInputFinished(stream);
    while (
        alive &&
        (!segmented_mode || (!atomic_load(&capture_failed) && !atomic_load(&capture_cancelled))) &&
        SherpaOnnxIsKeywordStreamReady(spotter, stream)) {
        SherpaOnnxDecodeKeywordStream(spotter, stream);
        const SherpaOnnxKeywordResult *r = SherpaOnnxGetKeywordResult(spotter, stream);
        if (r && r->keyword && r->keyword[0]) {
            if (!segmented_mode || !phrase_emitted) {
                uint64_t before = mono_us();
                dispatch(r->keyword);
                dispatch_us += mono_us() - before;
                phrase_emitted = 1;
            }
            SherpaOnnxResetKeywordStream(spotter, stream);
        }
        SherpaOnnxDestroyKeywordResult(r);
        if (segmented_mode && phrase_emitted)
            break;
    }
    decode_us += mono_us() - began - (dispatch_us - previous_dispatch);
}
static void queue_phrase(const Phrase *p) {
    pthread_mutex_lock(&queue.mutex);
    if (queue.count == QUEUE_CAP)
        queue.dropped++;
    else {
        Phrase *to = &queue.slots[(queue.head + queue.count) % QUEUE_CAP];
        to->count = p->count;
        to->start_sample = p->start_sample;
        memcpy(to->samples, p->samples, p->count * sizeof(float));
        queue.count++;
        queue.enqueued++;
        pthread_cond_signal(&queue.cond);
    }
    pthread_mutex_unlock(&queue.mutex);
}
static void capture_finished(const char *error) {
    pthread_mutex_lock(&queue.mutex);
    queue.done = 1;
    queue.vad_active = 0;
    if (error) {
        queue.failed = 1;
        snprintf(queue.error, sizeof queue.error, "%s", error);
        atomic_store(&capture_failed, 1);
    }
    pthread_cond_broadcast(&queue.cond);
    pthread_mutex_unlock(&queue.mutex);
}
static void *capture_thread(void *argument) {
    unsigned seconds = *(unsigned *)argument;
    char error[96] = {0};
    snd_pcm_t *pcm = NULL;
    int rc = snd_pcm_open(&pcm, capture_device, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (rc < 0) {
        snprintf(error, sizeof error, "microphone_open_%d", rc);
        capture_finished(error);
        return NULL;
    }
    /* The physical mic and speaker share SAI3 BCLK/LRCK. Match the player's
     * 48kHz/2x32-bit slots, then low-pass and decimate in memory for the 16k model. */
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S32_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2,
                            CAPTURE_RATE, 0, 256000);
    if (rc < 0) {
        snprintf(error, sizeof error, "microphone_format_%d", rc);
        goto done;
    }
    if (snd_pcm_start(pcm) < 0) {
        snprintf(error, sizeof error, "microphone_start");
        goto done;
    }
    int32_t raw[CAPTURE_N * 2];
    float f[N], pre[PRE_SAMPLES], history[33] = {0}, kernel[33];
    unsigned history_pos = 0;
    double total = 0;
    for (int j = 0; j < 33; j++) {
        double x = j - 16;
        kernel[j] =
            (float)((j == 16 ? 2.0 * 7000 / 48000 : sin(2 * M_PI * 7000 / 48000 * x) / (M_PI * x)) *
                    (.54 - .46 * cos(2 * M_PI * j / 32)));
        total += kernel[j];
    }
    for (int j = 0; j < 33; j++)
        kernel[j] /= (float)total;
    unsigned used = 0, valid_frames = 0, pre_count = 0, pre_head = 0;
    unsigned speech_frames = 0, silent_samples = 0;
    int active = 0, selected = 0;
    double channel_energy[2] = {0}, noise = -85;
    uint64_t captured = 0, last_route_check = 0,
             until = seconds ? ms() + (uint64_t)seconds * 1000 : UINT64_MAX;
    memset(pre, 0, sizeof pre);
    capture_phrase.count = 0;
    while (!atomic_load(&capture_stop) && ms() < until) {
        if (!standalone && ms() - last_route_check >= 250) {
            last_route_check = ms();
            if (ms() - started > 2000 && !route_music()) {
                atomic_store(&capture_cancelled, 1);
                break;
            }
        }
        snd_pcm_sframes_t got = snd_pcm_readi(pcm, raw + used * 2, CAPTURE_N - used);
        if (got == -EAGAIN) {
            snd_pcm_wait(pcm, 60);
            continue;
        }
        if (got < 0) {
            pthread_mutex_lock(&queue.mutex);
            queue.xruns++;
            pthread_mutex_unlock(&queue.mutex);
            if (snd_pcm_recover(pcm, (int)got, 1) < 0) {
                snprintf(error, sizeof error, "microphone_read");
                break;
            }
            if (snd_pcm_start(pcm) < 0) {
                snprintf(error, sizeof error, "microphone_restart");
                break;
            }
            used = 0;
            active = 0;
            capture_phrase.count = 0;
            pre_count = pre_head = 0;
            continue;
        }
        if (!got) {
            snd_pcm_wait(pcm, 20);
            continue;
        }
        used += (unsigned)got;
        if (used < CAPTURE_N)
            continue;
        used = 0;
        double means[2] = {0}, energy[2] = {0};
        int nonzero = 0;
        for (unsigned i = 0; i < CAPTURE_N; i++)
            for (int c = 0; c < 2; c++) {
                means[c] += (double)raw[i * 2 + c] / 2147483648.0;
                nonzero |= raw[i * 2 + c] != 0;
            }
        means[0] /= CAPTURE_N;
        means[1] /= CAPTURE_N;
        for (unsigned i = 0; i < CAPTURE_N; i++)
            for (int c = 0; c < 2; c++) {
                double x = (double)raw[i * 2 + c] / 2147483648.0 - means[c];
                energy[c] += x * x;
            }
        channel_energy[0] = channel_energy[0] * .95 + energy[0];
        channel_energy[1] = channel_energy[1] * .95 + energy[1];
        if (nonzero)
            valid_frames++;
        if (valid_frames <= 100 && nonzero)
            selected = channel_energy[1] > channel_energy[0] ? 1 : 0;
        double raw_db = energy[selected] > 0 ? 10 * log10(energy[selected] / CAPTURE_N) : -120,
               db = fmax(-120, fmin(0, raw_db + 20 * log10(gain)));
        for (unsigned i = 0; i < CAPTURE_N; i++) {
            history[history_pos] =
                (float)(((double)raw[i * 2 + selected] / 2147483648.0 - means[selected]) * gain);
            history_pos = (history_pos + 1) % 33;
            if (i % 3 == 2) {
                float x = 0;
                for (unsigned j = 0; j < 33; j++)
                    x += kernel[j] * history[(history_pos + 32 - j) % 33];
                f[i / 3] = fmaxf(-1, fminf(1, x));
            }
        }
        uint64_t frame_start = captured;
        captured += N;
        /* Initial 500ms of valid samples calibrates the floor; zeros never lock the
         * microphone channel. Quiet frames subsequently follow changing room noise.
         * The energy test is deliberately small and does not claim neural speech VAD. */
        if (nonzero && valid_frames <= 25) {
            noise += (db - noise) / (double)valid_frames;
        }
        double threshold = fmax(-72, noise + 12);
        int voiced = nonzero && valid_frames > 25 && db >= threshold;
        if (!active && voiced) {
            active = 1;
            speech_frames = 0;
            silent_samples = 0;
            capture_phrase.count = pre_count;
            capture_phrase.start_sample = frame_start - pre_count;
            for (unsigned i = 0; i < pre_count; i++)
                capture_phrase.samples[i] =
                    pre[(pre_head + PRE_SAMPLES - pre_count + i) % PRE_SAMPLES];
        }
        if (active) {
            unsigned take = N;
            if (take > PHRASE_SAMPLES - capture_phrase.count)
                take = PHRASE_SAMPLES - capture_phrase.count;
            memcpy(capture_phrase.samples + capture_phrase.count, f, take * sizeof(float));
            capture_phrase.count += take;
            if (voiced) {
                speech_frames++;
                silent_samples = 0;
            } else
                silent_samples += N;
            if (capture_phrase.count >= PHRASE_SAMPLES ||
                silent_samples >= SAMPLE_RATE * 65 / 100) {
                if (speech_frames >= 6)
                    queue_phrase(&capture_phrase);
                active = 0;
                capture_phrase.count = 0;
                speech_frames = silent_samples = 0;
            }
        } else if (nonzero && valid_frames > 25) {
            noise += .04 * (db - noise);
        }
        for (unsigned i = 0; i < N; i++) {
            pre[pre_head] = f[i];
            pre_head = (pre_head + 1) % PRE_SAMPLES;
        }
        if (pre_count < PRE_SAMPLES) {
            pre_count += N;
            if (pre_count > PRE_SAMPLES)
                pre_count = PRE_SAMPLES;
        }
        pthread_mutex_lock(&queue.mutex);
        queue.frames++;
        queue.zero_frames += !nonzero;
        queue.valid_frames = valid_frames;
        queue.captured_samples = captured;
        queue.audio_seconds = captured / (double)SAMPLE_RATE;
        channel = selected;
        level_db = raw_db;
        queue.noise_db = noise;
        queue.threshold_db = threshold;
        queue.vad_active = active;
        pthread_mutex_unlock(&queue.mutex);
    }
    if (active && speech_frames >= 6 && !atomic_load(&capture_stop) &&
        !atomic_load(&capture_cancelled) && !error[0])
        queue_phrase(&capture_phrase);
    memset(raw, 0, sizeof raw);
    memset(f, 0, sizeof f);
    memset(pre, 0, sizeof pre);
    memset(history, 0, sizeof history);
    memset(&capture_phrase, 0, sizeof capture_phrase);
done:
    if (pcm) {
        snd_pcm_drop(pcm);
        snd_pcm_close(pcm);
    }
    capture_finished(error[0] ? error : NULL);
    return NULL;
}
static int capture(unsigned seconds) {
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 128 * 1024);
    int rc = pthread_create(&thread, &attr, capture_thread, &seconds);
    pthread_attr_destroy(&attr);
    if (rc) {
        snprintf(last_reason, sizeof last_reason, "capture_thread_%d", rc);
        return 1;
    }
    segmented_mode = 1;
    snprintf(phase, sizeof phase, "listening");
    snprintf(last_reason, sizeof last_reason, "vad_calibrating");
    publish();
    while (alive && !atomic_load(&capture_failed) && !atomic_load(&capture_cancelled)) {
        int available = 0, done = 0;
        pthread_mutex_lock(&queue.mutex);
        if (!queue.count && !queue.done) {
            struct timespec deadline;
            clock_gettime(CLOCK_REALTIME, &deadline);
            deadline.tv_nsec += 100000000;
            if (deadline.tv_nsec >= 1000000000) {
                deadline.tv_sec++;
                deadline.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&queue.cond, &queue.mutex, &deadline);
        }
        if (queue.count) {
            Phrase *p = &queue.slots[queue.head];
            decode_phrase.count = p->count;
            decode_phrase.start_sample = p->start_sample;
            memcpy(decode_phrase.samples, p->samples, p->count * sizeof(float));
            queue.head = (queue.head + 1) % QUEUE_CAP;
            queue.count--;
            available = 1;
        }
        done = queue.done;
        unsigned valid = queue.valid_frames, zeros = queue.zero_frames, frames = queue.frames;
        pthread_mutex_unlock(&queue.mutex);
        if (available) {
            stream = SherpaOnnxCreateKeywordStream(spotter);
            if (!stream) {
                snprintf(last_reason, sizeof last_reason, "stream_create");
                rc = 5;
                break;
            }
            phrase_count++;
            phrase_emitted = 0;
            snprintf(phase, sizeof phase, "decoding");
            publish();
            for (unsigned pos = 0;
                 alive && !phrase_emitted && pos < decode_phrase.count &&
                 !atomic_load(&capture_failed) && !atomic_load(&capture_cancelled);
                 pos += N) {
                unsigned n = decode_phrase.count - pos;
                if (n > N)
                    n = N;
                feed(decode_phrase.samples + pos, (int)n, SAMPLE_RATE,
                     (decode_phrase.start_sample + pos + n) * 1000 / SAMPLE_RATE, 0);
            }
            if (alive && !phrase_emitted && !atomic_load(&capture_failed) &&
                !atomic_load(&capture_cancelled)) {
                float tail[TAIL_SAMPLES] = {0};
                feed(tail, TAIL_SAMPLES, SAMPLE_RATE,
                     (decode_phrase.start_sample + decode_phrase.count) * 1000 / SAMPLE_RATE, 1);
            }
            SherpaOnnxDestroyOnlineStream(stream);
            stream = NULL;
            memset(&decode_phrase, 0, sizeof decode_phrase);
            snprintf(phase, sizeof phase, "listening");
            publish();
        } else if (done)
            break;
        if (ms() - last_publish >= 1000) {
            if (zeros == frames && frames > 150)
                snprintf(last_reason, sizeof last_reason, "microphone_all_zero");
            else if (valid >= 25 && (!strcmp(last_reason, "vad_calibrating") ||
                                     !strcmp(last_reason, "microphone_all_zero")))
                snprintf(last_reason, sizeof last_reason, "vad_waiting");
            publish();
        }
    }
    atomic_store(&capture_stop, 1);
    pthread_join(thread, NULL);
    pthread_mutex_lock(&queue.mutex);
    if (queue.failed) {
        rc = 1;
        snprintf(last_reason, sizeof last_reason, "%s", queue.error);
    }
    memset(queue.slots, 0, sizeof queue.slots);
    queue.count = 0;
    pthread_mutex_unlock(&queue.mutex);
    return rc;
}
static int test_intents(void) {
    static const char *tags[] = {"NEXT", "PREVIOUS", "PLAY", "PAUSE", "VOLUME_UP", "VOLUME_DOWN"};
    static const char *actions[] = {"next",  "previous",  "play",
                                    "pause", "volume_up", "volume_down"};
    for (size_t i = 0; i < 6; i++) {
        const char *action = intent(tags[i]);
        if (!action || strcmp(action, actions[i]))
            return 1;
    }
    if (intent("") || intent("UNKNOWN") || intent("play"))
        return 1;
    dry_run = 1;
    event_clock_ms = 100;
    dispatch("PLAY");
    event_clock_ms = 1599;
    dispatch("PAUSE");
    if (events != 1 || strcmp(last_intent, "play"))
        return 1;
    event_clock_ms = 1600;
    dispatch("PAUSE");
    dispatch("PLAY");
    dispatch("UNKNOWN");
    if (events != 2 || strcmp(last_intent, "pause"))
        return 1;
    puts("Intent mapping and debounce checks passed");
    return 0;
}
int main(int argc, char **argv) {
#ifdef HWORB_INTENT_TEST
    (void)argc;
    (void)argv;
    return test_intents();
#else
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return test_intents();
    const char *base = "/usr/local/share/hw-orb-offline-voice/model", *wave = NULL;
    int threads = 2;
    unsigned seconds = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--model-dir") && i + 1 < argc)
            base = argv[++i];
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) {
            wave = argv[++i];
            dry_run = 1;
            standalone = 1;
        } else if (!strcmp(argv[i], "--standalone"))
            standalone = 1;
        else if (!strcmp(argv[i], "--dry-run"))
            dry_run = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc)
            threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gain") && i + 1 < argc)
            gain = atof(argv[++i]);
        else if (!strcmp(argv[i], "--threshold") && i + 1 < argc)
            keyword_threshold = (float)atof(argv[++i]);
        else if (!strcmp(argv[i], "--score") && i + 1 < argc)
            keyword_score = (float)atof(argv[++i]);
        else {
            fprintf(stderr, "Invalid argument\n");
            return 2;
        }
    }
    capture_device = getenv("HWORB_CAPTURE_DEVICE");
    if (!capture_device || !*capture_device)
        capture_device = "hw:0,1";
    if (threads < 1 || threads > 3 || !isfinite(gain) || gain < .25 || gain > 16 ||
        !isfinite(keyword_threshold) || keyword_threshold < .1f || keyword_threshold > .9f ||
        !isfinite(keyword_score) || keyword_score <= 0 || keyword_score > 10)
        return 2;
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGPIPE, SIG_IGN);
    umask(0077);
    setvbuf(stdout, NULL, _IOLBF, 0);
    int lock = -1;
    if (!dry_run) {
        mkdir(RUN, 0700);
        lock = open(RUN "/offline-voice.lock", O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0)
            return 3;
    }
    prctl(PR_SET_NAME, "orb-offline-asr", 0, 0, 0);
    started = ms();
    publish();
    if (!dry_run && !connect_ipc()) {
        snprintf(last_reason, sizeof last_reason, "ipc_bind");
        publish();
        return 4;
    }
    char encoder[512], decoder[512], joiner[512], tokens[512], keywords[512];
    if (strlen(base) > 450)
        return 2;
    snprintf(encoder, sizeof encoder, "%s/encoder.onnx", base);
    snprintf(decoder, sizeof decoder, "%s/decoder.onnx", base);
    snprintf(joiner, sizeof joiner, "%s/joiner.onnx", base);
    snprintf(tokens, sizeof tokens, "%s/tokens.txt", base);
    snprintf(keywords, sizeof keywords, "%s/keywords.txt", base);
    SherpaOnnxKeywordSpotterConfig c = {0};
    c.feat_config.sample_rate = 16000;
    c.feat_config.feature_dim = 80;
    c.model_config.transducer.encoder = encoder;
    c.model_config.transducer.decoder = decoder;
    c.model_config.transducer.joiner = joiner;
    c.model_config.tokens = tokens;
    c.model_config.provider = "cpu";
    c.model_config.num_threads = threads;
    c.max_active_paths = 4;
    c.num_trailing_blanks = 2;
    c.keywords_score = keyword_score;
    c.keywords_threshold = keyword_threshold;
    c.keywords_file = keywords;
    spotter = SherpaOnnxCreateKeywordSpotter(&c);
    int rc = 0;
    if (!spotter) {
        snprintf(last_reason, sizeof last_reason, "model_load");
        rc = 5;
        goto end;
    }
    if (wave) {
        struct stat st;
        if (stat(wave, &st) || st.st_size > 8 * 1024 * 1024) {
            rc = 2;
            goto end;
        }
        const SherpaOnnxWave *w = SherpaOnnxReadWave(wave);
        if (!w) {
            rc = 2;
            goto end;
        }
        if (w->sample_rate < 8000 || w->sample_rate > 192000) {
            SherpaOnnxFreeWave(w);
            rc = 2;
            goto end;
        }
        stream = SherpaOnnxCreateKeywordStream(spotter);
        if (!stream) {
            SherpaOnnxFreeWave(w);
            rc = 5;
            goto end;
        }
        snprintf(phase, sizeof phase, "fixture");
        for (int pos = 0; alive && pos < w->num_samples; pos += N) {
            int n = w->num_samples - pos;
            if (n > N)
                n = N;
            feed(w->samples + pos, n, w->sample_rate, (uint64_t)(pos + n) * 1000 / w->sample_rate,
                 0);
            queue.frames++;
            queue.audio_seconds += (double)n / w->sample_rate;
        }
        int tail_count = w->sample_rate * 3 / 5;
        float *tail = calloc((size_t)tail_count, sizeof(float));
        if (tail) {
            feed(tail, tail_count, w->sample_rate, (uint64_t)w->num_samples * 1000 / w->sample_rate,
                 1);
            free(tail);
        } else
            rc = 5;
        SherpaOnnxFreeWave(w);
    } else
        rc = capture(seconds);
end:
    if (stream)
        SherpaOnnxDestroyOnlineStream(stream);
    if (spotter)
        SherpaOnnxDestroyKeywordSpotter(spotter);
    snprintf(phase, sizeof phase, rc ? "error" : "stopped");
    publish();
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    printf("{\"summary\":true,\"events\":%u,\"accepted\":%u,\"frames\":%u,\"phrases\":%u,\"vad_"
           "dropped\":%u,\"audio_seconds\":%.3f,\"decode_audio_seconds\":%.3f,\"decode_ms\":%.1f,"
           "\"max_rss_kib\":%ld,\"exit\":%d}\n",
           events, accepted, queue.frames, phrase_count, queue.dropped, queue.audio_seconds,
           decode_audio_us / 1000000.0, decode_us / 1000.0, u.ru_maxrss, rc);
    if (ipc >= 0)
        close(ipc);
    if (client_path[0])
        unlink(client_path);
    if (lock >= 0)
        close(lock);
    return rc;
#endif
}
