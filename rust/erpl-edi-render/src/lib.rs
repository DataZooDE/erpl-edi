//! The Typst world and render step shared by the in-process path (erpl-edi-rs, bundled template) and the guarded
//! helper process (erpl-edi-render-helper, own templates). ADR 0007 decisions 4-6.
//!
//! The world holds exactly: one main source, the fonts it is given, and the virtual files it is given (the logo).
//! There is no file system, no network, no package loading, and `today()` is `None`. Invoice data reaches the
//! template only through `sys.inputs` (strings), never as source text.
//!
//! The PDF produced here is page content only, PDF/A-3b, with no attachment: packaging (the XML attachment and the
//! Factur-X XMP) is done by trusted code in erpl-edi-rs afterwards (decision 2).

pub mod frame;
pub mod pdf;

use typst::diag::{FileError, FileResult, SourceDiagnostic};
use typst::foundations::{Bytes, Datetime, Dict, Duration, Smart, Str, Value};
use typst::syntax::{FileId, RootedPath, Source, VirtualPath, VirtualRoot};
use typst::text::{Font, FontBook};
use typst::utils::LazyHash;
use typst::{Library, LibraryExt, World, WorldExt};
use typst_pdf::{PdfOptions, PdfStandard, PdfStandards, Timestamp};

pub use typst::comemo;
pub use typst::foundations::Bytes as TypstBytes;
pub use typst::text::Font as TypstFont;

/// Path of the main source inside the world.
pub const MAIN_PATH: &str = "/main.typ";

/// One render request.
pub struct Page<'a> {
    /// Typst source of the template.
    pub template: &'a str,
    /// `sys.inputs` (all strings).
    pub inputs: Vec<(String, String)>,
    /// Virtual files by absolute path, e.g. ("/logo.png", bytes).
    pub files: Vec<(String, Bytes)>,
    /// The fonts of the world, in fallback order.
    pub fonts: Vec<Font>,
    /// PDF document identifier (trailer /ID and xmpMM:DocumentID).
    pub ident: String,
    /// Creation and modification date (midnight UTC).
    pub date: (i32, u8, u8),
}

/// Why a render failed.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RenderError {
    /// The template does not compile or fails at run time (Typst diagnostics, with line numbers).
    Template(String),
    /// krilla refused the export under PDF/A-3b because a character has no glyph in the chosen font.
    Glyph { text: String, message: String },
    /// Any other export failure.
    Export(String),
}

/// A rendered page PDF.
pub struct Rendered {
    pub pdf: Vec<u8>,
    pub pages: usize,
}

/// Parses all faces of a font file.
pub fn fonts_from(data: Bytes) -> Vec<Font> {
    Font::iter(data).collect()
}

struct InvoiceWorld {
    library: LazyHash<Library>,
    book: LazyHash<FontBook>,
    fonts: Vec<Font>,
    main: Source,
    files: Vec<(FileId, Bytes)>,
}

fn file_id(path: &str) -> Option<FileId> {
    Some(RootedPath::new(VirtualRoot::Project, VirtualPath::new(path).ok()?).intern())
}

impl World for InvoiceWorld {
    fn library(&self) -> &LazyHash<Library> {
        &self.library
    }
    fn book(&self) -> &LazyHash<FontBook> {
        &self.book
    }
    fn main(&self) -> FileId {
        self.main.id()
    }
    fn source(&self, id: FileId) -> FileResult<Source> {
        if id == self.main.id() {
            Ok(self.main.clone())
        } else {
            Err(FileError::AccessDenied)
        }
    }
    fn file(&self, id: FileId) -> FileResult<Bytes> {
        self.files
            .iter()
            .find(|(f, _)| *f == id)
            .map(|(_, b)| b.clone())
            .ok_or(FileError::AccessDenied)
    }
    fn font(&self, index: usize) -> Option<Font> {
        self.fonts.get(index).cloned()
    }
    fn today(&self, _: Option<Duration>) -> Option<Datetime> {
        None
    }
}

impl InvoiceWorld {
    fn describe(&self, diags: &[SourceDiagnostic]) -> String {
        let mut out: Vec<String> = Vec::new();
        for d in diags.iter().take(5) {
            let mut s = String::new();
            let in_main = d.span.id() == Some(self.main.id());
            if let (true, Some(range)) = (in_main, WorldExt::range(self, d.span)) {
                let lines = self.main.lines();
                if let Some(line) = lines.byte_to_line(range.start) {
                    let col = lines.byte_to_column(range.start).unwrap_or(0);
                    s.push_str(&format!("line {}:{}: ", line + 1, col + 1));
                }
            }
            s.push_str(&d.message);
            for h in &d.hints {
                s.push_str(&format!(" (hint: {})", h.v));
            }
            out.push(s);
        }
        if diags.len() > 5 {
            out.push(format!("and {} more", diags.len() - 5));
        }
        out.join("; ")
    }
}

/// Renders `page` to a PDF/A-3b without attachments.
pub fn render(page: Page<'_>) -> Result<Rendered, RenderError> {
    let mut inputs = Dict::new();
    for (k, v) in page.inputs {
        inputs.insert(Str::from(k.as_str()), Value::Str(Str::from(v.as_str())));
    }
    let main_id = file_id(MAIN_PATH).expect("a valid main path");
    let mut files = Vec::with_capacity(page.files.len());
    for (path, bytes) in page.files {
        let id = file_id(&path).ok_or_else(|| RenderError::Export(format!("invalid virtual path {path}")))?;
        files.push((id, bytes));
    }
    let world = InvoiceWorld {
        library: LazyHash::new(Library::builder().with_inputs(inputs).build()),
        book: LazyHash::new(FontBook::from_fonts(&page.fonts)),
        fonts: page.fonts,
        main: Source::new(main_id, page.template.to_string()),
        files,
    };
    let compiled = typst::compile::<typst_layout::PagedDocument>(&world);
    let doc = compiled.output.map_err(|e| RenderError::Template(world.describe(&e)))?;
    let pages = doc.pages().len();
    let (y, m, d) = page.date;
    let dt = Datetime::from_ymd_hms(y, m, d, 0, 0, 0)
        .ok_or_else(|| RenderError::Export(format!("invalid date {y}-{m}-{d}")))?;
    let opts = PdfOptions {
        ident: Smart::Custom(page.ident),
        creator: Smart::Custom(Some("erpl_edi".into())),
        timestamp: Some(Timestamp::new_utc(dt)),
        standards: PdfStandards::new(&[PdfStandard::A_3b]).map_err(|e| RenderError::Export(e.message().to_string()))?,
        ..PdfOptions::default()
    };
    let pdf = typst_pdf::pdf(&doc, &opts).map_err(|e| {
        if let Some(g) = e.iter().find(|d| d.message.contains("could not be displayed with font")) {
            let text = g.message.split('"').nth(1).unwrap_or("").to_string();
            RenderError::Glyph { text, message: g.message.to_string() }
        } else {
            RenderError::Export(world.describe(&e))
        }
    })?;
    Ok(Rendered { pdf, pages })
}
