//! Pull request sets (MQ-13, MQ-27): pull requests of different repositories that land as one,
//! declared with Forgejo's own issue dependencies, which may cross repositories. A pull
//! request that depends on another is blocked by it; the set is the closure of those links
//! both ways. anvil (merge-queue's `Client.Set`, its README's "Sets") reads them and lands the
//! set; [`Client::set`] reads the same closure by the same rules, so the tools that write the
//! links (pull-request) and follow a set (strip-owner) see the set anvil sees.

use std::collections::{BTreeMap, BTreeSet};

use serde_json::json;

use ::gojson::go_struct;

use crate::{Client, Error, Kind, Pr};

/// The topic that has anvil read a repository's pull requests' dependency links: a set spans
/// only repositories carrying it, and a link to one without it is not followed (merge-queue
/// setqueue.go's `setTopic`).
pub const SET_TOPIC: &str = "anvil-sets";

go_struct! {
    /// The repository a dependency is in.
    pub struct DependencyRepo as r#"struct { FullName string "json:\"full_name\"" }"# {
        pub full_name: String = "full_name" as "string",
    }
}

go_struct! {
    /// Set when a dependency is a pull request, not an issue.
    pub struct DependencyPr as r#"struct { Merged bool "json:\"merged\"" }"# {
        pub merged: bool = "merged" as "bool",
    }
}

go_struct! {
    /// An issue or pull request another depends on, or one that depends on it: merge-queue's
    /// `Dependency`.
    pub struct Dependency as "forgejo.Dependency" {
        pub number: i64 = "number" as "int",
        /// open, closed
        pub state: String = "state" as "string",
        pub title: String = "title" as "string",
        pub html_url: String = "html_url" as "string",
        pub repository: DependencyRepo = "repository" as r#"struct { FullName string "json:\"full_name\"" }"#,
        pub pull_request: Option<DependencyPr> = "pull_request" as r#"*struct { Merged bool "json:\"merged\"" }"#,
    }
}

impl Dependency {
    /// "owner/name#n".
    pub fn id(&self) -> String {
        format!("{}#{}", self.repository.full_name, self.number)
    }
}

/// owner and name of "owner/name".
fn split_repo(repo: &str) -> Result<(&str, &str), Error> {
    repo.split_once('/')
        .filter(|(o, n)| !o.is_empty() && !n.is_empty() && !n.contains('/'))
        .ok_or_else(|| Error::other(format!("{repo:?} isn't owner/name")))
}

impl Client {
    /// What pull request (or issue) `n` of `repo` depends on: the pull requests it lands
    /// with, ahead of it. A repository with dependencies turned off has none.
    pub fn dependencies(&self, repo: &str, n: i64) -> Result<Vec<Dependency>, Error> {
        self.relations(repo, n, "dependencies")
    }

    /// What depends on pull request `n` of `repo`: the other side of [`Client::dependencies`].
    /// A repository with dependencies turned off has none.
    pub fn blocks(&self, repo: &str, n: i64) -> Result<Vec<Dependency>, Error> {
        self.relations(repo, n, "blocks")
    }

    fn relations(&self, repo: &str, n: i64, kind: &str) -> Result<Vec<Dependency>, Error> {
        match self.pages(&format!("/repos/{repo}/issues/{n}/{kind}")) {
            Err(e) if e.kind() == Kind::NotFound => Ok(Vec::new()),
            other => other,
        }
    }

    /// Makes pull request `n` of `repo` depend on pull request `on` of `on_repo`, which may be
    /// another repository: the two are then a set, and Forgejo won't merge `n` while `on` is
    /// open. Forgejo refuses a link that is there already or would make a cycle (a 500), and
    /// answers 404 when `repo` has dependencies turned off or either isn't readable.
    pub fn add_dependency(&self, repo: &str, n: i64, on_repo: &str, on: i64) -> Result<(), Error> {
        let (owner, name) = split_repo(on_repo)?;
        self.request(
            "POST",
            &format!("/repos/{repo}/issues/{n}/dependencies"),
            Some(&json!({ "index": on, "owner": owner, "repo": name })),
        )
    }

    /// Takes away pull request `n` of `repo`'s dependency on pull request `on` of `on_repo`.
    pub fn remove_dependency(
        &self,
        repo: &str,
        n: i64,
        on_repo: &str,
        on: i64,
    ) -> Result<(), Error> {
        let (owner, name) = split_repo(on_repo)?;
        self.request(
            "DELETE",
            &format!("/repos/{repo}/issues/{n}/dependencies"),
            Some(&json!({ "index": on, "owner": owner, "repo": name })),
        )
    }

