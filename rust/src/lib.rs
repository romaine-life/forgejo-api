//! A small client for the home Forgejo's API (forgejo.romaine.life, nelsong6/forgejo): what the
//! pr tools read and do to a pull request there, as the Go package
//! `forgejo.romaine.life/ordos/forgejo-api` does. It signs in with the token git's
//! credential helper holds for the host, the same credential git uses over HTTPS, so there is
//! one sign-in to keep. Its calls go through netclient.
//!
//! Answers decode as Go's `encoding/json` decoded them into the Go package's structs
//! ([`gojson`]), and bodies are written as Go's `json.Marshal` wrote its maps.

use std::fmt;
use std::io::{Read, Write};
use std::process::{Command, Stdio};

use serde_json::{Value, json};

pub mod escape;
pub mod gojson;
pub mod goscan;
pub mod gotime;
pub mod sets;

pub use escape::{path_escape, query_escape};
pub use gojson::{Decode, Serde};
pub use sets::{CARGO_TOPIC, Dependency, OutsideLink, SET_TOPIC, Set, SetMember, Worlds};

/// The home Forgejo.
pub const HOST: &str = "forgejo.romaine.life";

/// The label that puts a pull request in anvil's line (romaine-life/anvil, RLMQ-1), placed
/// by when it was last added.
pub const QUEUE_LABEL: &str = "anvil";
/// The commit status context anvil says where a pull request is, or why it stopped, in.
pub const QUEUE_CONTEXT: &str = "anvil";
/// anvil's Forgejo user: its bump commits, statuses and comments.
pub const QUEUE_USER: &str = "anvil";

// The rename's rollout (MQ-41): anvil wrote merge-queue's names (label `queue`, contexts
// `merge-queue` and `merge-queue / ...`, user `merge-queue`) until it was redeployed after this
// change landed, and a PC's strip-owner and pull-request run this change from then on. While
// both run, the readers below take either name; they go once anvil writes only its own.

/// The label merge-queue handed pull requests over with, before it was renamed anvil.
const OLD_QUEUE_LABEL: &str = "queue";

/// Whether a label hands its pull request to anvil: `anvil`, or merge-queue's `queue`.
pub fn is_queue_label(name: &str) -> bool {
    name == QUEUE_LABEL || name == OLD_QUEUE_LABEL
}

/// Whether `got` is anvil's status context `want` (given by its anvil name), under it or its
/// merge-queue name: `anvil / group` is also `merge-queue / group`.
pub fn is_queue_context(got: &str, want: &str) -> bool {
    got == want
        || want
            .strip_prefix("anvil")
            .is_some_and(|rest| got.strip_prefix("merge-queue") == Some(rest))
}

/// Whether a Forgejo login is anvil's own user, `anvil` or `merge-queue`.
pub fn is_queue_user(login: &str) -> bool {
    login == QUEUE_USER || login == "merge-queue"
}

/// What anvil said after its own name, in a comment or a description that starts with it
/// (`anvil ...` or `merge-queue ...`); None for text that doesn't.
pub fn queue_said(text: &str) -> Option<&str> {
    text.strip_prefix("anvil ")
        .or_else(|| text.strip_prefix("merge-queue "))
}

/// What kind of failure an [`Error`] is, as the Go package's sentinel errors tell them apart
/// (`errors.Is(err, forgejo.ErrNotFound)` is `err.kind() == Kind::NotFound`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A 404 (`ErrNotFound`). It is Forgejo saying a thing is missing only when Forgejo
    /// [`Client::answers`]: while the NAS is down, home DNS can hand out Forgejo's public
    /// address, where nginx answers 404 to every path.
    NotFound,
    /// Forgejo not answering (`ErrUnreachable`): no connection, or the proxy in front of it
    /// answering for it while it starts.
    Unreachable,
    /// A job Forgejo holds no log for (`ErrNoLog`): it has not started, its log expired, or
    /// it stopped before running anything, which Forgejo answers with a 500.
    NoLog,
    /// A merge refused because the PR isn't mergeable right now (`ErrTryLater`): Forgejo is
    /// checking it against a base that just moved, or it conflicts.
    TryLater,
    /// A write answered with a redirect (`ErrRedirected`): the repository the path names has
    /// moved (a transfer or rename leaves a 301 at its old address). Followed, it would be a
    /// GET, a read that answers 2xx and writes nothing, so a write never follows one.
    Redirected,
    /// Anything else: another status, an answer that doesn't decode, a refused request.
    Other,
}

/// The sentinels' own words, as Go's errors carry them.
pub const NOT_FOUND: &str = "not found";
pub const UNREACHABLE: &str = "Forgejo isn't answering";
pub const NO_LOG: &str = "no log";
pub const TRY_LATER: &str = "not mergeable right now";
pub const REDIRECTED: &str =
    "a write is not sent through a redirect: name the repository by its new address";

/// A failed call, worded as the Go package's error is.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    kind: Kind,
    text: String,
}

impl Error {
    fn new(kind: Kind, text: impl Into<String>) -> Error {
        Error {
            kind,
            text: text.into(),
        }
    }
    fn other(text: impl Into<String>) -> Error {
        Error::new(Kind::Other, text)
    }
    pub fn kind(&self) -> Kind {
        self.kind
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.text)
    }
}

impl std::error::Error for Error {}

/// An answer's body, and how reading it failed if it did.
type Answer = (Vec<u8>, Option<String>);

/// Calls Forgejo's API as the token's user.
#[derive(Clone, Debug)]
pub struct Client {
    /// The API's root, `https://forgejo.romaine.life/api/v1`.
    pub base: String,
    pub token: String,
    pub http: netclient::Client,
    /// What a write is sent with: one that follows no redirect (`Redirects::Never`), as the
    /// Go package's `Do` sends one.
    pub writes: netclient::Client,
}

/// The token git's credential helper printed: the last `password=` line, read as Go's
/// `bufio.Scanner` reads lines, which stops at one longer than 64 KiB.
fn token_from(out: &[u8]) -> String {
    let mut token = String::new();
    let mut rest = out;
    while !rest.is_empty() {
        let (line, next) = match rest.iter().position(|&b| b == b'\n') {
            Some(i) => (&rest[..i], &rest[i + 1..]),
            None => (rest, &rest[rest.len()..]),
        };
        if line.len() >= 64 * 1024 {
            break;
        }
        let line = line.strip_suffix(b"\r").unwrap_or(line);
        if let Some(v) = line.strip_prefix(b"password=") {
            token = String::from_utf8_lossy(v).into_owned();
        }
        rest = next;
    }
    token
}

