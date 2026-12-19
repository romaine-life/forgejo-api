// The client: signing in, one exchange with the API as the Go package's Do made it, and the calls.
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "base/dates.h"
#include "internal.h"
#include "forgejo_doors.h"
#include "platform/file.h"
#include "platform/system.h"

// The answers only this file reads.
#define FORGEJO_PROBLEM(X) X(string, message, "message")
DECL_RECORD(forgejo_problem, FORGEJO_PROBLEM);
DECL_DESCRIBE(forgejo_problem, FORGEJO_PROBLEM, .defaulted = true, .null_empty = true);

#define FORGEJO_NAMED(X) X(string, name, "name")
DECL_RECORD(forgejo_named, FORGEJO_NAMED);
DECL_DESCRIBE(forgejo_named, FORGEJO_NAMED, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_named);

#define FORGEJO_COMBINED_STATUS(X) X(list(record(forgejo_status)), statuses, "statuses")
DECL_RECORD(forgejo_combined_status, FORGEJO_COMBINED_STATUS);
DECL_DESCRIBE(forgejo_combined_status, FORGEJO_COMBINED_STATUS, .defaulted = true, .null_empty = true);

#define FORGEJO_RUN_PAGE(X) X(list(record(forgejo_run)), runs, "workflow_runs")
DECL_RECORD(forgejo_run_page, FORGEJO_RUN_PAGE);
DECL_DESCRIBE(forgejo_run_page, FORGEJO_RUN_PAGE, .defaulted = true, .null_empty = true);

#define FORGEJO_COMPARE(X) X(i64, total_commits, "total_commits")
DECL_RECORD(forgejo_compare, FORGEJO_COMPARE);
DECL_DESCRIBE(forgejo_compare, FORGEJO_COMPARE, .defaulted = true, .null_empty = true);

#define FORGEJO_ORG_NAME(X) X(string, name, "username")
DECL_RECORD(forgejo_org_name, FORGEJO_ORG_NAME);
DECL_DESCRIBE(forgejo_org_name, FORGEJO_ORG_NAME, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_org_name);

#define FORGEJO_PROTECTION_RULE(X)                                                                                 \
    X(string, rule, "rule_name")                                                                                   \
    X(string, branch, "branch_name")                                                                               \
    X(bool, outdated, "block_on_outdated_branch")
DECL_RECORD(forgejo_protection_rule, FORGEJO_PROTECTION_RULE);
DECL_DESCRIBE(forgejo_protection_rule, FORGEJO_PROTECTION_RULE, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_protection_rule);

#define FORGEJO_SHA(X) X(string, sha, "sha")
DECL_RECORD(forgejo_sha, FORGEJO_SHA);
DECL_DESCRIBE(forgejo_sha, FORGEJO_SHA, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_sha);

#define FORGEJO_TOPIC_LIST(X) X(list(string), topics, "topics")
DECL_RECORD(forgejo_topic_list, FORGEJO_TOPIC_LIST);
DECL_DESCRIBE(forgejo_topic_list, FORGEJO_TOPIC_LIST, .defaulted = true, .null_empty = true);

#define FORGEJO_REPO_BRANCH(X) X(string, default_branch, "default_branch")
DECL_RECORD(forgejo_repo_branch, FORGEJO_REPO_BRANCH);
DECL_DESCRIBE(forgejo_repo_branch, FORGEJO_REPO_BRANCH, .defaulted = true, .null_empty = true);

#define FORGEJO_WORKFLOW_RUN_PAGE(X) X(list(record(forgejo_workflow_run)), runs, "workflow_runs")
DECL_RECORD(forgejo_workflow_run_page, FORGEJO_WORKFLOW_RUN_PAGE);
DECL_DESCRIBE(forgejo_workflow_run_page, FORGEJO_WORKFLOW_RUN_PAGE, .defaulted = true, .null_empty = true);

#define FORGEJO_CONTENT_ENTRY(X)                                                                                   \
    X(string, name, "name")                                                                                        \
    X(string, type, "type")
DECL_RECORD(forgejo_content_entry, FORGEJO_CONTENT_ENTRY);
DECL_DESCRIBE(forgejo_content_entry, FORGEJO_CONTENT_ENTRY, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_content_entry);

// --- Errors and small helpers -------------------------------------------------------------------

str forgejo_error_text(const struct forgejo_error *e) {
    return error_text(&e->text);
}

enum status forgejo_fail(struct forgejo_error *err, enum forgejo_kind kind, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(err->text.text, sizeof err->text.text, format, args);
    va_end(args);
    err->kind = kind;
    return status_failed;
}

bool forgejo_same_ascii(str a, str b) {
    if (a.len != b.len) {
        return false;
    }
    for (size_t i = 0; i < a.len; i++) {
        char x = a.ptr[i], y = b.ptr[i];
        if ((x >= 'A' && x <= 'Z' ? x + 32 : x) != (y >= 'A' && y <= 'Z' ? y + 32 : y)) {
            return false;
        }
    }
    return true;
}

void forgejo_lower(str s, struct buf *out) {
    for (size_t i = 0; i < s.len; i++) {
        char x = s.ptr[i];
        buf_put_byte(out, x >= 'A' && x <= 'Z' ? (char)(x + 32) : x);
    }
}

static bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static str trim(str s) {
    while (s.len > 0 && is_space(s.ptr[0])) {
        s = str_slice(s, 1, s.len - 1);
    }
    while (s.len > 0 && is_space(s.ptr[s.len - 1])) {
        s.len--;
    }
    return s;
}

bool forgejo_is_queue_label(str name) {
    return str_eq(name, STR(FORGEJO_QUEUE_LABEL)) || str_eq(name, STR("queue"));
}

bool forgejo_is_queue_context(str got, str want) {
    if (str_eq(got, want)) {
        return true;
    }
    if (!str_starts_with(want, STR("anvil")) || !str_starts_with(got, STR("merge-queue"))) {
        return false;
    }
    str rest = str_slice(want, 5, want.len - 5);
    return str_eq(str_slice(got, 11, got.len - 11), rest);
}

bool forgejo_is_queue_user(str login) {
    return str_eq(login, STR(FORGEJO_QUEUE_USER)) || str_eq(login, STR("merge-queue"));
}

bool forgejo_queue_said(str text, str *said) {
    static const str names[] = {STR("anvil "), STR("merge-queue ")};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (str_starts_with(text, names[i])) {
            *said = str_slice(text, names[i].len, text.len - names[i].len);
            return true;
        }
    }
    return false;
}

bool forgejo_is_take_up_branch(str ref) {
    if (!str_starts_with(ref, STR("deps/")) || ref.len == 5) {
        return false;
    }
    for (size_t i = 5; i < ref.len; i++) {
        if (ref.ptr[i] < '0' || ref.ptr[i] > '9') {
            return false;
        }
    }
    return true;
}

int64_t forgejo_unix(str s) {
    struct date_moment m;
    return date_rfc3339_parse(trim(s), &m) ? m.unix : 0;
}

// --- The client ---------------------------------------------------------------------------------

static struct forgejo_client *client_of(str base, str token) {
    struct allocator *a = alloc_heap();
    struct forgejo_client *c = ALLOC_ZEROED(a, struct forgejo_client, 1);
    c->a = a;
    buf_init(&c->base, a);
    buf_put(&c->base, base);
    buf_init(&c->token, a);
    buf_put(&c->token, token);
    return c;
}