    /// Whether `repo`'s pull requests take part in sets: it carries [`SET_TOPIC`].
    pub fn sets_on(&self, repo: &str) -> Result<bool, Error> {
        Ok(self.topics(repo)?.iter().any(|t| t == SET_TOPIC))
    }

    /// The set pull request `pr` of `repo` is in, as anvil reads it (merge-queue setqueue.go's
    /// `setOf`): [`Client::set_in`] over the repositories that take part in sets (carry
    /// [`SET_TOPIC`]) on the same side of every world's edge as `repo` (MQ-30, kb
    /// world-sets-whole-no-edge). A link to a repository that takes part but is across that
    /// edge joins nothing either: it comes back among the outside links with the world it
    /// crosses as its `edge`. The worlds are read only once a link reaches another repository
    /// that takes part.
    pub fn set(&self, repo: &str, pr: &Pr) -> Result<(Option<Set>, Vec<OutsideLink>), Error> {
        let mut known: BTreeMap<String, bool> = BTreeMap::new();
        let mut worlds: Option<Worlds> = None;
        let mut failed: Option<Error> = None;
        let mut sets_on = |r: &str, failed: &mut Option<Error>| -> bool {
            let key = r.to_ascii_lowercase();
            if let Some(&on) = known.get(&key) {
                return on;
            }
            let on = match self.sets_on(r) {
                Ok(on) => on,
                Err(e) => {
                    failed.get_or_insert(e);
                    false
                }
            };
            known.insert(key, on);
            on
        };
        let mut world_of = |r: &str, failed: &mut Option<Error>| -> Option<String> {
            if worlds.is_none() {
                match self.worlds() {
                    Ok(w) => worlds = Some(w),
                    Err(e) => {
                        failed.get_or_insert(e);
                        worlds = Some(Worlds::default());
                    }
                }
            }
            worlds
                .as_ref()
                .and_then(|w| w.root_of(r))
                .map(str::to_string)
        };
        let found = {
            let mut peer = |r: &str| {
                if !sets_on(r, &mut failed) {
                    return false;
                }
                world_of(r, &mut failed) == world_of(repo, &mut failed)
            };
            self.set_in(repo, pr, &mut peer)
        };
        let (set, mut outside) = match (failed.take(), found) {
            (Some(e), _) => return Err(e),
            (None, found) => found?,
        };
        // A link to a repository that takes part in sets, across a world's edge: the world
        // repo is in, or, when it is in none, the other side's (setqueue.go's setOf).
        for l in &mut outside {
            let other = if l.from_outside { &l.from } else { &l.to };
            let other = other.rsplit_once('#').map_or(other.as_str(), |(r, _)| r);
            if sets_on(other, &mut failed) {
                l.edge = world_of(repo, &mut failed)
                    .or_else(|| world_of(other, &mut failed))
                    .unwrap_or_default();
            }
        }
        match failed {
            Some(e) => Err(e),
            None => Ok((set, outside)),
        }
    }

    /// The worlds as anvil reads them (merge-queue world.go's `read`): each repository
    /// carrying [`CARGO_TOPIC`] whose default branch's Cargo.toml declares
    /// `[package.metadata.anvil] world = true` is a world's root, and its members are the
    /// repositories its Cargo.lock takes packages from by git from our Forgejo. A root whose
    /// manifest or lock can't be read or parsed is no root, as anvil leaves it on a first read.
    pub fn worlds(&self) -> Result<Worlds, Error> {
        let repos = self.topic_repos(CARGO_TOPIC)?;
        // Each repository's manifest is its own read, so they go on a few threads at once: one
        // after another, some fifty of them took seconds.
        let next = std::sync::atomic::AtomicUsize::new(0);
        let found: Vec<Result<Vec<WorldRoot>, Error>> = std::thread::scope(|s| {
            let workers: Vec<_> = (0..WORLD_READERS.min(repos.len()))
                .map(|_| {
                    s.spawn(|| {
                        let mut roots = Vec::new();
                        loop {
                            let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                            let Some(r) = repos.get(i) else {
                                return Ok(roots);
                            };
                            if let Some(members) = self.world_of_root(r)? {
                                roots.push((r.full_name.clone(), members));
                            }
                        }
                    })
                })
                .collect();
            workers
                .into_iter()
                .map(|w| w.join().expect("a world reader panicked"))
                .collect()
        });
        let mut roots = BTreeMap::new();
        for f in found {
            roots.extend(f?);
        }
        Ok(Worlds { roots })
    }