impl Client {
    /// Signs in with `FORGEJO_TOKEN`, or else the credential git holds for [`HOST`] (`git
    /// credential fill`, which Git Credential Manager answers), never prompting.
    pub fn new() -> Result<Client, Error> {
        let client = |token: String| Client {
            base: format!("https://{HOST}/api/v1"),
            token,
            http: netclient::client().clone(),
            writes: netclient::Client::new(netclient::Options {
                redirects: netclient::Redirects::Never,
                ..netclient::Options::default()
            }),
        };
        if let Some(t) = std::env::var_os("FORGEJO_TOKEN").filter(|t| !t.is_empty()) {
            return Ok(client(t.to_string_lossy().into_owned()));
        }
        let fill = || -> Option<Vec<u8>> {
            let mut child = Command::new("git")
                .args(["credential", "fill"])
                .env("GIT_TERMINAL_PROMPT", "0")
                .env("GCM_INTERACTIVE", "never")
                .stdin(Stdio::piped())
                .stdout(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn()
                .ok()?;
            let mut stdin = child.stdin.take()?;
            let input = format!("protocol=https\nhost={HOST}\n\n");
            let writer = std::thread::spawn(move || {
                let _ = stdin.write_all(input.as_bytes());
            });
            let out = child.wait_with_output().ok()?;
            let _ = writer.join();
            out.status.success().then_some(out.stdout)
        };
        let Some(out) = fill() else {
            return Err(Error::other(format!(
                "no sign-in for {HOST} in git's credential helper: store a Forgejo access token with `git credential approve` (README, Forgejo)"
            )));
        };
        let token = token_from(&out);
        if token.is_empty() {
            return Err(Error::other(format!(
                "git's credential helper has no token for {HOST}"
            )));
        }
        Ok(client(token))
    }

    /// The URL as Go's `http.NewRequest` makes it: its path escaped as Go's url package
    /// escapes one, or Go's error for a URL it can't parse.
    fn url(&self, raw: &str) -> Result<String, Error> {
        escape::go_url(raw).map_err(Error::other)
    }

    fn authed(&self, req: netclient::Request) -> netclient::Request {
        req.header("Authorization", &format!("token {}", self.token))
    }

    /// Calls `method path` (relative to /api/v1) with `body` as JSON, and returns the
    /// answer's body when `want` and it is a 2xx; as the Go package's `Do`.
    fn exchange(
        &self,
        method: &str,
        path: &str,
        body: Option<&Value>,
        want: bool,
    ) -> Result<Option<Answer>, Error> {
        let mut req = self
            .authed(netclient::Request::new(
                method,
                &self.url(&format!("{}{path}", self.base))?,
            ))
            .header("Accept", "application/json");
        if let Some(body) = body {
            req = req
                .header("Content-Type", "application/json")
                .body(gojson::encode(body));
        }
        let write = method != "GET" && method != "HEAD";
        let mut resp = if write { &self.writes } else { &self.http }
            .send(req)
            .map_err(|e| Error::new(Kind::Unreachable, format!("{UNREACHABLE}: {e}")))?;
        if write && resp.status() / 100 == 3 {
            return Err(Error::new(
                Kind::Redirected,
                format!(
                    "{method} {path}: {} to {}: {REDIRECTED}",
                    resp.status_line(),
                    resp.header("Location").unwrap_or_default()
                ),
            ));
        }
        match resp.status() {
            404 => {
                return Err(Error::new(
                    Kind::NotFound,
                    format!("{method} {path}: {NOT_FOUND}"),
                ));
            }
            502..=504 => {
                return Err(Error::new(
                    Kind::Unreachable,
                    format!("{method} {path}: {}: {UNREACHABLE}", resp.status_line()),
                ));
            }
            _ => {}
        }
        if resp.status() / 100 != 2 {
            let msg = read_limited(&mut resp, 400);
            return Err(Error::other(format!(
                "{method} {path}: {} {}",
                resp.status_line(),
                String::from_utf8_lossy(&msg).trim()
            )));
        }
        if !want {
            return Ok(None);
        }
        // Go's decoder reads the body as it decodes, so a read that fails after a whole value
        // has arrived goes unnoticed.
        let mut all = Vec::new();
        let read_err = resp
            .body()
            .read_to_end(&mut all)
            .err()
            .map(|e| e.to_string());
        Ok(Some((all, read_err)))
    }

    /// Calls `method path` (relative to /api/v1) with `body` as JSON, not reading the
    /// answer: the Go package's `Do` with a nil `out`. A body is written as Go writes a map,
    /// its keys sorted.
    pub fn request(&self, method: &str, path: &str, body: Option<&Value>) -> Result<(), Error> {
        self.exchange(method, path, body, false).map(|_| ())
    }

    /// Calls `method path` with `body` as JSON and decodes the answer into a `T`: the Go
    /// package's `Do` with an `out`.
    pub fn request_into<T: Decode + Default + Send>(
        &self,
        method: &str,
        path: &str,
        body: Option<&Value>,
    ) -> Result<T, Error> {
        let (bytes, read_err) = self.exchange(method, path, body, true)?.unwrap_or_default();
        match gojson::decode_read::<T>(&bytes, read_err, &T::go_type()) {
            (t, None) => Ok(t),
            (_, Some(e)) => Err(Error::other(e)),
        }
    }

    /// `request_into` with GET: the Go package's `Get` with an `out`.
    pub fn get<T: Decode + Default + Send>(&self, path: &str) -> Result<T, Error> {
        self.request_into("GET", path, None)
    }

    /// Says whether Forgejo itself is answering, signed in.
    pub fn answers(&self) -> bool {
        self.request("GET", "/version", None).is_ok()
    }

    /// Reads one pull request.
    pub fn pr(&self, repo: &str, n: i64) -> Result<Pr, Error> {
        self.get(&format!("/repos/{repo}/pulls/{n}"))
    }

    /// Lists up to `limit` of the repo's PRs closed most recently, merged or not.
    pub fn closed_prs(&self, repo: &str, limit: i64) -> Result<Vec<Pr>, Error> {
        self.get(&format!(
            "/repos/{repo}/pulls?state=closed&sort=recentupdate&limit={limit}"
        ))
    }

    /// The repo's PR from branch `head`, open or among the 50 closed most recently, or
    /// `None` with none.
    pub fn pr_by_head(&self, repo: &str, head: &str) -> Result<Option<Pr>, Error> {
        let open: Vec<Pr> = self.get(&format!("/repos/{repo}/pulls?state=open&limit=50"))?;
        let closed = self.closed_prs(repo, 50)?;
        Ok(open
            .into_iter()
            .chain(closed)
            .find(|pr| pr.head.r#ref == head))
    }

    /// The repo's open take-up PR, on `deps/<run id>`, or `None` with none. The take-up
    /// template keeps one open, closing older ones as superseded (pipeline-templates
    /// suites/deps-pr.mjs); with more, the newest.
    pub fn open_take_up(&self, repo: &str) -> Result<Option<Pr>, Error> {
        let open: Vec<Pr> = self.get(&format!("/repos/{repo}/pulls?state=open&limit=50"))?;
        let mut found: Option<Pr> = None;
        for pr in open {
            if is_take_up_branch(&pr.head.r#ref)
                && found.as_ref().is_none_or(|f| pr.number > f.number)
            {
                found = Some(pr);
            }
        }
        Ok(found)
    }

    /// The newest status per context on `sha`.
    pub fn statuses(&self, repo: &str, sha: &str) -> Result<Vec<Status>, Error> {
        let combined: CombinedStatus =
            self.get(&format!("/repos/{repo}/commits/{sha}/status?limit=100"))?;
        Ok(combined.statuses)
    }

    /// Lists the repo's runs on the commit `sha`, newest first, whatever started them.
    /// Forgejo writes commit statuses only for a push's or a pull request's run, so a run a
    /// workflow_dispatch started (the release protocol's, strip-owner's) shows in this list
    /// alone (phone run 53, which released v0.1.8 while its commit showed only the
    /// cancelled run 52). The list is filtered on the commit here as well as by Forgejo.
    pub fn commit_runs(&self, repo: &str, sha: &str) -> Result<Vec<Run>, Error> {
        let page: RunPage = self.get(&format!(
            "/repos/{repo}/actions/runs?head_sha={}&limit=50",
            query_escape(sha)
        ))?;
        Ok(page
            .runs
            .into_iter()
            .filter(|r| r.commit_sha == sha)
            .collect())
    }

    /// Reads the repo's run numbered `index`, as a status's target URL names it (not its API
    /// id), or a default `Run` with no such run.
    pub fn run(&self, repo: &str, index: i64) -> Result<Run, Error> {
        let page: RunPage = self.get(&format!(
            "/repos/{repo}/actions/runs?run_number={index}&limit=1"
        ))?;
        Ok(page.runs.into_iter().next().unwrap_or_default())
    }

    /// Lists a run's jobs; `run_id` is its API id, not its number.
    pub fn jobs(&self, repo: &str, run_id: i64) -> Result<Vec<Job>, Error> {
        self.get(&format!("/repos/{repo}/actions/runs/{run_id}/jobs"))
    }

    /// Reads one job with its steps.
    pub fn job(&self, repo: &str, id: i64) -> Result<Job, Error> {
        self.get(&format!("/repos/{repo}/actions/jobs/{id}"))
    }

    /// Asks for a log from `offset`. Past the end is no bytes and no error, so a reader can
    /// ask what a running job has added.
    fn job_log_at(&self, path: &str, offset: i64) -> Result<Vec<u8>, Error> {
        let mut req = self
            .authed(netclient::Request::get(
                &self.url(&format!("{}{path}", self.base))?,
            ))
            .header("Accept", "text/plain");
        if offset > 0 {
            req = req.header("Range", &format!("bytes={offset}-"));
        }
        let mut resp = self
            .http
            .send(req)
            .map_err(|e| Error::other(e.to_string()))?;
        if resp.status() == 416 {
            return Ok(Vec::new());
        }
        if resp.status() / 100 == 2 {
            let mut all = Vec::new();
            resp.body()
                .read_to_end(&mut all)
                .map_err(|e| Error::other(e.to_string()))?;
            return Ok(all);
        }
        let head = read_limited(&mut resp, 4096);
        let (problem, _) = gojson::decode::<Problem>(&head, &Problem::go_type());
        if problem.message.contains("file does not exist") {
            // Its storage error ("dbfs open actions_log/: file does not exist") says only
            // that no log file was ever made; why is the job's to say (pr.noLogReason).
            return Err(Error::new(
                Kind::NoLog,
                format!("{NO_LOG}: Forgejo never stored one for it"),
            ));
        }
        if resp.status() == 404 {
            return Err(Error::new(
                Kind::NoLog,
                format!("{NO_LOG}: {}", problem.message),
            ));
        }
        Err(Error::other(format!(
            "GET {path}: {} {}",
            resp.status_line(),
            problem.message
        )))
    }

    /// Reads a job's whole log from `offset`: a running job's log so far. The offsets hold
    /// across the job's end, when Forgejo moves the log to its file.
    pub fn job_log(&self, repo: &str, id: i64, offset: i64) -> Result<Vec<u8>, Error> {
        self.job_log_at(&format!("/repos/{repo}/actions/jobs/{id}/logs"), offset)
    }

    /// Reads one step's slice of a job's log.
    pub fn step_log(&self, repo: &str, id: i64, step: i64) -> Result<Vec<u8>, Error> {
        self.job_log_at(
            &format!("/repos/{repo}/actions/jobs/{id}/logs?step={step}"),
            0,
        )
    }

    /// Reads one attempt's log of a job, 1 being its first run: a rerun keeps every earlier
    /// attempt's log, while `job_log` reads only the latest. A step of 0 or more reads only
    /// that step's slice.
    pub fn attempt_log(
        &self,
        repo: &str,
        id: i64,
        attempt: i64,
        step: i64,
    ) -> Result<Vec<u8>, Error> {
        let mut path = format!("/repos/{repo}/actions/jobs/{id}/logs?attempt={attempt}");
        if step >= 0 {
            path += &format!("&step={step}");
        }
        self.job_log_at(&path, 0)
    }

    /// Whether `ref_` has a workflow file for Forgejo Actions to run.
    pub fn has_workflows(&self, repo: &str, ref_: &str) -> Result<bool, Error> {
        for dir in [
            ".forgejo/workflows",
            ".gitea/workflows",
            ".github/workflows",
        ] {
            let files: Result<Vec<Named>, Error> = self.get(&format!(
                "/repos/{repo}/contents/{dir}?ref={}",
                query_escape(ref_)
            ));
            let files = match files {
                Err(e) if e.kind() == Kind::NotFound => continue,
                other => other?,
            };
            if files
                .iter()
                .any(|f| f.name.ends_with(".yml") || f.name.ends_with(".yaml"))
            {
                return Ok(true);
            }
        }
        Ok(false)
    }

    /// How many commits of `base` the `head` lacks.
    pub fn behind(&self, repo: &str, base: &str, head: &str) -> Result<i64, Error> {
        let cmp: Compare = self.get(&format!(
            "/repos/{repo}/compare/{}...{}",
            path_escape(head),
            path_escape(base)
        ))?;
        Ok(cmp.total_commits)
    }

    /// Lists a pull request's reviews.
    pub fn reviews(&self, repo: &str, n: i64) -> Result<Vec<Review>, Error> {
        self.get(&format!("/repos/{repo}/pulls/{n}/reviews?limit=50"))
    }

    /// Lists the conversation's comments.
    pub fn comments(&self, repo: &str, n: i64) -> Result<Vec<Comment>, Error> {
        self.get(&format!("/repos/{repo}/issues/{n}/comments?limit=50"))
    }

    /// Lists one review's line comments.
    pub fn review_comments(&self, repo: &str, n: i64, review: i64) -> Result<Vec<Comment>, Error> {
        self.get(&format!(
            "/repos/{repo}/pulls/{n}/reviews/{review}/comments"
        ))
    }

    /// Merges the base into the pull request's branch.
    pub fn update_branch(&self, repo: &str, n: i64) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/pulls/{n}/update?style=merge"),
            None,
        )
    }

    /// Squash-merges `head` and deletes the branch, returning once both are done. `force`
    /// merges past required checks that haven't passed, as an admin may (AGENT-237).
    ///
    /// merge_when_checks_succeed is never sent. Forgejo ignores head_commit_id on a
    /// scheduled merge, and nothing fires a schedule on a PR that is already green until the
    /// next status, approval or push to its base, which can be never (AHT-22).
    pub fn merge(&self, repo: &str, n: i64, head: &str, force: bool) -> Result<(), Error> {
        if head.is_empty() {
            return Err(Error::other("the verified head is required for a merge"));
        }
        let body = json!({
            "Do": "squash", "delete_branch_after_merge": true, "head_commit_id": head, "force_merge": force,
        });
        match self.request(
            "POST",
            &format!("/repos/{repo}/pulls/{n}/merge"),
            Some(&body),
        ) {
            // How Forgejo words its refusal, hard-coded there, not translated.
            Err(e) if e.text.contains("Please try again later") => {
                Err(Error::new(Kind::TryLater, format!("{TRY_LATER}: {e}")))
            }
            other => other,
        }
    }

    /// Changes a pull request's title (Forgejo marks a draft with a "WIP:" prefix).
    pub fn set_title(&self, repo: &str, n: i64, title: &str) -> Result<(), Error> {
        self.request(
            "PATCH",
            &format!("/repos/{repo}/pulls/{n}"),
            Some(&json!({ "title": title })),
        )
    }

    /// Opens a pull request.
    pub fn create(
        &self,
        repo: &str,
        head: &str,
        base: &str,
        title: &str,
        body: &str,
    ) -> Result<Pr, Error> {
        self.request_into(
            "POST",
            &format!("/repos/{repo}/pulls"),
            Some(&json!({ "head": head, "base": base, "title": title, "body": body })),
        )
    }

    /// Reruns a finished job and the jobs that depend on it; `id` is its API id, not its
    /// place in the run. Forgejo refuses a job that hasn't finished.
    pub fn rerun_job(&self, repo: &str, id: i64) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/actions/jobs/{id}/rerun"),
            None,
        )
    }

