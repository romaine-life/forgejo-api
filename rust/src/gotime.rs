//! Forgejo's times read as Go's `time.Parse(time.RFC3339, s)` reads them: Go's general
//! parser on the layout `2006-01-02T15:04:05Z07:00`, which is a little looser than RFC 3339
//! (a one-digit hour, a fraction after `,`, an offset up to 24:60).

/// A moment as seconds since 1970 (negative before) and nanoseconds into that second.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Moment {
    pub secs: i64,
    pub nanos: u32,
}

impl From<std::time::SystemTime> for Moment {
    /// A moment of the system clock, as Go's `time.Time` holds it.
    fn from(t: std::time::SystemTime) -> Moment {
        match t.duration_since(std::time::UNIX_EPOCH) {
            Ok(d) => Moment {
                secs: d.as_secs() as i64,
                nanos: d.subsec_nanos(),
            },
            Err(e) => {
                let d = e.duration();
                let (mut secs, mut nanos) = (-(d.as_secs() as i64), d.subsec_nanos());
                if nanos > 0 {
                    secs -= 1;
                    nanos = 1_000_000_000 - nanos;
                }
                Moment { secs, nanos }
            }
        }
    }
}

struct Cursor<'a>(&'a [u8]);

impl Cursor<'_> {
    fn lit(&mut self, c: u8) -> Option<()> {
        let (&first, rest) = self.0.split_first()?;
        (first == c).then(|| self.0 = rest)
    }
    /// Go's getnum: two digits when fixed, else one or two.
    fn num(&mut self, fixed: bool) -> Option<i64> {
        let d = |i: usize| {
            self.0
                .get(i)
                .filter(|c| c.is_ascii_digit())
                .map(|c| i64::from(c - b'0'))
        };
        let a = d(0)?;
        match d(1) {
            Some(b) => {
                self.0 = &self.0[2..];
                Some(a * 10 + b)
            }
            None if fixed => None,
            None => {
                self.0 = &self.0[1..];
                Some(a)
            }
        }
    }
}

/// Parses as Go's `time.Parse(time.RFC3339, s)`, or `None` where Go returns an error.
pub fn parse_rfc3339(s: &str) -> Option<Moment> {
    let b = s.as_bytes();
    // The year: four digits.
    let year_text = b.get(..4)?;
    if !year_text.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let year = year_text
        .iter()
        .fold(0i64, |n, d| n * 10 + i64::from(d - b'0'));
    let mut c = Cursor(&b[4..]);
    c.lit(b'-')?;
    let month = c.num(true)?;
    c.lit(b'-')?;
    let day = c.num(true)?;
    c.lit(b'T')?;
    let hour = c.num(false)?;
    c.lit(b':')?;
    let min = c.num(true)?;
    c.lit(b':')?;
    let sec = c.num(true)?;
    let mut nanos: u32 = 0;
    if c.0.len() >= 2 && (c.0[0] == b'.' || c.0[0] == b',') && c.0[1].is_ascii_digit() {
        let n = c.0[1..].iter().take_while(|d| d.is_ascii_digit()).count();
        let mut v: u64 = 0;
        for (i, d) in c.0[1..=n].iter().enumerate() {
            if i < 9 {
                v = v * 10 + u64::from(d - b'0');
            }
        }
        for _ in n..9 {
            v *= 10;
        }
        nanos = v as u32;
        c.0 = &c.0[1 + n..];
    }
    let offset = match c.0 {
        [b'Z', ..] => {
            c.0 = &c.0[1..];
            0
        }
        [sign @ (b'+' | b'-'), h1, h2, b':', m1, m2, ..] => {
            let digit = |x: &u8| x.is_ascii_digit().then(|| i64::from(x - b'0'));
            let (hh, mm) = (digit(h1)? * 10 + digit(h2)?, digit(m1)? * 10 + digit(m2)?);
            if hh > 24 || mm > 60 {
                return None;
            }
            let off = hh * 3600 + mm * 60;
            c.0 = &c.0[6..];
            if *sign == b'-' { -off } else { off }
        }
        _ => return None,
    };
    if !c.0.is_empty()
        || !(1..=12).contains(&month)
        || day < 1
        || day > days_in(month, year)
        || hour >= 24
        || min >= 60
        || sec >= 60
    {
        return None;
    }
    let days = days_from_civil(year, month, day);
    let secs = days * 86_400 + hour * 3600 + min * 60 + sec - offset;
    Some(Moment { secs, nanos })
}

fn leap(year: i64) -> bool {
    year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)
}

fn days_in(month: i64, year: i64) -> i64 {
    match month {
        2 if leap(year) => 29,
        2 => 28,
        4 | 6 | 9 | 11 => 30,
        _ => 31,
    }
}

/// Days from 1970-01-01 to a date of the proleptic Gregorian calendar.
fn days_from_civil(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (m + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146_097 + doe - 719_468
}
