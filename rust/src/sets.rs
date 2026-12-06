//! Pull request sets (MQ-13, MQ-27): pull requests of different repositories that land as one,
//! declared with Forgejo's own issue dependencies, which may cross repositories. A pull
//! request that depends on another is blocked by it; the set is the closure of those links
//! both ways. anvil (merge-queue's `Client.Set`, its README's "Sets") reads them and lands the
//! set; [`Client::set`] reads the same closure by the same rules, so the tools that write the
//! links (pull-request) and follow a set (strip-owner) see the set anvil sees.

use std::collections::BTreeMap;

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

    /// [`Client::set_in`] with each repository's topics read to say whether it takes part.
    pub fn set(&self, repo: &str, pr: &Pr) -> Result<(Option<Set>, Vec<OutsideLink>), Error> {
        let mut known: BTreeMap<String, bool> = BTreeMap::new();
        let mut failed: Option<Error> = None;
        let found = self.set_in(repo, pr, &mut |r: &str| {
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
        });
        match failed {
            Some(e) => Err(e),
            None => found,
        }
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
                            }
                        } else {
                            OutsideLink {
                                from: at_id.clone(),
                                to: id,
                                from_outside: false,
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
/// each), and one of them is in a repository that takes no part in sets: `to` when
/// `from_outside` is false, `from` when it is true.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct OutsideLink {
    pub from: String,
    pub to: String,
    pub from_outside: bool,
}

impl OutsideLink {
    /// Why the link holds the pull request `from` names, in anvil's words for it after that
    /// pull request's name (merge-queue setqueue.go's `held`).
    pub fn held(&self) -> String {
        format!(
            "depends on {}, whose repository lacks {SET_TOPIC}: no companion, so Forgejo holds it until {} lands or closes",
            self.to, self.to
        )
    }
}
