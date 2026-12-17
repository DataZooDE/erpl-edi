//! Dev-only tools for the LLM test set (ADR 0010, "Stripping and scans"). Not shipped, not linked into the extension
//! (CMakeLists.txt imports only `erpl-edi-rs` through corrosion).
//!
//! [`strip`] removes the embedded e-invoice from a hybrid PDF (Factur-X, ZUGFeRD 1/2, XRechnung, Order-X) so the PDF
//! reads as a plain PDF: the invoice file specs leave `/Names /EmbeddedFiles` and every `/AF` array, the file spec and
//! embedded-file objects are pruned with every other unreferenced object, and the Factur-X/ZUGFeRD XMP extension schema
//! and its properties leave the catalog's metadata stream. Pages, fonts, text and other attachments are untouched.
//! The output is reproducible: `/ID` is the SHA-256 of the input, the trailer is rebuilt from `/Root` and `/Info`
//! only, objects are written in object-number order with a classic xref table, and nothing time-based is added.

use std::collections::BTreeSet;

use lopdf::xref::XrefType;
use lopdf::{decode_text_string, Dictionary, Document, Object, ObjectId, StringFormat};
use sha2::{Digest, Sha256};

/// The attachment names the reader treats as an e-invoice (src/edi/edi_document.cpp, `IsEinvoiceAttachmentName`),
/// compared case-insensitively (so `ZUGFeRD-invoice.xml` matches).
pub const EINVOICE_NAMES: [&str; 4] = ["factur-x.xml", "zugferd-invoice.xml", "xrechnung.xml", "order-x.xml"];

/// XMP namespaces of the Factur-X / ZUGFeRD / Order-X PDF/A extension schemas (`fx:`, `zf:`), by prefix:
/// `urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#`, `urn:ferd:pdfa:CrossIndustryDocument:invoice:1p0#`,
/// `urn:ferd:pdfa:invoice:rc#`, `urn:zugferd:pdfa:CrossIndustryDocument:invoice:2p0#`, ...
pub const EINVOICE_XMP_NS: [&str; 4] = ["urn:factur-x:", "urn:ferd:", "urn:zugferd:", "urn:order-x:"];

const RDF_NS: &str = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
const PDFA_SCHEMA_NS: &str = "http://www.aiim.org/pdfa/ns/schema#";

/// What happened to the catalog's XMP metadata.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum XmpOutcome {
    /// No metadata stream, or one without an e-invoice namespace: left as it was.
    Untouched,
    /// The e-invoice schema and properties were removed; the stream is now written unfiltered.
    Stripped,
    /// The metadata names an e-invoice namespace but could not be rewritten safely; it was left as it was
    /// (it carries the document type, file name, version and profile, no invoice data).
    Kept(String),
}

#[derive(Debug, Clone)]
pub struct StripReport {
    /// Names of the removed attachments, in name-tree order.
    pub removed: Vec<String>,
    pub xmp: XmpOutcome,
    /// Number of objects pruned (the invoice file specs and streams plus anything that was already unreferenced).
    pub pruned: usize,
}

/// Is this attachment one the reader would take as the e-invoice? Mirrors `ParseDocuments` in
/// src/edi/edi_document.cpp: a well-known name, or any `.xml` with `/AFRelationship /Alternative` or `/Data`.
pub fn is_einvoice_attachment(name: &str, relationship: Option<&str>) -> bool {
    let n = name.to_ascii_lowercase();
    EINVOICE_NAMES.contains(&n.as_str())
        || (n.len() > 4 && n.ends_with(".xml") && matches!(relationship, Some("Alternative") | Some("Data")))
}

fn resolve<'a>(doc: &'a Document, obj: &'a Object) -> Option<&'a Object> {
    match obj {
        Object::Reference(id) => doc.get_object(*id).ok(),
        o => Some(o),
    }
}

fn text(obj: Option<&Object>) -> Option<String> {
    obj.and_then(|o| decode_text_string(o).ok())
}

