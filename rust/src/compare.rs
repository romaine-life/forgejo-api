//! The crate's JSON side by side with the Go package's (ATT-96). The Go's `TestCompareJSON`
//! writes generated answers for each record (and lists of them) with what Go's decoder
//! filled and said, and request bodies with what `json.Marshal` wrote, into `CMP_DIR`; this
//! test decodes and writes the same through the crate, prints how many it compared and
//! every difference. With no `CMP_DIR` it returns at once, so `cargo test` passes over it.
//! The README says how to run it.

use serde_json::Value;

use crate::*;

#[derive(serde::Deserialize)]
struct Decoded {
    r#type: String,
    body: String,
    err: String,
    out: String,
}

#[derive(serde::Deserialize)]
struct Encoded {
    r#in: String,
    out: String,
}

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len())
        .step_by(2)
        .map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap())
        .collect()
}

/// What a record holds, read alike from both sides: an empty list as none (a `Vec` can't
/// tell Go's nil from an empty one), and of Go's fields only those the record has.
fn canonical(go: &Value, rust: &Value) -> (Value, Value) {
    match (go, rust) {
        (Value::Array(g), _) if g.is_empty() => canonical(&Value::Null, rust),
        (_, Value::Array(r)) if r.is_empty() => canonical(go, &Value::Null),
        (Value::Object(g), Value::Object(r)) => {
            let (mut go_out, mut rust_out) = (serde_json::Map::new(), serde_json::Map::new());
            for (k, rv) in r {
                let gv = g
                    .get(k)
                    .cloned()
                    .unwrap_or(Value::String("<missing in Go>".into()));
                let (gc, rc) = canonical(&gv, rv);
                go_out.insert(k.clone(), gc);
                rust_out.insert(k.clone(), rc);
            }
            (Value::Object(go_out), Value::Object(rust_out))
        }
        (Value::Array(g), Value::Array(r)) if g.len() == r.len() => {
            let (gs, rs) = g.iter().zip(r).map(|(g, r)| canonical(g, r)).unzip();
            (Value::Array(gs), Value::Array(rs))
        }
        _ => (go.clone(), rust.clone()),
    }
}

/// Decodes `body` as `T` and writes what was filled, with the error.
fn decode_as<T: Decode + Default + Send + serde::Serialize>(body: &[u8]) -> (String, String) {
    let (t, err) = crate::gojson::decode::<T>(body, &T::go_type());
    let out = String::from_utf8(::gojson::marshal(&t).unwrap()).unwrap();
    (out, err.unwrap_or_default())
}

macro_rules! by_name {
    ($name:expr, $body:expr, $( $go:literal => $t:ty ),* $(,)?) => {
        match $name {
            $( $go => decode_as::<$t>($body), )*
            $( concat!("[]", $go) => decode_as::<Vec<$t>>($body), )*
            other => panic!("no record for {other}"),
        }
    };
}

#[test]
fn compare_json_with_go() {
    let Some(dir) = std::env::var("CMP_DIR").ok().filter(|d| !d.is_empty()) else {
        return;
    };
    let dir = std::path::Path::new(&dir);
    let read = |name: &str| {
        std::fs::read_to_string(dir.join(name)).expect("run the Go's TestCompareJSON first")
    };
    let decodes: Vec<Decoded> = serde_json::from_str(&read("decode.json")).unwrap();
    let encodes: Vec<Encoded> = serde_json::from_str(&read("encode.json")).unwrap();
    let mut differ = 0;
    for (i, d) in decodes.iter().enumerate() {
        let body = unhex(&d.body);
        let (out, err) = by_name!(d.r#type.as_str(), &body,
            "forgejo.Comment" => Comment, "forgejo.Commit" => Commit,
            "forgejo.CommitInfo" => CommitInfo, "forgejo.Issue" => Issue, "forgejo.Job" => Job,
            "forgejo.Label" => Label, "forgejo.PR" => Pr, "forgejo.Release" => Release,
            "forgejo.Repo" => Repo, "forgejo.Review" => Review, "forgejo.Run" => Run,
            "forgejo.Runner" => Runner, "forgejo.RunnerJob" => RunnerJob,
            "forgejo.Status" => Status, "forgejo.Step" => Step, "forgejo.Tag" => Tag,
            "forgejo.TimelineEvent" => TimelineEvent, "forgejo.WorkflowRun" => WorkflowRun,
        );
        let go: Value = serde_json::from_str(&d.out).unwrap();
        let rust: Value = serde_json::from_str(&out).unwrap();
        let (go, rust) = canonical(&go, &rust);
        if go != rust || err != d.err {
            differ += 1;
            println!(
                "DIFFERENT decode {i} {} of {}\n  go:   {} {go}\n  rust: {} {rust}",
                d.r#type,
                String::from_utf8_lossy(&body),
                d.err,
                err
            );
        }
    }
    for (i, e) in encodes.iter().enumerate() {
        let v: Value = serde_json::from_str(&e.r#in).unwrap();
        let out = String::from_utf8(crate::gojson::encode(&v)).unwrap();
        if out != e.out {
            differ += 1;
            println!("DIFFERENT encode {i}\n  go:   {}\n  rust: {out}", e.out);
        }
    }
    println!(
        "compared {} decodes and {} bodies with the Go's: {differ} different",
        decodes.len(),
        encodes.len()
    );
    assert_eq!(differ, 0, "results differ from the Go's");
}
