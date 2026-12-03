//! JSON read and written as Go's `encoding/json` reads and writes it, so the crate's records
//! decode exactly as the Go package's structs do. The work is the shared gojson crate's
//! (romaine-life/gojson, ATT-99); this module keeps the names the crate has always given it:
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

pub use ::gojson::{Cx, Decode, Json, Serde};
use serde_json::Value;

/// Reads a body's first JSON value into a `T`, as `json.NewDecoder(body).Decode(&t)` does
/// into a new value: what it filled, and the error if any. `go` is `T`'s Go type, which `T`
/// itself names.
pub fn decode<T: Decode + Default + Send>(body: &[u8], go: &str) -> (T, Option<String>) {
    decode_read(body, None, go)
}

/// [`decode`] of a body whose read failed after `body`, if it did (`read_err`): Go's decoder
/// meets that only when the bytes before it hold no whole value.
pub fn decode_read<T: Decode + Default + Send>(
    body: &[u8],
    read_err: Option<String>,
    _go: &str,
) -> (T, Option<String>) {
    let mut t = T::default();
    let err = ::gojson::decode_first_into(body, read_err.as_deref(), &mut t).err();
    (t, err.map(|e| e.to_string()))
}

/// A body as `json.Marshal` writes Go's maps: keys sorted at every level, and the
/// characters Go escapes for HTML escaped.
pub fn encode(v: &Value) -> Vec<u8> {
    ::gojson::marshal(v).unwrap_or_default()
}

/// A struct read from JSON as the Go struct of the Go name given is: each field's JSON name
/// and Go type (the type is what an error names).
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