    /// Reads `path` (relative to /api/v1) as bytes, for an endpoint that answers with a file
    /// rather than JSON.
    pub fn raw(&self, path: &str) -> Result<Vec<u8>, Error> {
        let req = self.authed(netclient::Request::get(
            &self.url(&format!("{}{path}", self.base))?,
        ));
        let mut resp = self
            .http
            .send(req)
            .map_err(|e| Error::new(Kind::Unreachable, format!("{UNREACHABLE}: {e}")))?;
        if resp.status() == 404 {
            return Err(Error::new(
                Kind::NotFound,
                format!("GET {path}: {NOT_FOUND}"),
            ));
        }
        if resp.status() / 100 != 2 {
            let msg = read_limited(&mut resp, 400);
            return Err(Error::other(format!(
                "GET {path}: {} {}",
                resp.status_line(),
                String::from_utf8_lossy(&msg).trim()
            )));
        }
        let mut all = Vec::new();
        resp.body()
            .read_to_end(&mut all)
            .map_err(|e| Error::other(e.to_string()))?;
        Ok(all)
    }

    // What the strip's CI load reads (AGT-43): the jobs waiting and running in each
    // organization the token's user is in, and the PRs in anvil's line. The admin view
    // of every job needs a token with the read:admin scope, which the sign-in git holds has
    // not; the home's CI repos all belong to organizations (romaine-life, nelsong6).

