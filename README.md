# forgejo-api

> A library of [ordos](https://forgejo.romaine.life/ix/ix): ordos is its first consumer,
> and what ordos needs decides a change here. Repositories outside ordos use it too, from
> `forgejo.romaine.life/ix/forgejo-api`; what they need comes second.

A small client for the home Forgejo's API (forgejo.romaine.life): what the PR tools read and do to a
pull request there, its CI runs and job logs, merges bound to the head that was checked, and the
merge queue. It signs in with this PC's Forgejo token in ix's secrets (`devices/<pc>/forgejo-git/token`, which a
birth brings from the wad: genesis reads it from OpenBao), declared in `src/forgejo_secrets.h`; nothing else is read
for one, no environment variable and no credential store. Its calls go through
[netclient](https://forgejo.romaine.life/ix/netclient).

Its names start `forgejo_`; the repository is `forgejo-api` because `forgejo` is the
Forgejo fork's (nelsong6/forgejo).

It was agent-tools' `forgejo` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

**C** (`include/forgejo.h`, a component of the ix world, [ORD-167](https://openproject.home.romaine.life/wp/ORD-167),
[ORD-206](https://openproject.home.romaine.life/wp/ORD-206)). It replaced the Rust crate, which is in
this repository's history up to the port; the Go module before it went with
[ORD-50](https://openproject.home.romaine.life/wp/ORD-50) (v0.1.9 is its last tag). A world
component builds it in through ix/builder, beside ix/base, ix/decl, ix/netclient and ix/platform:

```c
#include "forgejo.h"

struct forgejo_client *c = nullptr;
struct forgejo_error err;
if (forgejo_client_new(&c, &err) != status_ok) {
    // forgejo_error_text(&err): no sign-in, in the Rust's words
}
struct forgejo_pr pr = {0};
if (forgejo_pr(c, STR("romaine-life/x"), 12, &pr, &err) != status_ok) { /* ... */ }
decl_drop(&forgejo_pr_decl, &pr);

struct buf manifest;
buf_init(&manifest, alloc_heap());
if (forgejo_file(c, repo, STR("main"), STR("Cargo.toml"), &manifest, &err) != status_ok &&
    err.kind != forgejo_not_found) { /* ... */ }
buf_drop(&manifest);
forgejo_client_free(c);
```

| Rust | C |
| --- | --- |
| `Client::new()`, `Client { base, token, http }` | `forgejo_client_new(&c, &err)`, `forgejo_client_at(base, token, &options)` (a test's server), `forgejo_client_free` |
| `request(m, p, body)`, `request_into::<T>`, `get::<T>(p)` | `forgejo_request`, `forgejo_request_into(..., &forgejo_<t>_decl, &out, &err)`, `forgejo_get`, `forgejo_get_list` |
| `pr`, `pr_by_head`, `merge`, ... | `forgejo_pr`, `forgejo_pr_by_head` (with `bool *found` for Go's nil), `forgejo_merge`, ...; `i64` stays `int64_t` |
| `Pr`, `Vec<Pr>` | `struct forgejo_pr` (a decl record, `forgejo_pr_decl`), `struct forgejo_pr_list` (`FORGEJO_LIST`), given back with `decl_drop` and `forgejo_list_drop` |
| `err.kind() == Kind::NotFound` (`Unreachable`, `NoLog`, `TryLater`, `Redirected`) | `err.kind == forgejo_not_found` (`forgejo_unreachable`, `forgejo_no_log`, `forgejo_try_later`, `forgejo_redirected`); `forgejo_error_text(&err)` is the Rust's words |
| `runs(repo, wf, since)`, `unix(s)`, `gotime::Moment` | `forgejo_runs(..., since, ...)`, `forgejo_unix(s)`, `struct forgejo_moment` |
| `QUEUE_LABEL`, `QUEUE_CONTEXT`, `HOST` | `FORGEJO_QUEUE_LABEL`, `FORGEJO_QUEUE_CONTEXT`, `FORGEJO_HOST` |
| `escape::go_url`, `query_escape`, `path_escape` | `forgejo_go_url`, `forgejo_query_escape`, `forgejo_path_escape` |
| a caller's own record through `go_struct!` | a caller's own `DECL_DESCRIBE`d record with `.defaulted = true, .null_empty = true`, read by `forgejo_get` |

Answers are read with [decl](https://forgejo.romaine.life/ix/decl) into records described with
`.defaulted` (a missing field is empty, an unknown key skipped) and `.null_empty` (a null empties a
list, map or optional, and changes nothing else), as Go's `encoding/json` read them; a whole answer
of `null` is an empty list. Where decl reads otherwise than the Rust's gojson did (its error
wording, keys matched exactly rather than in any case, a wrongly typed value failing the read),
[ORD-206](https://openproject.home.romaine.life/wp/ORD-206) lists it. Bodies are written as Go
writes a `map[string]any`: keys sorted, `<`, `>`, `&`, U+2028 and U+2029 escaped. A URL is made
as Go's `http.NewRequest` makes one (`forgejo_go_url`): its path kept when Go counts it validly
encoded, else escaped again, and Go's error for a bad escape or a control character. Times are
read as RFC 3339 by [base](https://forgejo.romaine.life/ix/base)'s `date_rfc3339_parse`, and
percent-escapes' hex by its `hex_encode_upper` and `hex_digit_value`.

## Sets

Pull requests of different repositories that land as one (a set,
[MQ-13](https://openproject.home.romaine.life/wp/MQ-13),
[MQ-27](https://openproject.home.romaine.life/wp/MQ-27)) are declared with Forgejo's own issue
dependencies, which cross repositories: the pull request that needs another depends on it. This
library reads and writes them (`src/sets.c`), as the Rust crate did:

| Call | What it does |
| --- | --- |
| `forgejo_dependencies(c, repo, n, ...)`, `forgejo_blocks(...)` | What pull request `n` depends on, and what depends on it; none where dependencies are turned off. |
| `forgejo_add_dependency(c, repo, n, on_repo, on, &err)`, `forgejo_remove_dependency(...)` | Makes `n` depend on `on_repo`'s `on`, or takes the link away. Forgejo refuses a link already there or one making a cycle. |
| `forgejo_set(c, repo, &pr, &set, &outside, &err)` | The set `pr` is in, read as anvil reads it (anvil's `setOf`): `forgejo_set_in` over the repositories carrying `anvil-sets` on the same side of every world's edge as `repo` ([MQ-31](https://openproject.home.romaine.life/wp/MQ-31); kb world-sets-whole-no-edge). A link to a repository carrying the topic across that edge joins nothing either; it comes back as an outside link whose `edge` names the world's root. `forgejo_outside_link_held` and `_why` say each link in anvil's words. |
| `forgejo_set_in(c, repo, &pr, in_sets, ctx, ...)` | The closure of the links both ways over open pull requests of the repositories `in_sets` takes (anvil's `Client.Set`), one per repository, its root (`forgejo_set_root`) the first by repository that depends on no other; and the links it didn't follow. |
| `forgejo_worlds(c, &worlds, &err)` | The worlds as anvil reads them: each repository carrying `anvil-cargo` (`FORGEJO_CARGO_TOPIC`) whose default branch's Cargo.toml declares `[package.metadata.anvil] world = true` is a root, and its members are the repositories its Cargo.lock takes crates from by git from our Forgejo. `forgejo_worlds_root_of(&worlds, repo, &root)` is the root of the world a repository is in. `forgejo_set` reads them only once a link reaches another repository carrying `anvil-sets`: one repository search and each found repository's Cargo.toml. |

## Testing

```sh
bootstrap test ix/forgejo-api=<this checkout>   # in an ix/ix checkout (ix.md §8.1)
```

`test/forgejo_test.c` carries the Rust's tests, against scripted local servers
(`test/server.h`); no Forgejo is reached. `test/token_test.c` signs in from a test store of ix's secrets with a
made-up token.

## Shipping

The C is built into ix.exe by the world (kb c-world-birth-playbook), not taken by tag.
