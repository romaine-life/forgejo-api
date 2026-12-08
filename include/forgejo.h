// A small client for the home Forgejo's API (forgejo.romaine.life, nelsong6/forgejo): what the PR
// tools read and do to a pull request there, its CI runs and job logs, merges bound to the head
// that was checked, the merge queue's label, and sets of pull requests across repositories. It
// signs in with FORGEJO_TOKEN, or else the token Git Credential Manager keeps for the host, the
// same credential git uses over HTTPS, so there is one sign-in to keep. Answers are read with
// decl; calls go through netclient.
//
// Every call that can fail returns a status and fills a struct forgejo_error, whose kind tells the
// failures a caller acts on apart (the Rust's Kind). What a call reads is the caller's: a record
// is given back with decl_drop(&forgejo_<record>_decl, &value), a list with forgejo_list_drop, a
// struct buf with buf_drop. A struct buf a call fills is one the caller has initialised; the call
// appends to it.
#ifndef FORGEJO_H
#define FORGEJO_H

#include "base.h"
#include "decl.h"
#include "netclient.h"

// The home Forgejo.
#define FORGEJO_HOST "forgejo.romaine.life"

// The label that puts a pull request in anvil's line (romaine-life/anvil, RLMQ-1), placed by when
// it was last added.
#define FORGEJO_QUEUE_LABEL "anvil"
// The commit status context anvil says where a pull request is, or why it stopped, in.
#define FORGEJO_QUEUE_CONTEXT "anvil"
// anvil's Forgejo user: its bump commits, statuses and comments.
#define FORGEJO_QUEUE_USER "anvil"

// The rename's rollout (MQ-41): anvil wrote merge-queue's names (label `queue`, contexts
// `merge-queue` and `merge-queue / ...`, user `merge-queue`) until it was redeployed. While both
// may be met, the readers below take either name.

// Whether a label hands its pull request to anvil: `anvil`, or merge-queue's `queue`.
bool forgejo_is_queue_label(str name);
// Whether got is anvil's status context want (given by its anvil name), under it or its
// merge-queue name: `anvil / group` is also `merge-queue / group`.
bool forgejo_is_queue_context(str got, str want);
// Whether a Forgejo login is anvil's own user, `anvil` or `merge-queue`.
bool forgejo_is_queue_user(str login);
// What anvil said after its own name, in a comment or a description that starts with it
// (`anvil ...` or `merge-queue ...`); false for text that doesn't.
bool forgejo_queue_said(str text, str *said);

// --- Errors -------------------------------------------------------------------------------------

// What kind of failure an error is, as the Go package's sentinel errors told them apart.
enum forgejo_kind : uint8_t {
    // Anything else: another status, an answer that doesn't decode, a refused request.
    forgejo_other,
    // A 404. It is Forgejo saying a thing is missing only when Forgejo answers (forgejo_answers):
    // while the NAS is down, home DNS can hand out Forgejo's public address, where nginx answers
    // 404 to every path.
    forgejo_not_found,
    // Forgejo not answering: no connection, or the proxy in front of it answering for it while it
    // starts.
    forgejo_unreachable,
    // A job Forgejo holds no log for: it has not started, its log expired, or it stopped before
    // running anything, which Forgejo answers with a 500.
    forgejo_no_log,
    // A merge refused because the PR isn't mergeable right now: Forgejo is checking it against a
    // base that just moved, or it conflicts.
    forgejo_try_later,
    // A write answered with a redirect: the repository the path names has moved (a transfer or
    // rename leaves a 301 at its old address). Followed, it would be a GET, a read that answers
    // 2xx and writes nothing, so a write never follows one.
    forgejo_redirected,
};

// The sentinels' own words, which the errors of their kinds carry.
#define FORGEJO_NOT_FOUND "not found"
#define FORGEJO_UNREACHABLE "Forgejo isn't answering"
#define FORGEJO_NO_LOG "no log"
#define FORGEJO_TRY_LATER "not mergeable right now"
#define FORGEJO_REDIRECTED "a write is not sent through a redirect: name the repository by its new address"

struct forgejo_error {
    struct error text;
    enum forgejo_kind kind;
};

str forgejo_error_text(const struct forgejo_error *e);

// --- The client ---------------------------------------------------------------------------------

struct forgejo_client {
    struct allocator *a; // what every answer is read into
    // The API's root, "https://forgejo.romaine.life/api/v1".
    struct buf base;
    struct buf token;
    struct netclient_client *http;
    // What http was made with: forgejo_worlds' readers each make a client of their own from it.
    struct netclient_options options;
    // What a write is sent with: one that follows no redirect (netclient_redirects_never).
    struct netclient_client *writes;
    bool owns_http;
};

// Signs in with FORGEJO_TOKEN when it is set and not empty, or else the token Git Credential
// Manager keeps for FORGEJO_HOST in the OS's credential store (platform_credential_read of
// "git:https://forgejo.romaine.life"), never prompting. Reads go through netclient's shared
// client. On success *out is the caller's to free with forgejo_client_free.
STATUS enum status forgejo_client_new(struct forgejo_client **out, struct forgejo_error *err);
// A client of base (an API root) signed in with token, whose reads go through a client of its
// own made with options (nullptr for the defaults) and following redirects, and whose writes
// through one following none: what a test points at its own server.
struct forgejo_client *forgejo_client_at(str base, str token, const struct netclient_options *options);
void forgejo_client_free(struct forgejo_client *c);

