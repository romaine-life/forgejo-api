# forgejo-api

A small client for the home Forgejo's API (forgejo.romaine.life): what the PR tools read and do to a
pull request there, its CI runs and job logs, merges bound to the head that was checked, and the
merge queue. It signs in with the token git's credential helper holds for the host, the same
credential git uses over HTTPS, so there is one sign-in to keep. Its calls go through
[netclient](https://forgejo.romaine.life/romaine-life/netclient).

The package is still named `forgejo`; the repository is `forgejo-api` because `forgejo` is the
Forgejo fork's (nelsong6/forgejo).

It was agent-tools' `forgejo` package until shared packages got repositories of their own
([AGT-85](https://openproject.home.romaine.life/wp/AGT-85),
[AHT-258](https://openproject.home.romaine.life/wp/AHT-258)).

## Using it

```text
require forgejo.romaine.life/romaine-life/forgejo-api v0.1.0
```

```go
import forgejo "forgejo.romaine.life/romaine-life/forgejo-api"

client, err := forgejo.New()
```

## Testing

`go test ./...`, against `httptest` servers; no Forgejo is reached.

## Shipping

A library: the `release-module` topic in
[pipeline-templates](https://forgejo.romaine.life/romaine-life/pipeline-templates)' `fleet.json`
tags each merge that changes the code, and every fleet repository whose `go.mod` requires it
gets a take-up. Forgejo pushes it to its public GitHub copy, which `proxy.golang.org` serves to
builds outside CI.
