//! The Go package's tests, carried over one for one on a small scripted server, and tests of
//! what the crate keeps of Go itself (its JSON decoder and encoder, its RFC 3339 parser,
//! its URL escaping, the credential helper's output).

use super::*;
use std::io::{BufRead, BufReader};
use std::net::{TcpListener, TcpStream};
use std::sync::{Arc, Mutex};

/// A request the server received.
#[derive(Clone, Debug, Default)]
struct Req {
    #[allow(dead_code)]
    method: String,
    uri: String,
    headers: Vec<(String, String)>,
    body: Vec<u8>,
}

impl Req {
    fn header(&self, name: &str) -> String {
        self.headers
            .iter()
            .find(|(k, _)| k.eq_ignore_ascii_case(name))
            .map(|(_, v)| v.clone())
            .unwrap_or_default()
    }
    fn path(&self) -> &str {
        self.uri.split('?').next().unwrap_or("")
    }
    fn query(&self, key: &str) -> String {
        let q = self.uri.split_once('?').map(|(_, q)| q).unwrap_or("");
        q.split('&')
            .filter_map(|kv| kv.split_once('='))
            .find(|(k, _)| *k == key)
            .map(|(_, v)| v.to_string())
            .unwrap_or_default()
    }
}

type Handler = Arc<dyn Fn(&Req) -> (u16, String) + Send + Sync>;

/// A scripted HTTP/1.1 server on a loopback port, answering each request with the
/// handler's status and body, keeping connections open as Go's test server does.
fn serve(handler: impl Fn(&Req) -> (u16, String) + Send + Sync + 'static) -> String {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let base = format!("http://{}", listener.local_addr().unwrap());
    let handler: Handler = Arc::new(handler);
    std::thread::spawn(move || {
        for conn in listener.incoming() {
            let Ok(conn) = conn else { return };
            let handler = handler.clone();
            std::thread::spawn(move || answer(conn, handler));
        }
    });
    base
}

fn answer(conn: TcpStream, handler: Handler) {
    let mut reader = BufReader::new(conn.try_clone().unwrap());
    let mut conn = conn;
    loop {
        let mut line = String::new();
        if reader.read_line(&mut line).unwrap_or(0) == 0 {
            return;
        }
        let mut parts = line.split_whitespace();
        let mut req = Req {
            method: parts.next().unwrap_or("").to_string(),
            uri: parts.next().unwrap_or("").to_string(),
            ..Req::default()
        };
        loop {
            let mut h = String::new();
            if reader.read_line(&mut h).unwrap_or(0) == 0 {
                return;
            }
            let h = h.trim_end();
            if h.is_empty() {
                break;
            }
            if let Some((k, v)) = h.split_once(':') {
                req.headers
                    .push((k.trim().to_string(), v.trim().to_string()));
            }
        }
        let len: usize = req.header("Content-Length").parse().unwrap_or(0);
        req.body = vec![0; len];
        if reader.read_exact(&mut req.body).is_err() {
            return;
        }
        // A redirect's body is where it points.
        let (status, body) = handler(&req);
        let (location, body) = if (300..400).contains(&status) {
            (format!("Location: {body}\r\n"), String::new())
        } else {
            (String::new(), body)
        };
        let head = format!(
            "HTTP/1.1 {status} {}\r\n{location}Content-Length: {}\r\n\r\n",
            reason(status),
            body.len()
        );
        if conn
            .write_all(head.as_bytes())
            .and_then(|_| conn.write_all(body.as_bytes()))
            .is_err()
        {
            return;
        }
    }
}

fn reason(status: u16) -> &'static str {
    match status {
        200 => "OK",
        204 => "No Content",
        301 => "Moved Permanently",
        403 => "Forbidden",
        404 => "Not Found",
        405 => "Method Not Allowed",
        409 => "Conflict",
        416 => "Requested Range Not Satisfiable",
        500 => "Internal Server Error",
        502 => "Bad Gateway",
        _ => "",
    }
}

/// A client of `base` with one attempt per call, as Go's tests use the test server's own
/// client, which doesn't retry.
fn client(base: &str, token: &str) -> Client {
    let http = |redirects| {
        netclient::Client::new(netclient::Options {
            no_retry: true,
            redirects,
            ..netclient::Options::default()
        })
    };
    Client {
        base: base.to_string(),
        token: token.to_string(),
        http: http(netclient::Redirects::Follow),
        writes: http(netclient::Redirects::Never),
    }
}

