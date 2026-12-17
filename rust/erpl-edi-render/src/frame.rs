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
//! A PDF request (ADR 0010 decision 7: the `text` and `pages` kinds) starts with a kind record instead:
//! ```text
//! "ERPLH1\n"  6 kind     "text" | "pages"
//!             8 limits   "key=value\n" lines (PdfLimits; unknown keys are rejected)
//!             7 pdf      the PDF bytes        (at most MAX_PDF)
//!             0 end
//! ```
//! and its answer on stdout is a page list (`write_items` / `read_items`):
//! ```text
//! "ERPLP1\n"  count u32 LE, then per page: length u64 LE, bytes (UTF-8 text or a PNG)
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
/// A PDF for the `text` and `pages` kinds (the C++ reader's maximum_object_size is 16 MiB by default).
pub const MAX_PDF: u64 = 64 * 1024 * 1024;
pub const ITEMS_MAGIC: &[u8; 7] = b"ERPLP1\n";

/// Exit codes and stderr prefixes of the helper.
pub const EXIT_TEMPLATE: i32 = 2;
pub const EXIT_GLYPH: i32 = 3;
pub const EXIT_EXPORT: i32 = 4;
pub const EXIT_REQUEST: i32 = 5;
/// `text` / `pages`: a limit of the request was hit; stderr is "cause\tmessage" (cause: pages, pixels, output,
/// image, operations, page_size, text).
pub const EXIT_LIMIT: i32 = 6;
/// `text` / `pages`: the PDF cannot be read (damaged, encrypted; no pages is the limit `pages`).
pub const EXIT_PDF: i32 = 7;
/// `text` / `pages`: the PDF reader panicked (caught; stderr holds the message).
pub const EXIT_PANIC: i32 = 8;
/// `text` / `pages`: the helper's own time budget ran out (before the parent's CPU and wall limits).
pub const EXIT_TIME: i32 = 9;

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

/// What the helper does with a PDF (ADR 0010 decision 7).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PdfKind {
    /// The text layer of every page.
    Text,
    /// Every page as a PNG.
    Pages,
}

impl PdfKind {
    pub fn name(self) -> &'static str {
        match self {
            PdfKind::Text => "text",
            PdfKind::Pages => "pages",
        }
    }
}

/// Limits of a `text` or `pages` request. Exceeding one is a clean error (EXIT_LIMIT), except the per-page pixel
/// and edge caps, which scale the page image down instead.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PdfLimits {
    /// More pages than this: limit `pages` (the LLM's `llm_max_pages`).
    pub max_pages: u32,
    /// Resolution of the page images before the caps below.
    pub dpi: u32,
    /// Longest edge of a page image in pixels (scaled down to fit).
    pub max_edge_px: u32,
    /// Pixels of one page image (scaled down to fit).
    pub max_page_pixels: u64,
    /// Pixels of all page images together: limit `pixels`.
    pub max_total_pixels: u64,
    /// Bytes of all PNGs, or of all page texts, together: limit `output` (or `text`).
    pub max_output_bytes: u64,
    /// Pixels of one image in the PDF (and of its soft mask): limit `image` (an image bomb is never decoded).
    pub max_image_pixels: u64,
    /// Pixels of all images drawn in the document, counting every draw: limit `image`.
    pub max_drawn_image_pixels: u64,
    /// Drawing operations (paths, glyphs, images, clips, groups) in the whole document, each weighted by 1 + its
    /// clip/group nesting: limit `operations`. The largest of 220 corpus invoices needs 10 472.
    pub max_operations: u64,
    /// A page larger than this (in pt, either side) is limit `page_size` for `pages` (PDF 2.0 Annex C: 14 400).
    pub max_page_pt: u32,
    /// The helper's own time budget in milliseconds (EXIT_TIME); 0 = none.
    pub time_budget_ms: u64,
}

