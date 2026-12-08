// The records' descriptions. Every field may be missing, and a null reads as Go's encoding/json
// read it into the Go package's structs: nothing changed, a list, map or pointer emptied.
#include <string.h>

#include "internal.h"

DECL_DESCRIBE(forgejo_label, FORGEJO_LABEL, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_pr_head, FORGEJO_PR_HEAD, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_pr_base, FORGEJO_PR_BASE, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_user, FORGEJO_USER, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_pr, FORGEJO_PR, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_status, FORGEJO_STATUS, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_run, FORGEJO_RUN, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_step, FORGEJO_STEP, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_job, FORGEJO_JOB, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_review, FORGEJO_REVIEW, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_comment, FORGEJO_COMMENT, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_runner_job, FORGEJO_RUNNER_JOB, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_issue_repository, FORGEJO_ISSUE_REPOSITORY, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_issue_pull_request, FORGEJO_ISSUE_PULL_REQUEST, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_issue, FORGEJO_ISSUE, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_runner, FORGEJO_RUNNER, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_release, FORGEJO_RELEASE, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_tag_commit, FORGEJO_TAG_COMMIT, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_tag, FORGEJO_TAG, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_commit, FORGEJO_COMMIT, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_repo, FORGEJO_REPO, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_committer, FORGEJO_COMMITTER, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_commit_detail, FORGEJO_COMMIT_DETAIL, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_commit_info, FORGEJO_COMMIT_INFO, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_workflow_run, FORGEJO_WORKFLOW_RUN, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_timeline_event, FORGEJO_TIMELINE_EVENT, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_dependency_repo, FORGEJO_DEPENDENCY_REPO, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_dependency_pr, FORGEJO_DEPENDENCY_PR, .defaulted = true, .null_empty = true);
DECL_DESCRIBE(forgejo_dependency, FORGEJO_DEPENDENCY, .defaulted = true, .null_empty = true);

void forgejo_list_drop(const struct decl_type *type, void *list) {
    struct decl_list_layout *l = list;
    for (size_t i = 0; i < l->len; i++) {
        decl_drop(type, &((char *)l->items)[i * type->size]);
    }
    if (l->cap > 0) {
        alloc_drop(l->a, l->items, l->cap, type->size, type->align, ALLOC_SITE);
    }
    *l = (struct decl_list_layout){0};
}

void forgejo_list_append(const struct decl_type *type, void *to, void *from) {
    struct decl_list_layout *t = to, *f = from;
    for (size_t i = 0; i < f->len; i++) {
        void *slot = decl_list_push_(&t->a, (void *)&t->items, &t->len, &t->cap, type->size, type->align, f->a);
        memcpy(slot, &((char *)f->items)[i * type->size], type->size);
    }
    f->len = 0;
    forgejo_list_drop(type, from);
}

bool forgejo_run_over(const struct forgejo_run *r) {
    str s = buf_str(&r->status);
    return str_eq(s, STR("success")) || str_eq(s, STR("failure")) || str_eq(s, STR("cancelled")) ||
           str_eq(s, STR("skipped"));
}
