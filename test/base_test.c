// What forgejo-api now reads and writes through ix/base (base/dates.h, base/codec.h): Forgejo's times and the
// percent-escapes of its paths come out as they did.
#include "forgejo.h"

#include <test_harness.h>

TEST(forgejo_times_read_as_seconds) {
    EXPECT_EQ(forgejo_unix(STR("2026-12-19T04:05:06Z")), (int64_t)1'797'653'106);
    EXPECT_EQ(forgejo_unix(STR(" 2026-12-19T05:05:06.5+01:00\n")), (int64_t)1'797'653'106);
    EXPECT_EQ(forgejo_unix(STR("1969-12-31T23:59:59Z")), (int64_t)-1);
    EXPECT_EQ(forgejo_unix(STR("")), (int64_t)0);
    EXPECT_EQ(forgejo_unix(STR("2026-02-30T00:00:00Z")), (int64_t)0);
    EXPECT_EQ(forgejo_unix(STR("not a time")), (int64_t)0);
}

static void escaped(void (*escape)(str, struct buf *), str s, str want) {
    struct buf b;
    buf_init(&b, alloc_heap());
    escape(s, &b);
    EXPECT_STR_EQ(buf_str(&b), want);
    buf_drop(&b);
}

TEST(escapes_are_upper_case_hex) {
    escaped(forgejo_query_escape, STR("a b/c?\xc3\xa9"), STR("a+b%2Fc%3F%C3%A9"));
    escaped(forgejo_path_escape, STR("feat/x y:z@\x7f"), STR("feat%2Fx%20y:z@%7F"));
}

TEST(a_url_is_unescaped_by_either_case_of_hex) {
    struct buf out;
    buf_init(&out, alloc_heap());
    struct error err;
    EXPECT(forgejo_go_url(STR("https://h/%c3%A9 x?q=%zz"), &out, &err) == status_ok);
    EXPECT_STR_EQ(buf_str(&out), STR("https://h/%C3%A9%20x?q=%zz"));
    buf_clear(&out);
    EXPECT(forgejo_go_url(STR("https://h/a%zz"), &out, &err) == status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("parse \"https://h/a%zz\": invalid URL escape \"%zz\""));
    buf_drop(&out);
}
