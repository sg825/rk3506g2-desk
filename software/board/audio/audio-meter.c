/* SPDX-License-Identifier: MIT
 * PCM is consumed in memory only. stdout carries bounded measurements, not audio.
 */
#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#define N 512
#define BANDS 24
#define WAVE 64
static volatile sig_atomic_t running = 1;
static void stop(int s) {
    (void)s;
    running = 0;
}
static void fft(double *re, double *im) {
    for (unsigned i = 1, j = 0; i < N; i++) {
        unsigned bit = N >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (unsigned len = 2; len <= N; len <<= 1) {
        double a = -6.283185307179586 / len, wr0 = cos(a), wi0 = sin(a);
        for (unsigned i = 0; i < N; i += len) {
            double wr = 1, wi = 0;
            for (unsigned j = 0; j < len / 2; j++) {
                unsigned x = i + j, y = x + len / 2;
                double r = re[y] * wr - im[y] * wi, v = re[y] * wi + im[y] * wr;
                re[y] = re[x] - r;
                im[y] = im[x] - v;
                re[x] += r;
                im[x] += v;
                double nr = wr * wr0 - wi * wi0;
                wi = wr * wi0 + wi * wr0;
                wr = nr;
            }
        }
    }
}
struct result {
    int rms, peak, zero, clip, band[BANDS], wave[WAVE];
};
static double energy(const int32_t *pcm, int channel) {
    double mean = 0, e = 0;
    for (int i = 0; i < N; i++)
        mean += (double)pcm[i * 2 + channel] / 2147483648.0;
    mean /= N;
    for (int i = 0; i < N; i++) {
        double x = (double)pcm[i * 2 + channel] / 2147483648.0 - mean;
        e += x * x;
    }
    return e;
}
static int db10(double x) { return x > 1e-6 ? (int)lround(200 * log10(x)) : -1200; }
static void analyze(const int32_t *pcm, int channel, struct result *out) {
    double re[N], im[N] = {0}, mean = 0, sum = 0, peak = 0;
    int nonzero = 0;
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < N; i++)
        mean += (double)pcm[i * 2 + channel] / 2147483648.0;
    mean /= N;
    for (int i = 0; i < N; i++) {
        int32_t raw = pcm[i * 2 + channel];
        double value = (double)raw / 2147483648.0, x = value - mean;
        nonzero |= raw != 0;
        sum += x * x;
        if (fabs(x) > peak)
            peak = fabs(x);
        if (fabs(value) >= 0.98)
            out->clip++;
        re[i] = x * (0.5 - 0.5 * cos(6.283185307179586 * i / (N - 1)));
    }
    out->zero = !nonzero;
    out->rms = db10(sqrt(sum / N));
    out->peak = db10(peak);
    for (int i = 0; i < WAVE; i++) {
        double x = (double)pcm[(i * N / WAVE) * 2 + channel] / 2147483648.0 - mean;
        out->wave[i] = (int)lround(x * 32767);
    }
    fft(re, im);
    for (int b = 0; b < BANDS; b++) {
        int lo = (int)floor(60 * pow(125.0, (double)b / BANDS) * N / 16000),
            hi = (int)ceil(60 * pow(125.0, (double)(b + 1) / BANDS) * N / 16000);
        if (lo < 1)
            lo = 1;
        if (hi <= lo)
            hi = lo + 1;
        if (hi > N / 2)
            hi = N / 2;
        double strongest = 0;
        for (int k = lo; k < hi; k++) {
            double a = hypot(re[k], im[k]) * 4 / N;
            if (a > strongest)
                strongest = a;
        }
        int level = (db10(strongest) + 900) * 1000 / 900;
        out->band[b] = level < 0 ? 0 : level > 1000 ? 1000 : level;
    }
}
static int self_test(void) {
    int32_t pcm[N * 2] = {0};
    struct result r;
    analyze(pcm, 0, &r);
    if (r.rms != -1200 || !r.zero)
        return 1;
    for (int i = 0; i < N; i++)
        pcm[i * 2] = (int32_t)(sin(6.283185307179586 * 1000 * i / 16000) * 1073741824.0);
    analyze(pcm, 0, &r);
    if (r.rms < -92 || r.rms > -89 || r.zero || r.clip)
        return 2;
    int best = 0;
    for (int i = 1; i < BANDS; i++)
        if (r.band[i] > r.band[best])
            best = i;
    if (best < 12 || best > 15)
        return 3;
    printf("{\"silence\":true,\"sine_1kHz_rms_dbfs\":%.1f,\"peak_band\":%d,\"passed\":true}\n",
           r.rms / 10.0, best);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--self-test"))
        return self_test();
    unsigned limit = 0;
    if (argc > 2 && !strcmp(argv[1], "--frames"))
        limit = (unsigned)strtoul(argv[2], NULL, 10);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    signal(SIGPIPE, stop);
    setvbuf(stdout, NULL, _IOLBF, 0);
    snd_pcm_t *pcm = NULL;
    int err = snd_pcm_open(&pcm, "hw:0,1", SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (err < 0) {
        printf("ERROR OPEN %d\n", err);
        return 1;
    }
    err = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S32_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, 16000, 0,
                             128000);
    if (err < 0) {
        printf("ERROR PARAMS %d\n", err);
        snd_pcm_close(pcm);
        return 1;
    }
    err = snd_pcm_start(pcm);
    if (err < 0) {
        printf("ERROR START %d\n", err);
        snd_pcm_close(pcm);
        return 1;
    }
    int32_t samples[N * 2];
    unsigned used = 0, seq = 0, zero_frames = 0;
    int channel = 0;
    while (running && (!limit || seq < limit)) {
        snd_pcm_sframes_t got = snd_pcm_readi(pcm, samples + used * 2, N - used);
        if (got == -EAGAIN) {
            snd_pcm_wait(pcm, 100);
            continue;
        }
        if (got < 0) {
            if (snd_pcm_recover(pcm, (int)got, 1) < 0) {
                printf("ERROR READ %ld\n", (long)got);
                break;
            }
            if (snd_pcm_state(pcm) == SND_PCM_STATE_PREPARED)
                snd_pcm_start(pcm);
            used = 0;
            continue;
        }
        if (!got)
            continue;
        used += (unsigned)got;
        if (used < N)
            continue;
        used = 0;
        double e0 = energy(samples, 0), e1 = energy(samples, 1);
        if (!seq)
            channel = e1 > e0 ? 1 : 0;
        else if (channel == 0 && e1 > e0 * 4 + 1e-10)
            channel = 1;
        else if (channel == 1 && e0 > e1 * 4 + 1e-10)
            channel = 0;
        struct result r;
        analyze(samples, channel, &r);
        zero_frames = r.zero ? zero_frames + 1 : 0;
        printf("AUDIO 1 %u %d %d %d %u %d", ++seq, channel, r.rms, r.peak, zero_frames, r.clip);
        for (int i = 0; i < BANDS; i++)
            printf(" %d", r.band[i]);
        for (int i = 0; i < WAVE; i++)
            printf(" %d", r.wave[i]);
        putchar('\n');
        if (ferror(stdout))
            break;
    }
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
    memset(samples, 0, sizeof(samples));
    return 0;
}