/// Checks the names under which a file spec may be presented (name-tree key, /UF, /F) with its /AFRelationship.
fn filespec_is_invoice(doc: &Document, key: Option<&Object>, spec: &Object) -> bool {
    let Some(Object::Dictionary(d)) = resolve(doc, spec) else {
        return text(key).is_some_and(|n| is_einvoice_attachment(&n, None));
    };
    let rel = d.get(b"AFRelationship").and_then(Object::as_name).ok().map(|n| String::from_utf8_lossy(n).into_owned());
    [key, d.get(b"UF").ok(), d.get(b"F").ok()]
        .into_iter()
        .filter_map(text)
        .any(|n| is_einvoice_attachment(&n, rel.as_deref()))
}

/// Flattens a name tree into (key, value) pairs, in tree order. Bounded against cycles and deep trees.
fn collect_names(
    doc: &Document, node: &Object, depth: usize, seen: &mut BTreeSet<ObjectId>, out: &mut Vec<(Object, Object)>,
) -> Result<(), String> {
    if depth > 32 {
        return Err("EmbeddedFiles name tree deeper than 32 levels".into());
    }
    if let Object::Reference(id) = node {
        if !seen.insert(*id) {
            return Err("EmbeddedFiles name tree has a cycle".into());
        }
    }
    let Some(Object::Dictionary(d)) = resolve(doc, node) else {
        return Err("EmbeddedFiles name tree node is not a dictionary".into());
    };
    if let Ok(names) = d.get(b"Names") {
        let Some(Object::Array(a)) = resolve(doc, names) else {
            return Err("EmbeddedFiles /Names is not an array".into());
        };
        for pair in a.chunks(2) {
            if let [k, v] = pair {
                out.push((k.clone(), v.clone()));
            }
        }
    }
    if let Ok(kids) = d.get(b"Kids") {
        let Some(Object::Array(a)) = resolve(doc, kids) else {
            return Err("EmbeddedFiles /Kids is not an array".into());
        };
        for kid in a.clone() {
            collect_names(doc, &kid, depth + 1, seen, out)?;
        }
    }
    Ok(())
}

/// Applies `f` to the dictionary under `key` of object `holder`, where it lives (inline or behind one reference).
fn with_dict<R>(doc: &mut Document, holder: ObjectId, key: &[u8], f: impl FnOnce(&mut Dictionary) -> R) -> Option<R> {
    let target = doc.get_dictionary(holder).ok()?.get(key).ok()?.clone();
    match target {
        Object::Reference(id) => doc.get_dictionary_mut(id).ok().map(f),
        Object::Dictionary(_) => match doc.get_dictionary_mut(holder).ok()?.get_mut(key).ok()? {
            Object::Dictionary(d) => Some(f(d)),
            _ => None,
        },
        _ => None,
    }
}