    /// Reads every page of a list, 50 at a time, until one comes back empty.
    fn pages<T: Decode + Default + Send>(&self, path: &str) -> Result<Vec<T>, Error> {
        let sep = if path.contains('?') { "&" } else { "?" };
        let mut all = Vec::new();
        for page in 1.. {
            let got: Vec<T> = self.get(&format!("{path}{sep}limit=50&page={page}"))?;
            if got.is_empty() {
                break;
            }
            all.extend(got);
        }
        Ok(all)
    }

    /// Names the organizations the token's user is in.
    pub fn orgs(&self) -> Result<Vec<String>, Error> {
        let orgs: Vec<OrgName> = self.pages("/user/orgs")?;
        Ok(orgs.into_iter().map(|o| o.name).collect())
    }

    /// Lists the org's jobs waiting and running. Forgejo answers with every one, unpaged, and
    /// null for none.
    pub fn runner_jobs(&self, org: &str) -> Result<Vec<RunnerJob>, Error> {
        self.get(&format!("/orgs/{}/actions/runners/jobs", path_escape(org)))
    }

    /// Lists the open pull requests carrying anvil's label, in every repo the token's user
    /// can see. The label filter is only a hint: Forgejo drops a label name
    /// no repository has and answers with every open pull request, so each one's labels are
    /// checked here.
    pub fn queued_prs(&self) -> Result<Vec<Issue>, Error> {
        // The label filter is only a hint: Forgejo drops a label name no repository has and
        // answers with every open pull request, so each one's labels are checked here.
        let mut found: Vec<Issue> = Vec::new();
        for label in [QUEUE_LABEL, OLD_QUEUE_LABEL] {
            let some: Vec<Issue> = self.pages(&format!(
                "/repos/issues/search?type=pulls&state=open&labels={}",
                query_escape(label)
            ))?;
            for i in some {
                if i.labels.iter().any(|l| is_queue_label(&l.name))
                    && !found.iter().any(|f| f.html_url == i.html_url)
                {
                    found.push(i);
                }
            }
        }
        Ok(found)
    }

