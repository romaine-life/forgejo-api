// Pull request sets (MQ-13, MQ-27): pull requests of different repositories that land as one,
// declared with Forgejo's own issue dependencies, read by anvil's rules; and the worlds anvil reads
// from the repositories carrying anvil-cargo.
#include <inttypes.h>
#include <string.h>

#include "base/ascii.h"
#include "internal.h"
#include "platform/thread.h"

// The host a Cargo.lock's git source names our crates by (anvil cargo.go's cargoHost); a crate
// from its GitHub copy names the same "owner/name".
#define CARGO_HOST "forgejo.romaine.life"

// How many repositories' manifests forgejo_worlds reads at once.
enum { world_readers = 8 };

// --- Dependencies -------------------------------------------------------------------------------

void forgejo_dependency_id(const struct forgejo_dependency *d, struct buf *out) {
    buf_format(out, "%.*s#%" PRId64, FORGEJO_S(buf_str(&d->repository.full_name)), d->number);
}

STATUS static enum status relations(struct forgejo_client *c, str repo, int64_t n, const char *kind,
                             struct forgejo_dependency_list *out, struct forgejo_error *err) {
    struct buf p;
    buf_init(&p, c->a);
    buf_format(&p, "/repos/%.*s/issues/%" PRId64 "/%s", FORGEJO_S(repo), n, kind);
    *out = (struct forgejo_dependency_list){0};
    enum status s = forgejo_pages(c, buf_str(&p), &forgejo_dependency_decl, out, err);
    buf_drop(&p);
    if (s != status_ok && err->kind == forgejo_not_found) {
        return status_ok;
    }
    return s;
}

STATUS enum status forgejo_dependencies(struct forgejo_client *c, str repo, int64_t n,
                                        struct forgejo_dependency_list *out, struct forgejo_error *err) {
    return relations(c, repo, n, "dependencies", out, err);
}

STATUS enum status forgejo_blocks(struct forgejo_client *c, str repo, int64_t n, struct forgejo_dependency_list *out,
                                  struct forgejo_error *err) {
    return relations(c, repo, n, "blocks", out, err);
}

// owner and name of "owner/name".
STATUS static enum status split_repo(str repo, str *owner, str *name, struct forgejo_error *err) {
    size_t slash = str_find(repo, STR("/"));
    if (slash < repo.len) {
        *owner = str_slice(repo, 0, slash);
        *name = str_slice(repo, slash + 1, repo.len - slash - 1);
        if (owner->len > 0 && name->len > 0 && str_find(*name, STR("/")) == name->len) {
            return status_ok;
        }
    }
    return forgejo_fail(err, forgejo_other, "\"%.*s\" isn't owner/name", FORGEJO_S(repo));
}

STATUS static enum status dependency(struct forgejo_client *c, str method, str repo, int64_t n, str on_repo, int64_t on,
                              struct forgejo_error *err) {
    str owner = STR(""), name = STR("");
    if (split_repo(on_repo, &owner, &name, err) != status_ok) {
        return status_failed;
    }
    struct buf b, p;
    buf_init(&b, c->a);
    buf_init(&p, c->a);
    struct decl_json_writer w;
    decl_json_writer_init(&w, &b, decl_json_compact);
    decl_json_object_begin(&w);
    decl_json_key(&w, STR("index"));
    decl_json_i64(&w, on);
    decl_json_key(&w, STR("owner"));
    decl_json_string(&w, owner);
    decl_json_key(&w, STR("repo"));
    decl_json_string(&w, name);
    decl_json_object_end(&w);
    buf_format(&p, "/repos/%.*s/issues/%" PRId64 "/dependencies", FORGEJO_S(repo), n);
    str body = buf_str(&b);
    enum status s = forgejo_request(c, method, buf_str(&p), &body, err);
    buf_drop(&b);
    buf_drop(&p);
    return s;
}

STATUS enum status forgejo_add_dependency(struct forgejo_client *c, str repo, int64_t n, str on_repo, int64_t on,
                                          struct forgejo_error *err) {
    return dependency(c, STR("POST"), repo, n, on_repo, on, err);
}

STATUS enum status forgejo_remove_dependency(struct forgejo_client *c, str repo, int64_t n, str on_repo, int64_t on,
                                             struct forgejo_error *err) {
    return dependency(c, STR("DELETE"), repo, n, on_repo, on, err);
}