STATUS enum status forgejo_client_new(struct forgejo_client **out, struct forgejo_error *err) {
    struct buf token;
    buf_init(&token, alloc_heap());
    bool have = platform_env(platform_env_forgejo_token, &token) && token.len > 0;
    if (!have) {
        buf_clear(&token);
        bool found = false;
        struct error why;
        if (platform_credential_read(STR("git:https://" FORGEJO_HOST), &token, &found, &why) != status_ok || !found) {
            buf_drop(&token);
            return forgejo_fail(err, forgejo_other,
                                "no sign-in for " FORGEJO_HOST " in git's credential helper: store a Forgejo access "
                                "token with `git credential approve` (README, Forgejo)");
        }
        if (token.len == 0) {
            buf_drop(&token);
            return forgejo_fail(err, forgejo_other, "git's credential helper has no token for " FORGEJO_HOST);
        }
    }
    struct forgejo_client *c = client_of(STR("https://" FORGEJO_HOST "/api/v1"), buf_str(&token));
    if (token.len > 0) {
        memset(token.ptr, 0, token.len);
    }
    buf_drop(&token);
    c->http = netclient_shared();
    c->writes = netclient_client_new(&(struct netclient_options){.redirects = netclient_redirects_never});
    *out = c;
    return status_ok;
}

struct forgejo_client *forgejo_client_at(str base, str token, const struct netclient_options *options) {
    struct forgejo_client *c = client_of(base, token);
    struct netclient_options o = options != nullptr ? *options : (struct netclient_options){0};
    o.redirects = netclient_redirects_follow;
    c->http = netclient_client_new(&o);
    c->options = o;
    o.redirects = netclient_redirects_never;
    c->writes = netclient_client_new(&o);
    c->owns_http = true;
    return c;
}

void forgejo_client_free(struct forgejo_client *c) {
    if (c == nullptr) {
        return;
    }
    if (c->owns_http) {
        netclient_client_free(c->http);
    }
    netclient_client_free(c->writes);
    if (c->token.len > 0) {
        memset(c->token.ptr, 0, c->token.len);
    }
    buf_drop(&c->token);
    buf_drop(&c->base);
    ALLOC_DROP(c->a, c, 1);
}

// --- One exchange -------------------------------------------------------------------------------

// The URL of base + path, as Go's http.NewRequest makes it.
STATUS static enum status url_of(str raw, struct buf *url, struct forgejo_error *err) {
    struct error why;
    if (forgejo_go_url(raw, url, &why) != status_ok) {
        return forgejo_fail(err, forgejo_other, "%s", why.text);
    }
    return status_ok;
}

// A JSON body as Go's encoder writes its strings: <, >, &, U+2028 and U+2029 escaped. They only
// stand inside strings, so the whole text is gone over.
static void go_body(str in, struct buf *out) {
    for (size_t i = 0; i < in.len; i++) {
        unsigned char b = (unsigned char)in.ptr[i];
        if (b == '<' || b == '>' || b == '&') {
            buf_format(out, "\\u00%02x", b);
        } else if (b == 0xE2 && i + 2 < in.len && (unsigned char)in.ptr[i + 1] == 0x80 &&
                   ((unsigned char)in.ptr[i + 2] == 0xA8 || (unsigned char)in.ptr[i + 2] == 0xA9)) {
            buf_put(out, (unsigned char)in.ptr[i + 2] == 0xA8 ? STR("\\u2028") : STR("\\u2029"));
            i += 2;
        } else {
            buf_put_byte(out, (char)b);
        }
    }
}

// Up to limit bytes of an answer's body, appended to out, as Go's io.ReadAll(io.LimitReader(body,
// n)); a read error ends it early, and is said in why when why isn't nullptr.
STATUS static enum status read_up_to(struct netclient_response *r, uint64_t limit, struct buf *out,
                              struct netclient_error *why) {
    char chunk[16384];
    uint64_t left = limit;
    while (left > 0) {
        size_t got = 0;
        struct netclient_error e;
        size_t want = left < sizeof chunk ? (size_t)left : sizeof chunk;
        if (netclient_response_read(r, chunk, want, &got, &e) != status_ok) {
            if (why != nullptr) {
                *why = e;
            }
            return status_failed;
        }
        if (got == 0) {
            break;
        }
        buf_put(out, (str){chunk, got});
        left -= got;
    }
    return status_ok;
}

// A request out, through the door its URL is at (doors.h), or to a test's stand-in on loopback: any other API isn't
// reached.
STATUS static enum status client_out(struct netclient_client *via, const struct netclient_request *req,
                                     struct netclient_response **resp, struct netclient_error *why) {
    struct decl_door_test test;
    str rest;
    if (decl_door_stand_in(req->url, &test)) {
        return forgejo_door_forgejo(&test, via, req, resp, why);
    }
    if (decl_door_fits(str_from(forgejo_door_forgejo_far), req->url, &rest)) {
        return forgejo_door_forgejo(nullptr, via, req, resp, why);
    }
    if (decl_door_fits(str_from(forgejo_door_source_far), req->url, &rest)) {
        return forgejo_door_source(nullptr, via, req, resp, why);
    }
    *why = (struct netclient_error){.fault = netclient_fault_other};
    error_set(&why->text, "%.*s: the Forgejo client reaches only Forgejo and source (ix/forgejo-api's doors)",
              (int)req->url.len, req->url.ptr);
    return status_failed;
}

// Sends a request to url with the token and the headers given; a failure to send is said in why.
STATUS static enum status send_request(struct forgejo_client *c, struct netclient_client *via, str method, str url,
                        const struct netclient_header *extra, size_t extra_count, const str *body,
                        struct netclient_response **resp, struct netclient_error *why) {
    struct buf auth;
    buf_init(&auth, c->a);
    buf_put(&auth, STR("token "));
    buf_put(&auth, buf_str(&c->token));
    struct netclient_header headers[4] = {{STR("Authorization"), buf_str(&auth)}};
    size_t count = 1;
    for (size_t i = 0; i < extra_count && count < 4; i++) {
        headers[count++] = extra[i];
    }
    struct buf sent;
    buf_init(&sent, c->a);
    if (body != nullptr) {
        go_body(*body, &sent);
    }
    struct netclient_request req = {
        .method = method,
        .url = url,
        .headers = headers,
        .header_count = count,
        .has_body = body != nullptr,
        .body = buf_str(&sent),
    };
    enum status s = client_out(via, &req, resp, why);
    memset(auth.ptr, 0, auth.len);
    buf_drop(&auth);
    buf_drop(&sent);
    return s;
}