    /// When the queue label was last added to pull request `n`, which is its place in its
    /// repo's line, as anvil reads it; 0 if the timeline has no such event.
    pub fn queued_since(&self, repo: &str, n: i64) -> Result<i64, Error> {
        let events = self.timeline(repo, n)?;
        let mut since = 0;
        for e in events {
            if e.r#type == "label"
                && e.body == "1"
                && e.label.as_ref().is_some_and(|l| is_queue_label(&l.name))
            {
                since = since.max(unix(&e.created));
            }
        }
        Ok(since)
    }

    /// Lists every runner that can take the repo's jobs: its own, its owner's and the
    /// instance's.
    pub fn runners(&self, repo: &str) -> Result<Vec<Runner>, Error> {
        self.pages(&format!("/repos/{repo}/actions/runners?visible=true"))
    }

    /// Lists every runner that can take the org's jobs: its own and the instance's.
    pub fn org_runners(&self, org: &str) -> Result<Vec<Runner>, Error> {
        self.pages(&format!(
            "/orgs/{}/actions/runners?visible=true",
            path_escape(org)
        ))
    }

    /// The start of a job's log, up to `n` bytes, where the runner that took it names
    /// itself.
    pub fn log_head(&self, repo: &str, id: i64, n: i64) -> Result<Vec<u8>, Error> {
        let req = self
            .authed(netclient::Request::get(&self.url(&format!(
                "{}/repos/{repo}/actions/jobs/{id}/logs",
                self.base
            ))?))
            .header("Accept", "text/plain")
            .header("Range", &format!("bytes=0-{}", n - 1));
        let mut resp = self
            .http
            .send(req)
            .map_err(|e| Error::new(Kind::Unreachable, format!("{UNREACHABLE}: {e}")))?;
        if resp.status() / 100 != 2 {
            return Err(Error::new(
                Kind::NoLog,
                format!("{NO_LOG}: {}", resp.status_line()),
            ));
        }
        let mut all = Vec::new();
        resp.body()
            .take(n.max(0) as u64)
            .read_to_end(&mut all)
            .map_err(|e| Error::other(e.to_string()))?;
        Ok(all)
    }

    // What strip-owner reads and starts to follow a merged PR to delivered (AHT-69).

    /// Lists a repo's newest 50 tags, newest commit first.
    pub fn tags(&self, repo: &str) -> Result<Vec<Tag>, Error> {
        self.get(&format!("/repos/{repo}/tags?limit=50"))
    }

    /// Says `branch`'s protection rule refuses to merge a PR behind it.
    pub fn blocks_outdated(&self, repo: &str, branch: &str) -> Result<bool, Error> {
        let rules: Vec<ProtectionRule> = self.get(&format!("/repos/{repo}/branch_protections"))?;
        Ok(rules
            .iter()
            .find(|r| r.rule == branch || r.branch == branch)
            .is_some_and(|r| r.outdated))
    }

    /// Lists a repo's newest releases, drafts included, newest first.
    pub fn releases(&self, repo: &str) -> Result<Vec<Release>, Error> {
        self.get(&format!("/repos/{repo}/releases?limit=10"))
    }

    /// Says whether `ref_`'s history holds `sha`, among its newest 50 commits.
    pub fn contains(&self, repo: &str, ref_: &str, sha: &str) -> Result<bool, Error> {
        let commits: Vec<Sha> = self.get(&format!(
            "/repos/{repo}/commits?limit=50&stat=false&files=false&verification=false&sha={}",
            query_escape(ref_)
        ))?;
        Ok(commits.iter().any(|c| c.sha == sha))
    }

    /// Lists the commits on `ref_` that `sha`'s history lacks, newest first: what `ref_` has
    /// gained since `sha`, when `ref_` holds it.
    pub fn after(&self, repo: &str, ref_: &str, sha: &str) -> Result<Vec<Commit>, Error> {
        let mut out = Vec::new();
        for page in 1.. {
            let list: Vec<Commit> = self.get(&format!(
                "/repos/{repo}/commits?sha={}&not={}&limit=50&page={page}&stat=false&files=false&verification=false",
                query_escape(ref_),
                query_escape(sha)
            ))?;
            let short = list.len() < 50;
            out.extend(list);
            if short {
                break;
            }
        }
        Ok(out)
    }

    /// Reads a file at `ref_`; `Kind::NotFound` when it isn't there.
    pub fn file(&self, repo: &str, ref_: &str, path: &str) -> Result<Vec<u8>, Error> {
        self.download(
            &format!(
                "{}/repos/{repo}/raw/{path}?ref={}",
                self.base,
                query_escape(ref_)
            ),
            &format!("{path} at {ref_} in {repo}"),
        )
    }

    /// Reads a file published with release `tag`; `Kind::NotFound` when it has none so
    /// named.
    pub fn release_file(&self, repo: &str, tag: &str, name: &str) -> Result<Vec<u8>, Error> {
        let site = self.base.strip_suffix("/api/v1").unwrap_or(&self.base);
        self.download(
            &format!(
                "{site}/{repo}/releases/download/{}/{}",
                path_escape(tag),
                path_escape(name)
            ),
            &format!("{name} of {repo} {tag}"),
        )
    }

    /// Reads what `link` serves, up to 1 MiB; `what` names it in an error.
    fn download(&self, link: &str, what: &str) -> Result<Vec<u8>, Error> {
        let req = self.authed(netclient::Request::get(&self.url(link)?));
        let mut resp = self
            .http
            .send(req)
            .map_err(|e| Error::new(Kind::Unreachable, format!("{UNREACHABLE}: {e}")))?;
        if resp.status() == 404 {
            return Err(Error::new(Kind::NotFound, format!("{what}: {NOT_FOUND}")));
        }
        if resp.status() / 100 != 2 {
            return Err(Error::other(format!("{what}: {}", resp.status_line())));
        }
        let mut all = Vec::new();
        resp.body()
            .take(1 << 20)
            .read_to_end(&mut all)
            .map_err(|e| Error::other(e.to_string()))?;
        Ok(all)
    }