// A repository that moved (a transfer to the ordos organization, a rename) answers its old
// address with a 301. A write through it is refused before anything follows it, so it never
// becomes the GET Go's client would send, which answers 2xx and writes nothing; a read still
// follows it (MQ-25, ORD-23).
#[test]
fn a_write_through_a_moved_repository_is_refused_and_a_read_follows() {
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));
    let s = seen.clone();
    let base = serve(move |r| {
        s.lock().unwrap().push(format!("{} {}", r.method, r.uri));
        match r.uri.strip_prefix("/repos/romaine-life/x/") {
            Some(rest) => (301, format!("/repos/ordos/x/{rest}")),
            None => (200, r#"{"number":7}"#.to_string()),
        }
    });
    let c = client(&base, "t");
    let body = serde_json::json!({"Do": "squash"});
    let err = c
        .request("POST", "/repos/romaine-life/x/pulls/7/merge", Some(&body))
        .unwrap_err();
    assert_eq!(err.kind(), Kind::Redirected, "{err}");
    assert!(
        err.to_string().contains("/repos/ordos/x/pulls/7/merge"),
        "{err}"
    );
    assert_eq!(
        *seen.lock().unwrap(),
        vec!["POST /repos/romaine-life/x/pulls/7/merge".to_string()]
    );

    let pr = c.pr("romaine-life/x", 7).unwrap();
    assert_eq!(pr.number, 7);
}

#[test]
fn job_log_reads_as_a_running_job_grows() {
    let seen = Arc::new(Mutex::new(Req::default()));
    let s = seen.clone();
    let base = serve(move |r| {
        *s.lock().unwrap() = r.clone();
        assert_eq!(r.header("Authorization"), "token t", "signed in as");
        if r.header("Range") == "bytes=100-" {
            return (416, String::new());
        }
        (200, "lines\n".to_string())
    });
    let c = client(&base, "t");
    let last = || seen.lock().unwrap().clone();
    let got = c.job_log("o/r", 7, 0).unwrap();
    assert_eq!(
        (
            got.as_slice(),
            last().header("Range").as_str(),
            last().uri.as_str()
        ),
        (&b"lines\n"[..], "", "/repos/o/r/actions/jobs/7/logs"),
        "from the start"
    );
    assert!(
        c.job_log("o/r", 7, 100).unwrap().is_empty(),
        "nothing new is no bytes, not an error"
    );
    assert_eq!(c.step_log("o/r", 7, 6).unwrap(), b"lines\n");
    assert_eq!(
        last().uri,
        "/repos/o/r/actions/jobs/7/logs?step=6",
        "a step"
    );
    // A rerun keeps each attempt's log; one is read by its number.
    assert_eq!(c.attempt_log("o/r", 7, 1, -1).unwrap(), b"lines\n");
    assert_eq!(
        last().uri,
        "/repos/o/r/actions/jobs/7/logs?attempt=1",
        "an attempt"
    );
    c.attempt_log("o/r", 7, 2, 6).unwrap();
    assert_eq!(
        last().uri,
        "/repos/o/r/actions/jobs/7/logs?attempt=2&step=6",
        "an attempt's step"
    );
}

#[test]
fn job_log_tells_no_log_from_a_failed_read() {
    for (status, body, no_log, says) in [
        (
            404,
            r#"{"message":"job has not been executed yet"}"#,
            true,
            "job has not been executed yet",
        ),
        (
            404,
            r#"{"message":"logs have expired"}"#,
            true,
            "logs have expired",
        ),
        (
            500,
            r#"{"message":"open logs for task 4357: dbfs open \"actions_log/\": file does not exist"}"#,
            true,
            "no log: Forgejo never stored one for it",
        ),
        (
            500,
            r#"{"message":"database is down"}"#,
            false,
            "database is down",
        ),
        (
            403,
            r#"{"message":"token lacks scope"}"#,
            false,
            "token lacks scope",
        ),
    ] {
        let base = serve(move |_| (status, body.to_string()));
        let err = client(&base, "").job_log("o/r", 7, 0).unwrap_err();
        let text = err.to_string();
        assert!(
            (err.kind() == Kind::NoLog) == no_log && text.contains(says) && !text.contains("dbfs"),
            "{status} {body}: {text}"
        );
    }
}

#[test]
fn merge_binds_the_checked_head_and_refuses_a_concurrent_push() {
    let merged = Arc::new(Mutex::new(false));
    let m = merged.clone();
    let base = serve(move |r| {
        let input: Value = serde_json::from_slice(&r.body).expect("invalid merge body");
        assert!(
            input.get("merge_when_checks_succeed").is_none(),
            "a scheduled merge ignores the head and waits for an event that may never come"
        );
        if input["head_commit_id"] != "new-head" {
            return (409, String::new());
        }
        *m.lock().unwrap() = true;
        (204, String::new())
    });
    let c = client(&base, "");
    assert!(
        c.merge("o/r", 1, "old-head", false).is_err() && !*merged.lock().unwrap(),
        "a new unchecked head was merged"
    );
    assert!(
        c.merge("o/r", 1, "new-head", false).is_ok() && *merged.lock().unwrap(),
        "verified head was not sent to the merge API"
    );
}

