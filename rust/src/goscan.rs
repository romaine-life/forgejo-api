//! JSON text read as Go's `encoding/json` Decoder reads it: its scanner's grammar and error
//! wording, a number kept as its literal, a string unquoted as Go unquotes it (each invalid
//! UTF-8 byte and each lone surrogate a U+FFFD), and an object's keys kept in order with
//! repeats, as Go's decoder applies them one by one.

/// A JSON value as Go's decoder sees it.
#[derive(Clone, Debug, PartialEq)]
pub enum Json {
    Null,
    Bool(bool),
    /// A number's literal text, as Go keeps it until it knows the field's type.
    Number(String),
    String(String),
    Array(Vec<Json>),
    /// Keys in order, repeats kept.
    Object(Vec<(String, Json)>),
}

impl Json {
    /// The kind of value, as Go's type errors name it.
    pub fn kind(&self) -> &'static str {
        match self {
            Json::Null => "null",
            Json::Bool(_) => "bool",
            Json::Number(_) => "number",
            Json::String(_) => "string",
            Json::Array(_) => "array",
            Json::Object(_) => "object",
        }
    }

    pub fn is_null(&self) -> bool {
        matches!(self, Json::Null)
    }
}

/// How reading a body's first value ended without one.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ScanError {
    /// Nothing but white space: Go's `io.EOF`.
    Eof,
    /// The text stopped part-way through a value: `io.ErrUnexpectedEOF`.
    UnexpectedEof,
    /// A byte the grammar doesn't allow, worded as Go's `SyntaxError`.
    Syntax(String),
}

impl std::fmt::Display for ScanError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ScanError::Eof => f.write_str("EOF"),
            ScanError::UnexpectedEof => f.write_str("unexpected EOF"),
            ScanError::Syntax(msg) => f.write_str(msg),
        }
    }
}

fn is_space(c: u8) -> bool {
    matches!(c, b' ' | b'\t' | b'\r' | b'\n')
}

/// Go's quoteChar: a byte as its scanner errors quote it.
fn quote_char(c: u8) -> String {
    match c {
        b'\'' => r"'\''".to_string(),
        b'"' => "'\"'".to_string(),
        _ => format!("'{}'", go_quote_rune(char::from(c))),
    }
}

/// The inside of Go's `strconv.Quote` for one rune.
fn go_quote_rune(r: char) -> String {
    match r {
        '\u{7}' => r"\a".to_string(),
        '\u{8}' => r"\b".to_string(),
        '\u{c}' => r"\f".to_string(),
        '\n' => r"\n".to_string(),
        '\r' => r"\r".to_string(),
        '\t' => r"\t".to_string(),
        '\u{b}' => r"\v".to_string(),
        '\\' => r"\\".to_string(),
        '"' => "\\\"".to_string(),
        c if (c as u32) < 0x20 || c as u32 == 0x7f => format!("\\x{:02x}", c as u32),
        // Go's IsPrint over Latin-1: the C1 controls, no-break space and soft hyphen aren't.
        c if (0x80..=0xa0).contains(&(c as u32)) || c as u32 == 0xad => {
            format!("\\{}{:04x}", 'u', c as u32)
        }
        c => c.to_string(),
    }
}

struct Scanner<'a> {
    b: &'a [u8],
    i: usize,
    depth: usize,
}

type Scan<T> = Result<T, ScanError>;

