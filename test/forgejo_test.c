// The Rust's tests (rust/src/tests.rs, the Go package's tests carried over), on a scripted Forgejo
// on a local port (server.h), and tests of what the client keeps of Go: its bodies, its RFC 3339
// parser, its URL escaping.
#include "forgejo.h"

#include <ammon_test.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "platform/thread.h"
#include "server.h"

// ---- The scripted server's side

// A request's target as path and query.
static void split_target(const struct seen *req, str *path, str *query) {
    str target = buf_str(&req->target);
    size_t q = str_find(target, STR("?"));
    *path = str_slice(target, 0, q);
    *query = q < target.len ? str_slice(target, q + 1, target.len - q - 1) : STR("");
}

// A query parameter's value, "" when it isn't given.
static str param(const struct seen *req, str key) {
    str path, query;
    split_target(req, &path, &query);
    while (query.len > 0) {
        size_t amp = str_find(query, STR("&"));
        str kv = str_slice(query, 0, amp);
        size_t eq = str_find(kv, STR("="));
        if (eq < kv.len && str_eq(str_slice(kv, 0, eq), key)) {
            return str_slice(kv, eq + 1, kv.len - eq - 1);
        }
        query = amp < query.len ? str_slice(query, amp + 1, query.len - amp - 1) : STR("");
    }
    return STR("");
}

static str path_of(const struct seen *req) {
    str path, query;
    split_target(req, &path, &query);
    return path;
}

// A client of the server, one attempt per call, as Go's tests use the test server's own client.
static struct forgejo_client *client_of(struct server *srv, const char *token) {
    char base[96];
    snprintf(base, sizeof base, "http://%s", srv->addr);
    return forgejo_client_at(str_from(base), str_from(token), &(struct netclient_options){.no_retry = true});
}

// What the server received: each request as "METHOD target", with " body" when with_body.
static void seen_lines(struct server *srv, bool with_body, struct buf *out) {
    platform_mutex_lock(&srv->lock);
    for (size_t i = 0; i < srv->seen_count; i++) {
        const struct seen *s = &srv->seen[i];
        buf_format(out, "%.*s %.*s", (int)s->method.len, s->method.ptr, (int)s->target.len, s->target.ptr);
        if (with_body) {
            buf_format(out, " %.*s", (int)s->body.len, s->body.ptr);
        }
        buf_put_byte(out, '\n');
    }
    platform_mutex_unlock(&srv->lock);
}

// One field of the last request the server received.
enum field : uint8_t { field_target, field_range, field_authorization, field_body };

static void last_seen(struct server *srv, enum field f, struct buf *out) {
    platform_mutex_lock(&srv->lock);
    if (srv->seen_count > 0) {
        const struct seen *s = &srv->seen[srv->seen_count - 1];
        const struct buf *b = f == field_target ? &s->target : f == field_range ? &s->range
                                                           : f == field_authorization ? &s->authorization
                                                                                      : &s->body;
        buf_put(out, buf_str(b));
    }
    platform_mutex_unlock(&srv->lock);
}

static bool contains(str s, str part) {
    return str_find(s, part) < s.len;
}

// ---- A moved repository

static void moved(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit;
    str target = buf_str(&req->target);
    if (str_starts_with(target, STR("/repos/romaine-life/x/"))) {
        struct buf to;
        buf_init(&to, alloc_heap());
        str rest = str_slice(target, 22, target.len - 22);
        buf_format(&to, "/repos/ordos/x/%.*s", (int)rest.len, rest.ptr);
        server_reply(c, 301, buf_str(&to));
        buf_drop(&to);
        return;
    }
    server_reply(c, 200, STR("{\"number\":7}"));
}

// A repository that moved (a transfer to the ordos organization, a rename) answers its old address
// with a 301. A write through it is refused before anything follows it, so it never becomes the
// GET Go's client would send, which answers 2xx and writes nothing; a read still follows it
// (MQ-25, ORD-23).
TEST(a_write_through_a_moved_repository_is_refused_and_a_read_follows) {
    struct server *srv = server_start(moved, nullptr);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_error err;
    str body = STR("{\"Do\":\"squash\"}");
    CHECK_EQ(forgejo_request(c, STR("POST"), STR("/repos/romaine-life/x/pulls/7/merge"), &body, &err), status_failed);
    EXPECT_EQ(err.kind, forgejo_redirected);
    EXPECT(contains(forgejo_error_text(&err), STR("/repos/ordos/x/pulls/7/merge")));
    struct buf seen;
    buf_init(&seen, alloc_heap());
    seen_lines(srv, false, &seen);
    EXPECT_STR_EQ(buf_str(&seen), STR("POST /repos/romaine-life/x/pulls/7/merge\n"));
    buf_drop(&seen);

    struct forgejo_pr pr = {0};
    CHECK_EQ(forgejo_pr(c, STR("romaine-life/x"), 7, &pr, &err), status_ok);
    EXPECT_EQ(pr.number, 7);
    decl_drop(&forgejo_pr_decl, &pr);
    forgejo_client_free(c);
    server_stop(srv);
}

// ---- Job logs

static void growing_log(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit;
    if (str_eq(buf_str(&req->range), STR("bytes=100-"))) {
        server_reply(c, 416, STR(""));
        return;
    }
    server_reply(c, 200, STR("lines\n"));
}

TEST(job_log_reads_as_a_running_job_grows) {
    struct server *srv = server_start(growing_log, nullptr);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_error err;
    struct buf log, last;
    buf_init(&log, alloc_heap());
    buf_init(&last, alloc_heap());

    CHECK_EQ(forgejo_job_log(c, STR("o/r"), 7, 0, &log, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&log), STR("lines\n"));
    last_seen(srv, field_range, &last);
    EXPECT_STR_EQ(buf_str(&last), STR(""));
    buf_clear(&last);
    last_seen(srv, field_target, &last);
    EXPECT_STR_EQ(buf_str(&last), STR("/repos/o/r/actions/jobs/7/logs"));
    buf_clear(&last);
    last_seen(srv, field_authorization, &last);
    EXPECT_STR_EQ(buf_str(&last), STR("token t"));

    // Nothing new is no bytes, not an error.
    buf_clear(&log);
    CHECK_EQ(forgejo_job_log(c, STR("o/r"), 7, 100, &log, &err), status_ok);
    EXPECT_EQ(log.len, 0U);

    CHECK_EQ(forgejo_step_log(c, STR("o/r"), 7, 6, &log, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&log), STR("lines\n"));
    buf_clear(&last);
    last_seen(srv, field_target, &last);
    EXPECT_STR_EQ(buf_str(&last), STR("/repos/o/r/actions/jobs/7/logs?step=6"));

    // A rerun keeps each attempt's log; one is read by its number.
    buf_clear(&log);
    CHECK_EQ(forgejo_attempt_log(c, STR("o/r"), 7, 1, -1, &log, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&log), STR("lines\n"));
    buf_clear(&last);
    last_seen(srv, field_target, &last);
    EXPECT_STR_EQ(buf_str(&last), STR("/repos/o/r/actions/jobs/7/logs?attempt=1"));
    CHECK_EQ(forgejo_attempt_log(c, STR("o/r"), 7, 2, 6, &log, &err), status_ok);
    buf_clear(&last);
    last_seen(srv, field_target, &last);
    EXPECT_STR_EQ(buf_str(&last), STR("/repos/o/r/actions/jobs/7/logs?attempt=2&step=6"));

    buf_drop(&log);
    buf_drop(&last);
    forgejo_client_free(c);
    server_stop(srv);
}