    /// Lists an owner's repos that aren't archived, each with its topics.
    pub fn repos(&self, owner: &str) -> Result<Vec<Repo>, Error> {
        let mut out = Vec::new();
        for page in 1.. {
            let list: Vec<Repo> = self.get(&format!("/orgs/{owner}/repos?limit=50&page={page}"))?;
            let short = list.len() < 50;
            out.extend(list.into_iter().filter(|r| !r.archived));
            if short {
                break;
            }
        }
        Ok(out)
    }

    /// A repo's topics; `Kind::NotFound` when Forgejo has no such repo.
    pub fn topics(&self, repo: &str) -> Result<Vec<String>, Error> {
        let r: TopicList = self.get(&format!("/repos/{repo}/topics?limit=50"))?;
        Ok(r.topics)
    }

    /// Reads a commit in `repo`.
    pub fn commit_of(&self, repo: &str, sha: &str) -> Result<CommitInfo, Error> {
        self.get(&format!(
            "/repos/{repo}/git/commits/{}?stat=false&files=false&verification=false",
            path_escape(sha)
        ))
    }

    /// The branch a repo releases from.
    pub fn default_branch(&self, repo: &str) -> Result<String, Error> {
        let r: RepoBranch = self.get(&format!("/repos/{repo}"))?;
        Ok(r.default_branch)
    }

    /// Starts a workflow on `ref_`.
    pub fn dispatch(&self, repo: &str, workflow: &str, ref_: &str) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/actions/workflows/{workflow}/dispatches"),
            Some(&json!({ "ref": ref_ })),
        )
    }

    /// Runs every job of a finished run again, on the run's own commit; `id` is its API id,
    /// not its number. Forgejo refuses a run that hasn't finished.
    pub fn rerun(&self, repo: &str, id: i64) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/actions/runs/{id}/rerun"),
            None,
        )
    }

    /// Ends a run and every job of it still waiting or running.
    pub fn cancel(&self, repo: &str, id: i64) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/actions/runs/{id}/cancel"),
            None,
        )
    }

    /// Lists a workflow's runs created at or after `since`, newest first.
    pub fn runs(
        &self,
        repo: &str,
        workflow: &str,
        since: impl Into<gotime::Moment>,
    ) -> Result<Vec<WorkflowRun>, Error> {
        let page: WorkflowRunPage = self.get(&format!("/repos/{repo}/actions/runs?limit=20"))?;
        let since = since.into();
        Ok(page
            .runs
            .into_iter()
            .filter(|r| {
                r.workflow == workflow
                    && gotime::parse_rfc3339(&r.created).is_some_and(|created| created >= since)
            })
            .collect())
    }

    /// Lists the workflow files in a repo's .forgejo/workflows at `ref_`.
    pub fn workflows(&self, repo: &str, ref_: &str) -> Result<Vec<String>, Error> {
        let list: Vec<ContentEntry> = self.get(&format!(
            "/repos/{repo}/contents/.forgejo/workflows?ref={}",
            query_escape(ref_)
        ))?;
        Ok(list
            .into_iter()
            .filter(|f| {
                f.r#type == "file" && (f.name.ends_with(".yml") || f.name.ends_with(".yaml"))
            })
            .map(|f| f.name)
            .collect())
    }

    // Labels and timelines: what handing a PR to anvil (romaine-life/anvil,
    // RLMQ-1) reads and writes. A PR carrying the label QUEUE_LABEL is in its queue, placed
    // by when the label was last added, and anvil says where it is, or why it stopped,
    // in a commit status on its head with the context QUEUE_CONTEXT.

    /// Lists a repo's own labels.
    pub fn labels(&self, repo: &str) -> Result<Vec<Label>, Error> {
        self.pages(&format!("/repos/{repo}/labels"))
    }

    /// Makes a label in a repo; `color` is #rrggbb.
    pub fn create_label(
        &self,
        repo: &str,
        name: &str,
        color: &str,
        description: &str,
    ) -> Result<Label, Error> {
        self.request_into(
            "POST",
            &format!("/repos/{repo}/labels"),
            Some(&json!({ "name": name, "color": color, "description": description })),
        )
    }

    /// Puts a label on pull request `n`.
    pub fn add_label(&self, repo: &str, n: i64, id: i64) -> Result<(), Error> {
        self.request(
            "POST",
            &format!("/repos/{repo}/issues/{n}/labels"),
            Some(&json!({ "labels": [id] })),
        )
    }

    /// Takes a label off pull request `n`.
    pub fn remove_label(&self, repo: &str, n: i64, id: i64) -> Result<(), Error> {
        self.request(
            "DELETE",
            &format!("/repos/{repo}/issues/{n}/labels/{id}"),
            None,
        )
    }

    /// Pull request `n`'s timeline, oldest first.
    pub fn timeline(&self, repo: &str, n: i64) -> Result<Vec<TimelineEvent>, Error> {
        self.pages(&format!("/repos/{repo}/issues/{n}/timeline"))
    }
}

/// Up to `n` bytes of an answer's body, as Go's `io.ReadAll(io.LimitReader(body, n))`, a
/// read error ending it early.
fn read_limited(resp: &mut netclient::Response, n: u64) -> Vec<u8> {
    let mut out = Vec::new();
    let _ = resp.body().take(n).read_to_end(&mut out);
    out
}

fn is_take_up_branch(r: &str) -> bool {
    r.strip_prefix("deps/")
        .is_some_and(|id| !id.is_empty() && id.bytes().all(|b| b.is_ascii_digit()))
}

/// Reads one of Forgejo's times as seconds since 1970, 0 when it has none.
pub fn unix(s: &str) -> i64 {
    gotime::parse_rfc3339(s.trim()).map_or(0, |m| m.secs)
}

impl Run {
    /// Says the run has ended.
    pub fn over(&self) -> bool {
        matches!(
            self.status.as_str(),
            "success" | "failure" | "cancelled" | "skipped"
        )
    }
}

go_struct! {
    /// A repo's label, or one on a pull request.
    pub struct Label as "forgejo.Label" {
        pub id: i64 = "id" as "int64",
        pub name: String = "name" as "string",
    }
}

go_struct! {
    /// A pull request's head: its branch and commit.
    pub struct PrHead as r#"struct { Ref string "json:\"ref\""; SHA string "json:\"sha\"" }"# {
        pub r#ref: String = "ref" as "string",
        pub sha: String = "sha" as "string",
    }
}

