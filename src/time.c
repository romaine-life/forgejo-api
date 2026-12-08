// Forgejo's times read as Go's time.Parse(time.RFC3339, s) reads them: Go's general parser on the
// layout 2006-01-02T15:04:05Z07:00, which is a little looser than RFC 3339 (a one-digit hour, a
// fraction after ',', an offset up to 24:60).
#include "internal.h"

static bool digit(str s, size_t i) {
    return i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9';
}

static bool literal(str *s, char c) {
    if (s->len == 0 || s->ptr[0] != c) {
        return false;
    }
    *s = str_slice(*s, 1, s->len - 1);
    return true;
}

// Go's getnum: two digits when fixed, else one or two.
static bool number(str *s, bool fixed, int64_t *n) {
    if (!digit(*s, 0)) {
        return false;
    }
    if (!digit(*s, 1)) {
        if (fixed) {
            return false;
        }
        *n = s->ptr[0] - '0';
        *s = str_slice(*s, 1, s->len - 1);
        return true;
    }
    *n = (s->ptr[0] - '0') * 10 + (s->ptr[1] - '0');
    *s = str_slice(*s, 2, s->len - 2);
    return true;
}

static bool leap(int64_t year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int64_t days_in(int64_t month, int64_t year) {
    switch (month) {
    case 2:
        return leap(year) ? 29 : 28;
    case 4:
    case 6:
    case 9:
    case 11:
        return 30;
    default:
        return 31;
    }
}

static int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

// Days from 1970-01-01 to a date of the proleptic Gregorian calendar.
static int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y = m <= 2 ? y - 1 : y;
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t mp = (m + 9) % 12;
    int64_t doy = (153 * mp + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146'097 + doe - 719'468;
}

bool forgejo_parse_rfc3339(str s, struct forgejo_moment *out) {
    // The year: four digits.
    int64_t year = 0;
    for (size_t i = 0; i < 4; i++) {
        if (!digit(s, i)) {
            return false;
        }
        year = year * 10 + (s.ptr[i] - '0');
    }
    str c = str_slice(s, 4, s.len - 4);
    int64_t month, day, hour, min, sec;
    if (!literal(&c, '-') || !number(&c, true, &month) || !literal(&c, '-') || !number(&c, true, &day) ||
        !literal(&c, 'T') || !number(&c, false, &hour) || !literal(&c, ':') || !number(&c, true, &min) ||
        !literal(&c, ':') || !number(&c, true, &sec)) {
        return false;
    }
    uint32_t nanos = 0;
    if (c.len >= 2 && (c.ptr[0] == '.' || c.ptr[0] == ',') && digit(c, 1)) {
        size_t n = 0;
        while (digit(c, 1 + n)) {
            n++;
        }
        uint64_t v = 0;
        for (size_t i = 0; i < n && i < 9; i++) {
            v = v * 10 + (uint64_t)(c.ptr[1 + i] - '0');
        }
        for (size_t i = n; i < 9; i++) {
            v *= 10;
        }
        nanos = (uint32_t)v;
        c = str_slice(c, 1 + n, c.len - 1 - n);
    }
    int64_t offset = 0;
    if (c.len >= 1 && c.ptr[0] == 'Z') {
        c = str_slice(c, 1, c.len - 1);
    } else if (c.len >= 6 && (c.ptr[0] == '+' || c.ptr[0] == '-') && c.ptr[3] == ':' && digit(c, 1) &&
               digit(c, 2) && digit(c, 4) && digit(c, 5)) {
        int64_t hh = (c.ptr[1] - '0') * 10 + (c.ptr[2] - '0');
        int64_t mm = (c.ptr[4] - '0') * 10 + (c.ptr[5] - '0');
        if (hh > 24 || mm > 60) {
            return false;
        }
        offset = hh * 3600 + mm * 60;
        if (c.ptr[0] == '-') {
            offset = -offset;
        }
        c = str_slice(c, 6, c.len - 6);
    } else {
        return false;
    }
    if (c.len != 0 || month < 1 || month > 12 || day < 1 || day > days_in(month, year) || hour >= 24 || min >= 60 ||
        sec >= 60) {
        return false;
    }
    int64_t days = days_from_civil(year, month, day);
    *out = (struct forgejo_moment){.secs = days * 86'400 + hour * 3600 + min * 60 + sec - offset, .nanos = nanos};
    return true;
}