struct canned {
    int code;
    const char *body;
};

static void canned(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit, (void)req;
    const struct canned *a = ctx;
    server_reply(c, a->code, str_from(a->body));
}

TEST(job_log_tells_no_log_from_a_failed_read) {
    static const struct {
        struct canned answer;
        bool no_log;
        const char *says;
    } cases[] = {
        {{404, "{\"message\":\"job has not been executed yet\"}"}, true, "job has not been executed yet"},
        {{404, "{\"message\":\"logs have expired\"}"}, true, "logs have expired"},
        {{500, "{\"message\":\"open logs for task 4357: dbfs open \\\"actions_log/\\\": file does not exist\"}"},
         true,
         "no log: Forgejo never stored one for it"},
        {{500, "{\"message\":\"database is down\"}"}, false, "database is down"},
        {{403, "{\"message\":\"token lacks scope\"}"}, false, "token lacks scope"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct server *srv = server_start(canned, (void *)&cases[i].answer);
        struct forgejo_client *c = client_of(srv, "");
        struct forgejo_error err;
        struct buf log;
        buf_init(&log, alloc_heap());
        CHECK_EQ(forgejo_job_log(c, STR("o/r"), 7, 0, &log, &err), status_failed);
        str text = forgejo_error_text(&err);
        EXPECT_EQ(err.kind == forgejo_no_log, cases[i].no_log);
        EXPECT(contains(text, str_from(cases[i].says)));
        EXPECT(!contains(text, STR("dbfs")));
        buf_drop(&log);
        forgejo_client_free(c);
        server_stop(srv);
    }
}

// ---- Merges

static void merge_check(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit;
    str body = buf_str(&req->body);
    // A scheduled merge ignores the head and waits for an event that may never come.
    if (contains(body, STR("merge_when_checks_succeed")) || !contains(body, STR("\"head_commit_id\":\"new-head\""))) {
        server_reply(c, 409, STR(""));
        return;
    }
    server_reply(c, 204, STR(""));
}

TEST(merge_binds_the_checked_head_and_refuses_a_concurrent_push) {
    struct server *srv = server_start(merge_check, nullptr);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    EXPECT_EQ(forgejo_merge(c, STR("o/r"), 1, STR("old-head"), false, &err), status_failed);
    EXPECT_EQ(forgejo_merge(c, STR("o/r"), 1, STR("new-head"), false, &err), status_ok);
    struct buf body;
    buf_init(&body, alloc_heap());
    last_seen(srv, field_body, &body);
    EXPECT_STR_EQ(buf_str(&body),
                  STR("{\"Do\":\"squash\",\"delete_branch_after_merge\":true,\"force_merge\":false,\"head_commit_id\":"
                      "\"new-head\"}"));
    buf_drop(&body);
    EXPECT_EQ(forgejo_merge(c, STR("o/r"), 1, STR(""), false, &err), status_failed);
    EXPECT_STR_EQ(forgejo_error_text(&err), STR("the verified head is required for a merge"));
    forgejo_client_free(c);
    server_stop(srv);
}

struct refusal {
    struct platform_mutex lock;
    const char *message;
};

static void refuse(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit, (void)req;
    struct refusal *r = ctx;
    platform_mutex_lock(&r->lock);
    struct buf body;
    buf_init(&body, alloc_heap());
    buf_format(&body, "{\"message\":\"%s\"}\n", r->message);
    platform_mutex_unlock(&r->lock);
    server_reply(c, 405, buf_str(&body));
    buf_drop(&body);
}

TEST(merge_names_a_refusal_to_try_later) {
    struct refusal r = {.message = "Please try again later"};
    platform_mutex_init(&r.lock);
    struct server *srv = server_start(refuse, &r);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    CHECK_EQ(forgejo_merge(c, STR("o/r"), 1, STR("head"), false, &err), status_failed);
    EXPECT_EQ(err.kind, forgejo_try_later);
    EXPECT(str_starts_with(forgejo_error_text(&err), STR(FORGEJO_TRY_LATER ": POST /repos/o/r/pulls/1/merge: 405")));
    platform_mutex_lock(&r.lock);
    r.message = "Not all required status checks successful";
    platform_mutex_unlock(&r.lock);
    CHECK_EQ(forgejo_merge(c, STR("o/r"), 1, STR("head"), false, &err), status_failed);
    // A lasting refusal isn't read as a passing one.
    EXPECT_NE(err.kind, forgejo_try_later);
    forgejo_client_free(c);
    server_stop(srv);
    platform_mutex_finish(&r.lock);
}

// ---- Reaching Forgejo

TEST(no_answer_is_unreachable) {
    struct canned gateway = {502, ""};
    struct server *srv = server_start(canned, &gateway);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    CHECK_EQ(forgejo_request(c, STR("GET"), STR("/x"), nullptr, &err), status_failed);
    // A 502 from the proxy.
    EXPECT_EQ(err.kind, forgejo_unreachable);
    EXPECT_STR_EQ(forgejo_error_text(&err), STR("GET /x: 502 Bad Gateway: " FORGEJO_UNREACHABLE));
    forgejo_client_free(c);
    // A port nothing listens on.
    c = client_of(srv, "");
    server_stop(srv);
    CHECK_EQ(forgejo_request(c, STR("GET"), STR("/x"), nullptr, &err), status_failed);
    EXPECT_EQ(err.kind, forgejo_unreachable);
    EXPECT(str_starts_with(forgejo_error_text(&err), STR(FORGEJO_UNREACHABLE ": ")));
    EXPECT(!forgejo_answers(c));
    forgejo_client_free(c);
}

// ---- Workflows, runs and jobs

struct folders {
    const char *dir;
    const char *body;
};

static void workflow_folders(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit;
    const struct folders *f = ctx;
    if (!str_eq(param(req, STR("ref")), STR("abc"))) {
        server_reply(c, 400, STR("read at another ref"));
        return;
    }
    str dir = path_of(req);
    if (str_starts_with(dir, STR("/repos/o/r/contents/"))) {
        dir = str_slice(dir, 20, dir.len - 20);
    }
    for (size_t i = 0; f[i].dir != nullptr; i++) {
        if (str_eq(dir, str_from(f[i].dir))) {
            server_reply(c, 200, str_from(f[i].body));
            return;
        }
    }
    server_reply(c, 404, STR(""));
}

TEST(has_workflows_looks_in_every_folder_forgejo_runs) {
    static const struct folders none[] = {{0}};
    static const struct folders forgejo[] = {{".forgejo/workflows", "[{\"name\":\"ci.yml\"}]"}, {0}};
    static const struct folders gitea[] = {{".gitea/workflows", "[{\"name\":\"ci.yaml\"}]"}, {0}};
    static const struct folders github[] = {{".github/workflows", "[{\"name\":\"ci.yml\"}]"}, {0}};
    static const struct folders readme[] = {{".forgejo/workflows", "[{\"name\":\"README.md\"}]"}, {0}};
    static const struct {
        const struct folders *dirs;
        bool want;
    } cases[] = {{none, false}, {forgejo, true}, {gitea, true}, {github, true}, {readme, false}};
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        struct server *srv = server_start(workflow_folders, (void *)cases[i].dirs);
        struct forgejo_client *c = client_of(srv, "");
        struct forgejo_error err;
        bool has = !cases[i].want;
        CHECK_EQ(forgejo_has_workflows(c, STR("o/r"), STR("abc"), &has, &err), status_ok);
        EXPECT_EQ(has, cases[i].want);
        forgejo_client_free(c);
        server_stop(srv);
    }
}

