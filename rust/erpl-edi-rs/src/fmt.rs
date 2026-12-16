//! Number, date and IBAN formatting per label language (ADR 0007 decision 4: all formatting in Rust).
//!
//! - de: 1.440,00   15.12.2026
//! - en: 1,440.00   15 Dec 2026   (day, abbreviated English month, year: unambiguous in UK, US and international use)
//! - fr: 1 440,00   15/12/2026    (thousands separator U+202F NARROW NO-BREAK SPACE)
//!
//! Values that are not well-formed decimals or dates are shown as they are (never guessed).

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Lang {
    De,
    En,
    Fr,
}

impl Lang {
    pub fn parse(s: &str) -> Option<Lang> {
        match s {
            "de" => Some(Lang::De),
            "en" => Some(Lang::En),
            "fr" => Some(Lang::Fr),
            _ => None,
        }
    }
    pub fn code(self) -> &'static str {
        match self {
            Lang::De => "de",
            Lang::En => "en",
            Lang::Fr => "fr",
        }
    }
    fn group(self) -> &'static str {
        match self {
            Lang::De => ".",
            Lang::En => ",",
            Lang::Fr => "\u{202F}",
        }
    }
    fn decimal(self) -> &'static str {
        match self {
            Lang::En => ".",
            _ => ",",
        }
    }
}

/// Splits "-1234.5" into (negative, "1234", "5"); None if not a plain decimal.
fn split_decimal(s: &str) -> Option<(bool, &str, &str)> {
    let s = s.trim();
    let (neg, rest) = match s.strip_prefix('-') {
        Some(r) => (true, r),
        None => (false, s.strip_prefix('+').unwrap_or(s)),
    };
    let (ip, fp) = rest.split_once('.').unwrap_or((rest, ""));
    if ip.is_empty() || !ip.bytes().all(|b| b.is_ascii_digit()) || !fp.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    if rest.ends_with('.') {
        return None;
    }
    Some((neg, ip, fp))
}

fn number(s: &str, lang: Lang, min_frac: usize) -> String {
    let Some((neg, ip, fp)) = split_decimal(s) else { return s.to_string() };
    let ip = ip.trim_start_matches('0');
    let ip = if ip.is_empty() { "0" } else { ip };
    let mut out = String::new();
    if neg {
        out.push('-');
    }
    let n = ip.len();
    for (i, c) in ip.chars().enumerate() {
        if i > 0 && (n - i) % 3 == 0 {
            out.push_str(lang.group());
        }
        out.push(c);
    }
    let mut frac = fp.to_string();
    while frac.len() < min_frac {
        frac.push('0');
    }
    if !frac.is_empty() {
        out.push_str(lang.decimal());
        out.push_str(&frac);
    }
    out
}

/// A money amount: at least two decimals, all given decimals kept ("0.2185" stays "0,2185").
pub fn amount(s: &str, lang: Lang) -> String {
    number(s, lang, 2)
}

/// An amount with its currency code: "1.440,00 EUR" (no-break space).
pub fn money(s: &str, currency: &str, lang: Lang) -> String {
    if currency.is_empty() {
        amount(s, lang)
    } else {
        format!("{}\u{00A0}{currency}", amount(s, lang))
    }
}

/// A quantity: decimals as given.
pub fn quantity(s: &str, lang: Lang) -> String {
    number(s, lang, 0)
}

/// A percentage: "19 %" (de, fr with no-break spaces), "19%" (en).
pub fn percent(s: &str, lang: Lang) -> String {
    let n = number(s, lang, 0);
    match lang {
        Lang::En => format!("{n}%"),
        Lang::De => format!("{n}\u{00A0}%"),
        Lang::Fr => format!("{n}\u{202F}%"),
    }
}

const MONTHS_EN: [&str; 12] = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];

