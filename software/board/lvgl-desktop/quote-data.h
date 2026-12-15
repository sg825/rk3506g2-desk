/* SPDX-License-Identifier: MIT */
#ifndef HW_ORB_QUOTE_DATA_H
#define HW_ORB_QUOTE_DATA_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#define QUOTE_MAX_RECORDS 15
#define QUOTE_OUTPUT_MAX 8192
struct quote_record {
    char code[9], name[64];
    double last, prev_close, change, pct;
    int64_t provider_time;
    int valid;
};
struct quote_batch {
    int count;
    struct quote_record quotes[QUOTE_MAX_RECORDS];
};

static inline int quote_valid_code(const char *code) {
    if (!code || strlen(code) != 8 || code[0] != 's' || (code[1] != 'h' && code[1] != 'z'))
        return 0;
    for (int i = 2; i < 8; ++i)
        if (code[i] < '0' || code[i] > '9')
            return 0;
    return 1;
}
static inline int quote_valid_name(const char *s) {
    if (!s || !s[0] || strlen(s) >= 64)
        return 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p++;
        unsigned n;
        if (c < 0x80) {
            if (c < 32 || c == 127)
                return 0;
            continue;
        }
        if (c >= 0xc2 && c <= 0xdf) {
            n = 1;
            c &= 31;
        } else if (c >= 0xe0 && c <= 0xef) {
            n = 2;
            c &= 15;
        } else if (c >= 0xf0 && c <= 0xf4) {
            n = 3;
            c &= 7;
        } else
            return 0;
        unsigned bytes = n;
        while (n--) {
            if ((*p & 0xc0) != 0x80)
                return 0;
            c = (c << 6) | (*p++ & 63);
        }
        if ((bytes == 1 && c < 0x80) || (bytes == 2 && c < 0x800) || (bytes == 3 && c < 0x10000) ||
            (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)
            return 0;
    }
    return 1;
}
static inline int quote_record_valid(const struct quote_record *q) {
    if (!q || !quote_valid_code(q->code) || !quote_valid_name(q->name) ||
        (q->valid != 0 && q->valid != 1))
        return 0;
    if (!q->valid)
        return q->last == 0 && q->prev_close == 0 && q->change == 0 && q->pct == 0 &&
               q->provider_time == 0;
    if (!isfinite(q->last) || !isfinite(q->prev_close) || !isfinite(q->change) ||
        !isfinite(q->pct) || q->last <= 0 || q->last > 10000000 || q->prev_close <= 0 ||
        q->prev_close > 10000000 || fabs(q->change) > 10000000 || fabs(q->pct) > 100000 ||
        q->provider_time < INT64_C(946684800) || q->provider_time > INT64_C(4102444800))
        return 0;
    /* Provider values are displayed rounded; tolerate at most two cents /
     * hundredths of a percentage point, not an arbitrary intrabar movement. */
    return fabs(q->last - q->prev_close - q->change) <= 0.021 &&
           fabs((q->last / q->prev_close - 1.0) * 100.0 - q->pct) <= 0.021;
}
static inline int quote_integer(const char *s, int64_t *out) {
    if (!s || !*s)
        return 0;
    int negative = *s == '-';
    if (negative)
        ++s;
    if (!*s)
        return 0;
    int64_t n = 0;
    unsigned digits = 0;
    while (*s) {
        if (*s < '0' || *s > '9' || ++digits > 13)
            return 0;
        n = n * 10 + (*s++ - '0');
    }
    *out = negative ? -n : n;
    return 1;
}
static inline int quote_split(char *s, char **fields, unsigned maximum) {
    unsigned n = 1;
    fields[0] = s;
    while (*s) {
        if (*s == '\t') {
            if (n == maximum)
                return -1;
            *s = 0;
            fields[n++] = s + 1;
        }
        ++s;
    }
    return (int)n;
}
/* Q1 count, Q rows, END count. The four numeric quotes are integer 1/10000
 * units in the wire protocol. Commit only after all rows and END validate. */
static inline int quote_parse_batch(const char *text, size_t length, struct quote_batch *out) {
    if (!text || !out || !length || length > QUOTE_OUTPUT_MAX || memchr(text, 0, length))
        return 0;
    struct quote_batch batch = {0};
    size_t offset = 0;
    int phase = 0, expected = 0;
    while (offset < length) {
        const char *end = memchr(text + offset, '\n', length - offset);
        if (!end)
            return 0;
        size_t size = (size_t)(end - text) - offset;
        if (size && text[offset + size - 1] == '\r')
            --size;
        if (!size || size >= 256)
            return 0;
        char line[256], *f[10];
        memcpy(line, text + offset, size);
        line[size] = 0;
        offset = (size_t)(end - text) + 1;
        int count = quote_split(line, f, 10);
        int64_t n;
        if (!phase) {
            if (count != 2 || strcmp(f[0], "Q1") || !quote_integer(f[1], &n) || n < 1 ||
                n > QUOTE_MAX_RECORDS)
                return 0;
            expected = (int)n;
            phase = 1;
            continue;
        }
        if (count == 2 && !strcmp(f[0], "END")) {
            if (!quote_integer(f[1], &n) || n != expected || batch.count != expected ||
                offset != length)
                return 0;
            *out = batch;
            return 1;
        }
        if (count != 9 || strcmp(f[0], "Q") || batch.count >= expected || !quote_valid_code(f[1]) ||
            !quote_valid_name(f[2]))
            return 0;
        struct quote_record q = {0};
        strcpy(q.code, f[1]);
        strcpy(q.name, f[2]);
        for (int i = 0; i < batch.count; ++i)
            if (!strcmp(q.code, batch.quotes[i].code))
                return 0;
        int64_t v[6];
        for (unsigned i = 0; i < 6; ++i)
            if (!quote_integer(f[i + 3], &v[i]))
                return 0;
        if (v[0] != 0 && v[0] != 1)
            return 0;
        q.valid = (int)v[0];
        q.last = v[1] / 10000.0;
        q.prev_close = v[2] / 10000.0;
        q.change = v[3] / 10000.0;
        q.pct = v[4] / 10000.0;
        q.provider_time = v[5];
        if (!quote_record_valid(&q))
            return 0;
        batch.quotes[batch.count++] = q;
    }
    return 0;
}
static inline int quote_batch_matches(const struct quote_batch *batch, const char expected[][9],
                                      int count) {
    if (!batch || !expected || count < 1 || count > QUOTE_MAX_RECORDS || batch->count != count)
        return 0;
    for (int i = 0; i < count; ++i) {
        if (!quote_valid_code(expected[i]))
            return 0;
        for (int j = 0; j < i; ++j)
            if (!strcmp(expected[i], expected[j]))
                return 0;
        int found = 0;
        for (int j = 0; j < count; ++j)
            if (!strcmp(expected[i], batch->quotes[j].code))
                found++;
        if (found != 1)
            return 0;
    }
    return 1;
}
#endif