// --- Records ------------------------------------------------------------------------------------
//
// What the calls read, as decl records. Every field may be missing, and a null reads as Go's
// encoding/json read it into the Go package's structs (.null_empty).

// A list of one record type, laid out as decl's list(k).
#define FORGEJO_LIST(t)                                                                                            \
    struct t##_list {                                                                                              \
        struct allocator *a;                                                                                       \
        struct t *items;                                                                                           \
        size_t len;                                                                                                \
        size_t cap;                                                                                                \
    }

// A list of strings, laid out as decl's list(string).
struct forgejo_strings {
    struct allocator *a;
    struct buf *items;
    size_t len;
    size_t cap;
};

// Gives back a list of items of type (any of the lists here: forgejo_strings with &decl_string)
// and leaves it empty.
void forgejo_list_drop(const struct decl_type *type, void *list);

// A repo's label, or one on a pull request.
#define FORGEJO_LABEL(X)                                                                                           \
    X(i64, id, "id")                                                                                               \
    X(string, name, "name")
DECL_RECORD(forgejo_label, FORGEJO_LABEL);
FORGEJO_LIST(forgejo_label);

// A pull request's head: its branch and commit.
#define FORGEJO_PR_HEAD(X)                                                                                         \
    X(string, ref, "ref")                                                                                          \
    X(string, sha, "sha")
DECL_RECORD(forgejo_pr_head, FORGEJO_PR_HEAD);

// A pull request's base branch.
#define FORGEJO_PR_BASE(X) X(string, ref, "ref")
DECL_RECORD(forgejo_pr_base, FORGEJO_PR_BASE);

// A user, as a reviewer, review or comment names one.
#define FORGEJO_USER(X) X(string, login, "login")
DECL_RECORD(forgejo_user, FORGEJO_USER);

// The part of a pull request the PR tools read. state is open or closed; mergeable is false when
// the branch conflicts with its base.
#define FORGEJO_PR(X)                                                                                              \
    X(i64, number, "number")                                                                                       \
    X(string, title, "title")                                                                                      \
    X(string, body, "body")                                                                                        \
    X(string, html_url, "html_url")                                                                                \
    X(string, state, "state")                                                                                      \
    X(bool, merged, "merged")                                                                                      \
    X(string, merged_at, "merged_at")                                                                              \
    X(string, created, "created_at")                                                                               \
    X(bool, draft, "draft")                                                                                        \
    X(list(record(forgejo_label)), labels, "labels")                                                               \
    X(bool, mergeable, "mergeable")                                                                                \
    X(string, merge_commit_sha, "merge_commit_sha")                                                                \
    X(record(forgejo_pr_head), head, "head")                                                                       \
    X(record(forgejo_pr_base), base, "base")                                                                       \
    X(list(record(forgejo_user)), requested_reviewers, "requested_reviewers")
DECL_RECORD(forgejo_pr, FORGEJO_PR);
FORGEJO_LIST(forgejo_pr);

// One commit status, which is how Forgejo Actions reports each job. status is pending, success,
// error, failure or warning.
#define FORGEJO_STATUS(X)                                                                                          \
    X(string, context, "context")                                                                                  \
    X(string, status, "status")                                                                                    \
    X(string, description, "description")                                                                          \
    X(string, target_url, "target_url")                                                                            \
    X(string, created, "created_at")
DECL_RECORD(forgejo_status, FORGEJO_STATUS);
FORGEJO_LIST(forgejo_status);

// What the API says of a run. index is its number in the repo, as a status's target URL and its
// page name it; title is what Forgejo heads it with; ref the branch or pull request it ran on
// ("main", "#13"); trigger the event that started it (push, pull_request, workflow_dispatch).
#define FORGEJO_RUN(X)                                                                                             \
    X(i64, id, "id")                                                                                               \
    X(string, workflow, "workflow_id")                                                                             \
    X(string, commit_sha, "commit_sha")                                                                            \
    X(string, status, "status")                                                                                    \
    X(string, created, "created")                                                                                  \
    X(string, started, "started")                                                                                  \
    X(string, stopped, "stopped")                                                                                  \
    X(i64, index, "index_in_repo")                                                                                 \
    X(string, event, "event")                                                                                      \
    X(string, html_url, "html_url")                                                                                \
    X(string, title, "title")                                                                                      \
    X(string, ref, "prettyref")                                                                                    \
    X(string, trigger, "trigger_event")
DECL_RECORD(forgejo_run, FORGEJO_RUN);
FORGEJO_LIST(forgejo_run);

// Says the run has ended.
bool forgejo_run_over(const struct forgejo_run *r);

// One step of a job. number is what a step's log is asked for by: 0 is always "Set up job" and
// the last is always "Complete job". started and stopped are RFC 3339, empty until then.
#define FORGEJO_STEP(X)                                                                                            \
    X(i64, number, "number")                                                                                       \
    X(string, name, "name")                                                                                        \
    X(string, status, "status")                                                                                    \
    X(string, started, "started")                                                                                  \
    X(string, stopped, "stopped")