/// Parses "YYYY-MM-DD".
pub fn ymd(s: &str) -> Option<(i32, u8, u8)> {
    let b = s.as_bytes();
    if b.len() != 10 || b[4] != b'-' || b[7] != b'-' {
        return None;
    }
    let y: i32 = s[0..4].parse().ok()?;
    let m: u8 = s[5..7].parse().ok()?;
    let d: u8 = s[8..10].parse().ok()?;
    let leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    let dim = [31, if leap { 29 } else { 28 }, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    if !(1..=12).contains(&m) || d == 0 || d > dim[m as usize - 1] {
        return None;
    }
    Some((y, m, d))
}

pub fn date(s: &str, lang: Lang) -> String {
    let Some((y, m, d)) = ymd(s) else { return s.to_string() };
    match lang {
        Lang::De => format!("{d:02}.{m:02}.{y:04}"),
        Lang::En => format!("{d} {} {y:04}", MONTHS_EN[m as usize - 1]),
        Lang::Fr => format!("{d:02}/{m:02}/{y:04}"),
    }
}

/// A period "start – end"; either side may be missing.
pub fn period(start: Option<&str>, end: Option<&str>, lang: Lang) -> Option<String> {
    match (start, end) {
        (Some(a), Some(b)) => Some(format!("{} – {}", date(a, lang), date(b, lang))),
        (Some(a), None) => Some(format!("{} –", date(a, lang))),
        (None, Some(b)) => Some(format!("– {}", date(b, lang))),
        (None, None) => None,
    }
}

/// An IBAN in groups of four: "DE79 0000 0000 1234 5678 90".
pub fn iban(s: &str) -> String {
    let compact: Vec<char> = s.chars().filter(|c| !c.is_whitespace()).collect();
    compact.chunks(4).map(|c| c.iter().collect::<String>()).collect::<Vec<_>>().join(" ")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn amounts_per_language() {
        assert_eq!(amount("1440", Lang::De), "1.440,00");
        assert_eq!(amount("1440", Lang::En), "1,440.00");
        assert_eq!(amount("1440", Lang::Fr), "1\u{202F}440,00");
        assert_eq!(amount("336.9", Lang::De), "336,90");
        assert_eq!(amount("-225.14", Lang::De), "-225,14");
        assert_eq!(amount("1234567.891", Lang::En), "1,234,567.891");
        assert_eq!(amount("0.2185", Lang::De), "0,2185");
        assert_eq!(amount("0", Lang::Fr), "0,00");
        assert_eq!(amount("12a", Lang::De), "12a");
        assert_eq!(money("2712", "EUR", Lang::De), "2.712,00\u{00A0}EUR");
    }

    #[test]
    fn quantities_and_percent() {
        assert_eq!(quantity("245.11", Lang::De), "245,11");
        assert_eq!(quantity("1000", Lang::De), "1.000");
        assert_eq!(quantity("12", Lang::En), "12");
        assert_eq!(percent("19", Lang::De), "19\u{00A0}%");
        assert_eq!(percent("7.5", Lang::En), "7.5%");
        assert_eq!(percent("5.5", Lang::Fr), "5,5\u{202F}%");
    }

    #[test]
    fn dates_per_language() {
        assert_eq!(date("2026-12-15", Lang::De), "15.12.2026");
        assert_eq!(date("2026-12-05", Lang::En), "5 Dec 2026");
        assert_eq!(date("2026-12-15", Lang::Fr), "15/12/2026");
        assert_eq!(date("2026-02-30", Lang::De), "2026-02-30");
        assert_eq!(date("20261215", Lang::De), "20261215");
        assert_eq!(
            period(Some("2018-05-01"), Some("2019-01-31"), Lang::De).unwrap(),
            "01.05.2018 – 31.01.2019"
        );
        assert_eq!(ymd("2024-02-29"), Some((2024, 2, 29)));
        assert_eq!(ymd("2023-02-29"), None);
    }

    #[test]
    fn iban_in_groups_of_four() {
        assert_eq!(iban("DE79000000001234567890"), "DE79 0000 0000 1234 5678 90");
        assert_eq!(iban("DE89 3704 0044 0532 0130 00"), "DE89 3704 0044 0532 0130 00");
    }
}
