// forgejo-api's sign-in: this PC's Forgejo token from ix's secrets, and nothing else. The store is a test's
// (secrets_for_test, in the test saves folder) and every value is made up: no credential store is read, and no
// Forgejo is reached.
#include "forgejo.h"
#include "forgejo_secrets.h"

#include <platform.h>
#include <platform/system.h>
#include <test_harness.h>

TEST(the_declaration_holds_to_the_list) {
    struct error err = {0};
    CHECK(secrets_check(forgejo_secrets, &err) == status_ok);
}

TEST(the_client_signs_in_with_this_pc_s_token) {
    platform_saves_dir_for_test();
    secrets_for_test();
    struct error err = {0};
    struct forgejo_error ferr = {0};
    struct forgejo_client *c = nullptr;

    // None kept: a failure that says where one comes from, with nothing signed in.
    CHECK(forgejo_client_new(&c, &ferr) != status_ok);
    CHECK(c == nullptr);
    str said = forgejo_error_text(&ferr);
    CHECK(str_find(said, STR("forgejo-git/token")) < said.len);

    // A birth brings this PC's (named as ix/secrets names it before the house says: the computer's name, lower case);
    // another PC's isn't read in its place.
    struct buf mine, other;
    buf_init(&mine, alloc_heap());
    buf_init(&other, alloc_heap());
    platform_hostname(&mine);
    for (size_t i = 0; i < mine.len; i++) {
        mine.ptr[i] = mine.ptr[i] >= 'A' && mine.ptr[i] <= 'Z' ? (char)(mine.ptr[i] - 'A' + 'a') : mine.ptr[i];
    }
    buf_format(&other, "devices/not-%.*s/forgejo-git/token", (int)mine.len, mine.ptr);
    CHECK(secrets_born(buf_str(&other), STR("another-pc-s-made-up-token"), 0, STR(""), STR("1-lab"), &err) == status_ok);
    CHECK(forgejo_client_new(&c, &ferr) != status_ok);
    struct buf name;
    buf_init(&name, alloc_heap());
    buf_format(&name, "devices/%.*s/forgejo-git/token", (int)mine.len, mine.ptr);
    CHECK(secrets_born(buf_str(&name), STR("made-up-token-good-for-nothing"), 0, STR(""), STR("1-lab"), &err) ==
          status_ok);
    CHECK(forgejo_client_new(&c, &ferr) == status_ok);
    CHECK(c != nullptr);
    if (c != nullptr) {
        EXPECT_STR_EQ(buf_str(&c->token), STR("made-up-token-good-for-nothing"));
        forgejo_client_free(c);
    }
    buf_drop(&name);
    buf_drop(&other);
    buf_drop(&mine);
    secrets_for_test(); // lets go of the test store's save
}