DECL_RECORD(forgejo_step, FORGEJO_STEP);

// One job of a run; only forgejo_job fills in steps. status is waiting, blocked, running,
// success, failure, cancelled or skipped. outputs are the job-level outputs its current task set,
// by name (FORGEJO-75); none given (Go's nil map) is none. The strip reads `delivered` (SO-4).
#define FORGEJO_JOB(X)                                                                                             \
    X(i64, id, "id")                                                                                               \
    X(string, name, "name")                                                                                        \
    X(string, status, "status")                                                                                    \
    X(list(string), needs, "needs")                                                                                \
    X(list(string), runs_on, "runs_on")                                                                            \
    X(string, html_url, "html_url")                                                                                \
    X(i64, task_id, "task_id")                                                                                     \
    X(list(record(forgejo_step)), steps, "steps")                                                                  \
    X(opt(map(string)), outputs, "outputs")
DECL_RECORD(forgejo_job, FORGEJO_JOB);
FORGEJO_LIST(forgejo_job);

// One review's author and verdict: APPROVED, REQUEST_CHANGES, COMMENT or PENDING.
#define FORGEJO_REVIEW(X)                                                                                          \
    X(record(forgejo_user), user, "user")                                                                          \
    X(string, state, "state")                                                                                      \
    X(i64, id, "id")
DECL_RECORD(forgejo_review, FORGEJO_REVIEW);
FORGEJO_LIST(forgejo_review);

// A conversation or review comment.
#define FORGEJO_COMMENT(X)                                                                                         \
    X(record(forgejo_user), user, "user")                                                                          \
    X(string, body, "body")                                                                                        \
    X(string, path, "path")                                                                                        \
    X(i64, line, "position")
DECL_RECORD(forgejo_comment, FORGEJO_COMMENT);
FORGEJO_LIST(forgejo_comment);

// A job Forgejo has waiting for a runner or running on one, as /orgs/{org}/actions/runners/jobs
// lists it: status is waiting or running, needs the jobs it waits on.
#define FORGEJO_RUNNER_JOB(X)                                                                                      \
    X(i64, id, "id")                                                                                               \
    X(string, name, "name")                                                                                        \
    X(string, status, "status")                                                                                    \
    X(list(string), runs_on, "runs_on")                                                                            \
    X(string, html_url, "html_url")                                                                                \
    X(list(string), needs, "needs")
DECL_RECORD(forgejo_runner_job, FORGEJO_RUNNER_JOB);
FORGEJO_LIST(forgejo_runner_job);

// The repo an issue search result is in.
#define FORGEJO_ISSUE_REPOSITORY(X) X(string, full_name, "full_name")
DECL_RECORD(forgejo_issue_repository, FORGEJO_ISSUE_REPOSITORY);

// What an issue search says of a result that is a pull request.
#define FORGEJO_ISSUE_PULL_REQUEST(X) X(bool, draft, "draft")
DECL_RECORD(forgejo_issue_pull_request, FORGEJO_ISSUE_PULL_REQUEST);

// A pull request as the issue search lists it.
#define FORGEJO_ISSUE(X)                                                                                           \
    X(i64, number, "number")                                                                                       \
    X(string, title, "title")                                                                                      \
    X(string, html_url, "html_url")                                                                                \
    X(list(record(forgejo_label)), labels, "labels")                                                               \
    X(record(forgejo_issue_repository), repository, "repository")                                                  \
    X(record(forgejo_issue_pull_request), pull_request, "pull_request")
DECL_RECORD(forgejo_issue, FORGEJO_ISSUE);
FORGEJO_LIST(forgejo_issue);

// A Forgejo Actions runner. status is idle, active (running a job) or offline. A job goes to a
// runner that has every label the job's runs-on names.
#define FORGEJO_RUNNER(X)                                                                                          \
    X(i64, id, "id")                                                                                               \
    X(string, uuid, "uuid")                                                                                        \
    X(string, name, "name")                                                                                        \
    X(string, status, "status")                                                                                    \
    X(list(string), labels, "labels")                                                                              \
    X(string, description, "description")
DECL_RECORD(forgejo_runner, FORGEJO_RUNNER);
FORGEJO_LIST(forgejo_runner);

// One of a repo's releases; commit is the commit it was cut at.
#define FORGEJO_RELEASE(X)                                                                                         \
    X(string, tag, "tag_name")                                                                                     \
    X(string, commit, "target_commitish")                                                                          \
    X(bool, draft, "draft")                                                                                        \
    X(string, created, "created_at")                                                                               \
    X(string, html_url, "html_url")
DECL_RECORD(forgejo_release, FORGEJO_RELEASE);
FORGEJO_LIST(forgejo_release);

// The commit a tag names.
#define FORGEJO_TAG_COMMIT(X) X(string, sha, "sha")
DECL_RECORD(forgejo_tag_commit, FORGEJO_TAG_COMMIT);

// One of a repo's git tags and the commit it names.
#define FORGEJO_TAG(X)                                                                                             \
    X(string, name, "name")                                                                                        \
    X(record(forgejo_tag_commit), commit, "commit")