STATUS enum status forgejo_sets_on(struct forgejo_client *c, str repo, bool *on, struct forgejo_error *err) {
    struct forgejo_strings topics = {0};
    *on = false;
    enum status s = forgejo_topics(c, repo, &topics, err);
    for (size_t i = 0; s == status_ok && i < topics.len; i++) {
        if (str_eq(buf_str(&topics.items[i]), STR(FORGEJO_SET_TOPIC))) {
            *on = true;
        }
    }
    forgejo_list_drop(&decl_string, &topics);
    return s;
}

// --- Sets ---------------------------------------------------------------------------------------

void forgejo_set_member_id(const struct forgejo_set_member *m, struct buf *out) {
    buf_format(out, "%.*s#%" PRId64, FORGEJO_S(buf_str(&m->repo)), m->pr.number);
}

static bool member_is(const struct forgejo_set_member *m, str id) {
    struct buf mine;
    buf_init(&mine, alloc_heap());
    forgejo_set_member_id(m, &mine);
    bool same = str_eq(buf_str(&mine), id);
    buf_drop(&mine);
    return same;
}

const struct forgejo_set_member *forgejo_set_root(const struct forgejo_set *s) {
    for (size_t i = 0; i < s->len; i++) {
        if (s->items[i].upstream.len == 0) {
            return &s->items[i];
        }
    }
    return &s->items[0];
}

const struct forgejo_set_member *forgejo_set_member(const struct forgejo_set *s, str id) {
    for (size_t i = 0; i < s->len; i++) {
        if (member_is(&s->items[i], id)) {
            return &s->items[i];
        }
    }
    return nullptr;
}

static void sort_strings(struct forgejo_strings *l) {
    for (size_t i = 1; i < l->len; i++) {
        struct buf at = l->items[i];
        size_t j = i;
        while (j > 0 && str_compare(buf_str(&l->items[j - 1]), buf_str(&at)) > 0) {
            l->items[j] = l->items[j - 1];
            j--;
        }
        l->items[j] = at;
    }
}

static bool strings_have(const struct forgejo_strings *l, str s) {
    for (size_t i = 0; i < l->len; i++) {
        if (str_eq(buf_str(&l->items[i]), s)) {
            return true;
        }
    }
    return false;
}

static void strings_push(struct forgejo_strings *l, str s, struct allocator *a) {
    struct buf *b = DECL_PUSH(*l, a);
    buf_init(b, a);
    buf_put(b, s);
}

void forgejo_set_ids(const struct forgejo_set *s, struct forgejo_strings *out, struct allocator *a) {
    *out = (struct forgejo_strings){0};
    for (size_t i = 0; i < s->len; i++) {
        struct buf *b = DECL_PUSH(*out, a);
        buf_init(b, a);
        forgejo_set_member_id(&s->items[i], b);
    }
    sort_strings(out);
}

static void member_drop(struct forgejo_set_member *m) {
    decl_drop(&forgejo_pr_decl, &m->pr);
    buf_drop(&m->repo);
    forgejo_list_drop(&decl_string, &m->upstream);
}

void forgejo_set_drop(struct forgejo_set *s) {
    for (size_t i = 0; i < s->len; i++) {
        member_drop(&s->items[i]);
    }
    if (s->cap > 0) {
        ALLOC_DROP(s->a, s->items, s->cap);
    }
    *s = (struct forgejo_set){0};
}

static void link_drop(struct forgejo_outside_link *l) {
    buf_drop(&l->from);
    buf_drop(&l->to);
    buf_drop(&l->edge);
}

void forgejo_outside_links_drop(struct forgejo_outside_links *l) {
    for (size_t i = 0; i < l->len; i++) {
        link_drop(&l->items[i]);
    }
    if (l->cap > 0) {
        ALLOC_DROP(l->a, l->items, l->cap);
    }
    *l = (struct forgejo_outside_links){0};
}

void forgejo_outside_link_held(const struct forgejo_outside_link *l, struct buf *out) {
    str to = buf_str(&l->to);
    if (l->edge.len > 0) {
        buf_format(out,
                   "depends on %.*s across %.*s's world edge: no companion, so Forgejo holds it until %.*s lands or "
                   "closes",
                   FORGEJO_S(to), FORGEJO_S(buf_str(&l->edge)), FORGEJO_S(to));
        return;
    }
    buf_format(out,
               "depends on %.*s, whose repository lacks " FORGEJO_SET_TOPIC
               ": no companion, so Forgejo holds it until %.*s lands or closes",
               FORGEJO_S(to), FORGEJO_S(to));
}