// Calls method path with body as JSON, as the Go package's Do; with want, the 2xx answer's body is
// appended to answer, and a failure to read it after the status is said in *read_failed and
// read_err (Go's decoder reads as it decodes, so a read failing after a whole value goes
// unnoticed).
STATUS static enum status exchange(struct forgejo_client *c, str method, str path, const str *body, bool want,
                            struct buf *answer, bool *read_failed, struct error *read_err,
                            struct forgejo_error *err) {
    struct buf raw, url;
    buf_init(&raw, c->a);
    buf_init(&url, c->a);
    buf_put(&raw, buf_str(&c->base));
    buf_put(&raw, path);
    enum status s = url_of(buf_str(&raw), &url, err);
    buf_drop(&raw);
    if (s != status_ok) {
        buf_drop(&url);
        return s;
    }
    struct netclient_header headers[2] = {{STR("Accept"), STR("application/json")},
                                          {STR("Content-Type"), STR("application/json")}};
    bool write = !str_eq(method, STR("GET")) && !str_eq(method, STR("HEAD"));
    struct netclient_response *resp = nullptr;
    struct netclient_error why;
    s = send_request(c, write ? c->writes : c->http, method, buf_str(&url), headers, body != nullptr ? 2 : 1, body, &resp,
             &why);
    buf_drop(&url);
    if (s != status_ok) {
        return forgejo_fail(err, forgejo_unreachable, FORGEJO_UNREACHABLE ": %.*s",
                            FORGEJO_S(netclient_error_text(&why)));
    }
    uint16_t status = netclient_response_status(resp);
    str line = netclient_response_status_line(resp);
    if (write && status / 100 == 3) {
        str location = STR("");
        (void)netclient_response_header(resp, STR("Location"), &location);
        s = forgejo_fail(err, forgejo_redirected, "%.*s %.*s: %.*s to %.*s: " FORGEJO_REDIRECTED, FORGEJO_S(method),
                         FORGEJO_S(path), FORGEJO_S(line), FORGEJO_S(location));
    } else if (status == 404) {
        s = forgejo_fail(err, forgejo_not_found, "%.*s %.*s: " FORGEJO_NOT_FOUND, FORGEJO_S(method), FORGEJO_S(path));
    } else if (status >= 502 && status <= 504) {
        s = forgejo_fail(err, forgejo_unreachable, "%.*s %.*s: %.*s: " FORGEJO_UNREACHABLE, FORGEJO_S(method),
                         FORGEJO_S(path), FORGEJO_S(line));
    } else if (status / 100 != 2) {
        struct buf msg;
        buf_init(&msg, c->a);
        (void)read_up_to(resp, 400, &msg, nullptr);
        s = forgejo_fail(err, forgejo_other, "%.*s %.*s: %.*s %.*s", FORGEJO_S(method), FORGEJO_S(path),
                         FORGEJO_S(line), FORGEJO_S(trim(buf_str(&msg))));
        buf_drop(&msg);
    } else if (want) {
        struct netclient_error e;
        *read_failed = netclient_response_read_all(resp, answer, &e) != status_ok;
        if (*read_failed) {
            error_set(read_err, "%.*s", FORGEJO_S(netclient_error_text(&e)));
        }
    }
    netclient_response_free(resp);
    return s;
}

// Reads an answer into out: a record of type, or with list a list of them.
STATUS static enum status decode(const struct decl_type *type, bool list, str text, bool read_failed,
                          const struct error *read_err, void *out, struct allocator *a, struct forgejo_error *err) {
    struct error why;
    enum status s = list ? decl_json_read_list(type, text, out, a, &why) : decl_json_read(type, text, out, a, &why);
    if (s == status_ok) {
        return s;
    }
    return forgejo_fail(err, forgejo_other, "%s", read_failed ? read_err->text : why.text);
}

STATUS static enum status request_into(struct forgejo_client *c, str method, str path, const str *body,
                                const struct decl_type *type, bool list, void *out, struct forgejo_error *err) {
    struct buf answer;
    buf_init(&answer, c->a);
    bool read_failed = false;
    struct error read_err;
    enum status s = exchange(c, method, path, body, true, &answer, &read_failed, &read_err, err);
    if (s == status_ok) {
        s = decode(type, list, buf_str(&answer), read_failed, &read_err, out, c->a, err);
    } else if (list) {
        *(struct decl_list_layout *)out = (struct decl_list_layout){0};
    } else {
        memset(out, 0, type->size);
    }
    buf_drop(&answer);
    return s;
}

STATUS enum status forgejo_request(struct forgejo_client *c, str method, str path, const str *body,
                                   struct forgejo_error *err) {
    return exchange(c, method, path, body, false, nullptr, nullptr, nullptr, err);
}

STATUS enum status forgejo_request_into(struct forgejo_client *c, str method, str path, const str *body,
                                        const struct decl_type *type, void *out, struct forgejo_error *err) {
    return request_into(c, method, path, body, type, false, out, err);
}

STATUS enum status forgejo_get(struct forgejo_client *c, str path, const struct decl_type *type, void *out,
                               struct forgejo_error *err) {
    return request_into(c, STR("GET"), path, nullptr, type, false, out, err);
}

STATUS enum status forgejo_get_list(struct forgejo_client *c, str path, const struct decl_type *type, void *list,
                                    struct forgejo_error *err) {
    return request_into(c, STR("GET"), path, nullptr, type, true, list, err);
}

bool forgejo_answers(struct forgejo_client *c) {
    struct forgejo_error err;
    return forgejo_request(c, STR("GET"), STR("/version"), nullptr, &err) == status_ok;
}

STATUS enum status forgejo_pages(struct forgejo_client *c, str path, const struct decl_type *type, void *list,
                                 struct forgejo_error *err) {
    const char *sep = str_find(path, STR("?")) < path.len ? "&" : "?";
    struct buf p;
    buf_init(&p, c->a);
    enum status s = status_ok;
    for (int64_t page = 1;; page++) {
        buf_clear(&p);
        buf_format(&p, "%.*s%slimit=50&page=%" PRId64, FORGEJO_S(path), sep, page);
        struct decl_list_layout got = {0};
        s = forgejo_get_list(c, buf_str(&p), type, &got, err);
        if (s != status_ok) {
            break;
        }
        bool empty = got.len == 0;
        forgejo_list_append(type, list, &got);
        if (empty) {
            break;
        }
    }
    buf_drop(&p);
    if (s != status_ok) {
        forgejo_list_drop(type, list);
    }
    return s;
}

// --- Pull requests ------------------------------------------------------------------------------

// A path made by format, for one call.
[[gnu::format(printf, 2, 3)]] static str path_of(struct buf *p, const char *format, ...) {
    va_list args;
    va_start(args, format);
    buf_vformat(p, format, args);
    va_end(args);
    return buf_str(p);
}