DECL_RECORD(forgejo_tag, FORGEJO_TAG);
FORGEJO_LIST(forgejo_tag);

// One commit and the commits it was made on, whose own parents a listing leaves out.
#define FORGEJO_COMMIT(X)                                                                                          \
    X(string, sha, "sha")                                                                                          \
    X(list(record(forgejo_commit)), parents, "parents")
DECL_RECORD(forgejo_commit, FORGEJO_COMMIT);
FORGEJO_LIST(forgejo_commit);

// One of an owner's repos, with its topics.
#define FORGEJO_REPO(X)                                                                                            \
    X(string, full_name, "full_name")                                                                              \
    X(bool, archived, "archived")                                                                                  \
    X(list(string), topics, "topics")
DECL_RECORD(forgejo_repo, FORGEJO_REPO);
FORGEJO_LIST(forgejo_repo);

// Who committed a commit, and when.
#define FORGEJO_COMMITTER(X) X(string, date, "date")
DECL_RECORD(forgejo_committer, FORGEJO_COMMITTER);

// A commit's own record: its message and committer.
#define FORGEJO_COMMIT_DETAIL(X)                                                                                   \
    X(string, message, "message")                                                                                  \
    X(record(forgejo_committer), committer, "committer")
DECL_RECORD(forgejo_commit_detail, FORGEJO_COMMIT_DETAIL);

// One commit as Forgejo shows it: its message, when it was committed and its page.
#define FORGEJO_COMMIT_INFO(X)                                                                                     \
    X(string, sha, "sha")                                                                                          \
    X(string, html_url, "html_url")                                                                                \
    X(record(forgejo_commit_detail), commit, "commit")
DECL_RECORD(forgejo_commit_info, FORGEJO_COMMIT_INFO);

// One run of a workflow; id is what the run knows itself by, github.run_id.
#define FORGEJO_WORKFLOW_RUN(X)                                                                                    \
    X(i64, id, "id")                                                                                               \
    X(string, workflow, "workflow_id")                                                                             \
    X(string, status, "status")                                                                                    \
    X(string, created, "created")                                                                                  \
    X(string, html_url, "html_url")
DECL_RECORD(forgejo_workflow_run, FORGEJO_WORKFLOW_RUN);
FORGEJO_LIST(forgejo_workflow_run);

// One entry of a pull request's timeline. A label event (type "label") has a body of "1" when the
// label was added and "" when it was removed (Forgejo v17, models/issues/issue_label.go).
#define FORGEJO_TIMELINE_EVENT(X)                                                                                  \
    X(string, type, "type")                                                                                        \
    X(string, body, "body")                                                                                        \
    X(string, created, "created_at")                                                                               \
    X(opt(record(forgejo_label)), label, "label")
DECL_RECORD(forgejo_timeline_event, FORGEJO_TIMELINE_EVENT);
FORGEJO_LIST(forgejo_timeline_event);

// --- Calls --------------------------------------------------------------------------------------
//
// repo is "owner/name". A path is relative to the API's root and is made into a URL as Go's
// http.NewRequest makes one (forgejo_go_url).

// Calls method path with body as JSON (nullptr for none), not reading the answer. body is sent as
// given but for Go's escapes of <, >, &, U+2028 and U+2029; write its keys sorted, as Go writes a
// map.
STATUS enum status forgejo_request(struct forgejo_client *c, str method, str path, const str *body,
                                   struct forgejo_error *err);
// forgejo_request, reading the answer into out, a value of type that owns nothing yet.
STATUS enum status forgejo_request_into(struct forgejo_client *c, str method, str path, const str *body,
                                        const struct decl_type *type, void *out, struct forgejo_error *err);
// forgejo_request_into with GET, reading into a record of type.
STATUS enum status forgejo_get(struct forgejo_client *c, str path, const struct decl_type *type, void *out,
                               struct forgejo_error *err);
// GET, reading a JSON array (or null) into list, a list of items of type.
STATUS enum status forgejo_get_list(struct forgejo_client *c, str path, const struct decl_type *type, void *list,
                                    struct forgejo_error *err);
// Says whether Forgejo itself is answering, signed in.
bool forgejo_answers(struct forgejo_client *c);

// Pull requests.

STATUS enum status forgejo_pr(struct forgejo_client *c, str repo, int64_t n, struct forgejo_pr *out,
                              struct forgejo_error *err);
// Up to limit of the repo's PRs closed most recently, merged or not.
STATUS enum status forgejo_closed_prs(struct forgejo_client *c, str repo, int64_t limit,
                                      struct forgejo_pr_list *out, struct forgejo_error *err);
// The repo's PR from branch head, open or among the 50 closed most recently; found false with none.
STATUS enum status forgejo_pr_by_head(struct forgejo_client *c, str repo, str head, struct forgejo_pr *out,
                                      bool *found, struct forgejo_error *err);
// The repo's open take-up PR, on `deps/<run id>`; found false with none. The take-up template
// keeps one open, closing older ones as superseded (pipeline-templates suites/deps-pr.mjs); with
// more, the newest.
STATUS enum status forgejo_open_take_up(struct forgejo_client *c, str repo, struct forgejo_pr *out, bool *found,
                                        struct forgejo_error *err);