TEST(has_workflows_reports_a_failed_read) {
    struct canned broken = {500, ""};
    struct server *srv = server_start(canned, &broken);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    bool has = false;
    EXPECT_EQ(forgejo_has_workflows(c, STR("o/r"), STR("abc"), &has, &err), status_failed);
    forgejo_client_free(c);
    server_stop(srv);
}

static void runs_by_number(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit;
    if (!str_eq(path_of(req), STR("/repos/o/r/actions/runs"))) {
        server_reply(c, 404, STR(""));
    } else if (str_eq(param(req, STR("run_number")), STR("257"))) {
        server_reply(c, 200, STR("{\"workflow_runs\":[{\"status\":\"failure\"}]}"));
    } else {
        server_reply(c, 200, STR("{\"workflow_runs\":[]}"));
    }
}

TEST(run_finds_a_run_by_its_number) {
    struct server *srv = server_start(runs_by_number, nullptr);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    struct forgejo_run run = {0};
    CHECK_EQ(forgejo_run(c, STR("o/r"), 257, &run, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&run.status), STR("failure"));
    EXPECT(!forgejo_run_over(&(struct forgejo_run){0}));
    EXPECT(forgejo_run_over(&run));
    decl_drop(&forgejo_run_decl, &run);
    // No such run.
    CHECK_EQ(forgejo_run(c, STR("o/r"), 258, &run, &err), status_ok);
    EXPECT_EQ(run.id, 0);
    decl_drop(&forgejo_run_decl, &run);
    forgejo_client_free(c);
    server_stop(srv);
}

static void job_outputs(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit;
    str path = path_of(req);
    if (str_eq(path, STR("/repos/o/r/actions/runs/900/jobs"))) {
        server_reply(c, 200,
                     STR("[\n"
                         "{\"id\":1,\"name\":\"deliver\",\"status\":\"success\",\"task_id\":11,\"outputs\":{"
                         "\"delivered\":\"published v1.2.3\",\"note\":\"a\\nb\"}},\n"
                         "{\"id\":2,\"name\":\"check\",\"status\":\"success\",\"task_id\":12,\"outputs\":{}},\n"
                         "{\"id\":3,\"name\":\"later\",\"status\":\"waiting\",\"task_id\":0,\"outputs\":null},\n"
                         "{\"id\":4,\"name\":\"old forgejo\",\"status\":\"success\",\"task_id\":14}]"));
    } else if (str_eq(path, STR("/repos/o/r/actions/jobs/1"))) {
        server_reply(c, 200,
                     STR("{\"id\":1,\"name\":\"deliver\",\"status\":\"success\",\"outputs\":{\"delivered\":"
                         "\"applied\"},\"steps\":[]}"));
    } else {
        server_reply(c, 404, STR(""));
    }
}

// A job's outputs, as Forgejo gives them on its job object (FORGEJO-75); a job without them, a
// Forgejo from before them included, reads as none.
TEST(jobs_carry_their_outputs) {
    struct server *srv = server_start(job_outputs, nullptr);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    struct forgejo_job_list jobs = {0};
    CHECK_EQ(forgejo_jobs(c, STR("o/r"), 900, &jobs, &err), status_ok);
    CHECK_EQ(jobs.len, 4U);
    CHECK(jobs.items[0].outputs.some);
    CHECK_EQ(jobs.items[0].outputs.value.len, 2U);
    EXPECT_STR_EQ(buf_str(&jobs.items[0].outputs.value.items[0].key), STR("delivered"));
    EXPECT_STR_EQ(buf_str(&jobs.items[0].outputs.value.items[0].value), STR("published v1.2.3"));
    EXPECT_STR_EQ(buf_str(&jobs.items[0].outputs.value.items[1].key), STR("note"));
    EXPECT_STR_EQ(buf_str(&jobs.items[0].outputs.value.items[1].value), STR("a\nb"));
    for (size_t i = 1; i < jobs.len; i++) {
        EXPECT(!jobs.items[i].outputs.some || jobs.items[i].outputs.value.len == 0);
    }
    forgejo_list_drop(&forgejo_job_decl, &jobs);

    struct forgejo_job job = {0};
    CHECK_EQ(forgejo_job(c, STR("o/r"), 1, &job, &err), status_ok);
    CHECK(job.outputs.some && job.outputs.value.len == 1);
    EXPECT_STR_EQ(buf_str(&job.outputs.value.items[0].value), STR("applied"));
    decl_drop(&forgejo_job_decl, &job);
    forgejo_client_free(c);
    server_stop(srv);
}