/// Removes the embedded e-invoice from `input` (see the crate docs). Fails when the PDF cannot be loaded, is
/// encrypted, or has no embedded e-invoice.
pub fn strip(input: &[u8]) -> Result<(Vec<u8>, StripReport), String> {
    let mut doc = Document::load_mem(input).map_err(|e| format!("cannot load the PDF: {e}"))?;
    if doc.was_encrypted() || doc.is_encrypted() {
        return Err("the PDF is encrypted; refusing to write a decrypted copy".into());
    }
    let root = doc
        .trailer
        .get(b"Root")
        .and_then(Object::as_reference)
        .map_err(|_| "the trailer has no /Root reference".to_string())?;
    let catalog = doc.get_dictionary(root).map_err(|_| "/Root is not a dictionary".to_string())?.clone();

    // 1. The EmbeddedFiles name tree, flattened, split into invoice and other attachments.
    let mut pairs = Vec::new();
    let names_dict = catalog.get(b"Names").ok().and_then(|n| match resolve(&doc, n) {
        Some(Object::Dictionary(d)) => Some(d.clone()),
        _ => None,
    });
    if let Some(ef) = names_dict.as_ref().and_then(|d| d.get(b"EmbeddedFiles").ok()) {
        collect_names(&doc, ef, 0, &mut BTreeSet::new(), &mut pairs)?;
    }
    let mut removed = Vec::new();
    let mut removed_ids = BTreeSet::new();
    let mut kept = Vec::new();
    for (k, v) in &pairs {
        if filespec_is_invoice(&doc, Some(k), v) {
            removed.push(text(Some(k)).unwrap_or_default());
            if let Object::Reference(id) = v {
                removed_ids.insert(*id);
            }
        } else {
            kept.push(k.clone());
            kept.push(v.clone());
        }
    }

    // 2. Catalog /AF entries that are invoice file specs (also one missing from the name tree).
    let af = catalog.get(b"AF").ok().and_then(|a| match resolve(&doc, a) {
        Some(Object::Array(a)) => Some(a.clone()),
        _ => None,
    });
    let mut af_kept = Vec::new();
    for e in af.iter().flatten() {
        if filespec_is_invoice(&doc, None, e) {
            if let Object::Reference(id) = e {
                if removed_ids.insert(*id) {
                    removed.push(format!("(only in /AF) object {} {}", id.0, id.1));
                }
            }
        } else if !matches!(e, Object::Reference(id) if removed_ids.contains(id)) {
            af_kept.push(e.clone());
        }
    }
    if removed.is_empty() {
        return Err("no embedded e-invoice found (nothing to strip)".into());
    }

    // 3. The name tree becomes one flat leaf (a removed key can change /Limits; a flat leaf needs none).
    if names_dict.is_some() && kept.len() != pairs.len() * 2 {
        let empty_names = with_dict(&mut doc, root, b"Names", |names| {
            if kept.is_empty() {
                names.remove(b"EmbeddedFiles");
            } else {
                let leaf = Dictionary::from_iter(vec![("Names", Object::Array(kept.clone()))]);
                names.set("EmbeddedFiles", Object::Dictionary(leaf));
            }
            names.is_empty()
        });
        if empty_names == Some(true) {
            doc.get_dictionary_mut(root).unwrap().remove(b"Names");
        }
    }

    // 4. The catalog /AF array, where it lives (inline, or an indirect array object).
    if let Some(af) = af {
        if af_kept.len() != af.len() {
            let target = doc.get_dictionary(root).unwrap().get(b"AF").unwrap().clone();
            match (target, af_kept.is_empty()) {
                (_, true) => {
                    doc.get_dictionary_mut(root).unwrap().remove(b"AF");
                }
                (Object::Reference(id), false) => {
                    doc.objects.insert(id, Object::Array(af_kept));
                }
                (_, false) => doc.get_dictionary_mut(root).unwrap().set("AF", Object::Array(af_kept)),
            }
        }
    }

    // 5. Any other reference to a removed file spec (a page /AF, an annotation): dropped from its array or dict.
    for id in &removed_ids {
        doc.delete_object(*id);
    }

    // 6. XMP: the Factur-X / ZUGFeRD extension schema and properties.
    let mut xmp = XmpOutcome::Untouched;
    if let Ok(Object::Reference(mid)) = doc.get_dictionary(root).unwrap().get(b"Metadata").cloned() {
        if let Ok(Object::Stream(s)) = doc.get_object_mut(mid) {
            match s.decompressed_content() {
                Ok(bytes) => match String::from_utf8(bytes) {
                    Ok(x) => match strip_xmp(&x) {
                        Ok(Some(new)) => {
                            s.set_plain_content(new.into_bytes());
                            xmp = XmpOutcome::Stripped;
                        }
                        Ok(None) => {}
                        Err(why) => xmp = XmpOutcome::Kept(why),
                    },
                    Err(e) => {
                        if EINVOICE_XMP_NS.iter().any(|ns| e.as_bytes().windows(ns.len()).any(|w| w == ns.as_bytes())) {
                            xmp = XmpOutcome::Kept("metadata is not UTF-8".into());
                        }
                    }
                },
                Err(e) => xmp = XmpOutcome::Kept(format!("metadata stream cannot be decoded: {e}")),
            }
        }
    }

    // 7. Prune, rebuild the trailer, write deterministically.
    let pruned = doc.prune_objects().len();
    // /Size = highest object number + 1 (qpdf warns otherwise; pruned xref/object streams were the highest here).
    doc.max_id = doc.objects.keys().map(|k| k.0).max().unwrap_or(0);
    let mut trailer = Dictionary::new();
    trailer.set("Root", Object::Reference(root));
    match doc.trailer.get(b"Info") {
        Ok(Object::Reference(i)) if doc.objects.contains_key(i) => trailer.set("Info", Object::Reference(*i)),
        Ok(d @ Object::Dictionary(_)) => trailer.set("Info", d.clone()),
        _ => {}
    }
    let id = Object::String(Sha256::digest(input).to_vec(), StringFormat::Hexadecimal);
    trailer.set("ID", Object::Array(vec![id.clone(), id]));
    doc.trailer = trailer;
    doc.reference_table.cross_reference_type = XrefType::CrossReferenceTable;
    let mut out = Vec::new();
    doc.save_to(&mut out).map_err(|e| format!("cannot write the PDF: {e}"))?;
    Ok((out, StripReport { removed, xmp, pruned }))
}