STATUS enum status forgejo_pr(struct forgejo_client *c, str repo, int64_t n, struct forgejo_pr *out,
                              struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get(c, path_of(&p, "/repos/%.*s/pulls/%" PRId64, FORGEJO_S(repo), n), &forgejo_pr_decl,
                                out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_closed_prs(struct forgejo_client *c, str repo, int64_t limit,
                                      struct forgejo_pr_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get_list(
        c, path_of(&p, "/repos/%.*s/pulls?state=closed&sort=recentupdate&limit=%" PRId64, FORGEJO_S(repo), limit),
        &forgejo_pr_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS static enum status open_prs(struct forgejo_client *c, str repo, struct forgejo_pr_list *out,
                            struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get_list(c, path_of(&p, "/repos/%.*s/pulls?state=open&limit=50", FORGEJO_S(repo)),
                                     &forgejo_pr_decl, out, err);
    buf_drop(&p);
    return s;
}

// Moves item i of list into out, leaving an empty one in its place.
static void take_pr(struct forgejo_pr_list *list, size_t i, struct forgejo_pr *out) {
    *out = list->items[i];
    list->items[i] = (struct forgejo_pr){0};
}

STATUS enum status forgejo_pr_by_head(struct forgejo_client *c, str repo, str head, struct forgejo_pr *out,
                                      bool *found, struct forgejo_error *err) {
    *found = false;
    *out = (struct forgejo_pr){0};
    struct forgejo_pr_list open = {0}, closed = {0};
    if (open_prs(c, repo, &open, err) != status_ok) {
        return status_failed;
    }
    if (forgejo_closed_prs(c, repo, 50, &closed, err) != status_ok) {
        forgejo_list_drop(&forgejo_pr_decl, &open);
        return status_failed;
    }
    struct forgejo_pr_list *lists[] = {&open, &closed};
    for (size_t l = 0; l < 2 && !*found; l++) {
        for (size_t i = 0; i < lists[l]->len; i++) {
            if (str_eq(buf_str(&lists[l]->items[i].head.ref), head)) {
                take_pr(lists[l], i, out);
                *found = true;
                break;
            }
        }
    }
    forgejo_list_drop(&forgejo_pr_decl, &open);
    forgejo_list_drop(&forgejo_pr_decl, &closed);
    return status_ok;
}

STATUS enum status forgejo_open_take_up(struct forgejo_client *c, str repo, struct forgejo_pr *out, bool *found,
                                        struct forgejo_error *err) {
    *found = false;
    *out = (struct forgejo_pr){0};
    struct forgejo_pr_list open = {0};
    if (open_prs(c, repo, &open, err) != status_ok) {
        return status_failed;
    }
    size_t best = open.len;
    for (size_t i = 0; i < open.len; i++) {
        if (forgejo_is_take_up_branch(buf_str(&open.items[i].head.ref)) &&
            (best == open.len || open.items[i].number > open.items[best].number)) {
            best = i;
        }
    }
    if (best < open.len) {
        take_pr(&open, best, out);
        *found = true;
    }
    forgejo_list_drop(&forgejo_pr_decl, &open);
    return status_ok;
}

STATUS enum status forgejo_reviews(struct forgejo_client *c, str repo, int64_t n, struct forgejo_review_list *out,
                                   struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s =
        forgejo_get_list(c, path_of(&p, "/repos/%.*s/pulls/%" PRId64 "/reviews?limit=50", FORGEJO_S(repo), n),
                         &forgejo_review_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_comments(struct forgejo_client *c, str repo, int64_t n,
                                    struct forgejo_comment_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s =
        forgejo_get_list(c, path_of(&p, "/repos/%.*s/issues/%" PRId64 "/comments?limit=50", FORGEJO_S(repo), n),
                         &forgejo_comment_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_review_comments(struct forgejo_client *c, str repo, int64_t n, int64_t review,
                                           struct forgejo_comment_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get_list(
        c, path_of(&p, "/repos/%.*s/pulls/%" PRId64 "/reviews/%" PRId64 "/comments", FORGEJO_S(repo), n, review),
        &forgejo_comment_decl, out, err);
    buf_drop(&p);
    return s;
}

// A request with no body and no answer read, to a path made by format.
STATUS [[gnu::format(printf, 4, 5)]] static enum status call(struct forgejo_client *c, struct forgejo_error *err,
                                                      str method, const char *format, ...) {
    struct buf p;
    buf_init(&p, c->a);
    va_list args;
    va_start(args, format);
    buf_vformat(&p, format, args);
    va_end(args);
    enum status s = forgejo_request(c, method, buf_str(&p), nullptr, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_update_branch(struct forgejo_client *c, str repo, int64_t n, struct forgejo_error *err) {
    return call(c, err, STR("POST"), "/repos/%.*s/pulls/%" PRId64 "/update?style=merge", FORGEJO_S(repo), n);
}

STATUS enum status forgejo_merge(struct forgejo_client *c, str repo, int64_t n, str head, bool force,
                                 struct forgejo_error *err) {
    if (head.len == 0) {
        return forgejo_fail(err, forgejo_other, "the verified head is required for a merge");
    }
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("Do"));
    decl_json_string(&w, STR("squash"));
    decl_json_key(&w, STR("delete_branch_after_merge"));
    decl_json_bool(&w, true);
    decl_json_key(&w, STR("force_merge"));
    decl_json_bool(&w, force);
    decl_json_key(&w, STR("head_commit_id"));
    decl_json_string(&w, head);
    decl_json_object_end(&w);
    str body = buf_str(&b);
    enum status s = forgejo_request(c, STR("POST"), path_of(&p, "/repos/%.*s/pulls/%" PRId64 "/merge", FORGEJO_S(repo), n),
                                    &body, err);
    buf_drop(&b);
    buf_drop(&p);
    // How Forgejo words its refusal, hard-coded there, not translated.
    str said = forgejo_error_text(err);
    if (s != status_ok && str_find(said, STR("Please try again later")) < said.len) {
        char was[sizeof err->text.text];
        memcpy(was, err->text.text, sizeof was);
        return forgejo_fail(err, forgejo_try_later, FORGEJO_TRY_LATER ": %s", was);
    }
    return s;
}

STATUS enum status forgejo_set_title(struct forgejo_client *c, str repo, int64_t n, str title,
                                     struct forgejo_error *err) {
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("title"));
    decl_json_string(&w, title);
    decl_json_object_end(&w);
    str body = buf_str(&b);
    enum status s =
        forgejo_request(c, STR("PATCH"), path_of(&p, "/repos/%.*s/pulls/%" PRId64, FORGEJO_S(repo), n), &body, err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_create(struct forgejo_client *c, str repo, str head, str base, str title, str body,
                                  struct forgejo_pr *out, struct forgejo_error *err) {
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("base"));
    decl_json_string(&w, base);
    decl_json_key(&w, STR("body"));
    decl_json_string(&w, body);
    decl_json_key(&w, STR("head"));
    decl_json_string(&w, head);
    decl_json_key(&w, STR("title"));
    decl_json_string(&w, title);
    decl_json_object_end(&w);
    str sent = buf_str(&b);
    enum status s = forgejo_request_into(c, STR("POST"), path_of(&p, "/repos/%.*s/pulls", FORGEJO_S(repo)), &sent,
                                         &forgejo_pr_decl, out, err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

// --- Statuses, runs, jobs and logs --------------------------------------------------------------

STATUS enum status forgejo_statuses(struct forgejo_client *c, str repo, str sha, struct forgejo_status_list *out,
                                    struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_combined_status combined = {0};
    enum status s = forgejo_get(c, path_of(&p, "/repos/%.*s/commits/%.*s/status?limit=100", FORGEJO_S(repo), FORGEJO_S(sha)),
                                &forgejo_combined_status_decl, &combined, err);
    buf_drop(&p);
    *out = (struct forgejo_status_list){0};
    if (s == status_ok) {
        forgejo_list_append(&forgejo_status_decl, out, &combined.statuses);
    }
    decl_drop(&forgejo_combined_status_decl, &combined);
    return s;
}

STATUS enum status forgejo_commit_runs(struct forgejo_client *c, str repo, str sha, struct forgejo_run_list *out,
                                       struct forgejo_error *err) {
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(sha, &q);
    struct forgejo_run_page page = {0};
    enum status s = forgejo_get(
        c, path_of(&p, "/repos/%.*s/actions/runs?head_sha=%.*s&limit=50", FORGEJO_S(repo), FORGEJO_S(buf_str(&q))),
        &forgejo_run_page_decl, &page, err);
    buf_drop(&p);
    buf_drop(&q);
    *out = (struct forgejo_run_list){0};
    if (s == status_ok) {
        for (size_t i = 0; i < page.runs.len; i++) {
            if (str_eq(buf_str(&page.runs.items[i].commit_sha), sha)) {
                *DECL_PUSH(*out, c->a) = page.runs.items[i];
                page.runs.items[i] = (struct forgejo_run){0};
            }
        }
    }
    decl_drop(&forgejo_run_page_decl, &page);
    return s;
}

STATUS enum status forgejo_run(struct forgejo_client *c, str repo, int64_t index, struct forgejo_run *out,
                               struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_run_page page = {0};
    enum status s =
        forgejo_get(c, path_of(&p, "/repos/%.*s/actions/runs?run_number=%" PRId64 "&limit=1", FORGEJO_S(repo), index),
                    &forgejo_run_page_decl, &page, err);
    buf_drop(&p);
    *out = (struct forgejo_run){0};
    if (s == status_ok && page.runs.len > 0) {
        *out = page.runs.items[0];
        page.runs.items[0] = (struct forgejo_run){0};
    }
    decl_drop(&forgejo_run_page_decl, &page);
    return s;
}

STATUS enum status forgejo_jobs(struct forgejo_client *c, str repo, int64_t run_id, struct forgejo_job_list *out,
                                struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s =
        forgejo_get_list(c, path_of(&p, "/repos/%.*s/actions/runs/%" PRId64 "/jobs", FORGEJO_S(repo), run_id),
                         &forgejo_job_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_job(struct forgejo_client *c, str repo, int64_t id, struct forgejo_job *out,
                               struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get(c, path_of(&p, "/repos/%.*s/actions/jobs/%" PRId64, FORGEJO_S(repo), id),
                                &forgejo_job_decl, out, err);
    buf_drop(&p);
    return s;
}

// Asks for a log from offset. Past the end is no bytes and no error, so a reader can ask what a
// running job has added.
STATUS static enum status job_log_at(struct forgejo_client *c, str path, int64_t offset, struct buf *out,
                              struct forgejo_error *err) {
    struct buf raw, url, range;
    buf_init(&raw, c->a);
    buf_init(&url, c->a);
    buf_init(&range, c->a);
    buf_put(&raw, buf_str(&c->base));
    buf_put(&raw, path);
    enum status s = url_of(buf_str(&raw), &url, err);
    buf_drop(&raw);
    struct netclient_response *resp = nullptr;
    if (s == status_ok) {
        buf_format(&range, "bytes=%" PRId64 "-", offset);
        struct netclient_header headers[2] = {{STR("Accept"), STR("text/plain")}, {STR("Range"), buf_str(&range)}};
        struct netclient_error why;
        if (send_request(c, c->http, STR("GET"), buf_str(&url), headers, offset > 0 ? 2 : 1, nullptr, &resp, &why) !=
            status_ok) {
            s = forgejo_fail(err, forgejo_other, "%.*s", FORGEJO_S(netclient_error_text(&why)));
        }
    }
    buf_drop(&url);
    buf_drop(&range);
    if (s != status_ok) {
        return s;
    }
    uint16_t status = netclient_response_status(resp);
    if (status == 416) {
        netclient_response_free(resp);
        return status_ok;
    }
    if (status / 100 == 2) {
        size_t was = out->len;
        struct netclient_error why;
        if (netclient_response_read_all(resp, out, &why) != status_ok) {
            out->len = was;
            s = forgejo_fail(err, forgejo_other, "%.*s", FORGEJO_S(netclient_error_text(&why)));
        }
        netclient_response_free(resp);
        return s;
    }
    struct buf head;
    buf_init(&head, c->a);
    (void)read_up_to(resp, 4096, &head, nullptr);
    struct forgejo_problem problem = {0};
    struct error ignored;
    if (decl_json_read(&forgejo_problem_decl, buf_str(&head), &problem, c->a, &ignored) != status_ok) {
        problem = (struct forgejo_problem){0};
    }
    buf_drop(&head);
    str message = buf_str(&problem.message);
    if (str_find(message, STR("file does not exist")) < message.len) {
        // Its storage error ("dbfs open actions_log/: file does not exist") says only that no log
        // file was ever made; why is the job's to say.
        s = forgejo_fail(err, forgejo_no_log, FORGEJO_NO_LOG ": Forgejo never stored one for it");
    } else if (status == 404) {
        s = forgejo_fail(err, forgejo_no_log, FORGEJO_NO_LOG ": %.*s", FORGEJO_S(message));
    } else {
        s = forgejo_fail(err, forgejo_other, "GET %.*s: %.*s %.*s", FORGEJO_S(path),
                         FORGEJO_S(netclient_response_status_line(resp)), FORGEJO_S(message));
    }
    decl_drop(&forgejo_problem_decl, &problem);
    netclient_response_free(resp);
    return s;
}

STATUS enum status forgejo_job_log(struct forgejo_client *c, str repo, int64_t id, int64_t offset, struct buf *out,
                                   struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s =
        job_log_at(c, path_of(&p, "/repos/%.*s/actions/jobs/%" PRId64 "/logs", FORGEJO_S(repo), id), offset, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_step_log(struct forgejo_client *c, str repo, int64_t id, int64_t step, struct buf *out,
                                    struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = job_log_at(
        c, path_of(&p, "/repos/%.*s/actions/jobs/%" PRId64 "/logs?step=%" PRId64, FORGEJO_S(repo), id, step), 0,
        out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_attempt_log(struct forgejo_client *c, str repo, int64_t id, int64_t attempt, int64_t step,
                                       struct buf *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    buf_format(&p, "/repos/%.*s/actions/jobs/%" PRId64 "/logs?attempt=%" PRId64, FORGEJO_S(repo), id, attempt);
    if (step >= 0) {
        buf_format(&p, "&step=%" PRId64, step);
    }
    enum status s = job_log_at(c, buf_str(&p), 0, out, err);
    buf_drop(&p);
    return s;
}

// A GET of url with the token and the headers given; a failure to send is Unreachable.
STATUS static enum status get_raw(struct forgejo_client *c, str link, const struct netclient_header *headers,
                           size_t count, struct netclient_response **resp, struct forgejo_error *err) {
    struct buf url;
    buf_init(&url, c->a);
    enum status s = url_of(link, &url, err);
    if (s == status_ok) {
        struct netclient_error why;
        if (send_request(c, c->http, STR("GET"), buf_str(&url), headers, count, nullptr, resp, &why) != status_ok) {
            s = forgejo_fail(err, forgejo_unreachable, FORGEJO_UNREACHABLE ": %.*s",
                             FORGEJO_S(netclient_error_text(&why)));
        }
    }
    buf_drop(&url);
    return s;
}

// Up to limit bytes of the body appended to out; a read failure is the error, and out is left as
// it was.
STATUS static enum status read_body(struct netclient_response *resp, uint64_t limit, struct buf *out,
                             struct forgejo_error *err) {
    size_t was = out->len;
    struct netclient_error why;
    if (read_up_to(resp, limit, out, &why) != status_ok) {
        out->len = was;
        return forgejo_fail(err, forgejo_other, "%.*s", FORGEJO_S(netclient_error_text(&why)));
    }
    return status_ok;
}

STATUS enum status forgejo_log_head(struct forgejo_client *c, str repo, int64_t id, int64_t n, struct buf *out,
                                    struct forgejo_error *err) {
    struct buf link, range;
    buf_init(&link, c->a);
    buf_init(&range, c->a);
    buf_format(&link, "%.*s/repos/%.*s/actions/jobs/%" PRId64 "/logs", FORGEJO_S(buf_str(&c->base)),
               FORGEJO_S(repo), id);
    buf_format(&range, "bytes=0-%" PRId64, n - 1);
    struct netclient_header headers[2] = {{STR("Accept"), STR("text/plain")}, {STR("Range"), buf_str(&range)}};
    struct netclient_response *resp = nullptr;
    enum status s = get_raw(c, buf_str(&link), headers, 2, &resp, err);
    buf_drop(&link);
    buf_drop(&range);
    if (s != status_ok) {
        return s;
    }
    if (netclient_response_status(resp) / 100 != 2) {
        s = forgejo_fail(err, forgejo_no_log, FORGEJO_NO_LOG ": %.*s", FORGEJO_S(netclient_response_status_line(resp)));
    } else {
        s = read_body(resp, n > 0 ? (uint64_t)n : 0, out, err);
    }
    netclient_response_free(resp);
    return s;
}

STATUS enum status forgejo_rerun_job(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err) {
    return call(c, err, STR("POST"), "/repos/%.*s/actions/jobs/%" PRId64 "/rerun", FORGEJO_S(repo), id);
}

static bool workflow_file(str name) {
    return str_ends_with(name, STR(".yml")) || str_ends_with(name, STR(".yaml"));
}

STATUS enum status forgejo_has_workflows(struct forgejo_client *c, str repo, str ref, bool *has,
                                         struct forgejo_error *err) {
    static const char *const dirs[] = {".forgejo/workflows", ".gitea/workflows", ".github/workflows"};
    *has = false;
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(ref, &q);
    enum status s = status_ok;
    for (size_t d = 0; d < sizeof dirs / sizeof dirs[0] && !*has; d++) {
        buf_clear(&p);
        struct forgejo_named_list files = {0};
        s = forgejo_get_list(
            c, path_of(&p, "/repos/%.*s/contents/%s?ref=%.*s", FORGEJO_S(repo), dirs[d], FORGEJO_S(buf_str(&q))),
            &forgejo_named_decl, &files, err);
        if (s != status_ok) {
            if (err->kind == forgejo_not_found) {
                s = status_ok;
                continue;
            }
            break;
        }
        for (size_t i = 0; i < files.len; i++) {
            if (workflow_file(buf_str(&files.items[i].name))) {
                *has = true;
            }
        }
        forgejo_list_drop(&forgejo_named_decl, &files);
    }
    buf_drop(&p);
    buf_drop(&q);
    return s;
}

STATUS enum status forgejo_workflows(struct forgejo_client *c, str repo, str ref, struct forgejo_strings *out,
                                     struct forgejo_error *err) {
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(ref, &q);
    struct forgejo_content_entry_list list = {0};
    enum status s = forgejo_get_list(
        c, path_of(&p, "/repos/%.*s/contents/.forgejo/workflows?ref=%.*s", FORGEJO_S(repo), FORGEJO_S(buf_str(&q))),
        &forgejo_content_entry_decl, &list, err);
    buf_drop(&p);
    buf_drop(&q);
    *out = (struct forgejo_strings){0};
    for (size_t i = 0; s == status_ok && i < list.len; i++) {
        struct forgejo_content_entry *f = &list.items[i];
        if (str_eq(buf_str(&f->type), STR("file")) && workflow_file(buf_str(&f->name))) {
            *DECL_PUSH(*out, c->a) = f->name;
            f->name = (struct buf){0};
        }
    }
    forgejo_list_drop(&forgejo_content_entry_decl, &list);
    return s;
}

STATUS enum status forgejo_dispatch(struct forgejo_client *c, str repo, str workflow, str ref,
                                    struct forgejo_error *err) {
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("ref"));
    decl_json_string(&w, ref);
    decl_json_object_end(&w);
    str body = buf_str(&b);
    enum status s = forgejo_request(
        c, STR("POST"),
        path_of(&p, "/repos/%.*s/actions/workflows/%.*s/dispatches", FORGEJO_S(repo), FORGEJO_S(workflow)), &body,
        err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_rerun(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err) {
    return call(c, err, STR("POST"), "/repos/%.*s/actions/runs/%" PRId64 "/rerun", FORGEJO_S(repo), id);
}

STATUS enum status forgejo_cancel(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err) {
    return call(c, err, STR("POST"), "/repos/%.*s/actions/runs/%" PRId64 "/cancel", FORGEJO_S(repo), id);
}

STATUS enum status forgejo_runs(struct forgejo_client *c, str repo, str workflow, struct forgejo_moment since,
                                struct forgejo_workflow_run_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_workflow_run_page page = {0};
    enum status s = forgejo_get(c, path_of(&p, "/repos/%.*s/actions/runs?limit=20", FORGEJO_S(repo)),
                                &forgejo_workflow_run_page_decl, &page, err);
    buf_drop(&p);
    *out = (struct forgejo_workflow_run_list){0};
    for (size_t i = 0; s == status_ok && i < page.runs.len; i++) {
        struct forgejo_workflow_run *r = &page.runs.items[i];
        struct date_moment created;
        if (str_eq(buf_str(&r->workflow), workflow) && date_rfc3339_parse(buf_str(&r->created), &created) &&
            (created.unix > since.secs || (created.unix == since.secs && (uint32_t)created.nanos >= since.nanos))) {
            *DECL_PUSH(*out, c->a) = *r;
            *r = (struct forgejo_workflow_run){0};
        }
    }
    decl_drop(&forgejo_workflow_run_page_decl, &page);
    return s;
}

// --- What the strip's CI load reads -------------------------------------------------------------

STATUS enum status forgejo_orgs(struct forgejo_client *c, struct forgejo_strings *out, struct forgejo_error *err) {
    struct forgejo_org_name_list orgs = {0};
    enum status s = forgejo_pages(c, STR("/user/orgs"), &forgejo_org_name_decl, &orgs, err);
    *out = (struct forgejo_strings){0};
    for (size_t i = 0; s == status_ok && i < orgs.len; i++) {
        *DECL_PUSH(*out, c->a) = orgs.items[i].name;
        orgs.items[i].name = (struct buf){0};
    }
    forgejo_list_drop(&forgejo_org_name_decl, &orgs);
    return s;
}

STATUS enum status forgejo_runner_jobs(struct forgejo_client *c, str org, struct forgejo_runner_job_list *out,
                                       struct forgejo_error *err) {
    struct buf p, e;
    buf_init(&p, c->a);
    buf_init(&e, c->a);
    forgejo_path_escape(org, &e);
    enum status s = forgejo_get_list(c, path_of(&p, "/orgs/%.*s/actions/runners/jobs", FORGEJO_S(buf_str(&e))),
                                     &forgejo_runner_job_decl, out, err);
    buf_drop(&p);
    buf_drop(&e);
    return s;
}

static bool has_queue_label(const struct forgejo_issue *i) {
    for (size_t l = 0; l < i->labels.len; l++) {
        if (forgejo_is_queue_label(buf_str(&i->labels.items[l].name))) {
            return true;
        }
    }
    return false;
}

STATUS enum status forgejo_queued_prs(struct forgejo_client *c, struct forgejo_issue_list *out,
                                      struct forgejo_error *err) {
    static const str labels[] = {STR(FORGEJO_QUEUE_LABEL), STR("queue")};
    *out = (struct forgejo_issue_list){0};
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    enum status s = status_ok;
    for (size_t l = 0; l < 2 && s == status_ok; l++) {
        buf_clear(&p);
        buf_clear(&q);
        forgejo_query_escape(labels[l], &q);
        struct forgejo_issue_list some = {0};
        s = forgejo_pages(c, path_of(&p, "/repos/issues/search?type=pulls&state=open&labels=%.*s", FORGEJO_S(buf_str(&q))),
                          &forgejo_issue_decl, &some, err);
        for (size_t i = 0; s == status_ok && i < some.len; i++) {
            bool seen = false;
            for (size_t f = 0; f < out->len && !seen; f++) {
                seen = str_eq(buf_str(&out->items[f].html_url), buf_str(&some.items[i].html_url));
            }
            if (has_queue_label(&some.items[i]) && !seen) {
                *DECL_PUSH(*out, c->a) = some.items[i];
                some.items[i] = (struct forgejo_issue){0};
            }
        }
        forgejo_list_drop(&forgejo_issue_decl, &some);
    }
    buf_drop(&p);
    buf_drop(&q);
    if (s != status_ok) {
        forgejo_list_drop(&forgejo_issue_decl, out);
    }
    return s;
}

STATUS enum status forgejo_queued_since(struct forgejo_client *c, str repo, int64_t n, int64_t *since,
                                        struct forgejo_error *err) {
    *since = 0;
    struct forgejo_timeline_event_list events = {0};
    enum status s = forgejo_timeline(c, repo, n, &events, err);
    for (size_t i = 0; s == status_ok && i < events.len; i++) {
        struct forgejo_timeline_event *e = &events.items[i];
        if (str_eq(buf_str(&e->type), STR("label")) && str_eq(buf_str(&e->body), STR("1")) && e->label.some &&
            forgejo_is_queue_label(buf_str(&e->label.value.name))) {
            int64_t at = forgejo_unix(buf_str(&e->created));
            if (at > *since) {
                *since = at;
            }
        }
    }
    forgejo_list_drop(&forgejo_timeline_event_decl, &events);
    return s;
}

STATUS enum status forgejo_runners(struct forgejo_client *c, str repo, struct forgejo_runner_list *out,
                                   struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    *out = (struct forgejo_runner_list){0};
    enum status s = forgejo_pages(c, path_of(&p, "/repos/%.*s/actions/runners?visible=true", FORGEJO_S(repo)),
                                  &forgejo_runner_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_org_runners(struct forgejo_client *c, str org, struct forgejo_runner_list *out,
                                       struct forgejo_error *err) {
    struct buf p, e;
    buf_init(&p, c->a);
    buf_init(&e, c->a);
    forgejo_path_escape(org, &e);
    *out = (struct forgejo_runner_list){0};
    enum status s = forgejo_pages(c, path_of(&p, "/orgs/%.*s/actions/runners?visible=true", FORGEJO_S(buf_str(&e))),
                                  &forgejo_runner_decl, out, err);
    buf_drop(&p);
    buf_drop(&e);
    return s;
}

// --- What strip-owner reads ---------------------------------------------------------------------

STATUS enum status forgejo_tags(struct forgejo_client *c, str repo, struct forgejo_tag_list *out,
                                struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get_list(c, path_of(&p, "/repos/%.*s/tags?limit=50", FORGEJO_S(repo)), &forgejo_tag_decl,
                                     out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_blocks_outdated(struct forgejo_client *c, str repo, str branch, bool *blocks,
                                           struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_protection_rule_list rules = {0};
    enum status s = forgejo_get_list(c, path_of(&p, "/repos/%.*s/branch_protections", FORGEJO_S(repo)),
                                     &forgejo_protection_rule_decl, &rules, err);
    buf_drop(&p);
    *blocks = false;
    for (size_t i = 0; s == status_ok && i < rules.len; i++) {
        if (str_eq(buf_str(&rules.items[i].rule), branch) || str_eq(buf_str(&rules.items[i].branch), branch)) {
            *blocks = rules.items[i].outdated;
            break;
        }
    }
    forgejo_list_drop(&forgejo_protection_rule_decl, &rules);
    return s;
}

STATUS enum status forgejo_releases(struct forgejo_client *c, str repo, struct forgejo_release_list *out,
                                    struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    enum status s = forgejo_get_list(c, path_of(&p, "/repos/%.*s/releases?limit=10", FORGEJO_S(repo)),
                                     &forgejo_release_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_contains(struct forgejo_client *c, str repo, str ref, str sha, bool *holds,
                                    struct forgejo_error *err) {
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(ref, &q);
    struct forgejo_sha_list commits = {0};
    enum status s = forgejo_get_list(
        c,
        path_of(&p, "/repos/%.*s/commits?limit=50&stat=false&files=false&verification=false&sha=%.*s", FORGEJO_S(repo),
                FORGEJO_S(buf_str(&q))),
        &forgejo_sha_decl, &commits, err);
    buf_drop(&p);
    buf_drop(&q);
    *holds = false;
    for (size_t i = 0; s == status_ok && i < commits.len; i++) {
        if (str_eq(buf_str(&commits.items[i].sha), sha)) {
            *holds = true;
        }
    }
    forgejo_list_drop(&forgejo_sha_decl, &commits);
    return s;
}

STATUS enum status forgejo_after(struct forgejo_client *c, str repo, str ref, str sha, struct forgejo_commit_list *out,
                                 struct forgejo_error *err) {
    struct buf p, r, q;
    buf_init(&p, c->a);
    buf_init(&r, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(ref, &r);
    forgejo_query_escape(sha, &q);
    *out = (struct forgejo_commit_list){0};
    enum status s = status_ok;
    for (int64_t page = 1;; page++) {
        buf_clear(&p);
        struct forgejo_commit_list list = {0};
        s = forgejo_get_list(c,
                             path_of(&p,
                                     "/repos/%.*s/commits?sha=%.*s&not=%.*s&limit=50&page=%" PRId64
                                     "&stat=false&files=false&verification=false",
                                     FORGEJO_S(repo), FORGEJO_S(buf_str(&r)), FORGEJO_S(buf_str(&q)), page),
                             &forgejo_commit_decl, &list, err);
        if (s != status_ok) {
            forgejo_list_drop(&forgejo_commit_decl, out);
            break;
        }
        bool short_page = list.len < 50;
        forgejo_list_append(&forgejo_commit_decl, out, &list);
        if (short_page) {
            break;
        }
    }
    buf_drop(&p);
    buf_drop(&r);
    buf_drop(&q);
    return s;
}

STATUS enum status forgejo_behind(struct forgejo_client *c, str repo, str base, str head, int64_t *behind,
                                  struct forgejo_error *err) {
    struct buf p, h, b;
    buf_init(&p, c->a);
    buf_init(&h, c->a);
    buf_init(&b, c->a);
    forgejo_path_escape(head, &h);
    forgejo_path_escape(base, &b);
    struct forgejo_compare cmp = {0};
    enum status s = forgejo_get(
        c, path_of(&p, "/repos/%.*s/compare/%.*s...%.*s", FORGEJO_S(repo), FORGEJO_S(buf_str(&h)), FORGEJO_S(buf_str(&b))),
        &forgejo_compare_decl, &cmp, err);
    *behind = s == status_ok ? cmp.total_commits : 0;
    buf_drop(&p);
    buf_drop(&h);
    buf_drop(&b);
    return s;
}

// What link serves, up to 1 MiB; what names it in an error.
STATUS static enum status download(struct forgejo_client *c, str link, str what, struct buf *out,
                            struct forgejo_error *err) {
    struct netclient_response *resp = nullptr;
    if (get_raw(c, link, nullptr, 0, &resp, err) != status_ok) {
        return status_failed;
    }
    uint16_t status = netclient_response_status(resp);
    enum status s;
    if (status == 404) {
        s = forgejo_fail(err, forgejo_not_found, "%.*s: " FORGEJO_NOT_FOUND, FORGEJO_S(what));
    } else if (status / 100 != 2) {
        s = forgejo_fail(err, forgejo_other, "%.*s: %.*s", FORGEJO_S(what),
                         FORGEJO_S(netclient_response_status_line(resp)));
    } else {
        s = read_body(resp, 1 << 20, out, err);
    }
    netclient_response_free(resp);
    return s;
}

STATUS enum status forgejo_file(struct forgejo_client *c, str repo, str ref, str path, struct buf *out,
                                struct forgejo_error *err) {
    struct buf link, what, q;
    buf_init(&link, c->a);
    buf_init(&what, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(ref, &q);
    buf_format(&link, "%.*s/repos/%.*s/raw/%.*s?ref=%.*s", FORGEJO_S(buf_str(&c->base)), FORGEJO_S(repo),
               FORGEJO_S(path), FORGEJO_S(buf_str(&q)));
    buf_format(&what, "%.*s at %.*s in %.*s", FORGEJO_S(path), FORGEJO_S(ref), FORGEJO_S(repo));
    enum status s = download(c, buf_str(&link), buf_str(&what), out, err);
    buf_drop(&link);
    buf_drop(&what);
    buf_drop(&q);
    return s;
}

STATUS enum status forgejo_release_file(struct forgejo_client *c, str repo, str tag, str name, struct buf *out,
                                        struct forgejo_error *err) {
    str site = buf_str(&c->base);
    if (str_ends_with(site, STR("/api/v1"))) {
        site.len -= 7;
    }
    struct buf link, what, t, n;
    buf_init(&link, c->a);
    buf_init(&what, c->a);
    buf_init(&t, c->a);
    buf_init(&n, c->a);
    forgejo_path_escape(tag, &t);
    forgejo_path_escape(name, &n);
    buf_format(&link, "%.*s/%.*s/releases/download/%.*s/%.*s", FORGEJO_S(site), FORGEJO_S(repo),
               FORGEJO_S(buf_str(&t)), FORGEJO_S(buf_str(&n)));
    buf_format(&what, "%.*s of %.*s %.*s", FORGEJO_S(name), FORGEJO_S(repo), FORGEJO_S(tag));
    enum status s = download(c, buf_str(&link), buf_str(&what), out, err);
    buf_drop(&link);
    buf_drop(&what);
    buf_drop(&t);
    buf_drop(&n);
    return s;
}

STATUS enum status forgejo_raw(struct forgejo_client *c, str path, struct buf *out, struct forgejo_error *err) {
    struct buf link;
    buf_init(&link, c->a);
    buf_put(&link, buf_str(&c->base));
    buf_put(&link, path);
    struct netclient_response *resp = nullptr;
    enum status s = get_raw(c, buf_str(&link), nullptr, 0, &resp, err);
    buf_drop(&link);
    if (s != status_ok) {
        return s;
    }
    uint16_t status = netclient_response_status(resp);
    if (status == 404) {
        s = forgejo_fail(err, forgejo_not_found, "GET %.*s: " FORGEJO_NOT_FOUND, FORGEJO_S(path));
    } else if (status / 100 != 2) {
        struct buf msg;
        buf_init(&msg, c->a);
        (void)read_up_to(resp, 400, &msg, nullptr);
        s = forgejo_fail(err, forgejo_other, "GET %.*s: %.*s %.*s", FORGEJO_S(path),
                         FORGEJO_S(netclient_response_status_line(resp)), FORGEJO_S(trim(buf_str(&msg))));
        buf_drop(&msg);
    } else {
        s = read_body(resp, UINT64_MAX, out, err);
    }
    netclient_response_free(resp);
    return s;
}

STATUS enum status forgejo_repos(struct forgejo_client *c, str owner, struct forgejo_repo_list *out,
                                 struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    *out = (struct forgejo_repo_list){0};
    enum status s = status_ok;
    for (int64_t page = 1;; page++) {
        buf_clear(&p);
        struct forgejo_repo_list list = {0};
        s = forgejo_get_list(c, path_of(&p, "/orgs/%.*s/repos?limit=50&page=%" PRId64, FORGEJO_S(owner), page),
                             &forgejo_repo_decl, &list, err);
        if (s != status_ok) {
            forgejo_list_drop(&forgejo_repo_decl, out);
            break;
        }
        bool short_page = list.len < 50;
        for (size_t i = 0; i < list.len; i++) {
            if (!list.items[i].archived) {
                *DECL_PUSH(*out, c->a) = list.items[i];
                list.items[i] = (struct forgejo_repo){0};
            }
        }
        forgejo_list_drop(&forgejo_repo_decl, &list);
        if (short_page) {
            break;
        }
    }
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_topics(struct forgejo_client *c, str repo, struct forgejo_strings *out,
                                  struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_topic_list r = {0};
    enum status s = forgejo_get(c, path_of(&p, "/repos/%.*s/topics?limit=50", FORGEJO_S(repo)),
                                &forgejo_topic_list_decl, &r, err);
    buf_drop(&p);
    *out = (struct forgejo_strings){0};
    if (s == status_ok) {
        forgejo_list_append(&decl_string, out, &r.topics);
    }
    decl_drop(&forgejo_topic_list_decl, &r);
    return s;
}

STATUS enum status forgejo_commit_of(struct forgejo_client *c, str repo, str sha, struct forgejo_commit_info *out,
                                     struct forgejo_error *err) {
    struct buf p, e;
    buf_init(&p, c->a);
    buf_init(&e, c->a);
    forgejo_path_escape(sha, &e);
    enum status s = forgejo_get(c,
                                path_of(&p, "/repos/%.*s/git/commits/%.*s?stat=false&files=false&verification=false",
                                        FORGEJO_S(repo), FORGEJO_S(buf_str(&e))),
                                &forgejo_commit_info_decl, out, err);
    buf_drop(&p);
    buf_drop(&e);
    return s;
}

STATUS enum status forgejo_default_branch(struct forgejo_client *c, str repo, struct buf *out,
                                          struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    struct forgejo_repo_branch r = {0};
    enum status s =
        forgejo_get(c, path_of(&p, "/repos/%.*s", FORGEJO_S(repo)), &forgejo_repo_branch_decl, &r, err);
    buf_drop(&p);
    if (s == status_ok) {
        buf_put(out, buf_str(&r.default_branch));
    }
    decl_drop(&forgejo_repo_branch_decl, &r);
    return s;
}

// --- Labels and timelines -----------------------------------------------------------------------

STATUS enum status forgejo_labels(struct forgejo_client *c, str repo, struct forgejo_label_list *out,
                                  struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    *out = (struct forgejo_label_list){0};
    enum status s =
        forgejo_pages(c, path_of(&p, "/repos/%.*s/labels", FORGEJO_S(repo)), &forgejo_label_decl, out, err);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_create_label(struct forgejo_client *c, str repo, str name, str color, str description,
                                        struct forgejo_label *out, struct forgejo_error *err) {
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("color"));
    decl_json_string(&w, color);
    decl_json_key(&w, STR("description"));
    decl_json_string(&w, description);
    decl_json_key(&w, STR("name"));
    decl_json_string(&w, name);
    decl_json_object_end(&w);
    str body = buf_str(&b);
    enum status s = forgejo_request_into(c, STR("POST"), path_of(&p, "/repos/%.*s/labels", FORGEJO_S(repo)), &body,
                                         &forgejo_label_decl, out, err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_add_label(struct forgejo_client *c, str repo, int64_t n, int64_t id,
                                     struct forgejo_error *err) {
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("labels"));
    decl_json_array_begin(&w);
    decl_json_i64(&w, id);
    decl_json_array_end(&w);
    decl_json_object_end(&w);
    str body = buf_str(&b);
    enum status s = forgejo_request(c, STR("POST"), path_of(&p, "/repos/%.*s/issues/%" PRId64 "/labels", FORGEJO_S(repo), n),
                                    &body, err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_remove_label(struct forgejo_client *c, str repo, int64_t n, int64_t id,
                                        struct forgejo_error *err) {
    return call(c, err, STR("DELETE"), "/repos/%.*s/issues/%" PRId64 "/labels/%" PRId64, FORGEJO_S(repo), n, id);
}

STATUS enum status forgejo_timeline(struct forgejo_client *c, str repo, int64_t n,
                                    struct forgejo_timeline_event_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    *out = (struct forgejo_timeline_event_list){0};
    enum status s = forgejo_pages(c, path_of(&p, "/repos/%.*s/issues/%" PRId64 "/timeline", FORGEJO_S(repo), n),
                                  &forgejo_timeline_event_decl, out, err);
    buf_drop(&p);
    return s;
}