// ---- What the client keeps of Go

// Answers read as the Go package read them: unknown keys skipped, a missing field empty, and a
// null changing nothing but a list, map or pointer, which it empties; a whole answer of null is an
// empty list.
TEST(answers_decode_as_go_decodes_them) {
    struct error why;
    struct forgejo_pr pr = {0};
    CHECK_EQ(decl_json_read(&forgejo_pr_decl,
                            STR("{\"number\": 4, \"title\": \"t\", \"labels\": null, \"head\": {\"ref\": \"b\"}, "
                                "\"extra\": [1], \"draft\": null, \"merged_at\": null}"),
                            &pr, alloc_heap(), &why),
             status_ok);
    EXPECT_EQ(pr.number, 4);
    EXPECT_STR_EQ(buf_str(&pr.title), STR("t"));
    EXPECT_STR_EQ(buf_str(&pr.head.ref), STR("b"));
    EXPECT_EQ(pr.labels.len, 0U);
    EXPECT(!pr.draft);
    EXPECT_STR_EQ(buf_str(&pr.merged_at), STR(""));
    decl_drop(&forgejo_pr_decl, &pr);

    struct forgejo_timeline_event ev = {0};
    CHECK_EQ(decl_json_read(&forgejo_timeline_event_decl, STR("{\"label\": null}"), &ev, alloc_heap(), &why),
             status_ok);
    EXPECT(!ev.label.some);
    decl_drop(&forgejo_timeline_event_decl, &ev);

    struct forgejo_runner_job_list jobs = {0};
    CHECK_EQ(decl_json_read_list(&forgejo_runner_job_decl, STR("null"), &jobs, alloc_heap(), &why), status_ok);
    EXPECT_EQ(jobs.len, 0U);

    // A wrong type is an error, and nothing is kept.
    EXPECT_EQ(decl_json_read(&forgejo_pr_decl, STR("{\"number\": \"x\", \"title\": \"kept\"}"), &pr, alloc_heap(),
                             &why),
              status_failed);
    EXPECT_EQ(decl_json_read_list(&forgejo_pr_decl, STR("{\"a\": 1}"), &jobs, alloc_heap(), &why), status_failed);
}

static void echo_created(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)ctx, (void)hit, (void)req;
    server_reply(c, 201, STR("{\"number\":3}"));
}

// Bodies are written as Go writes a map: keys sorted, and <, >, &, U+2028 and U+2029 escaped.
TEST(bodies_are_written_as_go_writes_a_map) {
    struct server *srv = server_start(echo_created, nullptr);
    struct forgejo_client *c = client_of(srv, "");
    struct forgejo_error err;
    struct forgejo_pr pr = {0};
    CHECK_EQ(forgejo_create(c, STR("o/r"), STR("h"), STR("main"), STR("a <b> & c"), STR("x\xe2\x80\xa8y"), &pr, &err),
             status_ok);
    EXPECT_EQ(pr.number, 3);
    decl_drop(&forgejo_pr_decl, &pr);
    struct buf body;
    buf_init(&body, alloc_heap());
    last_seen(srv, field_body, &body);
    EXPECT_STR_EQ(buf_str(&body), STR("{\"base\":\"main\",\"body\":\"x\\u2028y\",\"head\":\"h\",\"title\":\"a "
                                      "\\u003cb\\u003e \\u0026 c\"}"));
    buf_drop(&body);
    forgejo_client_free(c);
    server_stop(srv);
}