go_struct! {
    /// A pull request's base branch.
    pub struct PrBase as r#"struct { Ref string "json:\"ref\"" }"# {
        pub r#ref: String = "ref" as "string",
    }
}

go_struct! {
    /// A user, as a reviewer, review or comment names one.
    pub struct User as r#"struct { Login string "json:\"login\"" }"# {
        pub login: String = "login" as "string",
    }
}

go_struct! {
    /// The part of a pull request the pr tools read.
    pub struct Pr as "forgejo.PR" {
        pub number: i64 = "number" as "int",
        pub title: String = "title" as "string",
        pub body: String = "body" as "string",
        pub html_url: String = "html_url" as "string",
        /// open, closed
        pub state: String = "state" as "string",
        pub merged: bool = "merged" as "bool",
        pub merged_at: String = "merged_at" as "string",
        pub created: String = "created_at" as "string",
        pub draft: bool = "draft" as "bool",
        pub labels: Vec<Label> = "labels" as "[]forgejo.Label",
        /// False when the branch conflicts with its base.
        pub mergeable: bool = "mergeable" as "bool",
        pub merge_commit_sha: String = "merge_commit_sha" as "string",
        pub head: PrHead = "head" as r#"struct { Ref string "json:\"ref\""; SHA string "json:\"sha\"" }"#,
        pub base: PrBase = "base" as r#"struct { Ref string "json:\"ref\"" }"#,
        pub requested_reviewers: Vec<User> = "requested_reviewers" as r#"[]struct { Login string "json:\"login\"" }"#,
    }
}

go_struct! {
    /// One commit status, which is how Forgejo Actions reports each job.
    pub struct Status as "forgejo.Status" {
        pub context: String = "context" as "string",
        /// pending, success, error, failure, warning
        pub status: String = "status" as "string",
        pub description: String = "description" as "string",
        pub target_url: String = "target_url" as "string",
        pub created: String = "created_at" as "string",
    }
}

go_struct! {
    struct CombinedStatus as r#"struct { Statuses []forgejo.Status "json:\"statuses\"" }"# {
        pub statuses: Vec<Status> = "statuses" as "[]forgejo.Status",
    }
}

go_struct! {
    /// What the API says of a run.
    pub struct Run as "forgejo.Run" {
        pub id: i64 = "id" as "int64",
        pub workflow: String = "workflow_id" as "string",
        pub commit_sha: String = "commit_sha" as "string",
        pub status: String = "status" as "string",
        pub created: String = "created" as "string",
        pub started: String = "started" as "string",
        pub stopped: String = "stopped" as "string",
        /// Its number in the repo, as a status's target URL and its page name it.
        pub index: i64 = "index_in_repo" as "int",
        pub event: String = "event" as "string",
        pub html_url: String = "html_url" as "string",
        /// What Forgejo heads the run with: a pull request's or a commit's title, or a
        /// dispatched workflow's name.
        pub title: String = "title" as "string",
        /// The branch or pull request it ran on ("main", "#13").
        pub r#ref: String = "prettyref" as "string",
        /// The event that started it (push, pull_request, workflow_dispatch).
        pub trigger: String = "trigger_event" as "string",
    }
}

go_struct! {
    struct RunPage as r#"struct { Runs []forgejo.Run "json:\"workflow_runs\"" }"# {
        pub runs: Vec<Run> = "workflow_runs" as "[]forgejo.Run",
    }
}

go_struct! {
    /// One step of a job. `number` is what a step's log is asked for by: 0 is always "Set up
    /// job" and the last is always "Complete job".
    pub struct Step as "forgejo.Step" {
        pub number: i64 = "number" as "int",
        pub name: String = "name" as "string",
        pub status: String = "status" as "string",
        /// RFC 3339, empty until the step starts.
        pub started: String = "started" as "string",
        /// RFC 3339, empty until the step stops.
        pub stopped: String = "stopped" as "string",
    }
}

go_struct! {
    /// One job of a run. Only [`Client::job`] fills in `steps`.
    pub struct Job as "forgejo.Job" {
        pub id: i64 = "id" as "int64",
        pub name: String = "name" as "string",
        /// waiting, blocked, running, success, failure, cancelled, skipped
        pub status: String = "status" as "string",
        pub needs: Vec<String> = "needs" as "[]string",
        pub runs_on: Vec<String> = "runs_on" as "[]string",
        pub html_url: String = "html_url" as "string",
        pub task_id: i64 = "task_id" as "int64",
        pub steps: Vec<Step> = "steps" as "[]forgejo.Step",
        /// The job-level outputs its current task set, by name (FORGEJO-75); Go's nil map,
        /// for none given, is `None`. The strip reads `delivered` (SO-4).
        pub outputs: Option<std::collections::BTreeMap<String, String>> = "outputs" as "map[string]string",
    }
}

go_struct! {
    struct Problem as r#"struct { Message string "json:\"message\"" }"# {
        pub message: String = "message" as "string",
    }
}

go_struct! {
    struct Named as r#"struct { Name string "json:\"name\"" }"# {
        pub name: String = "name" as "string",
    }
}

go_struct! {
    struct Compare as r#"struct { TotalCommits int "json:\"total_commits\"" }"# {
        pub total_commits: i64 = "total_commits" as "int",
    }
}

go_struct! {
    /// One review's author and verdict.
    pub struct Review as "forgejo.Review" {
        pub user: User = "user" as r#"struct { Login string "json:\"login\"" }"#,
        /// APPROVED, REQUEST_CHANGES, COMMENT, PENDING
        pub state: String = "state" as "string",
        pub id: i64 = "id" as "int64",
    }
}

go_struct! {
    /// A conversation or review comment.
    pub struct Comment as "forgejo.Comment" {
        pub user: User = "user" as r#"struct { Login string "json:\"login\"" }"#,
        pub body: String = "body" as "string",
        pub path: String = "path" as "string",
        pub line: i64 = "position" as "int",
    }
}

go_struct! {
    /// A job Forgejo has waiting for a runner or running on one, as
    /// /orgs/{org}/actions/runners/jobs lists it.
    pub struct RunnerJob as "forgejo.RunnerJob" {
        pub id: i64 = "id" as "int64",
        pub name: String = "name" as "string",
        /// waiting or running
        pub status: String = "status" as "string",
        pub runs_on: Vec<String> = "runs_on" as "[]string",
        pub html_url: String = "html_url" as "string",
        /// The jobs it waits on.
        pub needs: Vec<String> = "needs" as "[]string",
    }
}

