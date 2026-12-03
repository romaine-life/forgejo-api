//! JSON read and written as Go's `encoding/json` reads and writes it, so the crate's records
//! decode exactly as the Go package's structs do:
//!
//! - a key is matched to a field by its JSON name exactly or in any case, each key in the
//!   order given, so the later of two wins;
//! - a key with no field is skipped;
//! - a null leaves a field as it was, except a list or a pointer (`Option`), which it empties;
//! - a value of the wrong type is skipped and decoding goes on, the first such mismatch being
//!   the error, worded as Go words it;
//! - only the first JSON value of a body is read, so trailing bytes are ignored.
//!
//! A body is written as Go's `json.Marshal` writes a `map[string]any`: keys sorted, and `<`,
//! `>`, `&`, U+2028 and U+2029 escaped.

pub use crate::goscan::Json;
use serde_json::{Map, Value};

/// Where a decode is, for a mismatch's wording: the struct being filled (its Go name, empty
/// for an anonymous one) and the JSON names of the fields leading to the value.
#[derive(Debug, Default)]
pub struct Cx {
    strukt: String,
    stack: Vec<&'static str>,
    first: Option<String>,
}

impl Cx {
    /// Notes a value that doesn't fit, keeping the first.
    pub fn mismatch(&mut self, v: &Json, go: &str) {
        if self.first.is_some() {
            return;
        }
        let what = match v {
            // Go names a number's text when it is one an integer field can't hold.
            Json::Number(n) if is_int_type(go) || go == "float64" => format!("number {n}"),
            other => other.kind().to_string(),
        };
        self.first = Some(if self.strukt.is_empty() && self.stack.is_empty() {
            format!("json: cannot unmarshal {what} into Go value of type {go}")
        } else {
            format!(
                "json: cannot unmarshal {what} into Go struct field {}.{} of type {go}",
                self.strukt,
                self.stack.join(".")
            )
        });
    }

    /// Fills a struct from an object, as Go's decoder fills one: `fields` is each field's
    /// JSON name, Go type and slot.
    pub fn object(
        &mut self,
        v: &Json,
        go: &str,
        fields: &mut [(&'static str, &str, &mut dyn Decode)],
    ) {
        let obj = match v {
            Json::Null => return,
            Json::Object(obj) => obj,
            other => return self.mismatch(other, go),
        };
        let saved_struct = std::mem::replace(&mut self.strukt, struct_name(go));
        let depth = self.stack.len();
        for (key, value) in obj {
            let i = fields
                .iter()
                .position(|(name, _, _)| name == key)
                .or_else(|| fields.iter().position(|(name, _, _)| fold_eq(name, key)));
            let Some(i) = i else { continue };
            let (name, field_go, slot) = &mut fields[i];
            self.stack.push(name);
            slot.decode(value, field_go, self);
            self.stack.truncate(depth);
        }
        self.strukt = saved_struct;
    }
}

/// Go's name for a struct type as an error gives it: `PR` for `forgejo.PR`, nothing for an
/// anonymous struct.
fn struct_name(go: &str) -> String {
    if go.starts_with("struct") {
        return String::new();
    }
    go.rsplit('.').next().unwrap_or(go).to_string()
}

fn is_int_type(go: &str) -> bool {
    matches!(
        go,
        "int"
            | "int8"
            | "int16"
            | "int32"
            | "int64"
            | "uint"
            | "uint8"
            | "uint16"
            | "uint32"
            | "uint64"
    )
}

/// Go's case folding for field names, simple folding being what an ASCII JSON name needs,
/// with the Kelvin sign and long s that fold onto k and s.
fn fold_eq(name: &str, key: &str) -> bool {
    let fold = |c: char| match c {
        '\u{212A}' => 'k',
        '\u{017F}' => 's',
        c => c.to_ascii_lowercase(),
    };
    name.chars().map(fold).eq(key.chars().map(fold))
}

/// A value Go's decoder can fill from JSON. `go` is the Go type it stands for, as a
/// mismatch names it.
pub trait Decode {
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx);
    /// The Go type it stands for, as an error names it at the top of a body.
    fn go_type() -> String
    where
        Self: Sized;
}

impl Decode for String {
    fn go_type() -> String {
        "string".to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => {}
            Json::String(s) => *self = s.clone(),
            other => cx.mismatch(other, go),
        }
    }
}

impl Decode for bool {
    fn go_type() -> String {
        "bool".to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => {}
            Json::Bool(b) => *self = *b,
            other => cx.mismatch(other, go),
        }
    }
}

