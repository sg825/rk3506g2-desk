/* SPDX-License-Identifier: MIT
 * Open-Meteo current-condition protocol, values in fixed-point units.
 * Coordinates are provided locally at runtime. No default site is shipped.
 * Model current conditions, not a measurement from a local weather station.
 */
#ifndef HW_ORB_WEATHER_DATA_H
#define HW_ORB_WEATHER_DATA_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WEATHER_LOCATION "本地天气"
#include <math.h>
#include <stdlib.h>

static inline int weather_site(double site[2]) {
    const char *keys[] = {"HWORB_WEATHER_LAT", "HWORB_WEATHER_LON"};
    for (int i = 0; i < 2; ++i) {
        const char *value = getenv(keys[i]);
        char *end;
        if (!value || !*value || strlen(value) > 24)
            return 0;
        const char *p = value;
        if (*p == '+' || *p == '-')
            ++p;
        if (*p < '0' || *p > '9')
            return 0;
        while (*p >= '0' && *p <= '9')
            ++p;
        if (*p == '.') {
            ++p;
            if (*p < '0' || *p > '9')
                return 0;
            while (*p >= '0' && *p <= '9')
                ++p;
        }
        if (*p)
            return 0;
        site[i] = strtod(value, &end);
        if (end == value || *end || !isfinite(site[i]) || fabs(site[i]) > (i ? 180.0 : 90.0))
            return 0;
    }
    return 1;
}
#define WEATHER_SOURCE "Open-Meteo"
#define WEATHER_LINE_MAX 160u

struct weather_data {
    int64_t unix_seconds; /* Provider's UTC data time, not the request time. */
    int temp_tenths, humidity, wind_tenths_kmh, apparent_tenths, code, is_day;
};

static inline int weather_valid(const struct weather_data *d) {
    return d && d->unix_seconds >= INT64_C(946684800) && d->unix_seconds <= INT64_C(4102444800) &&
           d->temp_tenths >= -900 && d->temp_tenths <= 650 && d->humidity >= 0 &&
           d->humidity <= 100 && d->wind_tenths_kmh >= 0 && d->wind_tenths_kmh <= 5000 &&
           d->apparent_tenths >= -1200 && d->apparent_tenths <= 850 && d->code >= 0 &&
           d->code <= 99 && (d->is_day == 0 || d->is_day == 1);
}

/* Accept exactly one bounded W1 record. Failed parses never overwrite out. */
static inline int weather_parse_line(const char *line, size_t length, struct weather_data *out) {
    if (!line || !out || length < 4 || length > WEATHER_LINE_MAX || memcmp(line, "W1\t", 3))
        return 0;
    if (line[length - 1] == '\n')
        --length;
    if (length && line[length - 1] == '\r')
        --length;
    size_t p = 3;
    int64_t values[7];
    for (unsigned i = 0; i < 7; ++i) {
        int negative = p < length && line[p] == '-';
        if (negative)
            ++p;
        size_t start = p;
        int64_t value = 0;
        while (p < length && line[p] >= '0' && line[p] <= '9') {
            if (p - start >= 11)
                return 0;
            value = value * 10 + (line[p++] - '0');
        }
        if (p == start)
            return 0;
        values[i] = negative ? -value : value;
        if (i < 6) {
            if (p >= length || line[p++] != '\t')
                return 0;
        } else if (p != length)
            return 0;
    }
    for (unsigned i = 1; i < 7; ++i)
        if (values[i] < -100000 || values[i] > 100000)
            return 0;
    struct weather_data d = {values[0],      (int)values[1], (int)values[2], (int)values[3],
                             (int)values[4], (int)values[5], (int)values[6]};
    if (!weather_valid(&d))
        return 0;
    *out = d;
    return 1;
}

/* Current Open-Meteo weather-code definitions, including code 97.
 * https://open-meteo.com/en/docs#weather_variable_documentation */
static inline const char *weather_code_text(int code) {
    switch (code) {
    case 0:
        return "晴";
    case 1:
        return "晴间少云";
    case 2:
        return "多云";
    case 3:
        return "阴";
    case 45:
        return "雾";
    case 48:
        return "雾凇雾";
    case 51:
        return "轻毛毛雨";
    case 53:
        return "毛毛雨";
    case 55:
        return "浓毛毛雨";
    case 56:
        return "轻冻毛毛雨";
    case 57:
        return "强冻毛毛雨";
    case 61:
        return "小雨";
    case 63:
        return "中雨";
    case 65:
        return "大雨";
    case 66:
        return "轻冻雨";
    case 67:
        return "强冻雨";
    case 71:
        return "小雪";
    case 73:
        return "中雪";
    case 75:
        return "大雪";
    case 77:
        return "雪粒";
    case 80:
        return "小阵雨";
    case 81:
        return "中阵雨";
    case 82:
        return "强阵雨";
    case 85:
        return "小阵雪";
    case 86:
        return "强阵雪";
    case 95:
        return "雷暴";
    case 96:
        return "雷暴伴冰雹";
    case 97:
        return "强雷暴";
    case 99:
        return "雷暴伴强冰雹";
    default:
        return "未知天气";
    }
}

/* Beaufort 0..12; display 12 as "12+级". Thresholds from GB/T28591-2012,
 * expressed in 0.1 m/s. Compare exact integers before any display rounding.
 * 0.1 km/h * 10 >= 0.1 m/s * 36, e.g. 1.6m/s = 5.76km/h. */
static inline int weather_beaufort(int wind_tenths_kmh) {
    static const unsigned char thresholds[] = {3, 16, 34, 55, 80, 108, 139, 172, 208, 245};
    if (wind_tenths_kmh < 0)
        return -1;
    for (unsigned i = 0; i < sizeof thresholds; ++i)
        if ((int64_t)wind_tenths_kmh * 10 < (int)thresholds[i] * 36)
            return (int)i;
    if ((int64_t)wind_tenths_kmh * 10 < 285 * 36)
        return 10;
    if ((int64_t)wind_tenths_kmh * 10 < 327 * 36)
        return 11;
    return 12;
}
#endif