void forgejo_outside_link_why(const struct forgejo_outside_link *l, struct buf *out) {
    str from = buf_str(&l->from), to = buf_str(&l->to);
    if (!l->from_outside) {
        buf_format(out, "%.*s ", FORGEJO_S(from));
        forgejo_outside_link_held(l, out);
    } else if (l->edge.len > 0) {
        buf_format(out, "%.*s, across %.*s's world edge, depends on %.*s: no companion, so %.*s lands without it",
                   FORGEJO_S(from), FORGEJO_S(buf_str(&l->edge)), FORGEJO_S(to), FORGEJO_S(to));
    } else {
        buf_format(out,
                   "%.*s, whose repository lacks " FORGEJO_SET_TOPIC
                   ", depends on %.*s: no companion, so %.*s lands without it",
                   FORGEJO_S(from), FORGEJO_S(to), FORGEJO_S(to));
    }
}

// Adds the link unless one the same is there.
static void add_outside(struct forgejo_outside_links *outside, str from, str to, bool from_outside,
                        struct allocator *a) {
    for (size_t i = 0; i < outside->len; i++) {
        struct forgejo_outside_link *l = &outside->items[i];
        if (str_eq(buf_str(&l->from), from) && str_eq(buf_str(&l->to), to) && l->from_outside == from_outside &&
            l->edge.len == 0) {
            return;
        }
    }
    struct forgejo_outside_link *l = DECL_PUSH(*outside, a);
    buf_init(&l->from, a);
    buf_init(&l->to, a);
    buf_init(&l->edge, a);
    buf_put(&l->from, from);
    buf_put(&l->to, to);
    l->from_outside = from_outside;
}

static struct forgejo_set_member *find_member(struct forgejo_set *members, str id) {
    for (size_t i = 0; i < members->len; i++) {
        if (member_is(&members->items[i], id)) {
            return &members->items[i];
        }
    }
    return nullptr;
}

// The member of repo's repository, in any case.
static struct forgejo_set_member *member_of_repo(struct forgejo_set *members, str repo) {
    for (size_t i = 0; i < members->len; i++) {
        if (ascii_same_fold(buf_str(&members->items[i].repo), repo)) {
            return &members->items[i];
        }
    }
    return nullptr;
}

static int member_order(const struct forgejo_set_member *a, const struct forgejo_set_member *b) {
    int by_repo = str_compare(buf_str(&a->repo), buf_str(&b->repo));
    if (by_repo != 0) {
        return by_repo;
    }
    struct buf x, y;
    buf_init(&x, alloc_heap());
    buf_init(&y, alloc_heap());
    forgejo_set_member_id(a, &x);
    forgejo_set_member_id(b, &y);
    int order = str_compare(buf_str(&x), buf_str(&y));
    buf_drop(&x);
    buf_drop(&y);
    return order;
}

// Follows the links of the member at index at, adding members and outside links.
STATUS static enum status follow(struct forgejo_client *c, str repo, int64_t start_number, size_t at,
                          forgejo_in_sets_fn *in_sets, void *ctx, struct forgejo_set *members,
                          struct forgejo_outside_links *outside, struct forgejo_error *err) {
    static const char *const kinds[] = {"dependencies", "blocks"};
    struct allocator *a = c->a;
    struct buf at_id, at_repo, id;
    buf_init(&at_id, a);
    buf_init(&at_repo, a);
    buf_init(&id, a);
    forgejo_set_member_id(&members->items[at], &at_id);
    buf_put(&at_repo, buf_str(&members->items[at].repo));
    int64_t at_n = members->items[at].pr.number;
    enum status s = status_ok;
    for (size_t k = 0; k < 2 && s == status_ok; k++) {
        bool blocks = k == 1;
        struct forgejo_dependency_list deps = {0};
        s = relations(c, buf_str(&at_repo), at_n, kinds[k], &deps, err);
        for (size_t i = 0; s == status_ok && i < deps.len; i++) {
            struct forgejo_dependency *d = &deps.items[i];
            str name = buf_str(&d->repository.full_name);
            if (!d->pull_request.some || !str_eq(buf_str(&d->state), STR("open")) || name.len == 0 ||
                ascii_same_fold(name, buf_str(&at_repo))) {
                continue;
            }
            buf_clear(&id);
            forgejo_dependency_id(d, &id);
            if (!in_sets(ctx, name)) {
                if (blocks) {
                    add_outside(outside, buf_str(&id), buf_str(&at_id), true, a);
                } else {
                    add_outside(outside, buf_str(&at_id), buf_str(&id), false, a);
                }
                continue;
            }
            if (find_member(members, buf_str(&id)) == nullptr) {
                struct forgejo_set_member *other = member_of_repo(members, name);
                if (other != nullptr) {
                    struct buf other_id;
                    buf_init(&other_id, a);
                    forgejo_set_member_id(other, &other_id);
                    s = forgejo_fail(err, forgejo_other,
                                     "%.*s and %.*s are both in %.*s#%" PRId64
                                     "'s set: a set holds one pull request per repository",
                                     FORGEJO_S(buf_str(&id)), FORGEJO_S(buf_str(&other_id)), FORGEJO_S(repo),
                                     start_number);
                    buf_drop(&other_id);
                    break;
                }
                struct forgejo_pr read = {0};
                s = forgejo_pr(c, name, d->number, &read, err);
                if (s != status_ok) {
                    break;
                }
                struct forgejo_set_member *m = DECL_PUSH(*members, a);
                m->pr = read;
                buf_init(&m->repo, a);
                buf_put(&m->repo, name);
            }
            // at depends on id; with blocks, id depends on at.
            str up = blocks ? buf_str(&at_id) : buf_str(&id);
            struct forgejo_set_member *down = find_member(members, blocks ? buf_str(&id) : buf_str(&at_id));
            if (!strings_have(&down->upstream, up)) {
                strings_push(&down->upstream, up, a);
            }
        }
        forgejo_list_drop(&forgejo_dependency_decl, &deps);
    }
    buf_drop(&at_id);
    buf_drop(&at_repo);
    buf_drop(&id);
    return s;
}