impl Scanner<'_> {
    fn err<T>(&self, c: u8, context: &str) -> Scan<T> {
        Err(ScanError::Syntax(format!(
            "invalid character {} {context}",
            quote_char(c)
        )))
    }

    /// The next byte, or the end of the text part-way through a value.
    fn next(&mut self) -> Scan<u8> {
        let c = *self.b.get(self.i).ok_or(ScanError::UnexpectedEof)?;
        self.i += 1;
        Ok(c)
    }

    fn peek(&self) -> Option<u8> {
        self.b.get(self.i).copied()
    }

    fn skip_space(&mut self) {
        while self.peek().is_some_and(is_space) {
            self.i += 1;
        }
    }

    fn value(&mut self) -> Scan<Json> {
        self.skip_space();
        let c = self.next()?;
        match c {
            b'{' => self.object(),
            b'[' => self.array(),
            b'"' => Ok(Json::String(self.string()?)),
            b'-' | b'0'..=b'9' => self.number(c),
            b't' => self.literal(c, b"true", "true").map(|_| Json::Bool(true)),
            b'f' => self
                .literal(c, b"false", "false")
                .map(|_| Json::Bool(false)),
            b'n' => self.literal(c, b"null", "null").map(|_| Json::Null),
            _ => self.err(c, "looking for beginning of value"),
        }
    }

    fn literal(&mut self, _first: u8, word: &[u8], name: &str) -> Scan<()> {
        for &want in &word[1..] {
            let c = self.next()?;
            if c != want {
                return self.err(
                    c,
                    &format!("in literal {name} (expecting {})", quote_char(want)),
                );
            }
        }
        Ok(())
    }

    fn push(&mut self, c: u8) -> Scan<()> {
        self.depth += 1;
        if self.depth > 10_000 {
            return self.err(c, "exceeded max depth");
        }
        Ok(())
    }

    fn object(&mut self) -> Scan<Json> {
        self.push(b'{')?;
        let mut fields = Vec::new();
        self.skip_space();
        if self.peek() == Some(b'}') {
            self.i += 1;
            self.depth -= 1;
            return Ok(Json::Object(fields));
        }
        loop {
            self.skip_space();
            let c = self.next()?;
            if c != b'"' {
                return self.err(c, "looking for beginning of object key string");
            }
            let key = self.string()?;
            self.skip_space();
            let c = self.next()?;
            if c != b':' {
                return self.err(c, "after object key");
            }
            let v = self.value()?;
            fields.push((key, v));
            self.skip_space();
            match self.next()? {
                b',' => continue,
                b'}' => break,
                c => return self.err(c, "after object key:value pair"),
            }
        }
        self.depth -= 1;
        Ok(Json::Object(fields))
    }

    fn array(&mut self) -> Scan<Json> {
        self.push(b'[')?;
        let mut items = Vec::new();
        self.skip_space();
        if self.peek() == Some(b']') {
            self.i += 1;
            self.depth -= 1;
            return Ok(Json::Array(items));
        }
        loop {
            items.push(self.value()?);
            self.skip_space();
            match self.next()? {
                b',' => continue,
                b']' => break,
                c => return self.err(c, "after array element"),
            }
        }
        self.depth -= 1;
        Ok(Json::Array(items))
    }

    /// A string after its opening quote: checked as Go's scanner checks it, then unquoted as
    /// Go's decoder unquotes it.
    fn string(&mut self) -> Scan<String> {
        let start = self.i;
        loop {
            let c = self.next()?;
            match c {
                b'"' => break,
                b'\\' => {
                    let e = self.next()?;
                    match e {
                        b'b' | b'f' | b'n' | b'r' | b't' | b'\\' | b'/' | b'"' => {}
                        b'u' => {
                            for _ in 0..4 {
                                let h = self.next()?;
                                if !h.is_ascii_hexdigit() {
                                    return self.err(
                                        h,
                                        &format!("in {}{} hexadecimal character escape", '\\', 'u'),
                                    );
                                }
                            }
                        }
                        _ => return self.err(e, "in string escape code"),
                    }
                }
                c if c < 0x20 => return self.err(c, "in string literal"),
                _ => {}
            }
        }
        Ok(unquote(&self.b[start..self.i - 1]))
    }

    fn number(&mut self, first: u8) -> Scan<Json> {
        let start = self.i - 1;
        let digit = |s: &Self| s.peek().is_some_and(|c| c.is_ascii_digit());
        let mut c = first;
        if c == b'-' {
            c = self.next()?;
            if !c.is_ascii_digit() {
                return self.err(c, "in numeric literal");
            }
        }
        if c != b'0' {
            while digit(self) {
                self.i += 1;
            }
        }
        if self.peek() == Some(b'.') {
            self.i += 1;
            let c = self.next()?;
            if !c.is_ascii_digit() {
                return self.err(c, "after decimal point in numeric literal");
            }
            while digit(self) {
                self.i += 1;
            }
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            self.i += 1;
            let mut c = self.next()?;
            if c == b'+' || c == b'-' {
                c = self.next()?;
            }
            if !c.is_ascii_digit() {
                return self.err(c, "in exponent of numeric literal");
            }
            while digit(self) {
                self.i += 1;
            }
        }
        Ok(Json::Number(
            String::from_utf8_lossy(&self.b[start..self.i]).into_owned(),
        ))
    }
}

