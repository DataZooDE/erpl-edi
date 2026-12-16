//! The length-framed request the library writes to the helper's stdin (ADR 0007 decision 5).
//!
//! ```text
//! "ERPLH1\n"  then records: tag u8, length u64 little-endian, payload; tag 0 (length 0) ends the request.
//!   1 template   UTF-8 Typst source                  (at most MAX_TEMPLATE)
//!   2 input      key '\0' value, UTF-8 (sys.inputs)  (at most MAX_INPUT each)
//!   3 file       path '\0' bytes (virtual file)      (at most MAX_FILE each)
//!   4 font       font file bytes                     (at most MAX_FONT each)
//!   5 meta       "ident\nYYYY-MM-DD"
//! ```
//! Reads are bounded per record and in total, so a broken or hostile writer cannot make the reader allocate more.

use std::io::{self, Read, Write};

pub const MAGIC: &[u8; 7] = b"ERPLH1\n";
pub const MAX_TEMPLATE: u64 = 256 * 1024;
pub const MAX_INPUT: u64 = 64 * 1024 * 1024;
pub const MAX_FILE: u64 = 6 * 1024 * 1024;
pub const MAX_FONT: u64 = 32 * 1024 * 1024;
pub const MAX_TOTAL: u64 = 192 * 1024 * 1024;
pub const MAX_RECORDS: usize = 64;

/// Exit codes and stderr prefixes of the helper.
pub const EXIT_TEMPLATE: i32 = 2;
pub const EXIT_GLYPH: i32 = 3;
pub const EXIT_EXPORT: i32 = 4;
pub const EXIT_REQUEST: i32 = 5;

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Request {
    pub template: String,
    pub inputs: Vec<(String, String)>,
    pub files: Vec<(String, Vec<u8>)>,
    pub fonts: Vec<Vec<u8>>,
    pub ident: String,
    pub date: (i32, u8, u8),
}

fn record(w: &mut impl Write, tag: u8, parts: &[&[u8]]) -> io::Result<()> {
    let len: usize = parts.iter().map(|p| p.len()).sum();
    w.write_all(&[tag])?;
    w.write_all(&(len as u64).to_le_bytes())?;
    for p in parts {
        w.write_all(p)?;
    }
    Ok(())
}

impl Request {
    pub fn write_to(&self, w: &mut impl Write) -> io::Result<()> {
        w.write_all(MAGIC)?;
        let meta = format!("{}\n{:04}-{:02}-{:02}", self.ident, self.date.0, self.date.1, self.date.2);
        record(w, 5, &[meta.as_bytes()])?;
        record(w, 1, &[self.template.as_bytes()])?;
        for (k, v) in &self.inputs {
            record(w, 2, &[k.as_bytes(), b"\0", v.as_bytes()])?;
        }
        for (p, b) in &self.files {
            record(w, 3, &[p.as_bytes(), b"\0", b])?;
        }
        for f in &self.fonts {
            record(w, 4, &[f])?;
        }
        record(w, 0, &[])?;
        w.flush()
    }

    pub fn read_from(r: &mut impl Read) -> Result<Request, String> {
        let mut magic = [0u8; 7];
        r.read_exact(&mut magic).map_err(|e| format!("request header: {e}"))?;
        if &magic != MAGIC {
            return Err("not an erpl render request".into());
        }
        let mut req = Request::default();
        let mut total = 0u64;
        let (mut have_meta, mut have_template) = (false, false);
        for _ in 0..MAX_RECORDS {
            let mut head = [0u8; 9];
            r.read_exact(&mut head).map_err(|e| format!("record header: {e}"))?;
            let tag = head[0];
            let len = u64::from_le_bytes(head[1..9].try_into().unwrap());
            let cap = match tag {
                0 => 0,
                1 => MAX_TEMPLATE,
                2 => MAX_INPUT,
                3 => MAX_FILE,
                4 => MAX_FONT,
                5 => 4096,
                _ => return Err(format!("unknown record tag {tag}")),
            };
            if len > cap {
                return Err(format!("record {tag} has {len} bytes, more than {cap}"));
            }
            total += len;
            if total > MAX_TOTAL {
                return Err(format!("request larger than {MAX_TOTAL} bytes"));
            }
            if tag == 0 {
                if !have_meta || !have_template {
                    return Err("request without meta or template".into());
                }
                return Ok(req);
            }
            let mut buf = Vec::new();
            r.by_ref().take(len).read_to_end(&mut buf).map_err(|e| format!("record {tag}: {e}"))?;
            if buf.len() as u64 != len {
                return Err(format!("record {tag} truncated"));
            }
            let split = |buf: Vec<u8>| -> Result<(String, Vec<u8>), String> {
                let i = buf.iter().position(|&b| b == 0).ok_or("record without key")?;
                let key = String::from_utf8(buf[..i].to_vec()).map_err(|_| "key is not UTF-8")?;
                Ok((key, buf[i + 1..].to_vec()))
            };
            match tag {
                1 => {
                    req.template = String::from_utf8(buf).map_err(|_| "template is not UTF-8")?;
                    have_template = true;
                }
                2 => {
                    let (k, v) = split(buf)?;
                    req.inputs.push((k, String::from_utf8(v).map_err(|_| "input is not UTF-8")?));
                }
                3 => req.files.push(split(buf)?),
                4 => req.fonts.push(buf),
                5 => {
                    let s = String::from_utf8(buf).map_err(|_| "meta is not UTF-8")?;
                    let (ident, date) = s.split_once('\n').ok_or("meta without date")?;
                    let p: Vec<&str> = date.split('-').collect();
                    let num = |i: usize| p.get(i).and_then(|x| x.parse::<i32>().ok()).ok_or("bad meta date");
                    req.ident = ident.to_string();
                    req.date = (num(0)?, num(1)? as u8, num(2)? as u8);
                    have_meta = true;
                }
                _ => unreachable!(),
            }
        }
        Err(format!("more than {MAX_RECORDS} records"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Request {
        Request {
            template: "#sys.inputs.view".into(),
            inputs: vec![("view".into(), "{\"a\":1}".into())],
            files: vec![("/logo.png".into(), vec![1, 0, 2])],
            fonts: vec![vec![9; 10]],
            ident: "abc".into(),
            date: (2026, 12, 15),
        }
    }

    #[test]
    fn round_trip() {
        let mut buf = Vec::new();
        sample().write_to(&mut buf).unwrap();
        assert_eq!(Request::read_from(&mut &buf[..]).unwrap(), sample());
    }

    #[test]
    fn rejects_oversized_template_without_reading_it() {
        let mut buf = MAGIC.to_vec();
        buf.push(1);
        buf.extend_from_slice(&(MAX_TEMPLATE + 1).to_le_bytes());
        let err = Request::read_from(&mut &buf[..]).unwrap_err();
        assert!(err.contains("more than 262144"), "{err}");
    }

    #[test]
    fn rejects_truncated_and_garbage() {
        let mut buf = Vec::new();
        sample().write_to(&mut buf).unwrap();
        for cut in [3, 10, 20, buf.len() - 1] {
            assert!(Request::read_from(&mut &buf[..cut]).is_err(), "cut at {cut}");
        }
        assert!(Request::read_from(&mut &b"GARBAGE\n"[..]).is_err());
    }
}
