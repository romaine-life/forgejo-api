//! Go's `url.QueryEscape` and `url.PathEscape`, which the Go package builds its paths with.

/// Go's `url.QueryEscape`: a space is `+`, and every byte but letters, digits and `-_.~` is
/// `%XX`.
pub fn query_escape(s: &str) -> String {
    escape(s, |c| matches!(c, b'-' | b'_' | b'.' | b'~'), true)
}

/// Go's `url.PathEscape`: one path segment, keeping `$&+:=@` as well as letters, digits
/// and `-_.~`.
pub fn path_escape(s: &str) -> String {
    escape(
        s,
        |c| {
            matches!(
                c,
                b'-' | b'_' | b'.' | b'~' | b'$' | b'&' | b'+' | b':' | b'=' | b'@'
            )
        },
        false,
    )
}

fn escape(s: &str, keep: impl Fn(u8) -> bool, space_plus: bool) -> String {
    const HEX: &[u8; 16] = b"0123456789ABCDEF";
    let mut out = String::with_capacity(s.len());
    for &c in s.as_bytes() {
        if c.is_ascii_alphanumeric() || keep(c) {
            out.push(char::from(c));
        } else if c == b' ' && space_plus {
            out.push('+');
        } else {
            out.push('%');
            out.push(char::from(HEX[usize::from(c >> 4)]));
            out.push(char::from(HEX[usize::from(c & 15)]));
        }
    }
    out
}

/// Go's `shouldEscape(c, encodePath)`.
fn path_should_escape(c: u8) -> bool {
    !(c.is_ascii_alphanumeric()
        || matches!(
            c,
            b'-' | b'_'
                | b'.'
                | b'~'
                | b'$'
                | b'&'
                | b'+'
                | b','
                | b'/'
                | b':'
                | b';'
                | b'='
                | b'@'
        ))
}

/// Go's `shouldEscape(c, encodeFragment)`.
fn fragment_should_escape(c: u8) -> bool {
    path_should_escape(c) && !matches!(c, b'?' | b'!' | b'(' | b')' | b'*')
}

/// Go's `validEncoded`: a path or fragment Go keeps as it was written.
fn valid_encoded(s: &[u8], should_escape: fn(u8) -> bool) -> bool {
    s.iter().all(|&c| {
        matches!(
            c,
            b'!' | b'$'
                | b'&'
                | b'\''
                | b'('
                | b')'
                | b'*'
                | b'+'
                | b','
                | b';'
                | b'='
                | b':'
                | b'@'
                | b'['
                | b']'
                | b'%'
        ) || !should_escape(c)
    })
}

/// Go's EscapedPath and EscapedFragment: as written when that is a valid encoding, else
/// unescaped and escaped again.
fn go_escaped(raw: &str, should_escape: fn(u8) -> bool) -> Result<String, String> {
    let decoded = unescape_path(raw.as_bytes())?;
    if valid_encoded(raw.as_bytes(), should_escape) {
        return Ok(raw.to_string());
    }
    Ok(decoded
        .iter()
        .map(|&c| {
            if should_escape(c) {
                format!("%{c:02X}")
            } else {
                char::from(c).to_string()
            }
        })
        .collect())
}

/// Go's `unescape(s, encodePath)`, or the bad escape as Go's `EscapeError` quotes it.
fn unescape_path(s: &[u8]) -> Result<Vec<u8>, String> {
    let mut out = Vec::with_capacity(s.len());
    let mut i = 0;
    while i < s.len() {
        if s[i] == b'%' {
            let hex = |c: Option<&u8>| c.and_then(|c| char::from(*c).to_digit(16));
            match (hex(s.get(i + 1)), hex(s.get(i + 2))) {
                (Some(a), Some(b)) => {
                    out.push((a * 16 + b) as u8);
                    i += 3;
                }
                _ => {
                    let bad = &s[i..(i + 3).min(s.len())];
                    return Err(format!(
                        "invalid URL escape {}",
                        go_quote(&String::from_utf8_lossy(bad))
                    ));
                }
            }
        } else {
            out.push(s[i]);
            i += 1;
        }
    }
    Ok(out)
}

/// Go's `strconv.Quote` for the text its URL errors carry.
fn go_quote(s: &str) -> String {
    let mut out = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => out.push_str(r#"\""#),
            '\\' => out.push_str(r"\\"),
            '\n' => out.push_str(r"\n"),
            '\r' => out.push_str(r"\r"),
            '\t' => out.push_str(r"\t"),
            c if (c as u32) < 0x20 || c as u32 == 0x7f => {
                out.push_str(&format!(r"\x{:02x}", c as u32))
            }
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

/// A URL as Go's `http.NewRequest` leaves it: `url.Parse` then the URL it sends, its path
/// kept as written when Go counts that a valid encoding, else unescaped and escaped again;
/// its query and anything before the path as written; a fragment kept for the error text,
/// as Go's URL keeps it, and never sent. A URL Go can't parse is Go's error.
pub fn go_url(raw: &str) -> Result<String, String> {
    let fail = |why: String| format!("parse {}: {why}", go_quote(raw));
    if raw.bytes().any(|c| c < 0x20 || c == 0x7f) {
        return Err(fail(
            "net/url: invalid control character in URL".to_string(),
        ));
    }
    let (raw_url, fragment) = match raw.split_once('#') {
        Some((u, f)) => (u, Some(f)),
        None => (raw, None),
    };
    let (before_query, query) = match raw_url.split_once('?') {
        Some((a, q)) => (a, Some(q)),
        None => (raw_url, None),
    };
    // The path starts at the first slash after "scheme://host".
    let after_scheme = before_query.find("://").map_or(0, |i| i + 3);
    let path_start = before_query[after_scheme..]
        .find('/')
        .map_or(before_query.len(), |i| after_scheme + i);
    let (prefix, path) = before_query.split_at(path_start);
    let mut sent = String::from(prefix);
    sent.push_str(&go_escaped(path, path_should_escape).map_err(fail)?);
    if let Some(q) = query {
        sent.push('?');
        sent.push_str(q);
    }
    if let Some(f) = fragment {
        sent.push('#');
        sent.push_str(&go_escaped(f, fragment_should_escape).map_err(fail)?);
    }
    Ok(sent)
}