    /// The members of the world `r` is the root of, `None` when it is none.
    fn world_of_root(&self, r: &TopicRepo) -> Result<Option<BTreeSet<String>>, Error> {
        let read = |path: &str| match self.file(&r.full_name, &r.default_branch, path) {
            Err(e) if e.kind() == Kind::NotFound => Ok(None),
            other => other.map(Some),
        };
        let Some(manifest) = read("Cargo.toml")? else {
            return Ok(None);
        };
        if !declares_world(&String::from_utf8_lossy(&manifest)) {
            return Ok(None);
        }
        let Some(lock) = read("Cargo.lock")? else {
            return Ok(None);
        };
        Ok(lock_members(&String::from_utf8_lossy(&lock)))
    }

    /// The repositories carrying `topic` that aren't archived, as Forgejo's repository
    /// search finds them by topic, each with its default branch.
    fn topic_repos(&self, topic: &str) -> Result<Vec<TopicRepo>, Error> {
        let mut out = Vec::new();
        for page in 1.. {
            let found: TopicSearch = self.get(&format!(
                "/repos/search?q={}&topic=true&limit=50&page={page}",
                crate::query_escape(topic)
            ))?;
            if found.data.is_empty() {
                break;
            }
            out.extend(
                found
                    .data
                    .into_iter()
                    .filter(|r| !r.archived && r.topics.iter().any(|t| t == topic)),
            );
        }
        Ok(out)
    }

    /// The set pull request `pr` of `repo` is in, `None` when it is in none: the closure of its
    /// dependencies both ways (what it depends on, and what depends on it), each member read
    /// whole, as merge-queue's `Client.Set` reads it. A dependency on an issue, on a pull
    /// request that merged or closed, or on one of the same repository (a stack, not a set)
    /// joins nothing. Two open pull requests of one repository in it are refused: a set lands
    /// one commit per repository.
    ///
    /// `in_sets` says which repositories take part (carry [`SET_TOPIC`]): a link to a pull
    /// request of one it says no to is not followed, and is returned among the outside links.
    pub fn set_in(
        &self,
        repo: &str,
        pr: &Pr,
        in_sets: &mut dyn FnMut(&str) -> bool,
    ) -> Result<(Option<Set>, Vec<OutsideLink>), Error> {
        let start = SetMember {
            pr: pr.clone(),
            repo: repo.to_string(),
            upstream: Vec::new(),
        };
        let start_id = start.id();
        let mut members: BTreeMap<String, SetMember> = BTreeMap::new();
        let mut by_repo: BTreeMap<String, String> = BTreeMap::new();
        by_repo.insert(repo.to_ascii_lowercase(), start_id.clone());
        members.insert(start_id.clone(), start);
        let mut outside: Vec<OutsideLink> = Vec::new();
        let mut todo = vec![start_id];
        let mut at_i = 0;
        while at_i < todo.len() {
            let at_id = todo[at_i].clone();
            at_i += 1;
            let (at_repo, at_n) = {
                let m = &members[&at_id];
                (m.repo.clone(), m.pr.number)
            };
            for kind in ["dependencies", "blocks"] {
                for d in self.relations(&at_repo, at_n, kind)? {
                    let name = d.repository.full_name.clone();
                    if d.pull_request.is_none()
                        || d.state != "open"
                        || name.is_empty()
                        || name.eq_ignore_ascii_case(&at_repo)
                    {
                        continue;
                    }
                    let id = format!("{name}#{}", d.number);
                    if !in_sets(&name) {
                        let l = if kind == "blocks" {
                            OutsideLink {
                                from: id,
                                to: at_id.clone(),
                                from_outside: true,
                                ..Default::default()
                            }
                        } else {
                            OutsideLink {
                                from: at_id.clone(),
                                to: id,
                                from_outside: false,
                                ..Default::default()
                            }
                        };
                        if !outside.contains(&l) {
                            outside.push(l);
                        }
                        continue;
                    }
                    if !members.contains_key(&id) {
                        if let Some(other) = by_repo.get(&name.to_ascii_lowercase()) {
                            return Err(Error::other(format!(
                                "{id} and {other} are both in {repo}#{}'s set: a set holds one pull request per repository",
                                pr.number
                            )));
                        }
                        let read = self.pr(&name, d.number)?;
                        members.insert(
                            id.clone(),
                            SetMember {
                                pr: read,
                                repo: name.clone(),
                                upstream: Vec::new(),
                            },
                        );
                        by_repo.insert(name.to_ascii_lowercase(), id.clone());
                        todo.push(id.clone());
                    }
                    // at depends on id; with blocks, id depends on at.
                    let (up, down) = if kind == "blocks" {
                        (at_id.clone(), id)
                    } else {
                        (id, at_id.clone())
                    };
                    let m = members.get_mut(&down).expect("member read above");
                    if !m.upstream.contains(&up) {
                        m.upstream.push(up);
                    }
                }
            }
        }
        if members.len() == 1 {
            return Ok((None, outside));
        }
        let mut list: Vec<SetMember> = members.into_values().collect();
        for m in &mut list {
            m.upstream.sort();
        }
        // BTreeMap's order is by id; a stable sort by repository keeps it within one.
        list.sort_by(|a, b| a.repo.cmp(&b.repo));
        Ok((Some(Set { members: list }), outside))
    }
}