impl Decode for i64 {
    fn go_type() -> String {
        "int64".to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => {}
            // Go's strconv.ParseInt over the literal: an integer in range, no fraction or
            // exponent ("-0" is 0).
            Json::Number(n) => match n.parse::<i64>() {
                Ok(i) => *self = i,
                Err(_) => cx.mismatch(v, go),
            },
            other => cx.mismatch(other, go),
        }
    }
}

impl Decode for f64 {
    fn go_type() -> String {
        "float64".to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => {}
            Json::Number(n) => match go_float(n) {
                Some(f) => *self = f,
                None => cx.mismatch(v, go),
            },
            other => cx.mismatch(other, go),
        }
    }
}

/// Go's strconv.ParseFloat(s, 64): a literal out of range is an error.
fn go_float(n: &str) -> Option<f64> {
    n.parse::<f64>().ok().filter(|f| f.is_finite())
}

impl<T: Decode + Default> Decode for Vec<T> {
    fn go_type() -> String {
        format!("[]{}", T::go_type())
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => self.clear(),
            Json::Array(items) => {
                let elem = go.strip_prefix("[]").unwrap_or(go);
                self.clear();
                for item in items {
                    let mut t = T::default();
                    t.decode(item, elem, cx);
                    self.push(t);
                }
            }
            other => cx.mismatch(other, go),
        }
    }
}

/// A Go pointer: null empties it; anything else fills what it points at, made when needed.
impl<T: Decode + Default> Decode for Option<T> {
    fn go_type() -> String {
        format!("*{}", T::go_type())
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        if v.is_null() {
            *self = None;
            return;
        }
        let elem = go.strip_prefix('*').unwrap_or(go);
        self.get_or_insert_with(T::default).decode(v, elem, cx);
    }
}

/// Go's `any`: the value with each number a float64, as Go's decoder makes it.
impl Decode for Value {
    fn go_type() -> String {
        "interface {}".to_string()
    }
    fn decode(&mut self, v: &Json, _go: &str, cx: &mut Cx) {
        *self = any(v, cx);
    }
}

fn any(v: &Json, cx: &mut Cx) -> Value {
    match v {
        Json::Null => Value::Null,
        Json::Bool(b) => Value::Bool(*b),
        Json::Number(n) => match go_float(n) {
            Some(f) => serde_json::Number::from_f64(f).map_or(Value::Null, Value::Number),
            None => {
                cx.mismatch(v, "float64");
                Value::Null
            }
        },
        Json::String(s) => Value::String(s.clone()),
        Json::Array(items) => Value::Array(items.iter().map(|x| any(x, cx)).collect()),
        Json::Object(fields) => {
            let mut m = Map::new();
            for (k, x) in fields {
                let x = any(x, cx);
                m.insert(k.clone(), x);
            }
            Value::Object(m)
        }
    }
}

/// Go's `map[string]any`: null empties it, an object's keys are added over what it holds.
impl Decode for Map<String, Value> {
    fn go_type() -> String {
        "map[string]interface {}".to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        match v {
            Json::Null => self.clear(),
            Json::Object(fields) => {
                for (k, x) in fields {
                    let x = any(x, cx);
                    self.insert(k.clone(), x);
                }
            }
            other => cx.mismatch(other, go),
        }
    }
}

/// A type decoded by serde instead, for a caller's own record that needs nothing of Go's
/// decoder.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Serde<T>(pub T);

impl<T: serde::de::DeserializeOwned + Default> Decode for Serde<T> {
    fn go_type() -> String {
        std::any::type_name::<T>().to_string()
    }
    fn decode(&mut self, v: &Json, go: &str, cx: &mut Cx) {
        let mut quiet = Cx::default();
        match T::deserialize(any(v, &mut quiet)) {
            Ok(t) => self.0 = t,
            Err(_) => cx.mismatch(v, go),
        }
    }
}

/// Reads a body's first JSON value into a `T`, as `json.NewDecoder(body).Decode(&t)` does
/// into a new value: what it filled, and the error if any. `go` is `T`'s Go type. `read_err`
/// is how reading the body failed, if it did: Go's decoder meets it only when the bytes
/// before it hold no whole value.
pub fn decode<T: Decode + Default + Send>(body: &[u8], go: &str) -> (T, Option<String>) {
    decode_read(body, None, go)
}

