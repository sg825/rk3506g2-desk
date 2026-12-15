/* SPDX-License-Identifier: MIT
 * Bounded one-shot public quote batch. Price changes use previous close,
 * never the open/close movement of an intraday candle. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <inttypes.h>
#ifndef QUOTE_NO_CURL
#include <curl/curl.h>
#endif
#include "quote-data.h"
#include "quote-json.h"
#define QUOTE_BODY_MAX 32768u

static int collect_codes(int argc, char **argv, char codes[][9]) {
    int count = 0;
    if (argc < 1 || argc > 30)
        return -1;
    for (int i = 0; i < argc; ++i) {
        if (!quote_valid_code(argv[i]))
            return -1;
        int duplicate = 0;
        for (int j = 0; j < count; ++j)
            if (!strcmp(codes[j], argv[i]))
                duplicate = 1;
        if (duplicate)
            continue;
        if (count == QUOTE_MAX_RECORDS)
            return -1;
        strcpy(codes[count++], argv[i]);
    }
    return count;
}
static int decode(const char *text, size_t size, const char codes[][9], int count, int64_t now,
                  struct quote_batch *out) {
    if (!text || !out || !size || size > QUOTE_BODY_MAX || memchr(text, 0, size) || count < 1 ||
        count > QUOTE_MAX_RECORDS)
        return 0;
    struct qj_parser p = {.s = text, .length = size};
    int root = qj_value(&p, 0);
    qj_space(&p);
    if (root != 0 || p.pos != size || p.t[root].type != '{')
        return 0;
    double rc;
    if (!qj_number(&p, qj_member(&p, root, "rc"), &rc) || rc != 0)
        return 0;
    struct quote_batch batch = {.count = count};
    for (int i = 0; i < count; ++i) {
        strcpy(batch.quotes[i].code, codes[i]);
        strcpy(batch.quotes[i].name, codes[i]);
    }
    int data = qj_member(&p, root, "data");
    if (data < 0)
        return 0;
    /* Provider explicitly returns data:null for unavailable/unknown symbols. */
    if (p.t[data].type == 'n') {
        *out = batch;
        return 1;
    }
    double total;
    int diff = qj_member(&p, data, "diff");
    if (!qj_number(&p, qj_member(&p, data, "total"), &total) || total < 0 || total > count ||
        floor(total) != total || diff < 0 || p.t[diff].type != '[')
        return 0;
    unsigned seen = 0, rows = 0;
    for (int i = diff + 1; i < p.t[diff].next; i = p.t[i].next) {
        if (++rows > (unsigned)count || p.t[i].type != '{')
            return 0;
        double market;
        char symbol[9], code[9];
        if (!qj_number(&p, qj_member(&p, i, "f13"), &market) || (market != 0 && market != 1) ||
            !qj_string(&p, qj_member(&p, i, "f12"), symbol, sizeof symbol) || strlen(symbol) != 6)
            return 0;
        snprintf(code, sizeof code, "s%c%.6s", market == 1 ? 'h' : 'z', symbol);
        if (!quote_valid_code(code))
            return 0;
        int index = -1;
        for (int j = 0; j < count; ++j)
            if (!strcmp(code, codes[j]))
                index = j;
        if (index < 0 || (seen & (1u << index)))
            return 0;
        seen |= 1u << index;
        struct quote_record q = {0};
        strcpy(q.code, code);
        int name_token = qj_member(&p, i, "f14");
        const char *fields[] = {"f2", "f18", "f4", "f3", "f124"};
        double v[5] = {0};
        int valid = 1;
        if (name_token == -2)
            return 0;
        if (!qj_string(&p, name_token, q.name, sizeof q.name) || !quote_valid_name(q.name) ||
            !strcmp(q.name, "-")) {
            strcpy(q.name, code);
            valid = 0;
        }
        for (unsigned j = 0; j < 5; ++j) {
            int token = qj_member(&p, i, fields[j]);
            if (token == -2)
                return 0;
            if (!qj_number(&p, token, &v[j]))
                valid = 0;
        }
        if (v[4] < 946684800 || v[4] > 4102444800.0 || floor(v[4]) != v[4] ||
            (now >= 946684800 && v[4] > (double)now + 300))
            valid = 0;
        if (valid) {
            q.last = v[0];
            q.prev_close = v[1];
            q.change = v[2];
            q.pct = v[3];
            q.provider_time = (int64_t)v[4];
            q.valid = 1;
            if (!quote_record_valid(&q))
                valid = 0;
        }
        if (!valid) {
            q.last = q.prev_close = q.change = q.pct = 0;
            q.provider_time = 0;
            q.valid = 0;
        }
        batch.quotes[index] = q;
    }
    if (rows != (unsigned)total)
        return 0;
    /* Missing requested codes remain explicit invalid records in request order. */
    *out = batch;
    return 1;
}
static int emit(const struct quote_batch *batch) {
    /* Format and revalidate the complete bounded packet before any stdout. */
    char packet[QUOTE_OUTPUT_MAX];
    size_t used = (size_t)snprintf(packet, sizeof packet, "Q1\t%d\n", batch->count);
    for (int i = 0; i < batch->count; ++i) {
        const struct quote_record *q = &batch->quotes[i];
        if (!quote_record_valid(q))
            return 0;
        int n = snprintf(
            packet + used, sizeof packet - used,
            "Q\t%s\t%s\t%d\t%" PRId64 "\t%" PRId64 "\t%" PRId64 "\t%" PRId64 "\t%" PRId64 "\n",
            q->code, q->name, q->valid, (int64_t)llround(q->last * 10000),
            (int64_t)llround(q->prev_close * 10000), (int64_t)llround(q->change * 10000),
            (int64_t)llround(q->pct * 10000), q->provider_time);
        if (n < 0 || (size_t)n >= sizeof packet - used)
            return 0;
        used += (size_t)n;
    }
    int n = snprintf(packet + used, sizeof packet - used, "END\t%d\n", batch->count);
    if (n < 0 || (size_t)n >= sizeof packet - used)
        return 0;
    used += (size_t)n;
    struct quote_batch checked;
    if (!quote_parse_batch(packet, used, &checked))
        return 0;
    return fwrite(packet, 1, used, stdout) == used;
}
static int parse_file(const char *path, const char codes[][9], int count) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 1;
    char *text = malloc(QUOTE_BODY_MAX + 1);
    if (!text) {
        fclose(f);
        return 1;
    }
    size_t n = fread(text, 1, QUOTE_BODY_MAX + 1, f);
    int bad = ferror(f);
    fclose(f);
    struct quote_batch batch;
    int ok = !bad && decode(text, n, codes, count, (int64_t)time(NULL), &batch);
    free(text);
    return ok && emit(&batch) ? 0 : 1;
}
#ifndef QUOTE_NO_CURL
struct body {
    char *data;
    size_t used;
};
static size_t receive(void *ptr, size_t size, size_t count, void *opaque) {
    struct body *b = opaque;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t n = size * count;
    if (n > QUOTE_BODY_MAX - b->used)
        return 0;
    memcpy(b->data + b->used, ptr, n);
    b->used += n;
    b->data[b->used] = 0;
    return n;
}
static int fetch(const char codes[][9], int count) {
    char url[1024] = "https://push2.eastmoney.com/api/qt/ulist.np/get?secids=";
    size_t used = strlen(url);
    for (int i = 0; i < count; ++i)
        used += (size_t)snprintf(url + used, sizeof url - used, "%s%d.%s", i ? "," : "",
                                 codes[i][1] == 'h', codes[i] + 2);
    snprintf(url + used, sizeof url - used, "&fields=f2,f3,f4,f12,f13,f14,f18,f124&fltt=2&invt=2");
    struct body b = {.data = malloc(QUOTE_BODY_MAX + 1)};
    if (!b.data)
        return 1;
    CURL *curl = curl_easy_init();
    if (!curl) {
        free(b.data);
        return 1;
    }
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "HWOrb-Quotes/1.0");
    curl_easy_setopt(curl, CURLOPT_REFERER, "https://quote.eastmoney.com/");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, "/etc/ssl/certs/ca-certificates.crt");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    struct quote_batch batch;
    int ok = result == CURLE_OK && status == 200 &&
             decode(b.data, b.used, codes, count, (int64_t)time(NULL), &batch);
    free(b.data);
    if (!ok) {
        fprintf(stderr, "quotes: HTTPS/HTTP/data failure (curl=%d http=%ld)\n", result, status);
        return 1;
    }
    return emit(&batch) ? 0 : 1;
}
#endif
static int selftest(void) {
    const char *good =
        "Q1\t1\nQ\tsh000001\t测试甲\t1\t1010000\t1000000\t10000\t10000\t1609459200\nEND\t1\n";
    struct quote_batch b = {0};
    if (!quote_parse_batch(good, strlen(good), &b) || b.count != 1 ||
        fabs(b.quotes[0].last - 101.00) > 0.001)
        return 1;
    unsigned char before[sizeof b];
    memcpy(before, &b, sizeof b);
    for (size_t n = 0; n < strlen(good); ++n)
        if (quote_parse_batch(good, n, &b) || memcmp(before, &b, sizeof b))
            return 1;
    const char codes[][9] = {"sh000001"}, wrong[][9] = {"sz000001"};
    if (!quote_batch_matches(&b, codes, 1) || quote_batch_matches(&b, wrong, 1))
        return 1;
    if (!quote_valid_name("测试😀") || quote_valid_name("bad\tname") ||
        quote_valid_name("\xc0\xaf") || quote_valid_code("sh000001;"))
        return 1;
    puts("quote protocol/atomicity/identity/UTF8 self-test passed");
    return 0;
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test"))
        return selftest();
    int parse = argc > 2 && !strcmp(argv[1], "--parse");
    int first = parse ? 3 : 1;
    char codes[QUOTE_MAX_RECORDS][9];
    int count = collect_codes(argc - first, argv + first, codes);
    if (count < 1) {
        fputs("quotes: expected 1..15 unique sh/sz six-digit symbols\n", stderr);
        return 2;
    }
    if (parse)
        return parse_file(argv[2], codes, count);
#ifdef QUOTE_NO_CURL
    fputs("host parser build has no network client\n", stderr);
    return 2;
#else
    return fetch(codes, count);
#endif
}