/// Pull requests that land as one (MQ-13): the closure of Forgejo's issue dependencies between
/// open pull requests of different repositories, at most one per repository.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Set {
    /// Sorted by repository.
    pub members: Vec<SetMember>,
}

/// One pull request of a set, as read, with the members it depends on.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct SetMember {
    pub pr: Pr,
    pub repo: String,
    /// The ids ("owner/name#n") of the members it depends on, sorted.
    pub upstream: Vec<String>,
}

impl SetMember {
    /// "owner/name#n".
    pub fn id(&self) -> String {
        format!("{}#{}", self.repo, self.pr.number)
    }
}

impl Set {
    /// The member the set lands from, and whose test is the set's: the first, by repository,
    /// that depends on no other.
    pub fn root(&self) -> &SetMember {
        self.members
            .iter()
            .find(|m| m.upstream.is_empty())
            .unwrap_or(&self.members[0])
    }

    /// The member with id "owner/name#n".
    pub fn member(&self, id: &str) -> Option<&SetMember> {
        self.members.iter().find(|m| m.id() == id)
    }

    /// Every member's id, sorted.
    pub fn ids(&self) -> Vec<String> {
        let mut out: Vec<String> = self.members.iter().map(SetMember::id).collect();
        out.sort();
        out
    }
}

/// A dependency link [`Client::set_in`] didn't follow: `from` depends on `to` ("owner/name#n"
/// each), and one of them is outside the set's repositories: `to` when `from_outside` is
/// false, `from` when it is true. Outside means its repository takes no part in sets, or,
/// when `edge` is set, that it does but the link crosses the edge of that world (named by its
/// root): one side is in it and the other isn't (MQ-30).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct OutsideLink {
    pub from: String,
    pub to: String,
    pub from_outside: bool,
    pub edge: String,
}

impl OutsideLink {
    /// Why the link holds the pull request `from` names, in anvil's words for it after that
    /// pull request's name (merge-queue setqueue.go's `held`).
    pub fn held(&self) -> String {
        if !self.edge.is_empty() {
            return format!(
                "depends on {} across {}'s world edge: no companion, so Forgejo holds it until {} lands or closes",
                self.to, self.edge, self.to
            );
        }
        format!(
            "depends on {}, whose repository lacks {SET_TOPIC}: no companion, so Forgejo holds it until {} lands or closes",
            self.to, self.to
        )
    }

    /// The link said whole, in anvil's words (merge-queue setqueue.go's `why`): one that only
    /// another pull request depends on lands without it.
    pub fn why(&self) -> String {
        match (self.from_outside, self.edge.is_empty()) {
            (true, false) => format!(
                "{}, across {}'s world edge, depends on {}: no companion, so {} lands without it",
                self.from, self.edge, self.to, self.to
            ),
            (true, true) => format!(
                "{}, whose repository lacks {SET_TOPIC}, depends on {}: no companion, so {} lands without it",
                self.from, self.to, self.to
            ),
            (false, _) => format!("{} {}", self.from, self.held()),
        }
    }
}

/// The topic a world's root carries (merge-queue graph.go's `cargoTopic`): anvil reads a
/// world only from a repository carrying it.
pub const CARGO_TOPIC: &str = "anvil-cargo";

/// The host a Cargo.lock's git source names our crates by (merge-queue cargo.go's
/// `cargoHost`); a crate from its GitHub copy names the same "owner/name".
const CARGO_HOST: &str = "forgejo.romaine.life";

