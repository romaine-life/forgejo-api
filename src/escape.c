// Go's url.QueryEscape and url.PathEscape, which the paths are built with, and the URL Go's
// http.NewRequest makes of a string.
#include "internal.h"

static const char hex_digits[] = "0123456789ABCDEF";

static bool alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool one_of(unsigned char c, const char *set) {
    for (size_t i = 0; set[i] != 0; i++) {
        if ((unsigned char)set[i] == c) {
            return true;
        }
    }
    return false;
}

static void put_escaped(struct buf *out, unsigned char c) {
    buf_put_byte(out, '%');
    buf_put_byte(out, hex_digits[c >> 4]);
    buf_put_byte(out, hex_digits[c & 15]);
}

void forgejo_query_escape(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (alnum(c) || one_of(c, "-_.~")) {
            buf_put_byte(out, (char)c);
        } else if (c == ' ') {
            buf_put_byte(out, '+');
        } else {
            put_escaped(out, c);
        }
    }
}

void forgejo_path_escape(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (alnum(c) || one_of(c, "-_.~$&+:=@")) {
            buf_put_byte(out, (char)c);
        } else {
            put_escaped(out, c);
        }
    }
}

// Go's shouldEscape(c, encodePath).
static bool path_should_escape(unsigned char c) {
    return !(alnum(c) || one_of(c, "-_.~$&+,/:;=@"));
}

// Go's shouldEscape(c, encodeFragment).
static bool fragment_should_escape(unsigned char c) {
    return path_should_escape(c) && !one_of(c, "?!()*");
}

// Go's validEncoded: a path or fragment Go keeps as it was written.
static bool valid_encoded(str s, bool (*should_escape)(unsigned char)) {
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        if (!one_of(c, "!$&'()*+,;=:@[]%") && should_escape(c)) {
            return false;
        }
    }
    return true;
}

static int hex_value(unsigned char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// Go's strconv.Quote for the text its URL errors carry.
static void go_quote(str s, struct buf *out) {
    buf_put_byte(out, '"');
    for (size_t i = 0; i < s.len; i++) {
        unsigned char c = (unsigned char)s.ptr[i];
        switch (c) {
        case '"':
            buf_put(out, STR("\\\""));
            break;
        case '\\':
            buf_put(out, STR("\\\\"));
            break;
        case '\n':
            buf_put(out, STR("\\n"));
            break;
        case '\r':
            buf_put(out, STR("\\r"));
            break;
        case '\t':
            buf_put(out, STR("\\t"));
            break;
        default:
            if (c < 0x20 || c == 0x7f) {
                buf_format(out, "\\x%02x", c);
            } else {
                buf_put_byte(out, (char)c);
            }
        }
    }
    buf_put_byte(out, '"');
}

// Go's unescape(s, encodePath) into out, or the bad escape as Go's EscapeError says it in why.
STATUS static enum status unescape_path(str s, struct buf *out, struct buf *why) {
    for (size_t i = 0; i < s.len;) {
        if (s.ptr[i] != '%') {
            buf_put_byte(out, s.ptr[i++]);
            continue;
        }
        int a = i + 1 < s.len ? hex_value((unsigned char)s.ptr[i + 1]) : -1;
        int b = i + 2 < s.len ? hex_value((unsigned char)s.ptr[i + 2]) : -1;
        if (a < 0 || b < 0) {
            buf_put(why, STR("invalid URL escape "));
            go_quote(str_slice(s, i, 3), why);
            return status_failed;
        }
        buf_put_byte(out, (char)(a * 16 + b));
        i += 3;
    }
    return status_ok;
}

// Go's EscapedPath and EscapedFragment: as written when that is a valid encoding, else unescaped
// and escaped again.
STATUS static enum status go_escaped(str raw, bool (*should_escape)(unsigned char), struct buf *out, struct buf *why) {
    struct buf decoded;
    buf_init(&decoded, out->a);
    enum status s = unescape_path(raw, &decoded, why);
    if (s == status_ok) {
        if (valid_encoded(raw, should_escape)) {
            buf_put(out, raw);
        } else {
            for (size_t i = 0; i < decoded.len; i++) {
                unsigned char c = (unsigned char)decoded.ptr[i];
                if (should_escape(c)) {
                    put_escaped(out, c);
                } else {
                    buf_put_byte(out, (char)c);
                }
            }
        }
    }
    buf_drop(&decoded);
    return s;
}

STATUS static enum status url_failed(str raw, str why, struct error *err) {
    struct buf q;
    buf_init(&q, alloc_heap());
    go_quote(raw, &q);
    error_set(err, "parse %.*s: %.*s", FORGEJO_S(buf_str(&q)), FORGEJO_S(why));
    buf_drop(&q);
    return status_failed;
}

STATUS enum status forgejo_go_url(str raw, struct buf *out, struct error *err) {
    for (size_t i = 0; i < raw.len; i++) {
        unsigned char c = (unsigned char)raw.ptr[i];
        if (c < 0x20 || c == 0x7f) {
            return url_failed(raw, STR("net/url: invalid control character in URL"), err);
        }
    }
    size_t hash = str_find(raw, STR("#"));
    str before_fragment = str_slice(raw, 0, hash);
    size_t question = str_find(before_fragment, STR("?"));
    str before_query = str_slice(before_fragment, 0, question);
    // The path starts at the first slash after "scheme://host".
    size_t scheme = str_find(before_query, STR("://"));
    size_t after_scheme = scheme < before_query.len ? scheme + 3 : 0;
    str rest = str_slice(before_query, after_scheme, before_query.len - after_scheme);
    size_t path_start = after_scheme + str_find(rest, STR("/"));
    struct buf sent, why;
    buf_init(&sent, out->a);
    buf_init(&why, out->a);
    buf_put(&sent, str_slice(before_query, 0, path_start));
    enum status s =
        go_escaped(str_slice(before_query, path_start, before_query.len - path_start), path_should_escape, &sent, &why);
    if (s == status_ok && question < before_fragment.len) {
        buf_put(&sent, str_slice(before_fragment, question, before_fragment.len - question));
    }
    if (s == status_ok && hash < raw.len) {
        buf_put_byte(&sent, '#');
        s = go_escaped(str_slice(raw, hash + 1, raw.len - hash - 1), fragment_should_escape, &sent, &why);
    }
    if (s == status_ok) {
        buf_put(out, buf_str(&sent));
    } else {
        (void)url_failed(raw, buf_str(&why), err);
    }
    buf_drop(&sent);
    buf_drop(&why);
    return s;
}
