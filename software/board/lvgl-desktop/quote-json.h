/* SPDX-License-Identifier: MIT
 * Bounded JSON tokenizer reused from weather-fetch, with UTF-8/surrogate
 * string decoding for provider instrument names. No external JSON library.
 */
#ifndef HW_ORB_QUOTE_JSON_H
#define HW_ORB_QUOTE_JSON_H
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define QJ_TOKEN_LIMIT 512
struct qj_token {
    size_t start, end;
    int next, type;
};
struct qj_parser {
    const char *s;
    size_t length, pos;
    int count;
    struct qj_token t[QJ_TOKEN_LIMIT];
};
static void qj_space(struct qj_parser *p) {
    while (p->pos < p->length && strchr(" \r\n\t", p->s[p->pos]))
        ++p->pos;
}
static int qj_digit(char c) { return c >= '0' && c <= '9'; }
static int qj_value(struct qj_parser *p, unsigned depth) {
    qj_space(p);
    if (depth > 8 || p->pos >= p->length || p->count == QJ_TOKEN_LIMIT)
        return -1;
    int index = p->count++;
    struct qj_token *t = &p->t[index];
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
        qj_space(p);
        if (p->pos < p->length && p->s[p->pos] == close)
            ++p->pos;
        else
            for (;;) {
                if (t->type == '{') {
                    qj_space(p);
                    if (p->pos >= p->length || p->s[p->pos] != '"' || qj_value(p, depth + 1) < 0)
                        return -1;
                    qj_space(p);
                    if (p->pos >= p->length || p->s[p->pos++] != ':')
                        return -1;
                }
                if (qj_value(p, depth + 1) < 0)
                    return -1;
                qj_space(p);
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
            if (p->pos >= p->length || !qj_digit(p->s[p->pos]))
                return -1;
            if (p->s[p->pos] == '0')
                ++p->pos;
            else
                while (p->pos < p->length && qj_digit(p->s[p->pos]))
                    ++p->pos;
            if (p->pos < p->length && p->s[p->pos] == '.') {
                ++p->pos;
                size_t start = p->pos;
                while (p->pos < p->length && qj_digit(p->s[p->pos]))
                    ++p->pos;
                if (p->pos == start)
                    return -1;
            }
            if (p->pos < p->length && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
                ++p->pos;
                if (p->pos < p->length && (p->s[p->pos] == '+' || p->s[p->pos] == '-'))
                    ++p->pos;
                size_t start = p->pos;
                while (p->pos < p->length && qj_digit(p->s[p->pos]))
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
static int qj_string(const struct qj_parser *p, int index, char *out, size_t capacity) {
    if (index < 0 || p->t[index].type != '"' || !capacity)
        return 0;
    const struct qj_token *t = &p->t[index];
    size_t used = 0;
    for (size_t i = t->start + 1; i < t->end - 1; ++i) {
        uint32_t c = (unsigned char)p->s[i];
        if (c != '\\') {
            if (used + 1 >= capacity)
                return 0;
            out[used++] = (char)c;
            continue;
        }
        c = (unsigned char)p->s[++i];
        if (c == 'u') {
            char hex[5];
            memcpy(hex, p->s + i + 1, 4);
            hex[4] = 0;
            i += 4;
            c = (uint32_t)strtoul(hex, NULL, 16);
            if (c >= 0xd800 && c <= 0xdbff) {
                if (i + 6 >= t->end - 1 || p->s[i + 1] != '\\' || p->s[i + 2] != 'u')
                    return 0;
                memcpy(hex, p->s + i + 3, 4);
                hex[4] = 0;
                uint32_t low = (uint32_t)strtoul(hex, NULL, 16);
                if (low < 0xdc00 || low > 0xdfff)
                    return 0;
                c = 0x10000 + ((c - 0xd800) << 10) + low - 0xdc00;
                i += 6;
            } else if (c >= 0xdc00 && c <= 0xdfff)
                return 0;
            if (!c)
                return 0;
            unsigned n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
            if (used + n >= capacity)
                return 0;
            if (n == 1)
                out[used++] = (char)c;
            else {
                out[used++] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | (c >> (6 * (n - 1))));
                for (unsigned j = n - 1; j; --j)
                    out[used++] = (char)(0x80 | ((c >> (6 * (j - 1))) & 63));
            }
        } else {
            if (c == 'b')
                c = '\b';
            else if (c == 'f')
                c = '\f';
            else if (c == 'n')
                c = '\n';
            else if (c == 'r')
                c = '\r';
            else if (c == 't')
                c = '\t';
            if (used + 1 >= capacity)
                return 0;
            out[used++] = (char)c;
        }
    }
    out[used] = 0;
    return 1;
}
static int qj_string_equal(const struct qj_parser *p, int index, const char *expected) {
    char text[80];
    return qj_string(p, index, text, sizeof text) && !strcmp(text, expected);
}
static int qj_member(const struct qj_parser *p, int object, const char *key) {
    if (object < 0 || p->t[object].type != '{')
        return -1;
    int found = -1;
    for (int i = object + 1; i < p->t[object].next;) {
        int v = i + 1;
        if (v >= p->t[object].next)
            return -1;
        if (qj_string_equal(p, i, key)) {
            if (found >= 0)
                return -2;
            found = v;
        }
        i = p->t[v].next;
    }
    return found;
}
static int qj_number(const struct qj_parser *p, int index, double *out) {
    if (index < 0 || !(p->t[index].type == '-' || qj_digit((char)p->t[index].type)))
        return 0;
    const struct qj_token *t = &p->t[index];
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

#endif