// Whether ref is a take-up branch: `deps/` and digits.
bool forgejo_is_take_up_branch(str ref);
STATUS enum status forgejo_reviews(struct forgejo_client *c, str repo, int64_t n, struct forgejo_review_list *out,
                                   struct forgejo_error *err);
// The conversation's comments.
STATUS enum status forgejo_comments(struct forgejo_client *c, str repo, int64_t n,
                                    struct forgejo_comment_list *out, struct forgejo_error *err);
// One review's line comments.
STATUS enum status forgejo_review_comments(struct forgejo_client *c, str repo, int64_t n, int64_t review,
                                           struct forgejo_comment_list *out, struct forgejo_error *err);
// Merges the base into the pull request's branch.
STATUS enum status forgejo_update_branch(struct forgejo_client *c, str repo, int64_t n, struct forgejo_error *err);
// Squash-merges head and deletes the branch, returning once both are done. force merges past
// required checks that haven't passed, as an admin may (AGENT-237). merge_when_checks_succeed is
// never sent: Forgejo ignores head_commit_id on a scheduled merge, and nothing fires a schedule on
// a PR that is already green until the next status, approval or push to its base (AHT-22).
STATUS enum status forgejo_merge(struct forgejo_client *c, str repo, int64_t n, str head, bool force,
                                 struct forgejo_error *err);
// Changes a pull request's title (Forgejo marks a draft with a "WIP:" prefix).
STATUS enum status forgejo_set_title(struct forgejo_client *c, str repo, int64_t n, str title,
                                     struct forgejo_error *err);
// Opens a pull request.
STATUS enum status forgejo_create(struct forgejo_client *c, str repo, str head, str base, str title, str body,
                                  struct forgejo_pr *out, struct forgejo_error *err);

// Statuses, runs, jobs and logs.

// The newest status per context on sha.
STATUS enum status forgejo_statuses(struct forgejo_client *c, str repo, str sha, struct forgejo_status_list *out,
                                    struct forgejo_error *err);
// The repo's runs on the commit sha, newest first, whatever started them. Forgejo writes commit
// statuses only for a push's or a pull request's run, so a run a workflow_dispatch started shows
// in this list alone. The list is filtered on the commit here as well as by Forgejo.
STATUS enum status forgejo_commit_runs(struct forgejo_client *c, str repo, str sha, struct forgejo_run_list *out,
                                       struct forgejo_error *err);
// The repo's run numbered index, as a status's target URL names it (not its API id), or an empty
// run (id 0) with no such run.
STATUS enum status forgejo_run(struct forgejo_client *c, str repo, int64_t index, struct forgejo_run *out,
                               struct forgejo_error *err);
// A run's jobs; run_id is its API id, not its number.
STATUS enum status forgejo_jobs(struct forgejo_client *c, str repo, int64_t run_id, struct forgejo_job_list *out,
                                struct forgejo_error *err);
// One job with its steps.
STATUS enum status forgejo_job(struct forgejo_client *c, str repo, int64_t id, struct forgejo_job *out,
                               struct forgejo_error *err);
// A job's whole log from offset: a running job's log so far. Past the end is no bytes and no
// error, so a reader can ask what a running job has added. The offsets hold across the job's end,
// when Forgejo moves the log to its file.
STATUS enum status forgejo_job_log(struct forgejo_client *c, str repo, int64_t id, int64_t offset, struct buf *out,
                                   struct forgejo_error *err);
// One step's slice of a job's log.
STATUS enum status forgejo_step_log(struct forgejo_client *c, str repo, int64_t id, int64_t step, struct buf *out,
                                    struct forgejo_error *err);
// One attempt's log of a job, 1 being its first run: a rerun keeps every earlier attempt's log,
// while forgejo_job_log reads only the latest. A step of 0 or more reads only that step's slice.
STATUS enum status forgejo_attempt_log(struct forgejo_client *c, str repo, int64_t id, int64_t attempt, int64_t step,
                                       struct buf *out, struct forgejo_error *err);
// The start of a job's log, up to n bytes, where the runner that took it names itself.
STATUS enum status forgejo_log_head(struct forgejo_client *c, str repo, int64_t id, int64_t n, struct buf *out,
                                    struct forgejo_error *err);
// Reruns a finished job and the jobs that depend on it; id is its API id. Forgejo refuses a job
// that hasn't finished.
STATUS enum status forgejo_rerun_job(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err);
// Whether ref has a workflow file for Forgejo Actions to run.
STATUS enum status forgejo_has_workflows(struct forgejo_client *c, str repo, str ref, bool *has,
                                         struct forgejo_error *err);
// The workflow files in a repo's .forgejo/workflows at ref.
STATUS enum status forgejo_workflows(struct forgejo_client *c, str repo, str ref, struct forgejo_strings *out,
                                     struct forgejo_error *err);
// Starts a workflow on ref.
STATUS enum status forgejo_dispatch(struct forgejo_client *c, str repo, str workflow, str ref,
                                    struct forgejo_error *err);
// Runs every job of a finished run again, on the run's own commit; id is its API id. Forgejo
// refuses a run that hasn't finished.
STATUS enum status forgejo_rerun(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err);
// Ends a run and every job of it still waiting or running.
STATUS enum status forgejo_cancel(struct forgejo_client *c, str repo, int64_t id, struct forgejo_error *err);