#[test]
fn merge_names_a_refusal_to_try_later() {
    let message = Arc::new(Mutex::new("Please try again later".to_string()));
    let m = message.clone();
    let base = serve(move |_| {
        (
            405,
            json!({ "message": *m.lock().unwrap() }).to_string() + "\n",
        )
    });
    let c = client(&base, "");
    let err = c.merge("o/r", 1, "head", false).unwrap_err();
    assert_eq!(err.kind(), Kind::TryLater, "got {err}");
    *message.lock().unwrap() = "Not all required status checks successful".to_string();
    let err = c.merge("o/r", 1, "head", false).unwrap_err();
    assert_ne!(
        err.kind(),
        Kind::TryLater,
        "a lasting refusal read as a passing one: {err}"
    );
}

#[test]
fn no_answer_is_unreachable() {
    let base = serve(|_| (502, String::new()));
    let err = client(&base, "").request("GET", "/x", None).unwrap_err();
    assert_eq!(err.kind(), Kind::Unreachable, "a 502 from the proxy: {err}");
    // A port nothing listens on.
    let closed = {
        let l = TcpListener::bind("127.0.0.1:0").unwrap();
        format!("http://{}", l.local_addr().unwrap())
    };
    let err = client(&closed, "").request("GET", "/x", None).unwrap_err();
    assert_eq!(err.kind(), Kind::Unreachable, "no connection: {err}");
}