pub fn decode_read<T: Decode + Default + Send>(
    body: &[u8],
    read_err: Option<String>,
    go: &str,
) -> (T, Option<String>) {
    // Go's decoder takes nesting 10,000 deep; reading that needs more stack than a thread
    // starts with, so a deeply nested body is read on a thread of its own sized for it.
    let depth = nesting(body);
    if depth <= 128 {
        return decode_here(body, read_err, go);
    }
    std::thread::scope(|s| {
        std::thread::Builder::new()
            .stack_size((4 << 20) + depth.min(10_001) * 8192)
            .spawn_scoped(s, || decode_here(body, read_err, go))
            .expect("a thread to read a deeply nested answer")
            .join()
            .expect("reading a deeply nested answer")
    })
}

/// How deeply `body`'s arrays and objects nest, strings skipped.
fn nesting(body: &[u8]) -> usize {
    let (mut depth, mut max, mut in_string, mut escaped) = (0usize, 0usize, false, false);
    for &c in body {
        if in_string {
            match c {
                _ if escaped => escaped = false,
                b'\\' => escaped = true,
                b'"' => in_string = false,
                _ => {}
            }
            continue;
        }
        match c {
            b'"' => in_string = true,
            b'[' | b'{' => {
                depth += 1;
                max = max.max(depth);
            }
            b']' | b'}' => depth = depth.saturating_sub(1),
            _ => {}
        }
    }
    max
}

fn decode_here<T: Decode + Default>(
    body: &[u8],
    read_err: Option<String>,
    go: &str,
) -> (T, Option<String>) {
    let mut t = T::default();
    let v = match crate::goscan::first_value(body) {
        Ok(v) => v,
        Err(crate::goscan::ScanError::Syntax(msg)) => return (t, Some(msg)),
        Err(eof) => return (t, Some(read_err.unwrap_or_else(|| eof.to_string()))),
    };
    let mut cx = Cx::default();
    t.decode(&v, go, &mut cx);
    (t, cx.first)
}

/// A body as `json.Marshal` writes Go's maps: keys sorted at every level, and the
/// characters Go escapes for HTML escaped.
pub fn encode(v: &Value) -> Vec<u8> {
    let text = serde_json::to_string(&sorted(v)).unwrap_or_default();
    let mut out = String::with_capacity(text.len());
    for c in text.chars() {
        match c {
            '<' => out.push_str("\\u003c"),
            '>' => out.push_str("\\u003e"),
            '&' => out.push_str("\\u0026"),
            '\u{2028}' => out.push_str("\\u2028"),
            '\u{2029}' => out.push_str("\\u2029"),
            c => out.push(c),
        }
    }
    out.into_bytes()
}

fn sorted(v: &Value) -> Value {
    match v {
        Value::Object(obj) => {
            let mut keys: Vec<&String> = obj.keys().collect();
            keys.sort();
            let mut out = Map::new();
            for k in keys {
                out.insert(k.clone(), sorted(&obj[k]));
            }
            Value::Object(out)
        }
        Value::Array(items) => Value::Array(items.iter().map(sorted).collect()),
        other => other.clone(),
    }
}

/// Declares a record decoded as Go decodes its struct: its Go type, and each field's JSON
/// name and Go type, which an error names. It derives `serde::Serialize` with the JSON
/// names, so a crate using it needs serde.
///
/// ```ignore
/// go_struct! {
///     /// A label.
///     pub struct Label as "forgejo.Label" {
///         pub id: i64 = "id" as "int64",
///         pub name: String = "name" as "string",
///     }
/// }
/// ```
#[macro_export]
macro_rules! go_struct {
    ($(#[$m:meta])* $vis:vis struct $name:ident as $goname:literal { $( $(#[$fm:meta])* pub $f:ident : $t:ty = $json:literal as $go:literal ),* $(,)? }) => {
        $(#[$m])*
        #[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize)]
        $vis struct $name {
            $( $(#[$fm])* #[serde(rename = $json)] pub $f: $t, )*
        }
        impl $crate::gojson::Decode for $name {
            fn decode(&mut self, v: &$crate::gojson::Json, go: &str, cx: &mut $crate::gojson::Cx) {
                let fields: &mut [(&'static str, &str, &mut dyn $crate::gojson::Decode)] =
                    &mut [ $( ($json, $go, &mut self.$f) ),* ];
                cx.object(v, go, fields)
            }
            fn go_type() -> String {
                $goname.to_string()
            }
        }
    };
}
