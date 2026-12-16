//! Packaging the page PDF into a ZUGFeRD / Factur-X PDF/A-3b (ADR 0007 decision 2). Trusted code, not the template:
//! the CII XML is attached under the profile's name with AFRelationship /Alternative and mime text/xml, the Factur-X
//! PDF/A extension schema and fx: properties go into the XMP, and the result is checked before it leaves.
//!
//! Profile table (ZUGFeRD 2.3 / Factur-X 1.07): en16931 → factur-x.xml, "EN 16931"; xrechnung → xrechnung.xml,
//! "XRECHNUNG"; extended → factur-x.xml, "EXTENDED"; fx:DocumentType INVOICE, fx:Version 1.0.

use lopdf::{Dictionary, Document, Object, ObjectId, Stream, StringFormat};

use crate::options::Profile;

pub const FX_NS: &str = "urn:factur-x:pdfa:CrossIndustryDocument:invoice:1p0#";
const PDFAID_NS: &str = "http://www.aiim.org/pdfa/ns/id/";

fn fx_parts(file_name: &str, level: &str) -> (String, String) {
    let prop = |name: &str, desc: &str| {
        format!(
            "<rdf:li rdf:parseType=\"Resource\"><pdfaProperty:name>{name}</pdfaProperty:name>\
             <pdfaProperty:valueType>Text</pdfaProperty:valueType><pdfaProperty:category>external</pdfaProperty:category>\
             <pdfaProperty:description>{desc}</pdfaProperty:description></rdf:li>"
        )
    };
    let desc = format!(
        "<rdf:Description rdf:about=\"\" xmlns:fx=\"{FX_NS}\"><fx:DocumentType>INVOICE</fx:DocumentType>\
         <fx:DocumentFileName>{file_name}</fx:DocumentFileName><fx:Version>1.0</fx:Version>\
         <fx:ConformanceLevel>{level}</fx:ConformanceLevel></rdf:Description>\n"
    );
    let schema = format!(
        "<rdf:li rdf:parseType=\"Resource\"><pdfaSchema:schema>Factur-X PDFA Extension Schema</pdfaSchema:schema>\
         <pdfaSchema:namespaceURI>{FX_NS}</pdfaSchema:namespaceURI><pdfaSchema:prefix>fx</pdfaSchema:prefix>\
         <pdfaSchema:property><rdf:Seq>{}{}{}{}</rdf:Seq></pdfaSchema:property></rdf:li>",
        prop("DocumentFileName", "The name of the embedded XML document"),
        prop("DocumentType", "The type of the hybrid document in capital letters, e.g. INVOICE or ORDER"),
        prop("Version", "The actual version of the standard applying to the embedded XML document"),
        prop("ConformanceLevel", "The conformance level of the embedded XML document"),
    );
    (desc, schema)
}

/// Adds the fx: description and its extension schema to an XMP packet.
fn patch_xmp(xmp: &str, file_name: &str, level: &str) -> Result<String, String> {
    let (desc, schema) = fx_parts(file_name, level);
    let mut out = xmp.to_string();
    if let Some(i) = out.find("<pdfaExtension:schemas>") {
        let bag = out[i..].find("<rdf:Bag>").ok_or("XMP: pdfaExtension:schemas without rdf:Bag")? + i + "<rdf:Bag>".len();
        out.insert_str(bag, &schema);
    } else {
        let ext = format!(
            "<rdf:Description rdf:about=\"\" xmlns:pdfaExtension=\"http://www.aiim.org/pdfa/ns/extension/\" \
             xmlns:pdfaSchema=\"http://www.aiim.org/pdfa/ns/schema#\" xmlns:pdfaProperty=\"http://www.aiim.org/pdfa/ns/property#\">\
             <pdfaExtension:schemas><rdf:Bag>{schema}</rdf:Bag></pdfaExtension:schemas></rdf:Description>\n"
        );
        let end = out.find("</rdf:RDF>").ok_or("XMP: no </rdf:RDF>")?;
        out.insert_str(end, &ext);
    }
    let end = out.find("</rdf:RDF>").ok_or("XMP: no </rdf:RDF>")?;
    out.insert_str(end, &desc);
    Ok(out)
}