/// A world's root with its members, as [`Client::worlds`] finds one.
type WorldRoot = (String, BTreeSet<String>);

/// How many repositories' manifests [`Client::worlds`] reads at once.
const WORLD_READERS: usize = 8;

/// The worlds (MQ-28; kb world-queue-batches-one-event), as anvil reads them: each root
/// repository with its members, the repositories its Cargo.lock takes crates from.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Worlds {
    /// Each root, in order, with its members lowercased.
    roots: BTreeMap<String, BTreeSet<String>>,
}

impl Worlds {
    /// Worlds of the roots given, each with its members.
    pub fn new<I, M>(roots: I) -> Worlds
    where
        I: IntoIterator<Item = (String, M)>,
        M: IntoIterator<Item = String>,
    {
        Worlds {
            roots: roots
                .into_iter()
                .map(|(root, members)| {
                    let members = members.into_iter().map(|m| m.to_ascii_lowercase());
                    (root, members.collect())
                })
                .collect(),
        }
    }

    /// The root of the world `repo` is in, `None` for none (merge-queue world.go's `rootOf`):
    /// the first root, in order, that is `repo` or takes crates from it.
    pub fn root_of(&self, repo: &str) -> Option<&str> {
        let key = repo.to_ascii_lowercase();
        self.roots
            .iter()
            .find(|(root, members)| root.eq_ignore_ascii_case(repo) || members.contains(&key))
            .map(|(root, _)| root.as_str())
    }
}

/// Whether a Cargo.toml declares a world's root: `[package.metadata.anvil] world = true`
/// (merge-queue world.go's `worldMeta`). One that doesn't parse declares nothing.
fn declares_world(manifest: &str) -> bool {
    let Ok(t) = manifest.parse::<toml::Table>() else {
        return false;
    };
    t.get("package")
        .and_then(|p| p.get("metadata"))
        .and_then(|m| m.get("anvil"))
        .and_then(|a| a.get("world"))
        .and_then(toml::Value::as_bool)
        .unwrap_or(false)
}

/// The repositories ("owner/name", lowercased) a Cargo.lock takes packages from by git from
/// our Forgejo or its GitHub copy (merge-queue world.go's `lockMembers`); `None` when it
/// doesn't parse.
fn lock_members(lock: &str) -> Option<BTreeSet<String>> {
    let t = lock.parse::<toml::Table>().ok()?;
    let mut out = BTreeSet::new();
    let packages = t.get("package").and_then(toml::Value::as_array);
    for p in packages.into_iter().flatten() {
        let Some(source) = p.get("source").and_then(toml::Value::as_str) else {
            continue;
        };
        let Some(url) = source.strip_prefix("git+") else {
            continue;
        };
        let url = url.split(['?', '#']).next().unwrap_or("");
        let parts: Vec<String> = canonical(url).split('/').map(str::to_string).collect();
        if let [host, owner, name] = parts.as_slice()
            && (host == CARGO_HOST || host == "github.com")
            && !owner.is_empty()
            && !name.is_empty()
        {
            out.insert(format!("{owner}/{name}"));
        }
    }
    Some(out)
}

/// A git URL as "host/owner/name" (merge-queue cargo.go's `canonical`): lowercased, without
/// its scheme, user, trailing slash or ".git".
fn canonical(url: &str) -> String {
    let mut s = url.trim().to_lowercase();
    if let Some(i) = s.find("://") {
        s = s[i + 3..].to_string();
    }
    let slash = format!("{s}/").find('/').unwrap_or(s.len());
    if let Some(i) = s.find('@').filter(|&i| i < slash) {
        s = s[i + 1..].to_string();
    }
    let s = s.strip_suffix('/').unwrap_or(&s);
    s.strip_suffix(".git").unwrap_or(s).to_string()
}

go_struct! {
    /// A repository as the repository search finds it.
    struct TopicRepo as "forgejo.topicRepo" {
        pub full_name: String = "full_name" as "string",
        pub default_branch: String = "default_branch" as "string",
        pub archived: bool = "archived" as "bool",
        pub topics: Vec<String> = "topics" as "[]string",
    }
}

go_struct! {
    /// The repository search's answer.
    struct TopicSearch as r#"struct { Data []forgejo.topicRepo "json:\"data\"" }"# {
        pub data: Vec<TopicRepo> = "data" as "[]forgejo.topicRepo",
    }
}
