//! JSON text read as Go's `encoding/json` Decoder reads it: its scanner's grammar and error
//! wording, a number kept as its literal, a string unquoted as Go unquotes it (each invalid
//! UTF-8 byte and each lone surrogate a U+FFFD), and an object's keys kept in order with
//! repeats, as Go's decoder applies them one by one. The scanner is the shared gojson
//! crate's (ATT-99); this module keeps the names the crate has always given it.

/// A JSON value as Go's decoder sees it.
pub use ::gojson::Json;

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

/// Reads the first JSON value of `b`, as Go's Decoder does: what follows it is not read.
pub fn first_value(b: &[u8]) -> Result<Json, ScanError> {
    Json::parse_first(b).map_err(|e| match e.to_string().as_str() {
        "EOF" => ScanError::Eof,
        "unexpected EOF" => ScanError::UnexpectedEof,
        text => ScanError::Syntax(text.to_string()),
    })
}