/// Reads the first JSON value of `b`, as Go's Decoder does: what follows it is not read.
pub fn first_value(b: &[u8]) -> Result<Json, ScanError> {
    let mut s = Scanner { b, i: 0, depth: 0 };
    s.skip_space();
    if s.peek().is_none() {
        return Err(ScanError::Eof);
    }
    s.value()
}

/// Go's `utf8.DecodeRune`: a rune and its width, or U+FFFD and 1 for an invalid byte.
fn decode_rune(b: &[u8]) -> (char, usize) {
    let bad = ('\u{FFFD}', 1);
    let c0 = b[0];
    if c0 < 0x80 {
        return (char::from(c0), 1);
    }
    let cont = |i: usize, lo: u8, hi: u8| b.get(i).copied().filter(|c| (lo..=hi).contains(c));
    let (n, lo1, hi1, mask) = match c0 {
        0xc2..=0xdf => (2, 0x80, 0xbf, 0x1f),
        0xe0 => (3, 0xa0, 0xbf, 0x0f),
        0xe1..=0xec | 0xee..=0xef => (3, 0x80, 0xbf, 0x0f),
        0xed => (3, 0x80, 0x9f, 0x0f),
        0xf0 => (4, 0x90, 0xbf, 0x07),
        0xf1..=0xf3 => (4, 0x80, 0xbf, 0x07),
        0xf4 => (4, 0x80, 0x8f, 0x07),
        _ => return bad,
    };
    let Some(c1) = cont(1, lo1, hi1) else {
        return bad;
    };
    let mut r = (u32::from(c0 & mask) << 6) | u32::from(c1 & 0x3f);
    for i in 2..n {
        let Some(c) = cont(i, 0x80, 0xbf) else {
            return bad;
        };
        r = (r << 6) | u32::from(c & 0x3f);
    }
    (char::from_u32(r).unwrap_or('\u{FFFD}'), n)
}

/// Four hex digits after a backslash-u at `b[0..6]`, or none.
fn getu4(b: &[u8]) -> Option<u32> {
    if b.len() < 6 || b[0] != b'\\' || b[1] != b'u' {
        return None;
    }
    u32::from_str_radix(std::str::from_utf8(&b[2..6]).ok()?, 16).ok()
}

/// Go's unquote over a string's inside, which the scanner has checked.
fn unquote(s: &[u8]) -> String {
    let mut out = String::with_capacity(s.len());
    let mut r = 0;
    while r < s.len() {
        let c = s[r];
        if c == b'\\' {
            let e = s[r + 1];
            r += 2;
            match e {
                b'"' | b'\\' | b'/' | b'\'' => out.push(char::from(e)),
                b'b' => out.push('\u{8}'),
                b'f' => out.push('\u{c}'),
                b'n' => out.push('\n'),
                b'r' => out.push('\r'),
                b't' => out.push('\t'),
                b'u' => {
                    let rr = getu4(&s[r - 2..]).unwrap_or(0xfffd);
                    r += 4;
                    if (0xd800..0xe000).contains(&rr) {
                        if let Some(rr1) = getu4(&s[r..])
                            && (0xd800..0xdc00).contains(&rr)
                            && (0xdc00..0xe000).contains(&rr1)
                        {
                            let dec = 0x10000 + ((rr - 0xd800) << 10) + (rr1 - 0xdc00);
                            out.push(char::from_u32(dec).unwrap_or('\u{FFFD}'));
                            r += 6;
                            continue;
                        }
                        out.push('\u{FFFD}');
                    } else {
                        out.push(char::from_u32(rr).unwrap_or('\u{FFFD}'));
                    }
                }
                _ => out.push('\u{FFFD}'),
            }
            continue;
        }
        let (ch, w) = decode_rune(&s[r..]);
        out.push(ch);
        r += w;
    }
    out
}