STATUS enum status forgejo_set_in(struct forgejo_client *c, str repo, const struct forgejo_pr *pr,
                                  forgejo_in_sets_fn *in_sets, void *ctx, struct forgejo_set *set,
                                  struct forgejo_outside_links *outside, struct forgejo_error *err) {
    struct allocator *a = c->a;
    struct forgejo_set members = {0};
    *outside = (struct forgejo_outside_links){0};
    *set = (struct forgejo_set){0};
    // The start is a copy of pr: its JSON, read back.
    struct buf text;
    buf_init(&text, a);
    decl_json_write(&forgejo_pr_decl, pr, decl_json_compact, &text);
    struct forgejo_set_member *start = DECL_PUSH(members, a);
    struct error why;
    if (decl_json_read(&forgejo_pr_decl, buf_str(&text), &start->pr, a, &why) != status_ok) {
        fault("forgejo: a pull request written can't be read back: %s", why.text);
    }
    buf_drop(&text);
    buf_init(&start->repo, a);
    buf_put(&start->repo, repo);
    enum status s = status_ok;
    // Members are added in the order they are found, so the next to follow is the next added.
    for (size_t at = 0; at < members.len && s == status_ok; at++) {
        s = follow(c, repo, pr->number, at, in_sets, ctx, &members, outside, err);
    }
    if (s != status_ok || members.len == 1) {
        forgejo_set_drop(&members);
        if (s != status_ok) {
            forgejo_outside_links_drop(outside);
        }
        return s;
    }
    for (size_t i = 0; i < members.len; i++) {
        sort_strings(&members.items[i].upstream);
    }
    for (size_t i = 1; i < members.len; i++) {
        struct forgejo_set_member m = members.items[i];
        size_t j = i;
        while (j > 0 && member_order(&members.items[j - 1], &m) > 0) {
            members.items[j] = members.items[j - 1];
            j--;
        }
        members.items[j] = m;
    }
    *set = members;
    return status_ok;
}

// --- The set as anvil reads it ------------------------------------------------------------------

// What forgejo_set knows as it reads: each repository's sets_on, the worlds once read, and the
// first failure.
struct set_reader {
    struct forgejo_client *c;
    str repo;
    struct forgejo_strings known_on;  // lowercased repositories carrying the topic
    struct forgejo_strings known_off; // and those that don't
    bool worlds_read;
    struct forgejo_worlds worlds;
    bool failed;
    struct forgejo_error first;
};

static void note_failure(struct set_reader *r, const struct forgejo_error *e) {
    if (!r->failed) {
        r->failed = true;
        r->first = *e;
    }
}

static bool reader_sets_on(struct set_reader *r, str repo) {
    struct buf key;
    buf_init(&key, r->c->a);
    ascii_to_lower(&key, repo);
    bool on = false;
    if (strings_have(&r->known_on, buf_str(&key))) {
        on = true;
    } else if (!strings_have(&r->known_off, buf_str(&key))) {
        struct forgejo_error e;
        if (forgejo_sets_on(r->c, repo, &on, &e) != status_ok) {
            note_failure(r, &e);
            on = false;
        }
        strings_push(on ? &r->known_on : &r->known_off, buf_str(&key), r->c->a);
    }
    buf_drop(&key);
    return on;
}