// A moment as seconds since 1970 (negative before) and nanoseconds into that second.
struct forgejo_moment {
    int64_t secs;
    uint32_t nanos;
};

// A workflow's runs created at or after since, newest first.
STATUS enum status forgejo_runs(struct forgejo_client *c, str repo, str workflow, struct forgejo_moment since,
                                struct forgejo_workflow_run_list *out, struct forgejo_error *err);

// What the strip's CI load reads (AGT-43).

// The organizations the token's user is in.
STATUS enum status forgejo_orgs(struct forgejo_client *c, struct forgejo_strings *out, struct forgejo_error *err);
// The org's jobs waiting and running. Forgejo answers with every one, unpaged, and null for none.
STATUS enum status forgejo_runner_jobs(struct forgejo_client *c, str org, struct forgejo_runner_job_list *out,
                                       struct forgejo_error *err);
// The open pull requests carrying anvil's label (or merge-queue's), in every repo the token's user
// can see. The label filter is only a hint: Forgejo drops a label name no repository has and
// answers with every open pull request, so each one's labels are checked here.
STATUS enum status forgejo_queued_prs(struct forgejo_client *c, struct forgejo_issue_list *out,
                                      struct forgejo_error *err);
// When the queue label was last added to pull request n, which is its place in its repo's line,
// as anvil reads it; 0 if the timeline has no such event.
STATUS enum status forgejo_queued_since(struct forgejo_client *c, str repo, int64_t n, int64_t *since,
                                        struct forgejo_error *err);
// Every runner that can take the repo's jobs: its own, its owner's and the instance's.
STATUS enum status forgejo_runners(struct forgejo_client *c, str repo, struct forgejo_runner_list *out,
                                   struct forgejo_error *err);
// Every runner that can take the org's jobs: its own and the instance's.
STATUS enum status forgejo_org_runners(struct forgejo_client *c, str org, struct forgejo_runner_list *out,
                                       struct forgejo_error *err);

// What strip-owner reads and starts to follow a merged PR to delivered (AHT-69).

// A repo's newest 50 tags, newest commit first.
STATUS enum status forgejo_tags(struct forgejo_client *c, str repo, struct forgejo_tag_list *out,
                                struct forgejo_error *err);
// Says branch's protection rule refuses to merge a PR behind it.
STATUS enum status forgejo_blocks_outdated(struct forgejo_client *c, str repo, str branch, bool *blocks,
                                           struct forgejo_error *err);
// A repo's newest releases, drafts included, newest first.
STATUS enum status forgejo_releases(struct forgejo_client *c, str repo, struct forgejo_release_list *out,
                                    struct forgejo_error *err);
// Whether ref's history holds sha, among its newest 50 commits.
STATUS enum status forgejo_contains(struct forgejo_client *c, str repo, str ref, str sha, bool *holds,
                                    struct forgejo_error *err);
// The commits on ref that sha's history lacks, newest first: what ref has gained since sha, when
// ref holds it.
STATUS enum status forgejo_after(struct forgejo_client *c, str repo, str ref, str sha, struct forgejo_commit_list *out,
                                 struct forgejo_error *err);
// How many commits of base the head lacks.
STATUS enum status forgejo_behind(struct forgejo_client *c, str repo, str base, str head, int64_t *behind,
                                  struct forgejo_error *err);
// A file at ref, up to 1 MiB; forgejo_not_found when it isn't there.
STATUS enum status forgejo_file(struct forgejo_client *c, str repo, str ref, str path, struct buf *out,
                                struct forgejo_error *err);
// A file published with release tag, up to 1 MiB; forgejo_not_found when it has none so named.
STATUS enum status forgejo_release_file(struct forgejo_client *c, str repo, str tag, str name, struct buf *out,
                                        struct forgejo_error *err);
// path (relative to the API's root) as bytes, for an endpoint that answers with a file.
STATUS enum status forgejo_raw(struct forgejo_client *c, str path, struct buf *out, struct forgejo_error *err);
// An owner's repos that aren't archived, each with its topics.
STATUS enum status forgejo_repos(struct forgejo_client *c, str owner, struct forgejo_repo_list *out,
                                 struct forgejo_error *err);
// A repo's topics; forgejo_not_found when Forgejo has no such repo.
STATUS enum status forgejo_topics(struct forgejo_client *c, str repo, struct forgejo_strings *out,
                                  struct forgejo_error *err);
// A commit in repo.
STATUS enum status forgejo_commit_of(struct forgejo_client *c, str repo, str sha, struct forgejo_commit_info *out,
                                     struct forgejo_error *err);
// The branch a repo releases from, appended to out.
STATUS enum status forgejo_default_branch(struct forgejo_client *c, str repo, struct buf *out,
                                          struct forgejo_error *err);

// Labels and timelines: what handing a PR to anvil (romaine-life/anvil, RLMQ-1) reads and writes.

// A repo's own labels.
STATUS enum status forgejo_labels(struct forgejo_client *c, str repo, struct forgejo_label_list *out,
                                  struct forgejo_error *err);