fn is_einvoice_ns(uri: &str) -> bool {
    EINVOICE_XMP_NS.iter().any(|p| uri.starts_with(p))
}

fn mentions_einvoice_ns(s: &str) -> bool {
    EINVOICE_XMP_NS.iter().any(|p| s.contains(p))
}

/// Removes the e-invoice parts of an XMP packet: an `rdf:Description` whose properties are all in an e-invoice
/// namespace (otherwise just those properties), the `pdfaExtension:schemas` entry (`rdf:li`) whose
/// `pdfaSchema:namespaceURI` is an e-invoice namespace, and the `xmlns:` declarations of those namespaces.
/// `Ok(None)`: nothing to remove. `Err`: the packet mentions an e-invoice namespace but the result would not be
/// well-formed or would still mention one, so the caller keeps the original.
pub fn strip_xmp(xmp: &str) -> Result<Option<String>, String> {
    if !mentions_einvoice_ns(xmp) {
        return Ok(None);
    }
    let tree = roxmltree::Document::parse(xmp).map_err(|e| format!("metadata is not well-formed XML: {e}"))?;
    let in_ns = |ns: Option<&str>| ns.is_some_and(is_einvoice_ns);
    let mut cut: Vec<std::ops::Range<usize>> = Vec::new();
    for n in tree.descendants().filter(|n| n.is_element()) {
        let tag = n.tag_name();
        if tag.namespace() == Some(RDF_NS) && tag.name() == "Description" {
            let children: Vec<_> = n.children().filter(|c| c.is_element()).collect();
            let attrs: Vec<_> = n.attributes().filter(|a| a.namespace() != Some(RDF_NS)).collect();
            let all = children.iter().all(|c| in_ns(c.tag_name().namespace())) && attrs.iter().all(|a| in_ns(a.namespace()));
            if all && !(children.is_empty() && attrs.is_empty()) {
                cut.push(n.range());
            } else {
                cut.extend(children.iter().filter(|c| in_ns(c.tag_name().namespace())).map(|c| c.range()));
                cut.extend(attrs.iter().filter(|a| in_ns(a.namespace())).map(|a| a.range()));
            }
        } else if tag.namespace() == Some(RDF_NS) && tag.name() == "li" {
            // The schema entry is the li itself (rdf:parseType="Resource") or one rdf:Description inside it; its
            // pdfaSchema:namespaceURI is a child element or an attribute.
            let schema_uri = |e: roxmltree::Node| {
                e.attribute((PDFA_SCHEMA_NS, "namespaceURI")).map(str::to_string).or_else(|| {
                    e.children()
                        .find(|c| c.tag_name().namespace() == Some(PDFA_SCHEMA_NS) && c.tag_name().name() == "namespaceURI")
                        .and_then(|c| c.text().map(str::to_string))
                })
            };
            let mut entries = vec![n];
            entries.extend(n.children().filter(|c| c.tag_name().namespace() == Some(RDF_NS) && c.tag_name().name() == "Description"));
            if entries.into_iter().filter_map(schema_uri).any(|t| is_einvoice_ns(t.trim())) {
                cut.push(n.range());
            }
        }
    }
    // Namespace declarations of the e-invoice namespaces, wherever they are: xmlns:p="urn:..." (either quote).
    let mut pos = 0;
    while let Some(off) = xmp[pos..].find("xmlns:") {
        let start = pos + off;
        pos = start + 6;
        let Some(eq) = xmp[start..].find('=').map(|e| start + e) else { break };
        let after = xmp[eq + 1..].trim_start();
        let vstart = xmp.len() - after.len() + 1;
        let Some(q) = after.chars().next().filter(|c| *c == '"' || *c == '\'') else { continue };
        if let Some(vlen) = xmp[vstart..].find(q) {
            if is_einvoice_ns(&xmp[vstart..vstart + vlen]) {
                cut.push(start..vstart + vlen + 1);
            }
        }
    }
    // Take leading blanks with a removed range: the whole line for an element alone on it, the separating space
    // for an attribute.
    let bytes = xmp.as_bytes();
    for r in cut.iter_mut() {
        let mut s = r.start;
        while s > 0 && (bytes[s - 1] == b' ' || bytes[s - 1] == b'\t') {
            s -= 1;
        }
        if s > 0 && bytes[s - 1] == b'\n' {
            r.start = s - 1;
        } else if bytes[r.start] != b'<' {
            r.start = s;
        }
    }
    cut.sort_by_key(|r| (r.start, std::cmp::Reverse(r.end)));
    let mut out = String::with_capacity(xmp.len());
    let mut at = 0;
    for r in cut {
        if r.start < at {
            continue; // nested in a range already removed
        }
        out.push_str(&xmp[at..r.start]);
        at = r.end;
    }
    out.push_str(&xmp[at..]);
    if mentions_einvoice_ns(&out) {
        return Err("an e-invoice namespace remains after rewriting the metadata".into());
    }
    roxmltree::Document::parse(&out).map_err(|e| format!("rewritten metadata is not well-formed: {e}"))?;
    Ok(Some(out))
}