fn pdf_date((y, m, d): (i32, u8, u8)) -> String {
    format!("D:{y:04}{m:02}{d:02}000000Z")
}

fn deref<'a>(doc: &'a Document, o: &'a Object) -> Result<&'a Object, String> {
    match o {
        Object::Reference(r) => doc.get_object(*r).map_err(|e| e.to_string()),
        other => Ok(other),
    }
}

fn metadata_id(doc: &Document) -> Result<ObjectId, String> {
    doc.catalog()
        .and_then(|c| c.get(b"Metadata"))
        .and_then(Object::as_reference)
        .map_err(|e| format!("catalog /Metadata: {e}"))
}

/// Attaches `xml` and writes the Factur-X XMP into the page PDF.
pub fn package(page_pdf: &[u8], xml: &[u8], profile: Profile, date: (i32, u8, u8)) -> Result<Vec<u8>, String> {
    let mut doc = Document::load_mem(page_pdf).map_err(|e| format!("reading the page PDF: {e}"))?;
    let name = profile.file_name();

    let mut params = Dictionary::new();
    params.set("ModDate", Object::String(pdf_date(date).into_bytes(), StringFormat::Literal));
    params.set("Size", Object::Integer(xml.len() as i64));
    let mut ef_dict = Dictionary::new();
    ef_dict.set("Type", Object::Name(b"EmbeddedFile".to_vec()));
    ef_dict.set("Subtype", Object::Name(b"text/xml".to_vec()));
    ef_dict.set("Params", Object::Dictionary(params));
    let mut ef_stream = Stream::new(ef_dict, xml.to_vec());
    ef_stream.allows_compression = false;
    let ef_id = doc.add_object(Object::Stream(ef_stream));

    let mut ef = Dictionary::new();
    ef.set("F", Object::Reference(ef_id));
    ef.set("UF", Object::Reference(ef_id));
    let mut spec = Dictionary::new();
    spec.set("Type", Object::Name(b"Filespec".to_vec()));
    spec.set("F", Object::String(name.as_bytes().to_vec(), StringFormat::Literal));
    spec.set("UF", Object::String(name.as_bytes().to_vec(), StringFormat::Literal));
    spec.set("Desc", Object::String(b"Factur-X/ZUGFeRD invoice (CII)".to_vec(), StringFormat::Literal));
    spec.set("AFRelationship", Object::Name(b"Alternative".to_vec()));
    spec.set("EF", Object::Dictionary(ef));
    let spec_id = doc.add_object(Object::Dictionary(spec));

    // Catalog /AF and /Names /EmbeddedFiles: append, so that anything a template attached stays visible to the check.
    let catalog_id = doc.trailer.get(b"Root").and_then(Object::as_reference).map_err(|e| format!("trailer /Root: {e}"))?;
    let (mut af, mut names_dict, mut ef_names) = {
        let cat = doc.get_dictionary(catalog_id).map_err(|e| e.to_string())?;
        let af = match cat.get(b"AF") {
            Ok(o) => deref(&doc, o)?.as_array().map_err(|e| format!("/AF: {e}"))?.clone(),
            Err(_) => Vec::new(),
        };
        let names = match cat.get(b"Names") {
            Ok(o) => deref(&doc, o)?.as_dict().map_err(|e| format!("/Names: {e}"))?.clone(),
            Err(_) => Dictionary::new(),
        };
        let ef_names = match names.get(b"EmbeddedFiles") {
            Ok(o) => {
                let tree = deref(&doc, o)?.as_dict().map_err(|e| format!("/EmbeddedFiles: {e}"))?;
                match tree.get(b"Names") {
                    Ok(n) => deref(&doc, n)?.as_array().map_err(|e| e.to_string())?.clone(),
                    Err(_) => Vec::new(),
                }
            }
            Err(_) => Vec::new(),
        };
        (af, names, ef_names)
    };
    af.push(Object::Reference(spec_id));
    ef_names.push(Object::String(name.as_bytes().to_vec(), StringFormat::Literal));
    ef_names.push(Object::Reference(spec_id));
    let mut tree = Dictionary::new();
    tree.set("Names", Object::Array(ef_names));
    names_dict.set("EmbeddedFiles", Object::Dictionary(tree));
    {
        let cat = doc.get_dictionary_mut(catalog_id).map_err(|e| e.to_string())?;
        cat.set("AF", Object::Array(af));
        cat.set("Names", Object::Dictionary(names_dict));
    }

    let meta = metadata_id(&doc)?;
    let stream = doc.get_object_mut(meta).and_then(Object::as_stream_mut).map_err(|e| e.to_string())?;
    if stream.dict.has(b"Filter") {
        stream.decompress().map_err(|e| e.to_string())?;
    }
    let xmp = String::from_utf8(stream.content.clone()).map_err(|_| "XMP is not UTF-8".to_string())?;
    let patched = patch_xmp(&xmp, name, profile.level())?;
    stream.set_content(patched.into_bytes());
    stream.dict.remove(b"Filter");
    stream.dict.remove(b"DecodeParms");
    stream.allows_compression = false;

    let mut out = Vec::new();
    doc.save_to(&mut out).map_err(|e| format!("writing the PDF: {e}"))?;
    Ok(out)
}