impl Default for PdfLimits {
    fn default() -> Self {
        PdfLimits {
            max_pages: 20,
            dpi: 150,
            max_edge_px: 2000,
            max_page_pixels: 4 * 1024 * 1024,
            max_total_pixels: 64 * 1024 * 1024,
            max_output_bytes: 64 * 1024 * 1024,
            max_image_pixels: 40_000_000,
            max_drawn_image_pixels: 400_000_000,
            max_operations: 1_000_000,
            max_page_pt: 14_400,
            time_budget_ms: 0,
        }
    }
}

impl PdfLimits {
    fn fields(&self) -> [(&'static str, u64); 11] {
        [
            ("max_pages", self.max_pages as u64),
            ("dpi", self.dpi as u64),
            ("max_edge_px", self.max_edge_px as u64),
            ("max_page_pixels", self.max_page_pixels),
            ("max_total_pixels", self.max_total_pixels),
            ("max_output_bytes", self.max_output_bytes),
            ("max_image_pixels", self.max_image_pixels),
            ("max_drawn_image_pixels", self.max_drawn_image_pixels),
            ("max_operations", self.max_operations),
            ("max_page_pt", self.max_page_pt as u64),
            ("time_budget_ms", self.time_budget_ms),
        ]
    }

    /// Sets one limit by name; the value must be at least 1 (time_budget_ms: 0 = none) and fit its field.
    pub fn set(&mut self, key: &str, v: u64) -> Result<(), String> {
        let small = |v: u64, max: u64| -> Result<u32, String> {
            if v == 0 || v > max {
                Err(format!("{key} = {v} is outside 1..={max}"))
            } else {
                Ok(v as u32)
            }
        };
        let big = |v: u64| -> Result<u64, String> {
            if v == 0 {
                Err(format!("{key} = 0 is not allowed"))
            } else {
                Ok(v)
            }
        };
        match key {
            "max_pages" => self.max_pages = small(v, 100_000)?,
            "dpi" => self.dpi = small(v, 1200)?,
            "max_edge_px" => self.max_edge_px = small(v, 16_384)?,
            "max_page_pixels" => self.max_page_pixels = big(v)?,
            "max_total_pixels" => self.max_total_pixels = big(v)?,
            "max_output_bytes" => self.max_output_bytes = big(v)?,
            "max_image_pixels" => self.max_image_pixels = big(v)?,
            "max_drawn_image_pixels" => self.max_drawn_image_pixels = big(v)?,
            "max_operations" => self.max_operations = big(v)?,
            "max_page_pt" => self.max_page_pt = small(v, 1_000_000)?,
            "time_budget_ms" => self.time_budget_ms = v,
            _ => return Err(format!("unknown limit {key}")),
        }
        Ok(())
    }

    pub fn encode(&self) -> String {
        self.fields().iter().map(|(k, v)| format!("{k}={v}\n")).collect()
    }

    pub fn decode(s: &str) -> Result<PdfLimits, String> {
        let mut l = PdfLimits::default();
        for line in s.lines().filter(|l| !l.is_empty()) {
            let (k, v) = line.split_once('=').ok_or_else(|| format!("limit line without '=': {line}"))?;
            let v: u64 = v.parse().map_err(|_| format!("limit {k} is not a number: {v}"))?;
            l.set(k, v)?;
        }
        Ok(l)
    }
}

/// A `text` or `pages` request.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PdfJob {
    pub kind: PdfKind,
    pub limits: PdfLimits,
    pub pdf: Vec<u8>,
}

/// Any request the helper accepts.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Job {
    Render(Request),
    Pdf(PdfJob),
}

impl Job {
    pub fn read_from(r: &mut impl Read) -> Result<Job, String> {
        let mut magic = [0u8; 7];
        r.read_exact(&mut magic).map_err(|e| format!("request header: {e}"))?;
        if &magic != MAGIC {
            return Err("not an erpl render request".into());
        }
        let mut head = [0u8; 9];
        r.read_exact(&mut head).map_err(|e| format!("record header: {e}"))?;
        if head[0] == 6 {
            PdfJob::read_rest(head, r).map(Job::Pdf)
        } else {
            Request::read_rest(Some(head), r).map(Job::Render)
        }
    }
}

fn record_head(r: &mut impl Read) -> Result<(u8, u64), String> {
    let mut head = [0u8; 9];
    r.read_exact(&mut head).map_err(|e| format!("record header: {e}"))?;
    Ok(split_head(head))
}

