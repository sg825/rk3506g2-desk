/* SPDX-License-Identifier: MIT
 * One-shot bounded HTTPS weather request. No daemon, credentials or location
 * tracking. Use only explicitly configured coordinates.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <inttypes.h>
#ifndef WEATHER_NO_CURL
#include <curl/curl.h>
#endif
#include "weather-data.h"
#define BODY_LIMIT 8192u
#define TOKEN_LIMIT 128
struct token {
    size_t start, end;
    int next, type;
};
struct parser {
    const char *s;
    size_t length, pos;
    int count;
    struct token t[TOKEN_LIMIT];
};
static void space(struct parser *p) {
    while (p->pos < p->length && strchr(" \r\n\t", p->s[p->pos]))
        ++p->pos;
}
static int digit(char c) { return c >= '0' && c <= '9'; }
static int value(struct parser *p, unsigned depth) {
    space(p);
    if (depth > 8 || p->pos >= p->length || p->count == TOKEN_LIMIT)
        return -1;
    int index = p->count++;
    struct token *t = &p->t[index];
    t->start = p->pos;
    t->type = p->s[p->pos++];
    if (t->type == '"') {
        for (;;) {
            if (p->pos >= p->length)
                return -1;
            unsigned char c = p->s[p->pos++];
            if (c == '"')
                break;
            if (c < 32)
                return -1;
            if (c == '\\') {
                if (p->pos >= p->length)
                    return -1;
                c = p->s[p->pos++];
                if (c == 'u') {
                    for (unsigned n = 0; n < 4; ++n)
                        if (p->pos >= p->length || !isxdigit((unsigned char)p->s[p->pos++]))
                            return -1;
                } else if (!strchr("\"\\/bfnrt", c))
                    return -1;
            }
        }
    } else if (t->type == '{' || t->type == '[') {
        char close = t->type == '{' ? '}' : ']';
        space(p);
        if (p->pos < p->length && p->s[p->pos] == close)
            ++p->pos;
        else
            for (;;) {
                if (t->type == '{') {
                    space(p);
                    if (p->pos >= p->length || p->s[p->pos] != '"' || value(p, depth + 1) < 0)
                        return -1;
                    space(p);
                    if (p->pos >= p->length || p->s[p->pos++] != ':')
                        return -1;
                }
                if (value(p, depth + 1) < 0)
                    return -1;
                space(p);
                if (p->pos >= p->length)
                    return -1;
                char c = p->s[p->pos++];
                if (c == close)
                    break;
                if (c != ',')
                    return -1;
            }
    } else {
        p->pos = t->start;
        const char *literal = t->type == 'n'   ? "null"
                              : t->type == 't' ? "true"
                              : t->type == 'f' ? "false"
                                               : NULL;
        if (literal) {
            size_t n = strlen(literal);
            if (n > p->length - p->pos || memcmp(p->s + p->pos, literal, n))
                return -1;
            p->pos += n;
        } else {
            if (p->s[p->pos] == '-')
                ++p->pos;
            if (p->pos >= p->length || !digit(p->s[p->pos]))
                return -1;
            if (p->s[p->pos] == '0')
                ++p->pos;
            else
                while (p->pos < p->length && digit(p->s[p->pos]))
                    ++p->pos;
            if (p->pos < p->length && p->s[p->pos] == '.') {
                ++p->pos;
                size_t start = p->pos;
                while (p->pos < p->length && digit(p->s[p->pos]))
                    ++p->pos;
                if (p->pos == start)
                    return -1;
            }
            if (p->pos < p->length && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
                ++p->pos;
                if (p->pos < p->length && (p->s[p->pos] == '+' || p->s[p->pos] == '-'))
                    ++p->pos;
                size_t start = p->pos;
                while (p->pos < p->length && digit(p->s[p->pos]))
                    ++p->pos;
                if (p->pos == start)
                    return -1;
            }
        }
        if (p->pos < p->length && !strchr(",]} \r\n\t", p->s[p->pos]))
            return -1;
    }
    t->end = p->pos;
    t->next = p->count;
    return index;
}
static int string_equal(const struct parser *p, int index, const char *expected) {
    if (index < 0 || p->t[index].type != '"')
        return 0;
    const struct token *t = &p->t[index];
    char text[80];
    size_t used = 0;
    for (size_t i = t->start + 1; i < t->end - 1; ++i) {
        unsigned c = (unsigned char)p->s[i];
        if (c == '\\') {
            c = (unsigned char)p->s[++i];
            if (c == 'u') {
                char hex[5];
                memcpy(hex, p->s + i + 1, 4);
                hex[4] = 0;
                i += 4;
                c = (unsigned)strtoul(hex, NULL, 16);
                if (c >= 0x80) {
                    if (c > 0x7ff || used + 2 >= sizeof text)
                        return 0;
                    text[used++] = (char)(0xc0 | (c >> 6));
                    c = 0x80 | (c & 63);
                }
            } else if (strchr("bfnrt", c))
                return 0;
        }
        if (c == 0 || used + 1 >= sizeof text)
            return 0;
        text[used++] = (char)c;
    }
    text[used] = 0;
    return !strcmp(text, expected);
}
static int member(const struct parser *p, int object, const char *key) {
    if (object < 0 || p->t[object].type != '{')
        return -1;
    int found = -1;
    for (int i = object + 1; i < p->t[object].next;) {
        int v = i + 1;
        if (v >= p->t[object].next)
            return -1;
        if (string_equal(p, i, key)) {
            if (found >= 0)
                return -1;
            found = v;
        }
        i = p->t[v].next;
    }
    return found;
}
static int number(const struct parser *p, int index, double *out) {
    if (index < 0 || !(p->t[index].type == '-' || digit((char)p->t[index].type)))
        return 0;
    const struct token *t = &p->t[index];
    size_t n = t->end - t->start;
    if (n >= 64)
        return 0;
    char text[64], *end;
    memcpy(text, p->s + t->start, n);
    text[n] = 0;
    errno = 0;
    double d = strtod(text, &end);
    if (errno || *end || !isfinite(d))
        return 0;
    *out = d;
    return 1;
}
static int decode(const char *body, size_t length, struct weather_data *out, const double *site) {
    if (!body || !out || length == 0 || length > BODY_LIMIT || memchr(body, 0, length))
        return 0;
    struct parser p = {.s = body, .length = length};
    int root = value(&p, 0);
    space(&p);
    if (root != 0 || p.pos != length || p.t[root].type != '{')
        return 0;
    int current = member(&p, root, "current"), units = member(&p, root, "current_units");
    const char *keys[] = {"time",           "temperature_2m",       "relative_humidity_2m",
                          "wind_speed_10m", "apparent_temperature", "weather_code",
                          "is_day"};
    const char *unit_values[] = {"unixtime", "°C", "%", "km/h", "°C", "wmo code", ""};
    double v[7], offset, lat, lon;
    if (!number(&p, member(&p, root, "utc_offset_seconds"), &offset) || offset != 0 ||
        !number(&p, member(&p, root, "latitude"), &lat) || fabs(lat) > 90 ||
        !number(&p, member(&p, root, "longitude"), &lon) || fabs(lon) > 180)
        return 0;
    if (site && (fabs(lat - site[0]) > 0.5 || fabs(remainder(lon - site[1], 360.0)) > 0.5))
        return 0;
    for (unsigned i = 0; i < 7; ++i)
        if (!number(&p, member(&p, current, keys[i]), &v[i]) ||
            !string_equal(&p, member(&p, units, keys[i]), unit_values[i]))
            return 0;
    if (v[0] < 946684800 || v[0] > 4102444800.0 || floor(v[0]) != v[0] || v[1] < -90 || v[1] > 65 ||
        v[2] < 0 || v[2] > 100 || floor(v[2]) != v[2] || v[3] < 0 || v[3] > 500 || v[4] < -120 ||
        v[4] > 85 || v[5] < 0 || v[5] > 99 || floor(v[5]) != v[5] || (v[6] != 0 && v[6] != 1))
        return 0;
    struct weather_data d = {(int64_t)v[0],
                             (int)lround(v[1] * 10),
                             (int)v[2],
                             (int)lround(v[3] * 10),
                             (int)lround(v[4] * 10),
                             (int)v[5],
                             (int)v[6]};
    if (!weather_valid(&d))
        return 0;
    *out = d;
    return 1;
}
static void emit(const struct weather_data *d) {
    printf("W1\t%" PRId64 "\t%d\t%d\t%d\t%d\t%d\t%d\n", d->unix_seconds, d->temp_tenths,
           d->humidity, d->wind_tenths_kmh, d->apparent_tenths, d->code, d->is_day);
}
static int parse_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 1;
    char data[BODY_LIMIT + 1];
    size_t n = fread(data, 1, sizeof data, f);
    int failed = ferror(f);
    fclose(f);
    struct weather_data d;
    if (failed || !decode(data, n, &d, NULL))
        return 1;
    emit(&d);
    return 0;
}
static int selftest(void);
#ifndef WEATHER_NO_CURL
struct body {
    char data[BODY_LIMIT + 1];
    size_t used;
};
static size_t receive(void *ptr, size_t size, size_t count, void *opaque) {
    struct body *b = opaque;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t n = size * count;
    if (n > BODY_LIMIT - b->used)
        return 0;
    memcpy(b->data + b->used, ptr, n);
    b->used += n;
    b->data[b->used] = 0;
    return n;
}
static int fetch(void) {
    double site[2];
    if (!weather_site(site)) {
        fputs("weather: configure latitude and longitude before fetching\n", stderr);
        return 2;
    }
    char url[512];
    int length = snprintf(url, sizeof url,
                          "https://api.open-meteo.com/v1/forecast?latitude=%.6f&longitude=%.6f"
                          "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
                          "weather_code,is_day,wind_speed_10m"
                          "&temperature_unit=celsius&wind_speed_unit=kmh&timeformat=unixtime&"
                          "timezone=GMT&forecast_days=1",
                          site[0], site[1]);
    if (length <= 0 || (size_t)length >= sizeof url)
        return 1;
    struct body *b = calloc(1, sizeof *b);
    if (!b)
        return 1;
    CURL *curl = curl_easy_init();
    if (!curl) {
        free(b);
        return 1;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, b);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "HWOrb-Weather/1.0");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    struct weather_data d;
    int ok = result == CURLE_OK && status == 200 && decode(b->data, b->used, &d, site);
    free(b);
    if (!ok) {
        fprintf(stderr, "weather: HTTPS/HTTP/data failure (curl=%d http=%ld)\n", result, status);
        return 1;
    }
    emit(&d);
    return 0;
}
#endif
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return selftest();
    if (argc == 3 && !strcmp(argv[1], "--parse"))
        return parse_file(argv[2]);
    if (argc != 1) {
        fputs("usage: hw-orb-weather-fetch\n", stderr);
        return 2;
    }
#ifdef WEATHER_NO_CURL
    fputs("host parser test build has no network client\n", stderr);
    return 2;
#else
    return fetch();
#endif
}

static int selftest(void) {
    struct weather_data d = {0}, original = {0};
    double site[2];
    if (unsetenv("HWORB_WEATHER_LAT") || unsetenv("HWORB_WEATHER_LON") || weather_site(site))
        return 1;
    if (setenv("HWORB_WEATHER_LAT", "NaN", 1) || setenv("HWORB_WEATHER_LON", "0", 1) ||
        weather_site(site))
        return 1;
    if (setenv("HWORB_WEATHER_LAT", "91", 1) || weather_site(site))
        return 1;
    if (setenv("HWORB_WEATHER_LAT", "0", 1) || !weather_site(site))
        return 1;
    if (setenv("HWORB_WEATHER_LON", "181", 1) || weather_site(site))
        return 1;
    if (setenv("HWORB_WEATHER_LON", "0&x=y", 1) || weather_site(site))
        return 1;
    const char *line = "W1\t1793983500\t-32\t96\t33\t-44\t97\t0\n";
    if (!weather_parse_line(line, strlen(line), &d) || d.temp_tenths != -32 || d.code != 97)
        return 1;
    original = d;
    const char *bad[] = {"W1\t1793983500\t1\t101\t3\t4\t0\t1\n",
                         "W1\t1793983500\t1\t50\t-1\t4\t0\t1\n",
                         "W1\t1793983500\t1\t50\t3\t4\t0\t2\n",
                         "W1\t1793983500\t1\t50\t3\t4\t0\t1\nextra",
                         "W1\t99999999999999999999999\t1\t50\t3\t4\t0\t1",
                         "W1\t1793983500\tNaN\t50\t3\t4\t0\t1",
                         "W1\t1793983500\t1\t50\t3\t4\t0",
                         "W1\t1793983500\t1\t50\t3\t4\t0\t1\t2"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        if (weather_parse_line(bad[i], strlen(bad[i]), &d) || memcmp(&d, &original, sizeof d))
            return 1;
    if (strcmp(weather_code_text(97), "强雷暴") || strcmp(weather_code_text(4), "未知天气"))
        return 1;
    const int boundary[] = {11, 58, 123, 198, 288, 389, 501, 620, 749, 882, 1026, 1178};
    for (unsigned i = 0; i < sizeof boundary / sizeof boundary[0]; ++i)
        if (weather_beaufort(boundary[i] - 1) != (int)i ||
            weather_beaufort(boundary[i]) != (int)i + 1)
            return 1;
    if (weather_beaufort(-1) != -1 || weather_beaufort(5000) != 12)
        return 1;
    puts("weather protocol/range/unknown-code/Beaufort boundary tests passed");
    return 0;
}
