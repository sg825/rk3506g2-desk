/* SPDX-License-Identifier: MIT
 * Bounded public-market-data reader. HTTPS verification is never disabled.
 * Provider endpoint: https://push2his.eastmoney.com/api/qt/stock/kline/get
 * This is a public website endpoint, not a guaranteed exchange data feed.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#ifndef STOCK_NO_CURL
#include <curl/curl.h>
#endif
#include "stock-data.h"
#define BODY_LIMIT (256 * 1024)
struct body {
    char *data;
    size_t used;
};
struct token {
    int start, end, next, type;
};
struct parser {
    const char *s;
    size_t length, pos;
    struct token tokens[1024];
    int count;
};
static void whitespace(struct parser *p) {
    while (p->pos < p->length && isspace((unsigned char)p->s[p->pos]))
        p->pos++;
}
static int parse_value(struct parser *p, int depth) {
    whitespace(p);
    if (depth > 12 || p->pos >= p->length || p->count >= 1024)
        return -1;
    int t = p->count++;
    struct token *v = &p->tokens[t];
    v->start = (int)p->pos;
    v->type = p->s[p->pos++];
    if (v->type == '"') {
        while (p->pos < p->length) {
            unsigned char c = p->s[p->pos++];
            if (c == '"')
                goto done;
            if (c < 32)
                return -1;
            if (c == '\\') {
                if (p->pos >= p->length)
                    return -1;
                c = p->s[p->pos++];
                if (c == 'u') {
                    for (int n = 0; n < 4; n++)
                        if (p->pos >= p->length || !isxdigit((unsigned char)p->s[p->pos++]))
                            return -1;
                } else if (!strchr("\"\\/bfnrt", c))
                    return -1;
            }
        }
        return -1;
    } else if (v->type == '{' || v->type == '[') {
        char close = v->type == '{' ? '}' : ']';
        whitespace(p);
        if (p->pos < p->length && p->s[p->pos] == close) {
            p->pos++;
            goto done;
        }
        for (;;) {
            if (v->type == '{') {
                whitespace(p);
                if (p->pos >= p->length || p->s[p->pos] != '"' || parse_value(p, depth + 1) < 0)
                    return -1;
                whitespace(p);
                if (p->pos >= p->length || p->s[p->pos++] != ':')
                    return -1;
            }
            if (parse_value(p, depth + 1) < 0)
                return -1;
            whitespace(p);
            if (p->pos >= p->length)
                return -1;
            char c = p->s[p->pos++];
            if (c == close)
                break;
            if (c != ',')
                return -1;
        }
    } else {
        while (p->pos < p->length && !strchr(",]} \r\n\t", p->s[p->pos]))
            p->pos++;
    }
done:
    v->end = (int)p->pos;
    v->next = p->count;
    return t;
}
static int equals(struct parser *p, int t, const char *s) {
    struct token *v = &p->tokens[t];
    return v->type == '"' && v->end - v->start == (int)strlen(s) + 2 &&
           !memcmp(p->s + v->start + 1, s, strlen(s));
}
static int member(struct parser *p, int t, const char *name) {
    if (t < 0 || p->tokens[t].type != '{')
        return -1;
    int found = -1;
    for (int i = t + 1; i < p->tokens[t].next;) {
        int value = i + 1;
        if (value >= p->tokens[t].next)
            return -1;
        if (equals(p, i, name)) {
            if (found >= 0)
                return -1;
            found = value;
        }
        i = p->tokens[value].next;
    }
    return found;
}
static int token_text(struct parser *p, int t, char *out, size_t capacity) {
    if (t < 0 || p->tokens[t].type != '"')
        return -1;
    size_t used = 0;
    int end = p->tokens[t].end - 1;
    for (int i = p->tokens[t].start + 1; i < end; i++) {
        unsigned c = (unsigned char)p->s[i];
        if (c == '\\') {
            c = p->s[++i];
            if (c == 'u') {
                char code[5];
                memcpy(code, p->s + i + 1, 4);
                code[4] = 0;
                i += 4;
                unsigned u = (unsigned)strtoul(code, NULL, 16);
                if (u >= 0xd800 && u <= 0xdfff)
                    return -1;
                if (u > 0x7ff) {
                    if (used + 3 >= capacity)
                        return -1;
                    out[used++] = 0xe0 | (u >> 12);
                    out[used++] = 0x80 | ((u >> 6) & 63);
                    out[used++] = 0x80 | (u & 63);
                    continue;
                }
                if (u > 0x7f) {
                    if (used + 2 >= capacity)
                        return -1;
                    out[used++] = 0xc0 | (u >> 6);
                    out[used++] = 0x80 | (u & 63);
                    continue;
                }
                c = u;
            } else if (c == 'n' || c == 'r' || c == 't' || c == 'b' || c == 'f')
                c = ' ';
        }
        if (c < 32 || c == 127)
            c = ' ';
        if (used + 1 >= capacity)
            return -1;
        out[used++] = (char)c;
    }
    out[used] = 0;
    return (int)used;
}
static int minute_stamp_valid(const char *s) {
    if (!stock_date_valid(s) || strlen(s) != 16)
        return 0;
    int year, month, day, hour, minute;
    if (sscanf(s, "%4d-%2d-%2d %2d:%2d", &year, &month, &day, &hour, &minute) != 5 || year < 2000 ||
        year > 2100 || month < 1 || month > 12)
        return 0;
    const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int maximum =
        days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    if (day < 1 || day > maximum || hour < 0 || hour > 23 || minute < 0 || minute > 59)
        return 0;
    int m = hour * 60 + minute;
    return (m >= 570 && m <= 690) || (m >= 780 && m <= 900);
}
static int parse_csv(char *line, struct stock_bar *b, int interval) {
    char *fields[16];
    int count = 1;
    fields[0] = line;
    for (char *p = line; *p; p++)
        if (*p == ',') {
            if (count == 16)
                return -1;
            *p = 0;
            fields[count++] = p + 1;
        }
    if (count < 6 || (interval == 1 && count != 8) || !fields[0][0] ||
        strlen(fields[0]) >= sizeof(b->date))
        return -1;
    strcpy(b->date, fields[0]);
    double *values[] = {&b->open, &b->close, &b->high, &b->low, &b->volume};
    for (int i = 0; i < 5; i++) {
        const char *part = fields[i + 1];
        if (!*part || isspace((unsigned char)*part))
            return -1;
        char *end;
        errno = 0;
        *values[i] = strtod(part, &end);
        if (errno || *end || !isfinite(*values[i]))
            return -1;
        if (i < 4 && (*values[i] < 0.0001 || *values[i] > 10000000))
            return -1;
        if (i == 4 && (*values[i] < 0 || *values[i] > 1e15))
            return -1;
    }
    if (interval == 1 && !minute_stamp_valid(b->date))
        return -1;
    return stock_bar_valid(b) ? 0 : -1;
}
static int numeric_token(struct parser *p, int t, double *out) {
    if (t < 0 || p->tokens[t].type == '"')
        return 0;
    int n = p->tokens[t].end - p->tokens[t].start;
    if (n <= 0 || n >= 64)
        return 0;
    char b[64], *end;
    memcpy(b, p->s + p->tokens[t].start, (size_t)n);
    b[n] = 0;
    errno = 0;
    double v = strtod(b, &end);
    if (errno || end == b || *end || !isfinite(v))
        return 0;
    *out = v;
    return 1;
}
static int decode(const char *body, size_t length, struct stock_data *out) {
    if (!body || !length || length > BODY_LIMIT || memchr(body, 0, length))
        return -1;
    struct parser p = {.s = body, .length = length};
    int root = parse_value(&p, 0);
    whitespace(&p);
    if (root != 0 || p.pos != length)
        return -1;
    int data = member(&p, root, "data"), name = member(&p, data, "name"),
        bars = member(&p, data, out->interval == 1 ? "trends" : "klines");
    double rc, market;
    char symbol[16];
    if (!numeric_token(&p, member(&p, root, "rc"), &rc) || rc != 0 ||
        token_text(&p, member(&p, data, "code"), symbol, sizeof(symbol)) != 6 ||
        strcmp(symbol, out->code + 2) || !numeric_token(&p, member(&p, data, "market"), &market) ||
        market != (out->code[1] == 'h'))
        return -1;
    if (token_text(&p, name, out->name, sizeof(out->name)) <= 0 || bars < 0 ||
        p.tokens[bars].type != '[')
        return -1;
    if (out->interval == 1) {
        double stamp, previous;
        if (!numeric_token(&p, member(&p, data, "preClose"), &previous) || previous < 0.0001 ||
            previous > 10000000 || !numeric_token(&p, member(&p, data, "time"), &stamp) ||
            stamp < 946684800 || stamp > LONG_MAX || floor(stamp) != stamp)
            return -1;
        time_t now = time(NULL);
        if (now >= 946684800 && stamp > (double)now + 300)
            return -1;
        out->prev_close = previous;
        out->provider_time = (long)stamp;
    }
    out->count = 0;
    for (int i = bars + 1; i < p.tokens[bars].next; i = p.tokens[i].next) {
        if (out->count >= STOCK_MAX_BARS)
            return -1;
        char line[512];
        if (token_text(&p, i, line, sizeof(line)) < 0 ||
            parse_csv(line, &out->bars[out->count], out->interval))
            return -1;
        if (out->count && strcmp(out->bars[out->count - 1].date, out->bars[out->count].date) >= 0)
            return -1;
        if (out->interval == 1 && out->count &&
            strncmp(out->bars[0].date, out->bars[out->count].date, 10))
            return -1;
        out->count++;
    }
    if (out->interval == 1 && out->count) {
        time_t stamp = (time_t)out->provider_time + 8 * 3600;
        struct tm calendar;
        char latest[20];
        if (!gmtime_r(&stamp, &calendar) ||
            !strftime(latest, sizeof(latest), "%Y-%m-%d %H:%M", &calendar) ||
            strcmp(out->bars[out->count - 1].date, latest) > 0)
            return -1;
    }
    return out->count ? 0 : -1;
}
#ifndef STOCK_NO_CURL
static size_t receive(void *ptr, size_t size, size_t count, void *opaque) {
    struct body *body = opaque;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t n = size * count;
    if (n > BODY_LIMIT - body->used)
        return 0;
    memcpy(body->data + body->used, ptr, n);
    body->used += n;
    body->data[body->used] = 0;
    return n;
}
#endif
static int selftest(void) {
    struct stock_data data = {.code = "sh000001", .interval = 60};
    const char *good = "{\"rc\":0,\"data\":{\"code\":\"000001\",\"market\":1,\"name\":"
                       "\"\\u6d4b\\u8bd5\",\"klines\":[\"2026-11-06 "
                       "10:30,10,11,12,9,100,0\",\"2026-11-06 11:30,11,10,12,9,220,0\"]}}";
    if (decode(good, strlen(good), &data) || data.count != 2 || strcmp(data.name, "测试") ||
        data.bars[1].close != 10)
        return 1;
    const char *bad = "{\"rc\":0,\"data\":{\"code\":\"000001\",\"market\":1,\"name\":\"X\","
                      "\"klines\":[\"2026-11-06,10,11,9,8,100\"]}}";
    if (!decode(bad, strlen(bad), &data) || !decode(good, strlen(good) - 1, &data))
        return 1;
    if (!stock_valid_code("sh600000") || !stock_valid_code("sz000001") ||
        stock_valid_code("sh600000;id") || stock_valid_code("us123456") || stock_valid_interval(0))
        return 1;
    if (!stock_valid_interval(1) || !minute_stamp_valid("2026-11-06 09:30") ||
        !minute_stamp_valid("2026-11-06 15:00") || minute_stamp_valid("2026-11-06 12:00") ||
        minute_stamp_valid("2026-02-30 09:30"))
        return 1;
    puts("stock parser/code/range/minute-session self-test passed");
    return 0;
}
static void emit(const struct stock_data *data) {
    printf("META\t%s\t%d\t%s\t%ld", data->code, data->interval, data->name, data->fetched);
    if (data->interval == 1)
        printf("\t%.4f\t%ld", data->prev_close, data->provider_time);
    putchar('\n');
    for (int i = 0; i < data->count; i++) {
        const struct stock_bar *b = &data->bars[i];
        printf("BAR\t%s\t%.4f\t%.4f\t%.4f\t%.4f\t%.0f\n", b->date, b->open, b->close, b->high,
               b->low, b->volume);
    }
    printf("END\t%d\n", data->count);
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return selftest();
    int parse = argc == 5 && !strcmp(argv[1], "--parse");
    int first = parse ? 3 : 1;
    if ((argc != 3 && !parse) || !stock_valid_code(argv[first])) {
        puts("ERROR\t股票代码格式错误");
        return 2;
    }
    char *end;
    long interval = strtol(argv[first + 1], &end, 10);
    if (*end || interval < 1 || interval > 101 || !stock_valid_interval((int)interval)) {
        puts("ERROR\t周期无效");
        return 2;
    }
    struct stock_data data = {.interval = (int)interval, .fetched = (long)time(NULL)};
    strcpy(data.code, argv[first]);
    if (parse) {
        FILE *f = fopen(argv[2], "rb");
        if (!f)
            return 1;
        char *raw = malloc(BODY_LIMIT + 1);
        if (!raw) {
            fclose(f);
            return 1;
        }
        size_t n = fread(raw, 1, BODY_LIMIT + 1, f);
        int error = ferror(f);
        fclose(f);
        int bad = error || decode(raw, n, &data);
        free(raw);
        if (bad)
            return 1;
        emit(&data);
        return 0;
    }
#ifdef STOCK_NO_CURL
    fputs("host parser build has no network client\n", stderr);
    return 2;
#else
    char url[512];
    if (interval == 1)
        snprintf(url, sizeof(url),
                 "https://push2.eastmoney.com/api/qt/stock/trends2/"
                 "get?secid=%d.%s&fields1=f1,f2,f3,f4,f5,f6,f7,f8,f9,f10,f11,f12,f13&fields2=f51,"
                 "f52,f53,f54,f55,f56,f57,f58&ndays=1&iscr=0&iscca=0",
                 !strncmp(argv[first], "sh", 2) ? 1 : 0, argv[first] + 2);
    else
        snprintf(url, sizeof(url),
                 "https://push2his.eastmoney.com/api/qt/stock/kline/"
                 "get?secid=%d.%s&klt=%ld&fqt=1&lmt=80&end=20500101&fields1=f1,f2,f3,f4,f5,f6&"
                 "fields2=f51,f52,f53,f54,f55,f56",
                 !strncmp(argv[first], "sh", 2) ? 1 : 0, argv[first] + 2, interval);
    struct body body = {.data = malloc(BODY_LIMIT + 1)};
    if (!body.data)
        return 1;
    CURL *curl = curl_easy_init();
    if (!curl) {
        free(body.data);
        return 1;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "HWOrb/1.0");
    curl_easy_setopt(curl, CURLOPT_REFERER, "https://quote.eastmoney.com/");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK || status != 200) {
        printf("ERROR\t行情获取失败 (网络/TLS/HTTP %ld)\n", status);
        free(body.data);
        return 1;
    }
    if (decode(body.data, body.used, &data)) {
        puts("ERROR\t代码无数据或行情接口返回异常");
        free(body.data);
        return 1;
    }
    free(body.data);
    emit(&data);
    return 0;
#endif
}
