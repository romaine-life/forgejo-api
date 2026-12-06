# forgejo-api

> A library of [ordos](https://forgejo.romaine.life/ordos/ordos): ordos is its first consumer,
> and what ordos needs decides a change here. Repositories outside ordos use it too, from
> `forgejo.romaine.life/ordos/forgejo-api`; what they need comes second.

A small client for the home Forgejo's API (forgejo.romaine.life): what the PR tools read and do to a
pull request there, its CI runs and job logs, merges bound to the head that was checked, and the
merge queue. It signs in with the token git's credential helper holds for the host, the same
credential git uses over HTTPS, so there is one sign-in to keep. Its calls go through
[netclient](https://forgejo.romaine.life/ordos/netclient).

The package is still named `forgejo`; the repository is `forgejo-api` because `forgejo` is the
Forgejo fork's (nelsong6/forgejo).

It was agent-tools' `forgejo` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

The crate `forgejo-api` (`rust/`, library `forgejo`), taken by git tag as
[netclient](https://forgejo.romaine.life/ordos/netclient) is. It was converted from the Go
module ([ATT-52](https://openproject.home.romaine.life/wp/ATT-52),
[ATT-96](https://openproject.home.romaine.life/wp/ATT-96)), which went with
[ORD-50](https://openproject.home.romaine.life/wp/ORD-50) once no Go program imported it;
v0.1.9 is the last tag with it.

```toml
forgejo-api = { git = "https://forgejo.romaine.life/ordos/forgejo-api", tag = "<this repo's newest tag>" }
```

```rust
let client = forgejo::Client::new()?;
let pr = client.pr("romaine-life/x", 12)?;
match client.file(repo, "main", "Cargo.toml") {
    Err(e) if e.kind() == forgejo::Kind::NotFound => {}
    other => { other?; }
}
```

| Go | Rust |
| --- | --- |
| `New()`, `Client{Base, Token, HTTP}` | `Client::new()`, `Client { base, token, http: netclient::Client }` |
| `Do(m, p, body, nil)`, `Do(m, p, body, &out)`, `Get(p, &out)` | `request(m, p, Option<&Value>)`, `request_into::<T>(m, p, body)`, `get::<T>(p)` |
| `PR`, `PRByHead`, `ClosedPRs`, `Merge`, ... | the same in snake case (`pr`, `pr_by_head`, ...); `int` is `i64`; `*PR` is `Pr` or `Option<Pr>` |
| `errors.Is(err, ErrNotFound)` (`ErrUnreachable`, `ErrNoLog`, `ErrTryLater`) | `err.kind() == Kind::NotFound` (`Unreachable`, `NoLog`, `TryLater`); the text is Go's |
| `Runs(repo, wf, since time.Time)`, `Unix(s)` | `runs(repo, wf, since)` (a `gotime::Moment` or `SystemTime`), `unix(s)` |
| `QueueLabel`, `QueueContext`, `Host` | `QUEUE_LABEL`, `QUEUE_CONTEXT`, `HOST` |
| a struct of the caller's own, decoded by `Get` | `go_struct!` (Go's decoding, below), or `Serde<T>` for plain serde |

Answers decode as Go's `encoding/json` decoded them into the Go package's structs, through the
shared [gojson](https://forgejo.romaine.life/ordos/gojson) crate (the `gojson` and
`goscan` modules keep the names this crate gave its own copy until
[ATT-96](https://openproject.home.romaine.life/wp/ATT-96)): Go's scanner and its error wording, a key matched exactly or in any case and the
later of two winning, a null changing nothing but emptying a list or `Option`, the first
wrongly typed value being the error once the rest is filled, a list given twice filling the
first's elements, a number kept as its literal
(`-0` is 0, `1e1` no integer), each invalid UTF-8 byte and lone surrogate a U+FFFD, only the
body's first value read, and a read failing after a whole value unnoticed. Nesting up to
Go's 10,000 levels decodes on a thread sized for it. Bodies are written as Go writes a
`map[string]any`: keys sorted, `<`, `>`, `&`, U+2028 and U+2029 escaped. A URL is made as
Go's `http.NewRequest` makes one (`escape::go_url`): its path kept when Go counts it validly
encoded, else escaped again, and Go's error for a bad escape or a control character.

Moved onto gojson and measured against the Go side by side again at the layer that moved:
2,880 generated answers decoded into each of the 18 records and lists of them (fields
present, missing, null, of the wrong type, keys in other cases and given twice, broken
UTF-8, lone surrogates, out-of-range numbers, cut and trailing text) and 400 request bodies
written: every value filled, error and body identical. The copy it replaced started a list
given twice afresh where Go fills the first's elements; gojson does as Go does.

Before that, its own copy was measured against the Go on 1,180 scripted calls (every method; ordinary answers, every
status the package treats apart, broken, cut and closed connections, a dead port, odd JSON
grammar and types, invalid UTF-8, deep nesting, odd paths, redirects, paging) and 9 sign-ins
through a stand-in git: the 1,138 requests the server received are identical, and so is
every answer and error. Two limits: a `Value` decoded thousands of levels deep (Go's `any`)
can overflow the caller's stack when it is dropped, which Go's collector never does; and
`Runs`' `since` as a `SystemTime` has Windows' 100 ns resolution, so pass a `Moment` for
Go's nanoseconds.

## Sets

Pull requests of different repositories that land as one (a set,
[MQ-13](https://openproject.home.romaine.life/wp/MQ-13),
[MQ-27](https://openproject.home.romaine.life/wp/MQ-27)) are declared with Forgejo's own issue
dependencies, which cross repositories: the pull request that needs another depends on it. The
Rust crate reads and writes them (`rust/src/sets.rs`); the Go package doesn't, since its last
users (anvil) keep their own:

| Call | What it does |
| --- | --- |
| `dependencies(repo, n)`, `blocks(repo, n)` | What pull request `n` depends on, and what depends on it; none where dependencies are turned off. |
| `add_dependency(repo, n, on_repo, on)`, `remove_dependency(...)` | Makes `n` depend on `on_repo`'s `on`, or takes the link away. Forgejo refuses a link already there or one making a cycle. |
| `set(repo, &pr)` | The set `pr` is in, read as anvil reads it (merge-queue's `setOf`): `set_in` over the repositories carrying `anvil-sets` on the same side of every world's edge as `repo` ([MQ-31](https://openproject.home.romaine.life/wp/MQ-31); kb world-sets-whole-no-edge). A link to a repository carrying the topic across that edge joins nothing either; it comes back as an outside link whose `edge` names the world's root. `OutsideLink::held()` and `why()` say each link in anvil's words. |
| `set_in(repo, &pr, in_sets)` | The closure of the links both ways over open pull requests of the repositories `in_sets` takes (merge-queue's `Client.Set`), one per repository, its `root()` the first by repository that depends on no other; and the links it didn't follow. |
| `worlds()` | The worlds as anvil reads them: each repository carrying `anvil-cargo` (`CARGO_TOPIC`) whose default branch's Cargo.toml declares `[package.metadata.anvil] world = true` is a root, and its members are the repositories its Cargo.lock takes crates from by git from our Forgejo. `Worlds::root_of(repo)` is the root of the world a repository is in. `set` reads them only once a link reaches another repository carrying `anvil-sets`: one repository search and each found repository's Cargo.toml. |

## Testing

`cargo test`, against scripted local servers; no Forgejo is reached.

The side-by-side comparison of decoding and writing JSON runs only when `CMP_DIR` names an
empty folder: the Go writes the cases and its results there, then the Rust decodes and writes
the same and prints every difference. The Go's recorder is `compare_test.go` at v0.1.9, run
in a checkout of that tag:

```text
git worktree add ../forgejo-api-go v0.1.9
(cd ../forgejo-api-go && CMP_DIR=<folder> go test -run TestCompareJSON .)
CMP_DIR=<folder> cargo test compare_json -- --nocapture
```

## Shipping

A library: the `release-module` topic tags each merge that changes the code, and a user takes
the crate by that tag.