fn split_head(head: [u8; 9]) -> (u8, u64) {
    (head[0], u64::from_le_bytes(head[1..9].try_into().unwrap()))
}

fn record_body(r: &mut impl Read, tag: u8, len: u64) -> Result<Vec<u8>, String> {
    let mut buf = Vec::new();
    r.by_ref().take(len).read_to_end(&mut buf).map_err(|e| format!("record {tag}: {e}"))?;
    if buf.len() as u64 != len {
        return Err(format!("record {tag} truncated"));
    }
    Ok(buf)
}

impl PdfJob {
    pub fn write_to(&self, w: &mut impl Write) -> io::Result<()> {
        w.write_all(MAGIC)?;
        record(w, 6, &[self.kind.name().as_bytes()])?;
        record(w, 8, &[self.limits.encode().as_bytes()])?;
        record(w, 7, &[&self.pdf])?;
        record(w, 0, &[])?;
        w.flush()
    }

    fn read_rest(first: [u8; 9], r: &mut impl Read) -> Result<PdfJob, String> {
        let (tag, len) = split_head(first);
        debug_assert_eq!(tag, 6);
        if len > 16 {
            return Err(format!("record 6 has {len} bytes, more than 16"));
        }
        let kind = match &record_body(r, 6, len)?[..] {
            b"text" => PdfKind::Text,
            b"pages" => PdfKind::Pages,
            k => return Err(format!("unknown kind {}", String::from_utf8_lossy(k))),
        };
        let (mut limits, mut pdf) = (None, None);
        for _ in 0..3 {
            let (tag, len) = record_head(r)?;
            let cap = match tag {
                0 => 0,
                7 => MAX_PDF,
                8 => 4096,
                _ => return Err(format!("unknown record tag {tag} in a {} request", kind.name())),
            };
            if len > cap {
                return Err(format!("record {tag} has {len} bytes, more than {cap}"));
            }
            match tag {
                0 => {
                    let pdf = pdf.ok_or("request without a PDF")?;
                    return Ok(PdfJob { kind, limits: limits.unwrap_or_default(), pdf });
                }
                7 if pdf.is_none() => pdf = Some(record_body(r, 7, len)?),
                8 if limits.is_none() => {
                    let s = String::from_utf8(record_body(r, 8, len)?).map_err(|_| "limits are not UTF-8")?;
                    limits = Some(PdfLimits::decode(&s)?);
                }
                _ => return Err(format!("record {tag} twice")),
            }
        }
        Err("request without an end record".into())
    }
}

/// The helper's answer to a PDF request: the page list.
pub fn write_items(w: &mut impl Write, items: &[Vec<u8>]) -> io::Result<()> {
    w.write_all(ITEMS_MAGIC)?;
    w.write_all(&(items.len() as u32).to_le_bytes())?;
    for it in items {
        w.write_all(&(it.len() as u64).to_le_bytes())?;
        w.write_all(it)?;
    }
    w.flush()
}