// Makes a label in a repo; color is #rrggbb.
STATUS enum status forgejo_create_label(struct forgejo_client *c, str repo, str name, str color, str description,
                                        struct forgejo_label *out, struct forgejo_error *err);
// Puts a label on pull request n.
STATUS enum status forgejo_add_label(struct forgejo_client *c, str repo, int64_t n, int64_t id,
                                     struct forgejo_error *err);
// Takes a label off pull request n.
STATUS enum status forgejo_remove_label(struct forgejo_client *c, str repo, int64_t n, int64_t id,
                                        struct forgejo_error *err);
// Pull request n's timeline, oldest first.
STATUS enum status forgejo_timeline(struct forgejo_client *c, str repo, int64_t n,
                                    struct forgejo_timeline_event_list *out, struct forgejo_error *err);

// --- Sets (MQ-13, MQ-27) ------------------------------------------------------------------------
//
// Pull requests of different repositories that land as one, declared with Forgejo's own issue
// dependencies, which may cross repositories. A pull request that depends on another is blocked
// by it; the set is the closure of those links both ways. anvil reads them and lands the set;
// forgejo_set reads the same closure by the same rules.

// The topic that has anvil read a repository's pull requests' dependency links: a set spans only
// repositories carrying it (anvil setqueue.go's setTopic).
#define FORGEJO_SET_TOPIC "anvil-sets"
// The topic a world's root carries (anvil graph.go's cargoTopic).
#define FORGEJO_CARGO_TOPIC "anvil-cargo"

// The repository a dependency is in.
#define FORGEJO_DEPENDENCY_REPO(X) X(string, full_name, "full_name")
DECL_RECORD(forgejo_dependency_repo, FORGEJO_DEPENDENCY_REPO);

// Set when a dependency is a pull request, not an issue.
#define FORGEJO_DEPENDENCY_PR(X) X(bool, merged, "merged")
DECL_RECORD(forgejo_dependency_pr, FORGEJO_DEPENDENCY_PR);

// An issue or pull request another depends on, or one that depends on it: anvil's Dependency.
// state is open or closed.
#define FORGEJO_DEPENDENCY(X)                                                                                      \
    X(i64, number, "number")                                                                                       \
    X(string, state, "state")                                                                                      \
    X(string, title, "title")                                                                                      \
    X(string, html_url, "html_url")                                                                                \
    X(record(forgejo_dependency_repo), repository, "repository")                                                   \
    X(opt(record(forgejo_dependency_pr)), pull_request, "pull_request")
DECL_RECORD(forgejo_dependency, FORGEJO_DEPENDENCY);
FORGEJO_LIST(forgejo_dependency);

// "owner/name#n", appended to out.
void forgejo_dependency_id(const struct forgejo_dependency *d, struct buf *out);

// What pull request (or issue) n of repo depends on: the pull requests it lands with, ahead of
// it. A repository with dependencies turned off has none.
STATUS enum status forgejo_dependencies(struct forgejo_client *c, str repo, int64_t n,
                                        struct forgejo_dependency_list *out, struct forgejo_error *err);
// What depends on pull request n of repo: the other side of forgejo_dependencies.
STATUS enum status forgejo_blocks(struct forgejo_client *c, str repo, int64_t n, struct forgejo_dependency_list *out,
                                  struct forgejo_error *err);
// Makes pull request n of repo depend on pull request on of on_repo, which may be another
// repository: the two are then a set, and Forgejo won't merge n while on is open. Forgejo refuses
// a link that is there already or would make a cycle (a 500), and answers 404 when repo has
// dependencies turned off or either isn't readable.
STATUS enum status forgejo_add_dependency(struct forgejo_client *c, str repo, int64_t n, str on_repo, int64_t on,
                                          struct forgejo_error *err);
// Takes away pull request n of repo's dependency on pull request on of on_repo.
STATUS enum status forgejo_remove_dependency(struct forgejo_client *c, str repo, int64_t n, str on_repo, int64_t on,
                                             struct forgejo_error *err);
// Whether repo's pull requests take part in sets: it carries FORGEJO_SET_TOPIC.
STATUS enum status forgejo_sets_on(struct forgejo_client *c, str repo, bool *on, struct forgejo_error *err);

// One pull request of a set, as read, with the ids ("owner/name#n") of the members it depends on,
// sorted.
struct forgejo_set_member {
    struct forgejo_pr pr;
    struct buf repo;
    struct forgejo_strings upstream;
};

// Pull requests that land as one: at most one per repository, sorted by repository. Empty when a
// pull request is in no set.
struct forgejo_set {
    struct allocator *a;
    struct forgejo_set_member *items;
    size_t len;
    size_t cap;
};

// "owner/name#n", appended to out.
void forgejo_set_member_id(const struct forgejo_set_member *m, struct buf *out);
// The member the set lands from, and whose test is the set's: the first, by repository, that
// depends on no other. The set must not be empty.
const struct forgejo_set_member *forgejo_set_root(const struct forgejo_set *s);
// The member with id "owner/name#n", or nullptr.
const struct forgejo_set_member *forgejo_set_member(const struct forgejo_set *s, str id);
// Every member's id, sorted.
void forgejo_set_ids(const struct forgejo_set *s, struct forgejo_strings *out, struct allocator *a);
void forgejo_set_drop(struct forgejo_set *s);