pub(crate) const RSM: &str = "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100";
pub(crate) const RAM: &str = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100";

/// The XML's GuidelineID (BT-24, rsm:ExchangedDocumentContext/ram:GuidelineSpecifiedDocumentContextParameter/ram:ID)
/// must belong to the profile (ADR 0007 decision 2): en16931 exactly urn:cen.eu:en16931:2017, extended exactly the
/// Factur-X EXTENDED id, xrechnung the KoSIT XRechnung 3.0 CIUS id or its extension id.
pub fn guideline(xml: &[u8], profile: Profile) -> Result<(), String> {
    const EN: &str = "urn:cen.eu:en16931:2017";
    const EXT: &str = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
    const XR: &str = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
    const XR_EXT: &str = "#conformant#urn:xeinkauf.de:kosit:extension:xrechnung_3.0";
    let text = std::str::from_utf8(xml).map_err(|_| "the XML is not UTF-8, so its GuidelineID cannot be read".to_string())?;
    let doc = roxmltree::Document::parse_with_options(text, roxmltree::ParsingOptions { allow_dtd: false, ..Default::default() })
        .map_err(|e| format!("the XML cannot be parsed to read its GuidelineID: {e}"))?;
    let root = doc.root_element();
    if !root.has_tag_name((RSM, "CrossIndustryInvoice")) {
        return Err("the XML is not a CII rsm:CrossIndustryInvoice, so it has no GuidelineID".into());
    }
    let ids: Vec<String> = root
        .children()
        .filter(|n| n.has_tag_name((RSM, "ExchangedDocumentContext")))
        .flat_map(|c| c.children().filter(|n| n.has_tag_name((RAM, "GuidelineSpecifiedDocumentContextParameter"))))
        .flat_map(|g| g.children().filter(|n| n.has_tag_name((RAM, "ID"))))
        .map(|n| n.text().unwrap_or("").trim().to_string())
        .collect();
    let [id] = ids.as_slice() else {
        return Err(format!("the XML has {} GuidelineIDs (BT-24); exactly one is required", ids.len()));
    };
    let ok = match profile {
        Profile::En16931 => id == EN,
        Profile::Extended => id == EXT,
        Profile::Xrechnung => id.starts_with(XR) && (id.len() == XR.len() || id[XR.len()..].starts_with(XR_EXT)),
    };
    if ok {
        Ok(())
    } else {
        Err(format!("the XML's GuidelineID (BT-24) {id:?} does not belong to profile {}", profile.level()))
    }
}