#[cfg(test)]
mod tests {
    use super::*;

    // Hand-written packets in the two layouts seen in the corpus: element properties (factur-x python lib,
    // Mustang) and attribute properties with the namespace declared on rdf:RDF. Expected outputs written by hand.
    const ELEMENTS: &str = r#"<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/">
  <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
    <rdf:Description xmlns:dc="http://purl.org/dc/elements/1.1/" rdf:about="">
      <dc:format>application/pdf</dc:format>
    </rdf:Description>
    <rdf:Description xmlns:pdfaExtension="http://www.aiim.org/pdfa/ns/extension/" xmlns:pdfaSchema="http://www.aiim.org/pdfa/ns/schema#" rdf:about="">
      <pdfaExtension:schemas>
        <rdf:Bag>
          <rdf:li rdf:parseType="Resource">
            <pdfaSchema:namespaceURI>http://example.org/other#</pdfaSchema:namespaceURI>
          </rdf:li>
          <rdf:li rdf:parseType="Resource">
            <pdfaSchema:namespaceURI>urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#</pdfaSchema:namespaceURI>
            <pdfaSchema:property><rdf:Seq><rdf:li rdf:parseType="Resource"><x:n>DocumentFileName</x:n></rdf:li></rdf:Seq></pdfaSchema:property>
          </rdf:li>
        </rdf:Bag>
      </pdfaExtension:schemas>
    </rdf:Description>
    <rdf:Description xmlns:fx="urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#" rdf:about="">
      <fx:DocumentType>INVOICE</fx:DocumentType>
    </rdf:Description>
  </rdf:RDF>
</x:xmpmeta>
<?xpacket end="w"?>"#;

    const ELEMENTS_STRIPPED: &str = r#"<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/">
  <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
    <rdf:Description xmlns:dc="http://purl.org/dc/elements/1.1/" rdf:about="">
      <dc:format>application/pdf</dc:format>
    </rdf:Description>
    <rdf:Description xmlns:pdfaExtension="http://www.aiim.org/pdfa/ns/extension/" xmlns:pdfaSchema="http://www.aiim.org/pdfa/ns/schema#" rdf:about="">
      <pdfaExtension:schemas>
        <rdf:Bag>
          <rdf:li rdf:parseType="Resource">
            <pdfaSchema:namespaceURI>http://example.org/other#</pdfaSchema:namespaceURI>
          </rdf:li>
        </rdf:Bag>
      </pdfaExtension:schemas>
    </rdf:Description>
  </rdf:RDF>
</x:xmpmeta>
<?xpacket end="w"?>"#;