static bool reader_world_of(struct set_reader *r, str repo, str *root) {
    if (!r->worlds_read) {
        r->worlds_read = true;
        struct forgejo_error e;
        if (forgejo_worlds(r->c, &r->worlds, &e) != status_ok) {
            note_failure(r, &e);
            r->worlds = (struct forgejo_worlds){0};
        }
    }
    return forgejo_worlds_root_of(&r->worlds, repo, root);
}

static bool peer(void *ctx, str repo) {
    struct set_reader *r = ctx;
    if (!reader_sets_on(r, repo)) {
        return false;
    }
    str a = {0}, b = {0};
    bool in_a = reader_world_of(r, repo, &a);
    bool in_b = reader_world_of(r, r->repo, &b);
    return in_a == in_b && (!in_a || str_eq(a, b));
}

STATUS enum status forgejo_set(struct forgejo_client *c, str repo, const struct forgejo_pr *pr, struct forgejo_set *set,
                               struct forgejo_outside_links *outside, struct forgejo_error *err) {
    struct set_reader r = {.c = c, .repo = repo};
    enum status s = forgejo_set_in(c, repo, pr, peer, &r, set, outside, err);
    // A link to a repository that takes part in sets, across a world's edge: the world repo is in,
    // or, when it is in none, the other side's (setqueue.go's setOf).
    for (size_t i = 0; s == status_ok && !r.failed && i < outside->len; i++) {
        struct forgejo_outside_link *l = &outside->items[i];
        str other = buf_str(l->from_outside ? &l->from : &l->to);
        size_t hash = other.len;
        while (hash > 0 && other.ptr[hash - 1] != '#') {
            hash--;
        }
        if (hash > 0) {
            other.len = hash - 1;
        }
        if (reader_sets_on(&r, other)) {
            str root = {0};
            if (reader_world_of(&r, repo, &root) || reader_world_of(&r, other, &root)) {
                buf_put(&l->edge, root);
            }
        }
    }
    if (r.failed) {
        if (s == status_ok) {
            forgejo_set_drop(set);
            forgejo_outside_links_drop(outside);
        }
        *err = r.first;
        s = status_failed;
    }
    forgejo_list_drop(&decl_string, &r.known_on);
    forgejo_list_drop(&decl_string, &r.known_off);
    forgejo_worlds_drop(&r.worlds);
    return s;
}

// --- Worlds -------------------------------------------------------------------------------------

static void world_drop(struct forgejo_world *w) {
    buf_drop(&w->root);
    forgejo_list_drop(&decl_string, &w->members);
}

void forgejo_worlds_drop(struct forgejo_worlds *w) {
    for (size_t i = 0; i < w->len; i++) {
        world_drop(&w->items[i]);
    }
    if (w->cap > 0) {
        ALLOC_DROP(w->a, w->items, w->cap);
    }
    *w = (struct forgejo_worlds){0};
}

void forgejo_worlds_add(struct forgejo_worlds *w, str root, const str *members, size_t count, struct allocator *a) {
    size_t at = 0;
    while (at < w->len && str_compare(buf_str(&w->items[at].root), root) < 0) {
        at++;
    }
    if (at == w->len || !str_eq(buf_str(&w->items[at].root), root)) {
        (void)DECL_PUSH(*w, a);
        memmove(&w->items[at + 1], &w->items[at], (w->len - 1 - at) * sizeof w->items[0]);
        w->items[at] = (struct forgejo_world){0};
        buf_init(&w->items[at].root, a);
        buf_put(&w->items[at].root, root);
    }
    struct forgejo_strings *m = &w->items[at].members;
    struct buf key;
    buf_init(&key, a);
    for (size_t i = 0; i < count; i++) {
        buf_clear(&key);
        ascii_to_lower(&key, members[i]);
        if (!strings_have(m, buf_str(&key))) {
            strings_push(m, buf_str(&key), a);
        }
    }
    buf_drop(&key);
    sort_strings(m);
}

bool forgejo_worlds_root_of(const struct forgejo_worlds *w, str repo, str *root) {
    struct buf key;
    buf_init(&key, alloc_heap());
    ascii_to_lower(&key, repo);
    bool found = false;
    for (size_t i = 0; i < w->len && !found; i++) {
        if (ascii_same_fold(buf_str(&w->items[i].root), repo) || strings_have(&w->items[i].members, buf_str(&key))) {
            *root = buf_str(&w->items[i].root);
            found = true;
        }
    }
    buf_drop(&key);
    return found;
}

// What a manifest and a lock are read for.
#define FORGEJO_ANVIL_META(X) X(opt(bool), world, "world")
DECL_RECORD(forgejo_anvil_meta, FORGEJO_ANVIL_META);
DECL_DESCRIBE(forgejo_anvil_meta, FORGEJO_ANVIL_META, .defaulted = true);