/// Reads a page list: at most `max_count` items and `max_total` bytes, nothing after it.
pub fn read_items(mut b: &[u8], max_count: u32, max_total: u64) -> Result<Vec<Vec<u8>>, String> {
    let mut magic = [0u8; 7];
    b.read_exact(&mut magic).map_err(|_| "page list without a header")?;
    if &magic != ITEMS_MAGIC {
        return Err("not a page list".into());
    }
    let mut n = [0u8; 4];
    b.read_exact(&mut n).map_err(|_| "page list without a count")?;
    let n = u32::from_le_bytes(n);
    if n > max_count {
        return Err(format!("page list with {n} items, more than {max_count}"));
    }
    let mut out = Vec::with_capacity(n as usize);
    let mut total = 0u64;
    for i in 0..n {
        let mut len = [0u8; 8];
        b.read_exact(&mut len).map_err(|_| format!("page list item {i} without a length"))?;
        let len = u64::from_le_bytes(len);
        total = total.saturating_add(len);
        if total > max_total || len > b.len() as u64 {
            return Err(format!("page list item {i} has {len} bytes, more than is left or allowed"));
        }
        let (it, rest) = b.split_at(len as usize);
        out.push(it.to_vec());
        b = rest;
    }
    if !b.is_empty() {
        return Err("trailing bytes after the page list".into());
    }
    Ok(out)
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
        Request::read_rest(None, r)
    }

    /// The records after the magic; `first`: a record header already read.
    fn read_rest(mut first: Option<[u8; 9]>, r: &mut impl Read) -> Result<Request, String> {
        let mut req = Request::default();
        let mut total = 0u64;
        let (mut have_meta, mut have_template) = (false, false);
        for _ in 0..MAX_RECORDS {
            let (tag, len) = match first.take() {
                Some(h) => split_head(h),
                None => record_head(r)?,
            };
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
            let buf = record_body(r, tag, len)?;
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

    fn pdf_job(kind: PdfKind) -> PdfJob {
        let mut limits = PdfLimits::default();
        limits.max_pages = 3;
        limits.time_budget_ms = 1234;
        PdfJob { kind, limits, pdf: b"%PDF-1.7 not really".to_vec() }
    }

    #[test]
    fn pdf_jobs_round_trip_and_render_requests_still_parse_as_jobs() {
        for kind in [PdfKind::Text, PdfKind::Pages] {
            let mut buf = Vec::new();
            pdf_job(kind).write_to(&mut buf).unwrap();
            assert_eq!(Job::read_from(&mut &buf[..]).unwrap(), Job::Pdf(pdf_job(kind)));
            // The render-only reader refuses a PDF job (an old helper answers EXIT_REQUEST, not garbage).
            assert!(Request::read_from(&mut &buf[..]).unwrap_err().contains("unknown record tag 6"));
            for cut in [8, 17, 30, buf.len() - 1] {
                assert!(Job::read_from(&mut &buf[..cut]).is_err(), "cut at {cut}");
            }
        }
        let mut buf = Vec::new();
        sample().write_to(&mut buf).unwrap();
        assert_eq!(Job::read_from(&mut &buf[..]).unwrap(), Job::Render(sample()));
    }

    #[test]
    fn pdf_job_limits_are_checked_and_the_pdf_is_bounded() {
        assert!(PdfLimits::decode("max_pages=0\n").unwrap_err().contains("outside 1..="));
        assert!(PdfLimits::decode("dpi=5000\n").is_err());
        assert!(PdfLimits::decode("nope=1\n").unwrap_err().contains("unknown limit nope"));
        assert_eq!(PdfLimits::decode(&PdfLimits::default().encode()).unwrap(), PdfLimits::default());
        let mut buf = MAGIC.to_vec();
        buf.push(6);
        buf.extend_from_slice(&5u64.to_le_bytes());
        buf.extend_from_slice(b"pages");
        buf.push(7);
        buf.extend_from_slice(&(MAX_PDF + 1).to_le_bytes());
        let err = Job::read_from(&mut &buf[..]).unwrap_err();
        assert!(err.contains("more than 67108864"), "{err}");
    }

    #[test]
    fn page_lists_are_bounded() {
        let items = vec![b"page one".to_vec(), Vec::new(), vec![0xff; 3]];
        let mut buf = Vec::new();
        write_items(&mut buf, &items).unwrap();
        assert_eq!(read_items(&buf, 3, 11).unwrap(), items);
        assert!(read_items(&buf, 2, 100).unwrap_err().contains("3 items, more than 2"));
        assert!(read_items(&buf, 3, 10).is_err());
        assert!(read_items(&buf[..buf.len() - 1], 3, 100).is_err());
        let mut more = buf.clone();
        more.push(0);
        assert!(read_items(&more, 3, 100).unwrap_err().contains("trailing"));
        // A length larger than the buffer is refused before anything is allocated.
        let mut lie = ITEMS_MAGIC.to_vec();
        lie.extend_from_slice(&1u32.to_le_bytes());
        lie.extend_from_slice(&u64::MAX.to_le_bytes());
        assert!(read_items(&lie, 3, u64::MAX).is_err());
    }
}