fn str_of(o: &Object) -> Option<Vec<u8>> {
    match o {
        Object::String(s, _) => Some(s.clone()),
        _ => None,
    }
}

/// The package check (decision 2): exactly one attachment, named for the profile, AFRelationship /Alternative,
/// mime text/xml, content equal to `xml`; the XMP carries the fx: values of the profile and PDF/A part 3.
pub fn check(pdf: &[u8], profile: Profile, xml: &[u8]) -> Result<(), String> {
    let doc = Document::load_mem(pdf).map_err(|e| format!("the PDF cannot be read back: {e}"))?;
    let name = profile.file_name();
    let cat = doc.catalog().map_err(|e| format!("no catalog: {e}"))?;

    let af = cat.get(b"AF").map_err(|_| "the catalog has no /AF".to_string())?;
    let af = deref(&doc, af)?.as_array().map_err(|_| "/AF is not an array".to_string())?;
    if af.len() != 1 {
        return Err(format!("the PDF has {} associated files (/AF); exactly one, the invoice XML, is allowed", af.len()));
    }
    let names = cat.get(b"Names").map_err(|_| "the catalog has no /Names".to_string())?;
    let names = deref(&doc, names)?.as_dict().map_err(|_| "/Names is not a dictionary".to_string())?;
    let tree = names.get(b"EmbeddedFiles").map_err(|_| "no /EmbeddedFiles name tree".to_string())?;
    let tree = deref(&doc, tree)?.as_dict().map_err(|_| "/EmbeddedFiles is not a dictionary".to_string())?;
    if tree.has(b"Kids") {
        return Err("the /EmbeddedFiles name tree has /Kids; only one flat entry is allowed".into());
    }
    let entries = tree.get(b"Names").map_err(|_| "/EmbeddedFiles has no /Names".to_string())?;
    let entries = deref(&doc, entries)?.as_array().map_err(|_| "/EmbeddedFiles /Names is not an array".to_string())?;
    if entries.len() != 2 {
        return Err(format!("the PDF has {} embedded files; exactly one, the invoice XML, is allowed", entries.len() / 2));
    }
    let key = str_of(&entries[0]).ok_or("embedded file key is not a string")?;
    if key != name.as_bytes() {
        return Err(format!("the embedded file is named {:?}; profile needs {name:?}", String::from_utf8_lossy(&key)));
    }
    let spec_ref = entries[1].as_reference().map_err(|_| "embedded file entry is not a reference".to_string())?;
    if af[0].as_reference().ok() != Some(spec_ref) {
        return Err("/AF and /EmbeddedFiles name different file specifications".into());
    }
    let spec = doc.get_dictionary(spec_ref).map_err(|e| e.to_string())?;
    for k in [&b"F"[..], b"UF"] {
        let v = spec.get(k).ok().and_then(str_of).ok_or_else(|| format!("file specification without /{}", String::from_utf8_lossy(k)))?;
        if v != name.as_bytes() {
            return Err(format!("file specification /{} is {:?}; profile needs {name:?}", String::from_utf8_lossy(k), String::from_utf8_lossy(&v)));
        }
    }
    match spec.get(b"AFRelationship").and_then(Object::as_name) {
        Ok(b"Alternative") => {}
        Ok(other) => return Err(format!("AFRelationship is /{}; profile needs /Alternative", String::from_utf8_lossy(other))),
        Err(_) => return Err("file specification without /AFRelationship".into()),
    }
    let ef = spec.get(b"EF").and_then(Object::as_dict).map_err(|_| "file specification without /EF".to_string())?;
    let file_ref = ef.get(b"F").and_then(Object::as_reference).map_err(|_| "/EF without /F".to_string())?;
    let stream = doc.get_object(file_ref).and_then(Object::as_stream).map_err(|_| "/EF /F is not a stream".to_string())?;
    match stream.dict.get(b"Subtype").and_then(Object::as_name) {
        Ok(b"text/xml") => {}
        _ => return Err("the embedded file's /Subtype is not text/xml".into()),
    }
    let content = if stream.dict.has(b"Filter") {
        stream.decompressed_content().map_err(|e| format!("embedded file: {e}"))?
    } else {
        stream.content.clone()
    };
    if content != xml {
        return Err("the embedded XML differs from the invoice XML".into());
    }

    let meta = doc.get_object(metadata_id(&doc)?).and_then(Object::as_stream).map_err(|e| e.to_string())?;
    let xmp = String::from_utf8(meta.content.clone()).map_err(|_| "XMP is not UTF-8".to_string())?;
    let x = roxmltree::Document::parse_with_options(&xmp, roxmltree::ParsingOptions { allow_dtd: false, nodes_limit: 100_000, ..Default::default() })
        .map_err(|e| format!("XMP is not well-formed: {e}"))?;
    let one = |ns: &str, local: &str| -> Result<String, String> {
        let mut vals: Vec<String> = x
            .descendants()
            .filter(|n| n.is_element() && n.tag_name().namespace() == Some(ns) && n.tag_name().name() == local)
            .map(|n| n.text().unwrap_or("").trim().to_string())
            .collect();
        vals.extend(
            x.descendants()
                .filter(|n| n.is_element())
                .flat_map(|n| n.attributes().filter(|a| a.namespace() == Some(ns) && a.name() == local).map(|a| a.value().to_string()).collect::<Vec<_>>()),
        );
        match vals.len() {
            1 => Ok(vals.pop().unwrap()),
            0 => Err(format!("XMP has no {local}")),
            n => Err(format!("XMP has {n} values for {local}")),
        }
    };
    for (local, want) in [("DocumentType", "INVOICE"), ("DocumentFileName", name), ("Version", "1.0"), ("ConformanceLevel", profile.level())] {
        let got = one(FX_NS, local)?;
        if got != want {
            return Err(format!("XMP fx:{local} is {got:?}; profile needs {want:?}"));
        }
    }
    if one(PDFAID_NS, "part")? != "3" {
        return Err("XMP pdfaid:part is not 3".into());
    }
    if !xmp.contains(FX_NS) || !xmp.contains("<pdfaSchema:prefix>fx</pdfaSchema:prefix>") {
        return Err("XMP has no Factur-X extension schema".into());
    }
    guideline(xml, profile)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A minimal PDF built by hand with lopdf: one empty page and a PDF/A-style XMP packet.
    pub(crate) fn minimal_pdf() -> Vec<u8> {
        let mut doc = Document::with_version("1.7");
        let xmp = concat!(
            "<?xpacket begin=\"\u{feff}\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>",
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">",
            "<rdf:Description rdf:about=\"\" xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\" pdfaid:part=\"3\" pdfaid:conformance=\"B\"/>",
            "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>"
        );
        let mut md = Dictionary::new();
        md.set("Type", Object::Name(b"Metadata".to_vec()));
        md.set("Subtype", Object::Name(b"XML".to_vec()));
        let meta = doc.add_object(Object::Stream(Stream::new(md, xmp.as_bytes().to_vec())));
        let pages_id = doc.new_object_id();
        let mut page = Dictionary::new();
        page.set("Type", Object::Name(b"Page".to_vec()));
        page.set("Parent", Object::Reference(pages_id));
        page.set("MediaBox", Object::Array(vec![0.into(), 0.into(), 595.into(), 842.into()]));
        let page_id = doc.add_object(Object::Dictionary(page));
        let mut pages = Dictionary::new();
        pages.set("Type", Object::Name(b"Pages".to_vec()));
        pages.set("Kids", Object::Array(vec![Object::Reference(page_id)]));
        pages.set("Count", Object::Integer(1));
        doc.objects.insert(pages_id, Object::Dictionary(pages));
        let mut cat = Dictionary::new();
        cat.set("Type", Object::Name(b"Catalog".to_vec()));
        cat.set("Pages", Object::Reference(pages_id));
        cat.set("Metadata", Object::Reference(meta));
        let cat_id = doc.add_object(Object::Dictionary(cat));
        doc.trailer.set("Root", Object::Reference(cat_id));
        let mut out = Vec::new();
        doc.save_to(&mut out).unwrap();
        out
    }

    /// A CII skeleton carrying `id` as BT-24 (rsm:ExchangedDocumentContext/ram:GuidelineSpecifiedDocumentContextParameter/ram:ID).
    fn cii(id: &str) -> Vec<u8> {
        format!(
            "<?xml version=\"1.0\"?><rsm:CrossIndustryInvoice xmlns:rsm=\"{RSM}\" xmlns:ram=\"{RAM}\">\
             <rsm:ExchangedDocumentContext><ram:GuidelineSpecifiedDocumentContextParameter><ram:ID> {id}\n</ram:ID>\
             </ram:GuidelineSpecifiedDocumentContextParameter></rsm:ExchangedDocumentContext></rsm:CrossIndustryInvoice>"
        )
        .into_bytes()
    }

    const EN: &str = "urn:cen.eu:en16931:2017";
    const EXT: &str = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
    const XR: &str = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
    const XR_EXT: &str = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0#conformant#urn:xeinkauf.de:kosit:extension:xrechnung_3.0";

    fn xml_of(p: Profile) -> Vec<u8> {
        cii(match p {
            Profile::En16931 => EN,
            Profile::Xrechnung => XR,
            Profile::Extended => EXT,
        })
    }

    fn packaged(p: Profile) -> Vec<u8> {
        package(&minimal_pdf(), &xml_of(p), p, (2026, 12, 15)).unwrap()
    }

    #[test]
    fn guideline_id_must_match_the_profile() {
        use Profile::*;
        for (p, id) in [(En16931, EN), (Extended, EXT), (Xrechnung, XR), (Xrechnung, XR_EXT)] {
            let x = cii(id);
            let pdf = package(&minimal_pdf(), &x, p, (2026, 12, 15)).unwrap();
            check(&pdf, p, &x).unwrap_or_else(|e| panic!("{p:?} {id}: {e}"));
        }
        for (p, id) in [
            (En16931, XR),
            (En16931, EXT),
            (En16931, "urn:cen.eu:en16931:2017#compliant#urn:fdc:peppol.eu:2017:poacc:billing:3.0"),
            (Extended, EN),
            (Xrechnung, EN),
            (Xrechnung, "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_2.3"),
            (En16931, ""),
        ] {
            let x = cii(id);
            let pdf = package(&minimal_pdf(), &x, p, (2026, 12, 15)).unwrap();
            let e = check(&pdf, p, &x).unwrap_err();
            assert!(e.contains("GuidelineID") && e.contains(id), "{p:?} {id}: {e}");
        }
        // No BT-24 at all, two of them, or not CII.
        let none = format!("<rsm:CrossIndustryInvoice xmlns:rsm=\"{RSM}\"/>").into_bytes();
        let two = String::from_utf8(cii(EN)).unwrap().replace("</rsm:ExchangedDocumentContext>", "<ram:GuidelineSpecifiedDocumentContextParameter xmlns:ram=\"urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100\"><ram:ID>urn:cen.eu:en16931:2017</ram:ID></ram:GuidelineSpecifiedDocumentContextParameter></rsm:ExchangedDocumentContext>").into_bytes();
        for x in [none, two, b"<Invoice/>".to_vec(), b"not xml".to_vec()] {
            assert!(guideline(&x, En16931).unwrap_err().contains("GuidelineID"), "{}", String::from_utf8_lossy(&x));
        }
    }

    fn edit(pdf: &[u8], f: impl FnOnce(&mut Document)) -> Vec<u8> {
        let mut doc = Document::load_mem(pdf).unwrap();
        f(&mut doc);
        let mut out = Vec::new();
        doc.save_to(&mut out).unwrap();
        out
    }

    fn spec_id(doc: &Document) -> ObjectId {
        doc.catalog().unwrap().get(b"AF").unwrap().as_array().unwrap()[0].as_reference().unwrap()
    }

    #[test]
    fn accepts_each_profile() {
        for p in [Profile::En16931, Profile::Xrechnung, Profile::Extended] {
            check(&packaged(p), p, &xml_of(p)).unwrap();
        }
    }

    #[test]
    fn rejects_the_other_profiles_package() {
        let e = check(&packaged(Profile::En16931), Profile::Xrechnung, &xml_of(Profile::En16931)).unwrap_err();
        assert!(e.contains("xrechnung.xml"), "{e}");
        let e = check(&packaged(Profile::En16931), Profile::Extended, &xml_of(Profile::En16931)).unwrap_err();
        assert!(e.contains("ConformanceLevel"), "{e}");
    }

    #[test]
    fn rejects_a_wrong_attachment_name() {
        let pdf = edit(&packaged(Profile::En16931), |doc| {
            let id = spec_id(doc);
            let spec = doc.get_dictionary_mut(id).unwrap();
            spec.set("F", Object::String(b"invoice.xml".to_vec(), StringFormat::Literal));
            spec.set("UF", Object::String(b"invoice.xml".to_vec(), StringFormat::Literal));
        });
        let e = check(&pdf, Profile::En16931, &xml_of(Profile::En16931)).unwrap_err();
        assert!(e.contains("invoice.xml"), "{e}");
    }

    #[test]
    fn rejects_two_attachments() {
        // Package twice: the second call appends a second file specification, as a template's pdf.attach would.
        let once = packaged(Profile::En16931);
        let twice = package(&once, &xml_of(Profile::En16931), Profile::En16931, (2026, 12, 15)).unwrap();
        let e = check(&twice, Profile::En16931, &xml_of(Profile::En16931)).unwrap_err();
        assert!(e.contains("exactly one"), "{e}");
    }

    #[test]
    fn rejects_missing_xmp_level_and_wrong_relationship_and_content() {
        let pdf = edit(&packaged(Profile::Xrechnung), |doc| {
            let id = metadata_id(doc).unwrap();
            let s = doc.get_object_mut(id).unwrap().as_stream_mut().unwrap();
            let x = String::from_utf8(s.content.clone()).unwrap().replace("<fx:ConformanceLevel>XRECHNUNG</fx:ConformanceLevel>", "");
            s.set_content(x.into_bytes());
        });
        let e = check(&pdf, Profile::Xrechnung, &xml_of(Profile::Xrechnung)).unwrap_err();
        assert!(e.contains("no ConformanceLevel"), "{e}");

        let pdf = edit(&packaged(Profile::En16931), |doc| {
            let id = spec_id(doc);
            doc.get_dictionary_mut(id).unwrap().set("AFRelationship", Object::Name(b"Data".to_vec()));
        });
        assert!(check(&pdf, Profile::En16931, &xml_of(Profile::En16931)).unwrap_err().contains("AFRelationship"));

        let e = check(&packaged(Profile::En16931), Profile::En16931, b"<other/>").unwrap_err();
        assert!(e.contains("differs"), "{e}");
        assert!(check(&minimal_pdf(), Profile::En16931, &xml_of(Profile::En16931)).unwrap_err().contains("/AF"));
    }
}