#define FORGEJO_PACKAGE_META(X) X(record(forgejo_anvil_meta), anvil, "anvil")
DECL_RECORD(forgejo_package_meta, FORGEJO_PACKAGE_META);
DECL_DESCRIBE(forgejo_package_meta, FORGEJO_PACKAGE_META, .defaulted = true);

#define FORGEJO_MANIFEST_PACKAGE(X) X(record(forgejo_package_meta), metadata, "metadata")
DECL_RECORD(forgejo_manifest_package, FORGEJO_MANIFEST_PACKAGE);
DECL_DESCRIBE(forgejo_manifest_package, FORGEJO_MANIFEST_PACKAGE, .defaulted = true);

#define FORGEJO_MANIFEST(X) X(record(forgejo_manifest_package), package, "package")
DECL_RECORD(forgejo_manifest, FORGEJO_MANIFEST);
DECL_DESCRIBE(forgejo_manifest, FORGEJO_MANIFEST, .defaulted = true);

#define FORGEJO_LOCK_PACKAGE(X) X(opt(string), source, "source")
DECL_RECORD(forgejo_lock_package, FORGEJO_LOCK_PACKAGE);
DECL_DESCRIBE(forgejo_lock_package, FORGEJO_LOCK_PACKAGE, .defaulted = true);

#define FORGEJO_LOCK(X) X(list(record(forgejo_lock_package)), package, "package")
DECL_RECORD(forgejo_lock, FORGEJO_LOCK);
DECL_DESCRIBE(forgejo_lock, FORGEJO_LOCK, .defaulted = true);

// Whether a Cargo.toml declares a world's root: `[package.metadata.anvil] world = true` (anvil
// world.go's worldMeta). One that doesn't parse declares nothing.
static bool declares_world(str manifest, struct allocator *a) {
    struct forgejo_manifest m = {0};
    struct error why;
    if (decl_toml_read(&forgejo_manifest_decl, manifest, &m, a, &why) != status_ok) {
        return false;
    }
    bool world = m.package.metadata.anvil.world.some && m.package.metadata.anvil.world.value;
    decl_drop(&forgejo_manifest_decl, &m);
    return world;
}

// A git URL as "host/owner/name" (anvil cargo.go's canonical): lowercased, without its scheme,
// user, trailing slash or ".git".
static void canonical(str url, struct buf *out) {
    struct buf lower;
    buf_init(&lower, out->a);
    ascii_to_lower(&lower, url);
    str s = buf_str(&lower);
    while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\n' || s.ptr[0] == '\r')) {
        s = str_slice(s, 1, s.len - 1);
    }
    while (s.len > 0 && (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\n' ||
                         s.ptr[s.len - 1] == '\r')) {
        s.len--;
    }
    size_t scheme = str_find(s, STR("://"));
    if (scheme < s.len) {
        s = str_slice(s, scheme + 3, s.len - scheme - 3);
    }
    size_t slash = str_find(s, STR("/"));
    size_t at = str_find(s, STR("@"));
    if (at < s.len && at < slash) {
        s = str_slice(s, at + 1, s.len - at - 1);
    }
    if (str_ends_with(s, STR("/"))) {
        s.len--;
    }
    if (str_ends_with(s, STR(".git"))) {
        s.len -= 4;
    }
    buf_put(out, s);
    buf_drop(&lower);
}

// The repositories ("owner/name", lowercased) a Cargo.lock takes packages from by git from our
// Forgejo or its GitHub copy (anvil world.go's lockMembers); false when it doesn't parse.
static bool lock_members(str lock, struct forgejo_strings *out, struct allocator *a) {
    struct forgejo_lock l = {0};
    struct error why;
    if (decl_toml_read(&forgejo_lock_decl, lock, &l, a, &why) != status_ok) {
        return false;
    }
    struct buf url;
    buf_init(&url, a);
    for (size_t i = 0; i < l.package.len; i++) {
        if (!l.package.items[i].source.some) {
            continue;
        }
        str source = buf_str(&l.package.items[i].source.value);
        if (!str_starts_with(source, STR("git+"))) {
            continue;
        }
        source = str_slice(source, 4, source.len - 4);
        size_t q = str_find(source, STR("?")), h = str_find(source, STR("#"));
        source.len = q < h ? q : h;
        buf_clear(&url);
        canonical(source, &url);
        str u = buf_str(&url);
        size_t first = str_find(u, STR("/"));
        if (first == u.len) {
            continue;
        }
        str host = str_slice(u, 0, first);
        str path = str_slice(u, first + 1, u.len - first - 1);
        size_t second = str_find(path, STR("/"));
        if (second == path.len) {
            continue;
        }
        str owner = str_slice(path, 0, second);
        str name = str_slice(path, second + 1, path.len - second - 1);
        if (str_find(name, STR("/")) < name.len || owner.len == 0 || name.len == 0 ||
            !(str_eq(host, STR(CARGO_HOST)) || str_eq(host, STR("github.com")))) {
            continue;
        }
        struct buf member;
        buf_init(&member, a);
        buf_format(&member, "%.*s/%.*s", FORGEJO_S(owner), FORGEJO_S(name));
        if (!strings_have(out, buf_str(&member))) {
            *DECL_PUSH(*out, a) = member;
        } else {
            buf_drop(&member);
        }
    }
    buf_drop(&url);
    decl_drop(&forgejo_lock_decl, &l);
    sort_strings(out);
    return true;
}