go_struct! {
    struct OrgName as r#"struct { Name string "json:\"username\"" }"# {
        pub name: String = "username" as "string",
    }
}

go_struct! {
    /// The repo an issue search result is in.
    pub struct IssueRepository as r#"struct { FullName string "json:\"full_name\"" }"# {
        pub full_name: String = "full_name" as "string",
    }
}

go_struct! {
    /// What an issue search says of a result that is a pull request.
    pub struct IssuePullRequest as r#"struct { Draft bool "json:\"draft\"" }"# {
        pub draft: bool = "draft" as "bool",
    }
}

go_struct! {
    /// A pull request as the issue search lists it.
    pub struct Issue as "forgejo.Issue" {
        pub number: i64 = "number" as "int",
        pub title: String = "title" as "string",
        pub html_url: String = "html_url" as "string",
        pub labels: Vec<Label> = "labels" as "[]forgejo.Label",
        pub repository: IssueRepository = "repository" as r#"struct { FullName string "json:\"full_name\"" }"#,
        pub pull_request: IssuePullRequest = "pull_request" as r#"struct { Draft bool "json:\"draft\"" }"#,
    }
}

go_struct! {
    /// A Forgejo Actions runner. `status` is idle, active (running a job) or offline. A job
    /// goes to a runner that has every label the job's runs-on names.
    pub struct Runner as "forgejo.Runner" {
        pub id: i64 = "id" as "int64",
        pub uuid: String = "uuid" as "string",
        pub name: String = "name" as "string",
        pub status: String = "status" as "string",
        pub labels: Vec<String> = "labels" as "[]string",
        pub description: String = "description" as "string",
    }
}

go_struct! {
    /// One of a repo's releases; `commit` is the commit it was cut at.
    pub struct Release as "forgejo.Release" {
        pub tag: String = "tag_name" as "string",
        pub commit: String = "target_commitish" as "string",
        pub draft: bool = "draft" as "bool",
        pub created: String = "created_at" as "string",
        pub html_url: String = "html_url" as "string",
    }
}

go_struct! {
    /// The commit a tag names.
    pub struct TagCommit as r#"struct { SHA string "json:\"sha\"" }"# {
        pub sha: String = "sha" as "string",
    }
}

go_struct! {
    /// One of a repo's git tags and the commit it names.
    pub struct Tag as "forgejo.Tag" {
        pub name: String = "name" as "string",
        pub commit: TagCommit = "commit" as r#"struct { SHA string "json:\"sha\"" }"#,
    }
}

go_struct! {
    struct ProtectionRule as r#"struct { Rule string "json:\"rule_name\""; Branch string "json:\"branch_name\""; Outdated bool "json:\"block_on_outdated_branch\"" }"# {
        pub rule: String = "rule_name" as "string",
        pub branch: String = "branch_name" as "string",
        pub outdated: bool = "block_on_outdated_branch" as "bool",
    }
}

go_struct! {
    struct Sha as r#"struct { SHA string "json:\"sha\"" }"# {
        pub sha: String = "sha" as "string",
    }
}

go_struct! {
    /// One commit and the commits it was made on, whose own parents a listing leaves out.
    pub struct Commit as "forgejo.Commit" {
        pub sha: String = "sha" as "string",
        pub parents: Vec<Commit> = "parents" as "[]forgejo.Commit",
    }
}

go_struct! {
    /// One of an owner's repos, with its topics.
    pub struct Repo as "forgejo.Repo" {
        pub full_name: String = "full_name" as "string",
        pub archived: bool = "archived" as "bool",
        pub topics: Vec<String> = "topics" as "[]string",
    }
}

go_struct! {
    struct TopicList as r#"struct { Topics []string "json:\"topics\"" }"# {
        pub topics: Vec<String> = "topics" as "[]string",
    }
}

go_struct! {
    /// Who committed a commit, and when.
    pub struct Committer as r#"struct { Date string "json:\"date\"" }"# {
        pub date: String = "date" as "string",
    }
}

go_struct! {
    /// A commit's own record: its message and committer.
    pub struct CommitDetail as r#"struct { Message string "json:\"message\""; Committer struct { Date string "json:\"date\"" } "json:\"committer\"" }"# {
        pub message: String = "message" as "string",
        pub committer: Committer = "committer" as r#"struct { Date string "json:\"date\"" }"#,
    }
}

go_struct! {
    /// One commit as Forgejo shows it: its message, when it was committed and its page.
    pub struct CommitInfo as "forgejo.CommitInfo" {
        pub sha: String = "sha" as "string",
        pub html_url: String = "html_url" as "string",
        pub commit: CommitDetail = "commit" as r#"struct { Message string "json:\"message\""; Committer struct { Date string "json:\"date\"" } "json:\"committer\"" }"#,
    }
}

go_struct! {
    struct RepoBranch as r#"struct { DefaultBranch string "json:\"default_branch\"" }"# {
        pub default_branch: String = "default_branch" as "string",
    }
}

go_struct! {
    /// One run of a workflow.
    pub struct WorkflowRun as "forgejo.WorkflowRun" {
        /// What the run knows itself by: github.run_id.
        pub id: i64 = "id" as "int64",
        pub workflow: String = "workflow_id" as "string",
        pub status: String = "status" as "string",
        pub created: String = "created" as "string",
        pub html_url: String = "html_url" as "string",
    }
}

go_struct! {
    struct WorkflowRunPage as r#"struct { Runs []forgejo.WorkflowRun "json:\"workflow_runs\"" }"# {
        pub runs: Vec<WorkflowRun> = "workflow_runs" as "[]forgejo.WorkflowRun",
    }
}

go_struct! {
    struct ContentEntry as r#"struct { Name string "json:\"name\""; Type string "json:\"type\"" }"# {
        pub name: String = "name" as "string",
        pub r#type: String = "type" as "string",
    }
}

go_struct! {
    /// One entry of a pull request's timeline. A label event (type "label") has a body of
    /// "1" when the label was added and "" when it was removed (Forgejo v17,
    /// models/issues/issue_label.go).
    pub struct TimelineEvent as "forgejo.TimelineEvent" {
        pub r#type: String = "type" as "string",
        pub body: String = "body" as "string",
        pub created: String = "created_at" as "string",
        pub label: Option<Label> = "label" as "*forgejo.Label",
    }
}

#[cfg(test)]
mod tests;

#[cfg(test)]
mod compare;