TEST(times_read_as_go_reads_rfc_3339) {
    static const struct {
        const char *s;
        int64_t want;
    } cases[] = {
        {"2026-12-03T10:00:00Z", 1'796'292'000},      {"2026-12-03T02:00:00-08:00", 1'796'292'000},
        {"2026-12-03T2:00:00-08:00", 1'796'292'000},  {"2026-12-03T10:00:00.999Z", 1'796'292'000},
        {"1969-12-31T23:59:59.5Z", -1},               {"2026-02-29T10:00:00Z", 0},
        {"2026-12-03 10:00:00Z", 0},                  {"2026-12-03T10:00:00", 0},
        {"2026-12-03T24:00:00Z", 0},                  {"", 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        EXPECT_EQ(forgejo_unix(str_from(cases[i].s)), cases[i].want);
    }
    // Trimmed.
    EXPECT_EQ(forgejo_unix(STR(" 2026-12-03T10:00:00Z\n")), 1'796'292'000);
    struct forgejo_moment m;
    CHECK(forgejo_parse_rfc3339(STR("1969-12-31T23:59:59.5Z"), &m));
    EXPECT_EQ(m.nanos, 500'000'000U);
}

TEST(paths_escape_as_go_escapes_them) {
    struct buf out;
    buf_init(&out, alloc_heap());
    forgejo_query_escape(STR("a b/c?d&e=f~g"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("a+b%2Fc%3Fd%26e%3Df~g"));
    buf_clear(&out);
    forgejo_path_escape(STR("a b/c?d&e=f:g@h;i,j"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("a%20b%2Fc%3Fd&e=f:g@h%3Bi%2Cj"));
    buf_clear(&out);
    forgejo_query_escape(STR("\xc3\xa9"), &out);
    EXPECT_STR_EQ(buf_str(&out), STR("%C3%A9"));

    // A URL as Go's http.NewRequest makes it: a validly encoded path kept, another escaped again.
    struct error err;
    buf_clear(&out);
    CHECK_EQ(forgejo_go_url(STR("https://h/api/v1/repos/o/r/raw/a%20b.txt?ref=x y"), &out, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&out), STR("https://h/api/v1/repos/o/r/raw/a%20b.txt?ref=x y"));
    buf_clear(&out);
    CHECK_EQ(forgejo_go_url(STR("https://h/a b\"c"), &out, &err), status_ok);
    EXPECT_STR_EQ(buf_str(&out), STR("https://h/a%20b%22c"));
    EXPECT_EQ(forgejo_go_url(STR("https://h/a%zz"), &out, &err), status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("parse \"https://h/a%zz\": invalid URL escape \"%zz\""));
    EXPECT_EQ(forgejo_go_url(STR("https://h/a\nb"), &out, &err), status_failed);
    EXPECT_STR_EQ(error_text(&err), STR("parse \"https://h/a\\nb\": net/url: invalid control character in URL"));
    buf_drop(&out);
}

TEST(take_up_branches_are_deps_and_a_run_id) {
    EXPECT(forgejo_is_take_up_branch(STR("deps/123")));
    EXPECT(!forgejo_is_take_up_branch(STR("deps/")));
    EXPECT(!forgejo_is_take_up_branch(STR("deps/12a")));
    EXPECT(!forgejo_is_take_up_branch(STR("x/deps/1")));
}

// anvil's names, renamed from merge-queue's (MQ-41).
TEST(anvils_names) {
    EXPECT_CSTR_EQ(FORGEJO_QUEUE_LABEL, "anvil");
    EXPECT_CSTR_EQ(FORGEJO_QUEUE_CONTEXT, "anvil");
    EXPECT_CSTR_EQ(FORGEJO_QUEUE_USER, "anvil");
}

// While anvil still writes merge-queue's names (the rename's rollout), both are read.
TEST(merge_queues_names_are_read_while_anvil_switches) {
    EXPECT(forgejo_is_queue_label(STR("anvil")) && forgejo_is_queue_label(STR("queue")) &&
           !forgejo_is_queue_label(STR("anvil-sets")));
    EXPECT(forgejo_is_queue_context(STR("merge-queue"), STR(FORGEJO_QUEUE_CONTEXT)) &&
           forgejo_is_queue_context(STR("anvil"), STR(FORGEJO_QUEUE_CONTEXT)));
    EXPECT(forgejo_is_queue_context(STR("merge-queue / group"), STR("anvil / group")));
    EXPECT(forgejo_is_queue_context(STR("merge-queue / delivery"), STR("anvil / delivery")));
    EXPECT(!forgejo_is_queue_context(STR("merge-queue / group"), STR(FORGEJO_QUEUE_CONTEXT)) &&
           !forgejo_is_queue_context(STR("anvil"), STR("anvil / group")));
    EXPECT(forgejo_is_queue_user(STR("merge-queue")) && forgejo_is_queue_user(STR("anvil")) &&
           !forgejo_is_queue_user(STR("nelson")));
    str said = STR("");
    CHECK(forgejo_queue_said(STR("anvil writes no bump"), &said));
    EXPECT_STR_EQ(said, STR("writes no bump"));
    CHECK(forgejo_queue_said(STR("merge-queue writes no bump"), &said));
    EXPECT_STR_EQ(said, STR("writes no bump"));
    EXPECT(!forgejo_queue_said(STR("anvilled"), &said));
}

// ---- Sets

// A dependency as Forgejo lists one: an open pull request of repo unless said otherwise.
struct dep {
    const char *repo;
    int n;
    const char *state;
    bool pull;
};

// Each "repo#n" with the dependencies listed for it.
struct link_row {
    const char *id;
    struct dep deps[6];
};

// A repository carrying anvil-cargo, as the repository search finds it, with its default branch's
// Cargo.toml and Cargo.lock ("" for none).
struct cargo_repo {
    const char *repo;
    const char *manifest;
    const char *lock;
};

// A scripted Forgejo of links: what each pull request depends on and what depends on it, the
// repositories carrying anvil-sets, and those carrying anvil-cargo, which the repository search
// finds by topic, a page of two at a time, and whose files it serves at their default branch.
// Pages of links past the first are empty.
struct links {
    const struct link_row *deps;
    const struct link_row *blocks;
    const char *const *sets;
    const struct cargo_repo *cargo;
};

static void write_deps(struct buf *out, const struct link_row *rows, str id) {
    buf_put_byte(out, '[');
    for (size_t k = 0; rows != nullptr && rows[k].id != nullptr; k++) {
        const struct link_row *r = &rows[k];
        if (!str_eq(str_from(r->id), id)) {
            continue;
        }
        for (size_t i = 0; i < 6 && r->deps[i].repo != nullptr; i++) {
            const struct dep *d = &r->deps[i];
            buf_format(out,
                       "%s{\"number\":%d,\"state\":\"%s\",\"title\":\"%s %d\",\"html_url\":\"https://"
                       "forgejo.romaine.life/%s/pulls/%d\",\"repository\":{\"full_name\":\"%s\"}%s}",
                       i > 0 ? "," : "", d->n, d->state, d->repo, d->n, d->repo, d->n, d->repo,
                       d->pull ? ",\"pull_request\":{\"merged\":false}" : "");
        }
    }
    buf_put_byte(out, ']');
}

static void links_server(void *ctx, size_t hit, const struct seen *req, struct conn *c) {
    (void)hit;
    const struct links *l = ctx;
    str path = path_of(req);
    struct buf out;
    buf_init(&out, alloc_heap());
    int code = 404;
    if (str_eq(path, STR("/repos/search"))) {
        code = 200;
        if (!str_eq(param(req, STR("q")), STR("anvil-cargo")) || !str_eq(param(req, STR("topic")), STR("true"))) {
            code = 400;
        }
        str page_text = param(req, STR("page"));
        size_t page = 0;
        for (size_t i = 0; i < page_text.len; i++) {
            page = page * 10 + (size_t)(page_text.ptr[i] - '0');
        }
        buf_put(&out, STR("{\"ok\":true,\"data\":["));
        size_t n = 0;
        for (size_t i = 0; l->cargo != nullptr && l->cargo[i].repo != nullptr; i++) {
            if (page >= 1 && i >= (page - 1) * 2 && i < page * 2) {
                buf_format(&out,
                           "%s{\"full_name\":\"%s\",\"default_branch\":\"main\",\"archived\":false,\"topics\":["
                           "\"anvil-cargo\"]}",
                           n++ > 0 ? "," : "", l->cargo[i].repo);
            }
        }
        buf_put(&out, STR("]}"));
        server_reply(c, code, buf_str(&out));
        buf_drop(&out);
        return;
    }
    str rest = str_starts_with(path, STR("/repos/")) ? str_slice(path, 7, path.len - 7) : STR("");
    for (size_t i = 0; l->cargo != nullptr && l->cargo[i].repo != nullptr; i++) {
        str repo = str_from(l->cargo[i].repo);
        if (str_starts_with(rest, repo) && str_starts_with(str_slice(rest, repo.len, rest.len - repo.len), STR("/raw/"))) {
            str file = str_slice(rest, repo.len + 5, rest.len - repo.len - 5);
            str body = str_from(str_eq(file, STR("Cargo.toml")) ? l->cargo[i].manifest : l->cargo[i].lock);
            if (!str_eq(param(req, STR("ref")), STR("main"))) {
                server_reply(c, 400, STR("another ref"));
            } else if ((!str_eq(file, STR("Cargo.toml")) && !str_eq(file, STR("Cargo.lock"))) || body.len == 0) {
                server_reply(c, 404, STR(""));
            } else {
                server_reply(c, 200, body);
            }
            buf_drop(&out);
            return;
        }
    }
    if (str_ends_with(rest, STR("/topics"))) {
        str repo = str_slice(rest, 0, rest.len - 7);
        bool on = false;
        for (size_t i = 0; l->sets[i] != nullptr; i++) {
            on = on || str_eq(repo, str_from(l->sets[i]));
        }
        server_reply(c, 200, on ? STR("{\"topics\":[\"anvil-sets\"]}") : STR("{\"topics\":[]}"));
        buf_drop(&out);
        return;
    }
    // owner/name/pulls/n, owner/name/issues/n/kind
    str parts[6];
    size_t count = 0;
    while (count < 6) {
        size_t slash = str_find(rest, STR("/"));
        parts[count++] = str_slice(rest, 0, slash);
        if (slash == rest.len) {
            break;
        }
        rest = str_slice(rest, slash + 1, rest.len - slash - 1);
    }
    if (count == 4 && str_eq(parts[2], STR("pulls"))) {
        buf_format(&out,
                   "{\"number\":%.*s,\"title\":\"%.*s/%.*s\",\"state\":\"open\",\"head\":{\"sha\":\"%.*s/%.*s-head\"}}",
                   (int)parts[3].len, parts[3].ptr, (int)parts[0].len, parts[0].ptr, (int)parts[1].len, parts[1].ptr,
                   (int)parts[0].len, parts[0].ptr, (int)parts[1].len, parts[1].ptr);
        code = 200;
    } else if (count == 5 && str_eq(parts[2], STR("issues"))) {
        code = 200;
        if (!str_eq(param(req, STR("page")), STR("1"))) {
            buf_put(&out, STR("[]"));
        } else {
            struct buf id;
            buf_init(&id, alloc_heap());
            buf_format(&id, "%.*s/%.*s#%.*s", (int)parts[0].len, parts[0].ptr, (int)parts[1].len, parts[1].ptr,
                       (int)parts[3].len, parts[3].ptr);
            write_deps(&out, str_eq(parts[4], STR("dependencies")) ? l->deps : l->blocks, buf_str(&id));
            buf_drop(&id);
        }
    }
    server_reply(c, code, buf_str(&out));
    buf_drop(&out);
}

// The set of pull request n of repo, read with forgejo_set.
static void read_set(struct forgejo_client *c, const char *repo, int64_t n, struct forgejo_set *set,
                     struct forgejo_outside_links *outside, enum status *s, struct forgejo_error *err) {
    *set = (struct forgejo_set){0};
    *outside = (struct forgejo_outside_links){0};
    struct forgejo_pr pr = {0};
    *s = forgejo_pr(c, str_from(repo), n, &pr, err);
    if (*s == status_ok) {
        *s = forgejo_set(c, str_from(repo), &pr, set, outside, err);
    }
    decl_drop(&forgejo_pr_decl, &pr);
}

// The set's ids, joined by spaces.
static void ids_of(const struct forgejo_set *set, struct buf *out) {
    struct forgejo_strings ids;
    forgejo_set_ids(set, &ids, alloc_heap());
    for (size_t i = 0; i < ids.len; i++) {
        buf_format(out, "%s%.*s", i > 0 ? " " : "", (int)ids.items[i].len, ids.items[i].ptr);
    }
    forgejo_list_drop(&decl_string, &ids);
}

static str root_id(const struct forgejo_set *set, struct buf *out) {
    buf_clear(out);
    forgejo_set_member_id(forgejo_set_root(set), out);
    return buf_str(out);
}

static str upstream_of(const struct forgejo_set *set, const char *id, struct buf *out) {
    buf_clear(out);
    const struct forgejo_set_member *m = forgejo_set_member(set, str_from(id));
    for (size_t i = 0; m != nullptr && i < m->upstream.len; i++) {
        buf_format(out, "%s%.*s", i > 0 ? " " : "", (int)m->upstream.items[i].len, m->upstream.items[i].ptr);
    }
    return buf_str(out);
}

static bool link_is(const struct forgejo_outside_link *l, const char *from, const char *to, bool from_outside,
                    const char *edge) {
    return l != nullptr && str_eq(buf_str(&l->from), str_from(from)) && str_eq(buf_str(&l->to), str_from(to)) &&
           l->from_outside == from_outside && str_eq(buf_str(&l->edge), str_from(edge));
}

// A set is the closure of the links both ways, across the repositories carrying anvil-sets: an app
// depending on a library, and a tool depending on the same library, are one set from any member;
// an issue, a closed pull request, one of the same repository and one of a repository without
// anvil-sets join nothing, the last coming back as an outside link. Its root is the member
// depending on no other, as anvil's is.
TEST(a_set_is_the_closure_of_dependency_links_both_ways) {
    static const struct link_row deps[] = {
        {"o/app#5",
         {{"o/lib", 2, "open", true},
          {"o/lib", 9, "open", false},
          {"o/old", 3, "closed", true},
          {"o/app", 4, "open", true},
          {"o/plain", 8, "open", true}}},
        {"o/tool#7", {{"o/lib", 2, "open", true}}},
        {0},
    };
    static const struct link_row blocks[] = {
        {"o/lib#2", {{"o/app", 5, "open", true}, {"o/tool", 7, "open", true}}},
        {0},
    };
    static const char *const sets[] = {"o/app", "o/lib", "o/tool", nullptr};
    struct links l = {deps, blocks, sets, nullptr};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    static const struct {
        const char *repo;
        int64_t n;
    } from[] = {{"o/app", 5}, {"o/lib", 2}, {"o/tool", 7}};
    struct buf text;
    buf_init(&text, alloc_heap());
    for (size_t i = 0; i < 3; i++) {
        struct forgejo_set set;
        struct forgejo_outside_links outside;
        enum status s;
        struct forgejo_error err;
        read_set(c, from[i].repo, from[i].n, &set, &outside, &s, &err);
        CHECK_EQ(s, status_ok);
        buf_clear(&text);
        ids_of(&set, &text);
        EXPECT_STR_EQ(buf_str(&text), STR("o/app#5 o/lib#2 o/tool#7"));
        EXPECT_STR_EQ(root_id(&set, &text), STR("o/lib#2"));
        EXPECT_STR_EQ(upstream_of(&set, "o/app#5", &text), STR("o/lib#2"));
        EXPECT_STR_EQ(upstream_of(&set, "o/tool#7", &text), STR("o/lib#2"));
        EXPECT_STR_EQ(buf_str(&forgejo_set_member(&set, STR("o/tool#7"))->pr.head.sha), STR("o/tool-head"));
        CHECK_EQ(outside.len, 1U);
        EXPECT(link_is(&outside.items[0], "o/app#5", "o/plain#8", false, ""));
        buf_clear(&text);
        forgejo_outside_link_held(&outside.items[0], &text);
        EXPECT(str_starts_with(buf_str(&text), STR("depends on o/plain#8, whose repository lacks anvil-sets")));
        forgejo_set_drop(&set);
        forgejo_outside_links_drop(&outside);
    }
    buf_drop(&text);
    forgejo_client_free(c);
    server_stop(srv);
}

// A world's root manifest and lock: the root takes w/lib from our Forgejo by tag, w/app from its
// GitHub copy, and a crate from crates.io.
#define ROOT_MANIFEST "[package]\nname = \"root\"\n\n[package.metadata.anvil]\nworld = true\n"
#define ROOT_LOCK                                                                                                  \
    "version = 4\n"                                                                                                \
    "\n"                                                                                                           \
    "[[package]]\n"                                                                                                \
    "name = \"lib\"\n"                                                                                             \
    "version = \"0.1.3\"\n"                                                                                        \
    "source = \"git+https://forgejo.romaine.life/W/Lib.git?tag=v0.1.3#0123456789abcdef\"\n"                       \
    "\n"                                                                                                           \
    "[[package]]\n"                                                                                                \
    "name = \"app\"\n"                                                                                             \
    "version = \"0.1.0\"\n"                                                                                        \
    "source = \"git+ssh://git@github.com/w/app/#fedcba9876543210\"\n"                                              \
    "\n"                                                                                                           \
    "[[package]]\n"                                                                                                \
    "name = \"serde\"\n"                                                                                           \
    "version = \"1.0.0\"\n"                                                                                        \
    "source = \"registry+https://github.com/rust-lang/crates.io-index\"\n"                                         \
    "\n"                                                                                                           \
    "[[package]]\n"                                                                                                \
    "name = \"root\"\n"                                                                                            \
    "version = \"0.1.0\"\n"

// The proof world: w/root's lock takes w/lib and w/app; o/cargo carries anvil-cargo but declares no
// world, o/false declares world = false, o/nolock declares one with no lock.
static const struct cargo_repo proof_world[] = {
    {"o/cargo", "[package]\nname = \"cargo\"\n", "version = 4\n"},
    {"o/false", "[package.metadata.anvil]\nworld = false\n", ROOT_LOCK},
    {"o/nolock", ROOT_MANIFEST, ""},
    {"w/root", ROOT_MANIFEST, ROOT_LOCK},
    {0},
};

// The worlds are the repositories carrying anvil-cargo whose manifest declares one, each with the
// repositories its lock takes crates from by git, on our Forgejo or its GitHub copy, read over
// every page of the search; a manifest declaring none, or a root keeping no lock, makes no world.
TEST(worlds_are_read_as_anvil_reads_them) {
    static const char *const sets[] = {nullptr};
    struct links l = {nullptr, nullptr, sets, proof_world};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_worlds w;
    struct forgejo_error err;
    CHECK_EQ(forgejo_worlds(c, &w, &err), status_ok);
    CHECK_EQ(w.len, 1U);
    EXPECT_STR_EQ(buf_str(&w.items[0].root), STR("w/root"));
    CHECK_EQ(w.items[0].members.len, 2U);
    EXPECT_STR_EQ(buf_str(&w.items[0].members.items[0]), STR("w/app"));
    EXPECT_STR_EQ(buf_str(&w.items[0].members.items[1]), STR("w/lib"));
    str root = STR("");
    EXPECT(forgejo_worlds_root_of(&w, STR("w/root"), &root) && str_eq(root, STR("w/root")));
    EXPECT(forgejo_worlds_root_of(&w, STR("W/LIB"), &root) && str_eq(root, STR("w/root")));
    EXPECT(forgejo_worlds_root_of(&w, STR("w/app"), &root) && str_eq(root, STR("w/root")));
    EXPECT(!forgejo_worlds_root_of(&w, STR("o/cargo"), &root));
    EXPECT(!forgejo_worlds_root_of(&w, STR("rust-lang/crates.io-index"), &root));

    // The same worlds, given.
    struct forgejo_worlds given = {0};
    str members[] = {STR("w/lib"), STR("W/App")};
    forgejo_worlds_add(&given, STR("w/root"), members, 2, alloc_heap());
    CHECK_EQ(given.len, 1U);
    EXPECT_STR_EQ(buf_str(&given.items[0].members.items[0]), STR("w/app"));
    EXPECT_STR_EQ(buf_str(&given.items[0].members.items[1]), STR("w/lib"));
    forgejo_worlds_drop(&given);
    forgejo_worlds_drop(&w);
    forgejo_client_free(c);
    server_stop(srv);
}

// A link between two repositories carrying anvil-sets, one in a world and one outside it, joins no
// set (MQ-30, kb world-sets-whole-no-edge): read from the world's side, the member outside depends
// on it across the root's edge and lands after it; read from outside, it is held until the world's
// pull request lands. A link inside the world still makes the set.
TEST(a_link_across_a_world_edge_joins_no_set) {
    static const struct link_row deps[] = {
        {"w/app#5", {{"w/lib", 2, "open", true}}},
        {"o/tool#7", {{"w/lib", 2, "open", true}}},
        {0},
    };
    static const struct link_row blocks[] = {
        {"w/lib#2", {{"w/app", 5, "open", true}, {"o/tool", 7, "open", true}}},
        {0},
    };
    static const char *const sets[] = {"w/app", "w/lib", "o/tool", nullptr};
    struct links l = {deps, blocks, sets, proof_world};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    struct buf text;
    buf_init(&text, alloc_heap());
    static const struct {
        const char *repo;
        int64_t n;
    } from[] = {{"w/app", 5}, {"w/lib", 2}};
    for (size_t i = 0; i < 2; i++) {
        struct forgejo_set set;
        struct forgejo_outside_links outside;
        enum status s;
        struct forgejo_error err;
        read_set(c, from[i].repo, from[i].n, &set, &outside, &s, &err);
        CHECK_EQ(s, status_ok);
        buf_clear(&text);
        ids_of(&set, &text);
        EXPECT_STR_EQ(buf_str(&text), STR("w/app#5 w/lib#2"));
        EXPECT_STR_EQ(root_id(&set, &text), STR("w/lib#2"));
        CHECK_EQ(outside.len, 1U);
        EXPECT(link_is(&outside.items[0], "o/tool#7", "w/lib#2", true, "w/root"));
        buf_clear(&text);
        forgejo_outside_link_why(&outside.items[0], &text);
        EXPECT_STR_EQ(buf_str(&text), STR("o/tool#7, across w/root's world edge, depends on w/lib#2: no companion, "
                                          "so w/lib#2 lands without it"));
        forgejo_set_drop(&set);
        forgejo_outside_links_drop(&outside);
    }

    struct forgejo_set set;
    struct forgejo_outside_links outside;
    enum status s;
    struct forgejo_error err;
    read_set(c, "o/tool", 7, &set, &outside, &s, &err);
    CHECK_EQ(s, status_ok);
    EXPECT_EQ(set.len, 0U);
    CHECK_EQ(outside.len, 1U);
    EXPECT(link_is(&outside.items[0], "o/tool#7", "w/lib#2", false, "w/root"));
    buf_clear(&text);
    forgejo_outside_link_why(&outside.items[0], &text);
    EXPECT_STR_EQ(buf_str(&text), STR("o/tool#7 depends on w/lib#2 across w/root's world edge: no companion, so "
                                      "Forgejo holds it until w/lib#2 lands or closes"));
    forgejo_set_drop(&set);
    forgejo_outside_links_drop(&outside);
    buf_drop(&text);
    forgejo_client_free(c);
    server_stop(srv);
}

// Links that reach no other repository carrying anvil-sets never read the worlds: the repository
// search runs only once a set could cross an edge.
TEST(the_worlds_are_read_only_for_a_link_between_repositories_in_sets) {
    static const struct link_row deps[] = {{"o/app#5", {{"o/plain", 8, "open", true}}}, {0}};
    static const struct link_row blocks[] = {{0}};
    static const char *const sets[] = {"o/app", nullptr};
    struct links l = {deps, blocks, sets, proof_world};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_set set;
    struct forgejo_outside_links outside;
    enum status s;
    struct forgejo_error err;
    read_set(c, "o/app", 5, &set, &outside, &s, &err);
    CHECK_EQ(s, status_ok);
    EXPECT_EQ(set.len, 0U);
    CHECK_EQ(outside.len, 1U);
    EXPECT_EQ(outside.items[0].edge.len, 0U);
    struct buf text;
    buf_init(&text, alloc_heap());
    forgejo_outside_link_why(&outside.items[0], &text);
    EXPECT(str_starts_with(buf_str(&text), STR("o/app#5 depends on o/plain#8, whose repository lacks anvil-sets")));
    buf_clear(&text);
    seen_lines(srv, false, &text);
    EXPECT(!contains(buf_str(&text), STR("/repos/search")));
    buf_drop(&text);
    forgejo_set_drop(&set);
    forgejo_outside_links_drop(&outside);
    forgejo_client_free(c);
    server_stop(srv);
}

TEST(a_pull_request_with_no_links_is_in_no_set) {
    static const char *const sets[] = {"o/app", nullptr};
    struct links l = {nullptr, nullptr, sets, nullptr};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_set set;
    struct forgejo_outside_links outside;
    enum status s;
    struct forgejo_error err;
    read_set(c, "o/app", 1, &set, &outside, &s, &err);
    CHECK_EQ(s, status_ok);
    EXPECT_EQ(set.len, 0U);
    EXPECT_EQ(outside.len, 0U);
    forgejo_client_free(c);
    server_stop(srv);
}

TEST(a_set_holding_two_pull_requests_of_one_repository_is_refused) {
    static const struct link_row deps[] = {
        {"o/app#5", {{"o/lib", 2, "open", true}, {"o/lib", 3, "open", true}}},
        {0},
    };
    static const char *const sets[] = {"o/app", "o/lib", nullptr};
    struct links l = {deps, nullptr, sets, nullptr};
    struct server *srv = server_start(links_server, &l);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_set set;
    struct forgejo_outside_links outside;
    enum status s;
    struct forgejo_error err;
    read_set(c, "o/app", 5, &set, &outside, &s, &err);
    CHECK_EQ(s, status_failed);
    EXPECT_STR_EQ(forgejo_error_text(&err), STR("o/lib#3 and o/lib#2 are both in o/app#5's set: a set holds one "
                                                "pull request per repository"));
    forgejo_client_free(c);
    server_stop(srv);
}

// Dependencies turned off answer 404: no links, not a failure.
TEST(a_repository_without_dependencies_has_none) {
    struct canned off = {404, ""};
    struct server *srv = server_start(canned, &off);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_dependency_list list;
    struct forgejo_error err;
    CHECK_EQ(forgejo_dependencies(c, STR("o/app"), 1, &list, &err), status_ok);
    EXPECT_EQ(list.len, 0U);
    CHECK_EQ(forgejo_blocks(c, STR("o/app"), 1, &list, &err), status_ok);
    EXPECT_EQ(list.len, 0U);
    forgejo_client_free(c);
    server_stop(srv);
}

// The link is written on the pull request that depends, naming the one it depends on by its
// repository's owner and name and its number, as Forgejo's IssueMeta.
TEST(a_dependency_is_added_and_removed_on_the_pull_request_that_depends) {
    struct canned made = {201, "{}"};
    struct server *srv = server_start(canned, &made);
    struct forgejo_client *c = client_of(srv, "t");
    struct forgejo_error err;
    CHECK_EQ(forgejo_add_dependency(c, STR("o/app"), 5, STR("ordos/lib"), 2, &err), status_ok);
    CHECK_EQ(forgejo_remove_dependency(c, STR("o/app"), 5, STR("ordos/lib"), 2, &err), status_ok);
    struct buf seen;
    buf_init(&seen, alloc_heap());
    seen_lines(srv, true, &seen);
    EXPECT_STR_EQ(buf_str(&seen),
                  STR("POST /repos/o/app/issues/5/dependencies {\"index\":2,\"owner\":\"ordos\",\"repo\":\"lib\"}\n"
                      "DELETE /repos/o/app/issues/5/dependencies {\"index\":2,\"owner\":\"ordos\",\"repo\":\"lib\"}\n"));
    buf_drop(&seen);
    EXPECT_EQ(forgejo_add_dependency(c, STR("o/app"), 5, STR("lib"), 2, &err), status_failed);
    EXPECT_STR_EQ(forgejo_error_text(&err), STR("\"lib\" isn't owner/name"));
    forgejo_client_free(c);
    server_stop(srv);
}