// A repository as the repository search finds it.
#define FORGEJO_TOPIC_REPO(X)                                                                                      \
    X(string, full_name, "full_name")                                                                              \
    X(string, default_branch, "default_branch")                                                                    \
    X(bool, archived, "archived")                                                                                  \
    X(list(string), topics, "topics")
DECL_RECORD(forgejo_topic_repo, FORGEJO_TOPIC_REPO);
DECL_DESCRIBE(forgejo_topic_repo, FORGEJO_TOPIC_REPO, .defaulted = true, .null_empty = true);
FORGEJO_LIST(forgejo_topic_repo);

#define FORGEJO_TOPIC_SEARCH(X) X(list(record(forgejo_topic_repo)), data, "data")
DECL_RECORD(forgejo_topic_search, FORGEJO_TOPIC_SEARCH);
DECL_DESCRIBE(forgejo_topic_search, FORGEJO_TOPIC_SEARCH, .defaulted = true, .null_empty = true);

// The repositories carrying topic that aren't archived, as Forgejo's repository search finds them
// by topic, each with its default branch.
STATUS static enum status topic_repos(struct forgejo_client *c, str topic, struct forgejo_topic_repo_list *out,
                               struct forgejo_error *err) {
    struct buf p, q;
    buf_init(&p, c->a);
    buf_init(&q, c->a);
    forgejo_query_escape(topic, &q);
    *out = (struct forgejo_topic_repo_list){0};
    enum status s = status_ok;
    for (int64_t page = 1;; page++) {
        buf_clear(&p);
        buf_format(&p, "/repos/search?q=%.*s&topic=true&limit=50&page=%" PRId64, FORGEJO_S(buf_str(&q)), page);
        struct forgejo_topic_search found = {0};
        s = forgejo_get(c, buf_str(&p), &forgejo_topic_search_decl, &found, err);
        if (s != status_ok) {
            forgejo_list_drop(&forgejo_topic_repo_decl, out);
            break;
        }
        bool empty = found.data.len == 0;
        for (size_t i = 0; i < found.data.len; i++) {
            struct forgejo_topic_repo *r = &found.data.items[i];
            bool carries = false;
            for (size_t t = 0; t < r->topics.len; t++) {
                carries = carries || str_eq(buf_str(&r->topics.items[t]), topic);
            }
            if (!r->archived && carries) {
                *DECL_PUSH(*out, c->a) = *r;
                *r = (struct forgejo_topic_repo){0};
            }
        }
        decl_drop(&forgejo_topic_search_decl, &found);
        if (empty) {
            break;
        }
    }
    buf_drop(&p);
    buf_drop(&q);
    return s;
}

// A file of the repository at its default branch; found false when it isn't there.
STATUS static enum status read_file(struct forgejo_client *c, const struct forgejo_topic_repo *r, str path, struct buf *out,
                             bool *found, struct forgejo_error *err) {
    *found = false;
    if (forgejo_file(c, buf_str(&r->full_name), buf_str(&r->default_branch), path, out, err) != status_ok) {
        return err->kind == forgejo_not_found ? status_ok : status_failed;
    }
    *found = true;
    return status_ok;
}

// The members of the world r is the root of; root false when it is none.
STATUS static enum status world_of_root(struct forgejo_client *c, const struct forgejo_topic_repo *r, bool *root,
                                 struct forgejo_strings *members, struct forgejo_error *err) {
    *root = false;
    struct buf manifest, lock;
    buf_init(&manifest, c->a);
    buf_init(&lock, c->a);
    bool found = false;
    enum status s = read_file(c, r, STR("Cargo.toml"), &manifest, &found, err);
    if (s == status_ok && found && declares_world(buf_str(&manifest), c->a)) {
        s = read_file(c, r, STR("Cargo.lock"), &lock, &found, err);
        if (s == status_ok && found) {
            *root = lock_members(buf_str(&lock), members, c->a);
        }
    }
    buf_drop(&manifest);
    buf_drop(&lock);
    return s;
}