#[test]
fn has_workflows_looks_in_every_folder_forgejo_runs() {
    for (name, dirs, want) in [
        ("none", vec![], false),
        (
            "forgejo",
            vec![(".forgejo/workflows", r#"[{"name":"ci.yml"}]"#)],
            true,
        ),
        (
            "gitea",
            vec![(".gitea/workflows", r#"[{"name":"ci.yaml"}]"#)],
            true,
        ),
        (
            "github",
            vec![(".github/workflows", r#"[{"name":"ci.yml"}]"#)],
            true,
        ),
        (
            "not a workflow",
            vec![(".forgejo/workflows", r#"[{"name":"README.md"}]"#)],
            false,
        ),
    ] {
        let base = serve(move |r| {
            assert_eq!(r.query("ref"), "abc", "read at {}", r.uri);
            let dir = r.path().trim_start_matches("/repos/o/r/contents/");
            match dirs.iter().find(|(d, _)| *d == dir) {
                Some((_, body)) => (200, body.to_string()),
                None => (404, String::new()),
            }
        });
        assert_eq!(
            client(&base, "").has_workflows("o/r", "abc").unwrap(),
            want,
            "{name}"
        );
    }
}

#[test]
fn run_finds_a_run_by_its_number() {
    let base = serve(|r| {
        assert_eq!(r.path(), "/repos/o/r/actions/runs");
        if r.query("run_number") == "257" {
            return (
                200,
                r#"{"workflow_runs":[{"status":"failure"}]}"#.to_string(),
            );
        }
        (200, r#"{"workflow_runs":[]}"#.to_string())
    });
    let c = client(&base, "");
    assert_eq!(c.run("o/r", 257).unwrap().status, "failure");
    assert_eq!(c.run("o/r", 258).unwrap().id, 0, "no such run");
}

/// A job's outputs, as Forgejo gives them on its job object (FORGEJO-75); a job without
/// them, a Forgejo from before them included, reads as none.
#[test]
fn jobs_carry_their_outputs() {
    let base = serve(|r| {
        match r.path() {
        "/repos/o/r/actions/runs/900/jobs" => (
            200,
            r#"[
                {"id":1,"name":"deliver","status":"success","task_id":11,"outputs":{"delivered":"published v1.2.3","note":"a\nb"}},
                {"id":2,"name":"check","status":"success","task_id":12,"outputs":{}},
                {"id":3,"name":"later","status":"waiting","task_id":0,"outputs":null},
                {"id":4,"name":"old forgejo","status":"success","task_id":14}]"#
                .to_string(),
        ),
        "/repos/o/r/actions/jobs/1" => (
            200,
            r#"{"id":1,"name":"deliver","status":"success","outputs":{"delivered":"applied"},"steps":[]}"#
                .to_string(),
        ),
        p => panic!("read {p}"),
    }
    });
    let c = client(&base, "");
    let jobs = c.jobs("o/r", 900).unwrap();
    assert_eq!(jobs.len(), 4);
    let want: std::collections::BTreeMap<String, String> = [
        ("delivered".to_string(), "published v1.2.3".to_string()),
        ("note".to_string(), "a\nb".to_string()),
    ]
    .into();
    assert_eq!(jobs[0].outputs.as_ref(), Some(&want));
    for j in &jobs[1..] {
        assert!(
            j.outputs.as_ref().is_none_or(|o| o.is_empty()),
            "job {} has outputs {:?}",
            j.id,
            j.outputs
        );
    }
    let job = c.job("o/r", 1).unwrap();
    assert_eq!(
        job.outputs
            .as_ref()
            .and_then(|o| o.get("delivered"))
            .map(String::as_str),
        Some("applied")
    );
}

#[test]
fn has_workflows_reports_a_failed_read() {
    let base = serve(|_| (500, String::new()));
    assert!(
        client(&base, "").has_workflows("o/r", "abc").is_err(),
        "a 500 read as no workflows"
    );
}

// What the crate keeps of Go itself.

#[test]
fn answers_decode_as_go_decodes_them() {
    // Keys in any case, the later winning; unknown keys skipped; null changing nothing but
    // a list or pointer, which it empties.
    let body = br#"{"NUMBER": 3, "number": 4, "Title": "t", "labels": null, "head": {"Ref": "b"}, "extra": [1], "draft": null}"#;
    let (pr, err) = gojson::decode::<Pr>(body, "forgejo.PR");
    assert_eq!(err, None);
    assert_eq!(
        (
            pr.number,
            pr.title.as_str(),
            pr.head.r#ref.as_str(),
            pr.labels.len()
        ),
        (4, "t", "b", 0)
    );
    let (ev, err) = gojson::decode::<TimelineEvent>(
        br#"{"label": {"id": 1}, "label": null}"#,
        "forgejo.TimelineEvent",
    );
    assert_eq!((ev.label, err), (None, None));
    // The first mismatch is the error, worded as Go words it, and decoding goes on.
    let (pr, err) = gojson::decode::<Pr>(
        br#"{"number": "x", "head": {"sha": 5}, "title": "kept"}"#,
        "forgejo.PR",
    );
    assert_eq!(pr.title, "kept");
    assert_eq!(
        err.as_deref(),
        Some("json: cannot unmarshal string into Go struct field PR.number of type int")
    );
    let (_, err) = gojson::decode::<Pr>(br#"{"head": {"sha": 5}}"#, "forgejo.PR");
    assert_eq!(
        err.as_deref(),
        Some("json: cannot unmarshal number into Go struct field .head.sha of type string")
    );
    let (_, err) = gojson::decode::<Vec<Pr>>(br#"{"a": 1}"#, "[]forgejo.PR");
    assert_eq!(
        err.as_deref(),
        Some("json: cannot unmarshal object into Go value of type []forgejo.PR")
    );
    let (_, err) = gojson::decode::<Pr>(br#"{"number": 1.5}"#, "forgejo.PR");
    assert_eq!(
        err.as_deref(),
        Some("json: cannot unmarshal number 1.5 into Go struct field PR.number of type int")
    );
    // Only the first value is read; an empty body is EOF.
    assert_eq!(
        gojson::decode::<Label>(br#"{"name": "q"} trailing"#, "forgejo.Label")
            .0
            .name,
        "q"
    );
    assert_eq!(
        gojson::decode::<Label>(b"", "forgejo.Label").1.as_deref(),
        Some("EOF")
    );
    assert_eq!(
        gojson::decode::<Label>(b"{\"name\":", "forgejo.Label")
            .1
            .as_deref(),
        Some("unexpected EOF")
    );
}

#[test]
fn bodies_are_written_as_go_writes_a_map() {
    let body = json!({ "title": "a <b> & c", "Do": "squash", "base": "main" });
    assert_eq!(
        String::from_utf8(gojson::encode(&body)).unwrap(),
        // Go's escapes, built here so the expectation reads plainly.
        r#"{"Do":"squash","base":"main","title":"a <b> & c"}"#
            .replace('<', &format!("{}u003c", char::from(92)))
            .replace('>', &format!("{}u003e", char::from(92)))
            .replace('&', &format!("{}u0026", char::from(92)))
    );
}

#[test]
fn times_read_as_go_reads_rfc_3339() {
    for (s, want) in [
        ("2026-12-03T10:00:00Z", 1_796_292_000),
        ("2026-12-03T02:00:00-08:00", 1_796_292_000),
        ("2026-12-03T2:00:00-08:00", 1_796_292_000),
        ("2026-12-03T10:00:00.999Z", 1_796_292_000),
        ("1969-12-31T23:59:59.5Z", -1),
        ("2026-02-29T10:00:00Z", 0),
        ("2026-12-03 10:00:00Z", 0),
        ("2026-12-03T10:00:00", 0),
        ("2026-12-03T24:00:00Z", 0),
        ("", 0),
    ] {
        assert_eq!(unix(s), want, "{s}");
    }
    assert_eq!(unix(" 2026-12-03T10:00:00Z\n"), 1_796_292_000, "trimmed");
}

#[test]
fn paths_escape_as_go_escapes_them() {
    assert_eq!(query_escape("a b/c?d&e=f~g"), "a+b%2Fc%3Fd%26e%3Df~g");
    assert_eq!(
        path_escape("a b/c?d&e=f:g@h;i,j"),
        "a%20b%2Fc%3Fd&e=f:g@h%3Bi%2Cj"
    );
    assert_eq!(query_escape("é"), "%C3%A9");
}

#[test]
fn the_token_is_the_last_password_line() {
    assert_eq!(
        token_from(b"protocol=https\nhost=h\nusername=u\npassword=p1\r\npassword=p2\n"),
        "p2"
    );
    assert_eq!(token_from(b"protocol=https\n"), "");
    let mut long = b"password=a\n".to_vec();
    long.extend(vec![b'x'; 70_000]);
    long.extend(b"\npassword=b\n");
    assert_eq!(
        token_from(&long),
        "a",
        "Go's scanner stops at a line longer than 64 KiB"
    );
}

#[test]
fn take_up_branches_are_deps_and_a_run_id() {
    assert!(is_take_up_branch("deps/123"));
    assert!(!is_take_up_branch("deps/"));
    assert!(!is_take_up_branch("deps/12a"));
    assert!(!is_take_up_branch("x/deps/1"));
}

/// A dependency as Forgejo lists one: an open pull request of repo unless said otherwise.
fn dep(repo: &str, n: i64, state: &str, pull: bool) -> serde_json::Value {
    let mut d = serde_json::json!({
        "number": n, "state": state, "title": format!("{repo} {n}"),
        "html_url": format!("https://forgejo.romaine.life/{repo}/pulls/{n}"),
        "repository": {"full_name": repo},
    });
    if pull {
        d["pull_request"] = serde_json::json!({"merged": false});
    }
    d
}

/// A scripted Forgejo of links: each "repo#n" with what it depends on and what depends on it,
/// and the repositories carrying anvil-sets. Pages past the first are empty.
fn links_server(
    deps: Vec<(&'static str, Vec<serde_json::Value>)>,
    blocks: Vec<(&'static str, Vec<serde_json::Value>)>,
    sets: Vec<&'static str>,
) -> (String, Arc<Mutex<Vec<String>>>) {
    world_server(deps, blocks, sets, vec![])
}

/// A repository carrying anvil-cargo, as the repository search finds it, with its default
/// branch's Cargo.toml and Cargo.lock ("" for none).
struct CargoRepo {
    repo: &'static str,
    manifest: &'static str,
    lock: &'static str,
}

/// [`links_server`] with the repositories carrying anvil-cargo, which the repository search
/// finds by topic, a page of two at a time, and whose files it serves at their default branch.
fn world_server(
    deps: Vec<(&'static str, Vec<serde_json::Value>)>,
    blocks: Vec<(&'static str, Vec<serde_json::Value>)>,
    sets: Vec<&'static str>,
    cargo: Vec<CargoRepo>,
) -> (String, Arc<Mutex<Vec<String>>>) {
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));
    let s = seen.clone();
    let base = serve(move |r| {
        s.lock().unwrap().push(format!("{} {}", r.method, r.uri));
        if r.path() == "/repos/search" {
            assert_eq!(
                (r.query("q").as_str(), r.query("topic").as_str()),
                ("anvil-cargo", "true")
            );
            let page: usize = r.query("page").parse().unwrap();
            let data: Vec<serde_json::Value> = cargo
                .iter()
                .skip((page - 1) * 2)
                .take(2)
                .map(|c| {
                    serde_json::json!({"full_name": c.repo, "default_branch": "main",
                        "archived": false, "topics": ["anvil-cargo"]})
                })
                .collect();
            return (
                200,
                serde_json::json!({"ok": true, "data": data}).to_string(),
            );
        }
        let path = r.path().strip_prefix("/repos/").unwrap_or("");
        for c in &cargo {
            if let Some(file) = path
                .strip_prefix(c.repo)
                .and_then(|p| p.strip_prefix("/raw/"))
            {
                assert_eq!(r.query("ref"), "main");
                let body = if file == "Cargo.toml" {
                    c.manifest
                } else {
                    c.lock
                };
                if (file != "Cargo.toml" && file != "Cargo.lock") || body.is_empty() {
                    return (404, String::new());
                }
                return (200, body.to_string());
            }
        }
        if let Some(repo) = path.strip_suffix("/topics") {
            let topics: Vec<&str> = if sets.contains(&repo) {
                vec!["anvil-sets"]
            } else {
                vec![]
            };
            return (200, serde_json::json!({ "topics": topics }).to_string());
        }
        let parts: Vec<&str> = path.split('/').collect();
        if parts.len() == 4 && parts[2] == "pulls" {
            let repo = format!("{}/{}", parts[0], parts[1]);
            return (200, serde_json::json!({"number": parts[3].parse::<i64>().unwrap(), "title": repo, "state": "open", "head": {"sha": format!("{repo}-head")}}).to_string());
        }
        if parts.len() == 5 && parts[2] == "issues" {
            if r.query("page") != "1" {
                return (200, "[]".into());
            }
            let id = format!("{}/{}#{}", parts[0], parts[1], parts[3]);
            let table = if parts[4] == "dependencies" {
                &deps
            } else {
                &blocks
            };
            let found = table
                .iter()
                .find(|(k, _)| *k == id)
                .map(|(_, v)| v.clone())
                .unwrap_or_default();
            return (200, serde_json::Value::Array(found).to_string());
        }
        (404, String::new())
    });
    (base, seen)
}

// A set is the closure of the links both ways, across the repositories carrying anvil-sets:
// an app depending on a library, and a tool depending on the same library, are one set from
// any member; an issue, a closed pull request, one of the same repository and one of a
// repository without anvil-sets join nothing, the last coming back as an outside link. Its
// root is the member depending on no other, as anvil's is.
#[test]
fn a_set_is_the_closure_of_dependency_links_both_ways() {
    let (base, _) = links_server(
        vec![
            (
                "o/app#5",
                vec![
                    dep("o/lib", 2, "open", true),
                    dep("o/lib", 9, "open", false), // an issue
                    dep("o/old", 3, "closed", true),
                    dep("o/app", 4, "open", true),   // a stack
                    dep("o/plain", 8, "open", true), // no anvil-sets
                ],
            ),
            ("o/tool#7", vec![dep("o/lib", 2, "open", true)]),
        ],
        vec![(
            "o/lib#2",
            vec![
                dep("o/app", 5, "open", true),
                dep("o/tool", 7, "open", true),
            ],
        )],
        vec!["o/app", "o/lib", "o/tool"],
    );
    let c = client(&base, "t");
    for (repo, n) in [("o/app", 5), ("o/lib", 2), ("o/tool", 7)] {
        let pr = c.pr(repo, n).unwrap();
        let (set, outside) = c.set(repo, &pr).unwrap();
        let set = set.unwrap();
        assert_eq!(
            set.ids(),
            vec!["o/app#5", "o/lib#2", "o/tool#7"],
            "from {repo}"
        );
        assert_eq!(set.root().id(), "o/lib#2");
        assert_eq!(set.member("o/app#5").unwrap().upstream, vec!["o/lib#2"]);
        assert_eq!(set.member("o/tool#7").unwrap().upstream, vec!["o/lib#2"]);
        assert_eq!(set.member("o/tool#7").unwrap().pr.head.sha, "o/tool-head");
        assert_eq!(
            outside,
            vec![OutsideLink {
                from: "o/app#5".into(),
                to: "o/plain#8".into(),
                from_outside: false,
                edge: String::new(),
            }]
        );
        assert!(
            outside[0]
                .held()
                .starts_with("depends on o/plain#8, whose repository lacks anvil-sets")
        );
    }
}

/// A world's root manifest and lock: the root takes w/lib from our Forgejo by tag, w/app
/// from its GitHub copy, and a crate from crates.io.
const ROOT_MANIFEST: &str =
    "[package]\nname = \"root\"\n\n[package.metadata.anvil]\nworld = true\n";
const ROOT_LOCK: &str = r#"version = 4

[[package]]
name = "lib"
version = "0.1.3"
source = "git+https://forgejo.romaine.life/W/Lib.git?tag=v0.1.3#0123456789abcdef"

[[package]]
name = "app"
version = "0.1.0"
source = "git+ssh://git@github.com/w/app/#fedcba9876543210"

[[package]]
name = "serde"
version = "1.0.0"
source = "registry+https://github.com/rust-lang/crates.io-index"

[[package]]
name = "root"
version = "0.1.0"
"#;

/// The proof world: w/root's lock takes w/lib and w/app; o/cargo carries anvil-cargo but
/// declares no world, o/false declares world = false, o/nolock declares one with no lock.
fn proof_world() -> Vec<CargoRepo> {
    vec![
        CargoRepo {
            repo: "o/cargo",
            manifest: "[package]\nname = \"cargo\"\n",
            lock: "version = 4\n",
        },
        CargoRepo {
            repo: "o/false",
            manifest: "[package.metadata.anvil]\nworld = false\n",
            lock: ROOT_LOCK,
        },
        CargoRepo {
            repo: "o/nolock",
            manifest: ROOT_MANIFEST,
            lock: "",
        },
        CargoRepo {
            repo: "w/root",
            manifest: ROOT_MANIFEST,
            lock: ROOT_LOCK,
        },
    ]
}

// The worlds are the repositories carrying anvil-cargo whose manifest declares one, each with
// the repositories its lock takes crates from by git, on our Forgejo or its GitHub copy, read
// over every page of the search; a manifest declaring none, or a root keeping no lock, makes
// no world.
#[test]
fn worlds_are_read_as_anvil_reads_them() {
    let (base, _) = world_server(vec![], vec![], vec![], proof_world());
    let c = client(&base, "t");
    let w = c.worlds().unwrap();
    assert_eq!(
        w,
        Worlds::new([(
            "w/root".to_string(),
            ["w/lib".to_string(), "w/app".to_string()]
        )])
    );
    assert_eq!(w.root_of("w/root"), Some("w/root"));
    assert_eq!(w.root_of("W/LIB"), Some("w/root"));
    assert_eq!(w.root_of("w/app"), Some("w/root"));
    assert_eq!(w.root_of("o/cargo"), None);
    assert_eq!(w.root_of("rust-lang/crates.io-index"), None);
}

// A link between two repositories carrying anvil-sets, one in a world and one outside it,
// joins no set (MQ-30, kb world-sets-whole-no-edge): read from the world's side, the member
// outside depends on it across the root's edge and lands after it; read from outside, it is
// held until the world's pull request lands. A link inside the world still makes the set.
#[test]
fn a_link_across_a_world_edge_joins_no_set() {
    let (base, _) = world_server(
        vec![
            ("w/app#5", vec![dep("w/lib", 2, "open", true)]),
            ("o/tool#7", vec![dep("w/lib", 2, "open", true)]),
        ],
        vec![(
            "w/lib#2",
            vec![
                dep("w/app", 5, "open", true),
                dep("o/tool", 7, "open", true),
            ],
        )],
        vec!["w/app", "w/lib", "o/tool"],
        proof_world(),
    );
    let c = client(&base, "t");
    let across = OutsideLink {
        from: "o/tool#7".into(),
        to: "w/lib#2".into(),
        from_outside: true,
        edge: "w/root".into(),
    };
    for (repo, n) in [("w/app", 5), ("w/lib", 2)] {
        let pr = c.pr(repo, n).unwrap();
        let (set, outside) = c.set(repo, &pr).unwrap();
        let set = set.unwrap();
        assert_eq!(set.ids(), vec!["w/app#5", "w/lib#2"], "from {repo}");
        assert_eq!(set.root().id(), "w/lib#2");
        assert_eq!(outside, vec![across.clone()], "from {repo}");
    }
    assert_eq!(
        across.why(),
        "o/tool#7, across w/root's world edge, depends on w/lib#2: no companion, so w/lib#2 lands without it"
    );

    let pr = c.pr("o/tool", 7).unwrap();
    let (set, outside) = c.set("o/tool", &pr).unwrap();
    assert_eq!(set, None);
    let held = OutsideLink {
        from: "o/tool#7".into(),
        to: "w/lib#2".into(),
        from_outside: false,
        edge: "w/root".into(),
    };
    assert_eq!(outside, vec![held.clone()]);
    assert_eq!(
        held.why(),
        "o/tool#7 depends on w/lib#2 across w/root's world edge: no companion, so Forgejo holds it until w/lib#2 lands or closes"
    );
}

// Links that reach no other repository carrying anvil-sets never read the worlds: the
// repository search runs only once a set could cross an edge.
#[test]
fn the_worlds_are_read_only_for_a_link_between_repositories_in_sets() {
    let (base, seen) = world_server(
        vec![("o/app#5", vec![dep("o/plain", 8, "open", true)])],
        vec![],
        vec!["o/app"],
        proof_world(),
    );
    let c = client(&base, "t");
    let pr = c.pr("o/app", 5).unwrap();
    let (set, outside) = c.set("o/app", &pr).unwrap();
    assert_eq!(set, None);
    assert_eq!(outside[0].edge, "");
    assert!(
        outside[0]
            .why()
            .starts_with("o/app#5 depends on o/plain#8, whose repository lacks anvil-sets")
    );
    assert!(
        !seen
            .lock()
            .unwrap()
            .iter()
            .any(|r| r.contains("/repos/search"))
    );
}

#[test]
fn a_pull_request_with_no_links_is_in_no_set() {
    let (base, _) = links_server(vec![], vec![], vec!["o/app"]);
    let c = client(&base, "t");
    let pr = c.pr("o/app", 1).unwrap();
    assert_eq!(c.set("o/app", &pr).unwrap(), (None, vec![]));
}

#[test]
fn a_set_holding_two_pull_requests_of_one_repository_is_refused() {
    let (base, _) = links_server(
        vec![(
            "o/app#5",
            vec![dep("o/lib", 2, "open", true), dep("o/lib", 3, "open", true)],
        )],
        vec![],
        vec!["o/app", "o/lib"],
    );
    let c = client(&base, "t");
    let pr = c.pr("o/app", 5).unwrap();
    let err = c.set("o/app", &pr).unwrap_err();
    assert_eq!(
        err.to_string(),
        "o/lib#3 and o/lib#2 are both in o/app#5's set: a set holds one pull request per repository"
    );
}

// Dependencies turned off answer 404: no links, not a failure.
#[test]
fn a_repository_without_dependencies_has_none() {
    let base = serve(|_| (404, String::new()));
    let c = client(&base, "t");
    assert!(c.dependencies("o/app", 1).unwrap().is_empty());
    assert!(c.blocks("o/app", 1).unwrap().is_empty());
}

// The link is written on the pull request that depends, naming the one it depends on by its
// repository's owner and name and its number, as Forgejo's IssueMeta.
#[test]
fn a_dependency_is_added_and_removed_on_the_pull_request_that_depends() {
    let seen = Arc::new(Mutex::new(Vec::<String>::new()));
    let s = seen.clone();
    let base = serve(move |r| {
        s.lock().unwrap().push(format!(
            "{} {} {}",
            r.method,
            r.uri,
            String::from_utf8_lossy(&r.body)
        ));
        (201, "{}".into())
    });
    let c = client(&base, "t");
    c.add_dependency("o/app", 5, "ordos/lib", 2).unwrap();
    c.remove_dependency("o/app", 5, "ordos/lib", 2).unwrap();
    assert_eq!(
        *seen.lock().unwrap(),
        vec![
            r#"POST /repos/o/app/issues/5/dependencies {"index":2,"owner":"ordos","repo":"lib"}"#
                .to_string(),
            r#"DELETE /repos/o/app/issues/5/dependencies {"index":2,"owner":"ordos","repo":"lib"}"#
                .to_string(),
        ]
    );
    assert!(c.add_dependency("o/app", 5, "lib", 2).is_err());
}

// The set read against the live Forgejo, every repository counted as carrying anvil-sets: the
// pull request FORGEJO_SET_LIVE names ("owner/name#n"), printed with its set. Run by hand
// (MQ-27's proof on a pair of throwaway pull requests): FORGEJO_SET_LIVE=o/r#n cargo test
// live_set -- --ignored --nocapture.
#[test]
#[ignore]
fn live_set() {
    let Ok(at) = std::env::var("FORGEJO_SET_LIVE") else {
        return;
    };
    let (repo, n) = at.split_once('#').unwrap();
    let c = Client::new().unwrap();
    let pr = c.pr(repo, n.parse().unwrap()).unwrap();
    let (set, outside) = c.set_in(repo, &pr, &mut |_| true).unwrap();
    let set = set.expect("a set");
    println!("set of {at}: {:?}, root {}", set.ids(), set.root().id());
    for m in &set.members {
        println!(
            "  {} head {} upstream {:?}",
            m.id(),
            m.pr.head.sha,
            m.upstream
        );
    }
    println!("outside: {outside:?}");
    println!(
        "topic-read set: {:?}",
        c.set(repo, &pr).unwrap().0.map(|s| s.ids())
    );
}

// The worlds read from the live Forgejo, with how long the read took: each root and its
// members. Run by hand (MQ-31's proof): cargo test live_worlds -- --ignored --nocapture.
#[test]
#[ignore]
fn live_worlds() {
    let c = Client::new().unwrap();
    let at = std::time::Instant::now();
    let w = c.worlds().unwrap();
    println!("worlds read in {:?}: {w:?}", at.elapsed());
}

// anvil's names, renamed from merge-queue's (MQ-41).
#[test]
fn anvils_names() {
    assert_eq!(
        (QUEUE_LABEL, QUEUE_CONTEXT, QUEUE_USER),
        ("anvil", "anvil", "anvil")
    );
}

// While anvil still writes merge-queue's names (the rename's rollout), both are read.
#[test]
fn merge_queues_names_are_read_while_anvil_switches() {
    assert!(is_queue_label("anvil") && is_queue_label("queue") && !is_queue_label("anvil-sets"));
    assert!(
        is_queue_context("merge-queue", QUEUE_CONTEXT) && is_queue_context("anvil", QUEUE_CONTEXT)
    );
    assert!(is_queue_context("merge-queue / group", "anvil / group"));
    assert!(is_queue_context(
        "merge-queue / delivery",
        "anvil / delivery"
    ));
    assert!(
        !is_queue_context("merge-queue / group", QUEUE_CONTEXT)
            && !is_queue_context("anvil", "anvil / group")
    );
    assert!(is_queue_user("merge-queue") && is_queue_user("anvil") && !is_queue_user("nelson"));
    assert_eq!(queue_said("anvil writes no bump"), Some("writes no bump"));
    assert_eq!(
        queue_said("merge-queue writes no bump"),
        Some("writes no bump")
    );
    assert_eq!(queue_said("anvilled"), None);
}
