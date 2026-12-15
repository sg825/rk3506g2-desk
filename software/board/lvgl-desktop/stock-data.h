/* SPDX-License-Identifier: MIT */
#ifndef HW_ORB_STOCK_DATA_H
#define HW_ORB_STOCK_DATA_H
#include <math.h>
#define STOCK_MAX_BARS 256
#define STOCK_MAX_WATCH 12
struct stock_bar {
    char date[20];
    double open, close, high, low, volume;
};
struct stock_data {
    char code[9], name[96];
    int interval, count;
    long fetched;
    double prev_close;
    long provider_time;
    struct stock_bar bars[STOCK_MAX_BARS];
};
static int stock_valid_code(const char *s) {
    if (!s || strlen(s) != 8 || (strncmp(s, "sh", 2) && strncmp(s, "sz", 2)))
        return 0;
    for (int i = 2; i < 8; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}
static int stock_valid_interval(int n) { return n == 1 || n == 5 || n == 60 || n == 101; }
static int stock_date_valid(const char *s) {
    size_t n = strlen(s);
    if (n != 10 && n != 16)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (i == 4 || i == 7) {
            if (s[i] != '-')
                return 0;
        } else if (i == 10) {
            if (s[i] != ' ')
                return 0;
        } else if (i == 13) {
            if (s[i] != ':')
                return 0;
        } else if (!isdigit((unsigned char)s[i]))
            return 0;
    }
    return 1;
}
static int stock_bar_valid(const struct stock_bar *b) {
    return stock_date_valid(b->date) && isfinite(b->open) && isfinite(b->close) &&
           isfinite(b->high) && isfinite(b->low) && isfinite(b->volume) && b->open > 0 &&
           b->close > 0 && b->low > 0 && b->high >= b->low && b->high + 0.0001 >= b->open &&
           b->high + 0.0001 >= b->close && b->low <= b->open + 0.0001 &&
           b->low <= b->close + 0.0001 && b->volume >= 0;
}
#endif