    #[test]
    fn element_layout_loses_schema_and_properties_only() {
        assert_eq!(strip_xmp(ELEMENTS).unwrap().unwrap(), ELEMENTS_STRIPPED);
    }

    #[test]
    fn attribute_layout_with_namespace_on_rdf() {
        let x = r#"<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#" xmlns:zf='urn:ferd:pdfa:invoice:rc#' xmlns:pdf="http://ns.adobe.com/pdf/1.3/"><rdf:Description rdf:about="" zf:DocumentType="INVOICE" zf:Version="RC"/><rdf:Description rdf:about="" pdf:Producer="P" zf:ConformanceLevel="BASIC"/></rdf:RDF>"#;
        assert_eq!(
            strip_xmp(x).unwrap().unwrap(),
            r#"<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#" xmlns:pdf="http://ns.adobe.com/pdf/1.3/"><rdf:Description rdf:about="" pdf:Producer="P"/></rdf:RDF>"#
        );
    }

    #[test]
    fn compact_layout_one_description_with_attribute_schema() {
        // iText layout (corpus-zf2 FX-With-UBL-REC50304330.pdf): all properties as attributes of one Description,
        // the extension schema as an rdf:Description with attributes inside the rdf:li.
        let x = r#"<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
  <rdf:Description rdf:about=""
      xmlns:pdfaExtension="http://www.aiim.org/pdfa/ns/extension/"
      xmlns:pdfaSchema="http://www.aiim.org/pdfa/ns/schema#"
      xmlns:fx="urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#"
      xmlns:pdf="http://ns.adobe.com/pdf/1.3/"
    fx:DocumentType="INVOICE"
    pdf:Producer="P">
    <pdfaExtension:schemas>
      <rdf:Bag>
        <rdf:li>
          <rdf:Description pdfaSchema:namespaceURI="urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#" pdfaSchema:prefix="fx"/>
        </rdf:li>
      </rdf:Bag>
    </pdfaExtension:schemas>
  </rdf:Description>
</rdf:RDF>"#;
        let want = r#"<rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
  <rdf:Description rdf:about=""
      xmlns:pdfaExtension="http://www.aiim.org/pdfa/ns/extension/"
      xmlns:pdfaSchema="http://www.aiim.org/pdfa/ns/schema#"
      xmlns:pdf="http://ns.adobe.com/pdf/1.3/"
    pdf:Producer="P">
    <pdfaExtension:schemas>
      <rdf:Bag>
      </rdf:Bag>
    </pdfaExtension:schemas>
  </rdf:Description>
</rdf:RDF>"#;
        assert_eq!(strip_xmp(x).unwrap().unwrap(), want);
    }

    #[test]
    fn packet_without_einvoice_namespace_is_untouched() {
        assert_eq!(strip_xmp("<a/>").unwrap(), None);
    }

    #[test]
    fn unparseable_packet_with_einvoice_namespace_is_kept() {
        assert!(strip_xmp("<a xmlns:fx=\"urn:factur-x:x#\">").is_err());
    }

    #[test]
    fn attachment_names_follow_the_reader() {
        assert!(is_einvoice_attachment("ZUGFeRD-invoice.xml", None));
        assert!(is_einvoice_attachment("XRECHNUNG.XML", Some("Unspecified")));
        assert!(is_einvoice_attachment("invoice-123.xml", Some("Alternative")));
        assert!(is_einvoice_attachment("ubl.xml", Some("Data")));
        assert!(!is_einvoice_attachment("invoice-123.xml", Some("Supplement")));
        assert!(!is_einvoice_attachment("Bon_de_livraison.pdf", Some("Data")));
        assert!(!is_einvoice_attachment(".xml", Some("Data")));
    }
}