// One reader of the worlds: it takes the next repository until none are left or one fails.
struct world_reader {
    struct forgejo_client *c;
    const struct forgejo_topic_repo_list *repos;
    struct platform_mutex *lock;
    size_t *next;
    struct forgejo_worlds found;
    bool failed;
    struct forgejo_error err;
    struct platform_thread *thread;
};

static void read_worlds_with(struct world_reader *w);

// Each reader sends on a client of its own: in curl 8.23 two threads on one client's connection
// pool race on a pooled connection's peer count (TSan, forgejo-api#20, ORD-224), so no pool is
// shared until netclient makes that safe. The client copies the caller's but for that.
static void read_worlds(void *arg) {
    struct world_reader *w = arg;
    struct forgejo_client own = *w->c;
    own.http = netclient_client_new(&w->c->options);
    own.owns_http = false;
    struct forgejo_client *caller = w->c;
    w->c = &own;
    read_worlds_with(w);
    w->c = caller;
    netclient_client_free(own.http);
}

static void read_worlds_with(struct world_reader *w) {
    for (;;) {
        platform_mutex_lock(w->lock);
        size_t i = (*w->next)++;
        platform_mutex_unlock(w->lock);
        if (i >= w->repos->len) {
            return;
        }
        const struct forgejo_topic_repo *r = &w->repos->items[i];
        bool root = false;
        struct forgejo_strings members = {0};
        if (world_of_root(w->c, r, &root, &members, &w->err) != status_ok) {
            forgejo_list_drop(&decl_string, &members);
            w->failed = true;
            return;
        }
        if (root) {
            str *names = members.len > 0 ? ALLOC(w->c->a, str, members.len) : nullptr;
            for (size_t m = 0; m < members.len; m++) {
                names[m] = buf_str(&members.items[m]);
            }
            forgejo_worlds_add(&w->found, buf_str(&r->full_name), names, members.len, w->c->a);
            if (names != nullptr) {
                ALLOC_DROP(w->c->a, names, members.len);
            }
        }
        forgejo_list_drop(&decl_string, &members);
    }
}

STATUS enum status forgejo_worlds(struct forgejo_client *c, struct forgejo_worlds *out, struct forgejo_error *err) {
    *out = (struct forgejo_worlds){0};
    struct forgejo_topic_repo_list repos = {0};
    if (topic_repos(c, STR(FORGEJO_CARGO_TOPIC), &repos, err) != status_ok) {
        return status_failed;
    }
    // Each repository's manifest is its own read, so they go on a few threads at once: one after
    // another, some fifty of them took seconds.
    size_t count = repos.len < world_readers ? repos.len : world_readers;
    struct world_reader readers[world_readers] = {0};
    struct platform_mutex lock;
    platform_mutex_init(&lock);
    size_t next = 0;
    for (size_t i = 0; i < count; i++) {
        readers[i] = (struct world_reader){.c = c, .repos = &repos, .lock = &lock, .next = &next};
        struct error why;
        if (platform_thread_start(read_worlds, &readers[i], 0, "forgejo-worlds", &readers[i].thread, &why) !=
            status_ok) {
            fault("forgejo: can't start a world reader: %s", why.text);
        }
    }
    enum status s = status_ok;
    for (size_t i = 0; i < count; i++) {
        platform_thread_join(readers[i].thread);
    }
    for (size_t i = 0; i < count; i++) {
        if (readers[i].failed && s == status_ok) {
            *err = readers[i].err;
            s = status_failed;
        }
        for (size_t w = 0; s == status_ok && w < readers[i].found.len; w++) {
            struct forgejo_world *world = &readers[i].found.items[w];
            str *names = world->members.len > 0 ? ALLOC(c->a, str, world->members.len) : nullptr;
            for (size_t m = 0; m < world->members.len; m++) {
                names[m] = buf_str(&world->members.items[m]);
            }
            forgejo_worlds_add(out, buf_str(&world->root), names, world->members.len, c->a);
            if (names != nullptr) {
                ALLOC_DROP(c->a, names, world->members.len);
            }
        }
        forgejo_worlds_drop(&readers[i].found);
    }
    platform_mutex_finish(&lock);
    forgejo_list_drop(&forgejo_topic_repo_decl, &repos);
    if (s != status_ok) {
        forgejo_worlds_drop(out);
    }
    return s;
}