// A dependency link the set's read didn't follow: from depends on to ("owner/name#n" each), and
// one of them is outside the set's repositories: to when from_outside is false, from when it is
// true. Outside means its repository takes no part in sets, or, when edge is set, that it does
// but the link crosses the edge of that world (named by its root): one side is in it and the
// other isn't (MQ-30).
struct forgejo_outside_link {
    struct buf from;
    struct buf to;
    bool from_outside;
    struct buf edge;
};

struct forgejo_outside_links {
    struct allocator *a;
    struct forgejo_outside_link *items;
    size_t len;
    size_t cap;
};

// Why the link holds the pull request from names, in anvil's words for it after that pull
// request's name (anvil setqueue.go's held), appended to out.
void forgejo_outside_link_held(const struct forgejo_outside_link *l, struct buf *out);
// The link said whole, in anvil's words (anvil setqueue.go's why): one that only another pull
// request depends on lands without it.
void forgejo_outside_link_why(const struct forgejo_outside_link *l, struct buf *out);
void forgejo_outside_links_drop(struct forgejo_outside_links *l);

// Says which repositories take part in sets, for forgejo_set_in.
typedef bool forgejo_in_sets_fn(void *ctx, str repo);

// The set pull request pr of repo is in, as anvil reads it (anvil setqueue.go's setOf):
// forgejo_set_in over the repositories that take part in sets on the same side of every world's
// edge as repo (MQ-30, kb world-sets-whole-no-edge). A link to a repository that takes part but is
// across that edge joins nothing either: it comes back among the outside links with the world it
// crosses as its edge. The worlds are read only once a link reaches another repository that takes
// part. set and outside must own nothing yet.
STATUS enum status forgejo_set(struct forgejo_client *c, str repo, const struct forgejo_pr *pr, struct forgejo_set *set,
                               struct forgejo_outside_links *outside, struct forgejo_error *err);
// The set pull request pr of repo is in, empty when it is in none: the closure of its
// dependencies both ways, each member read whole, as anvil's Client.Set reads it. A dependency on
// an issue, on a pull request that merged or closed, or on one of the same repository (a stack,
// not a set) joins nothing. Two open pull requests of one repository in it are refused: a set
// lands one commit per repository. A link to a pull request of a repository in_sets says no to is
// not followed, and is returned among the outside links.
STATUS enum status forgejo_set_in(struct forgejo_client *c, str repo, const struct forgejo_pr *pr,
                                  forgejo_in_sets_fn *in_sets, void *ctx, struct forgejo_set *set,
                                  struct forgejo_outside_links *outside, struct forgejo_error *err);

// A world's root with its members, lowercased and sorted.
struct forgejo_world {
    struct buf root;
    struct forgejo_strings members;
};

// The worlds (MQ-28), as anvil reads them, sorted by root.
struct forgejo_worlds {
    struct allocator *a;
    struct forgejo_world *items;
    size_t len;
    size_t cap;
};

// Adds the root with its members (lowercased here), keeping the roots sorted; a root already
// there takes the members too.
void forgejo_worlds_add(struct forgejo_worlds *w, str root, const str *members, size_t count, struct allocator *a);
// The root of the world repo is in (anvil world.go's rootOf): the first root, in order, that is
// repo or takes crates from it; false for none.
bool forgejo_worlds_root_of(const struct forgejo_worlds *w, str repo, str *root);
void forgejo_worlds_drop(struct forgejo_worlds *w);

// The worlds as anvil reads them (anvil world.go's read): each repository carrying
// FORGEJO_CARGO_TOPIC whose default branch's Cargo.toml declares `[package.metadata.anvil] world =
// true` is a world's root, and its members are the repositories its Cargo.lock takes packages from
// by git from our Forgejo or its GitHub copy. A root whose manifest or lock can't be read or parsed
// is no root. The manifests are read on up to 8 threads at once.
STATUS enum status forgejo_worlds(struct forgejo_client *c, struct forgejo_worlds *out, struct forgejo_error *err);

// --- What the client keeps of Go ------------------------------------------------------------------

// Go's url.QueryEscape: a space is +, and every byte but letters, digits and -_.~ is %XX.
void forgejo_query_escape(str s, struct buf *out);
// Go's url.PathEscape: one path segment, keeping $&+:=@ as well as letters, digits and -_.~.
void forgejo_path_escape(str s, struct buf *out);
// A URL as Go's http.NewRequest leaves it: its path kept as written when Go counts that a valid
// encoding, else unescaped and escaped again; its query and anything before the path as written;
// a fragment kept as Go keeps it. A URL Go can't parse fails with Go's error.
STATUS enum status forgejo_go_url(str raw, struct buf *out, struct error *err);

// Parses as Go's time.Parse(time.RFC3339, s), which is a little looser than RFC 3339 (a one-digit
// hour, a fraction after ',', an offset up to 24:60); false where Go returns an error.
bool forgejo_parse_rfc3339(str s, struct forgejo_moment *out);
// One of Forgejo's times as seconds since 1970, trimmed first; 0 when it has none.
int64_t forgejo_unix(str s);

#endif
