#include "edi_document.hpp"

#include "edi_map.hpp"
#include "edi_pdf.hpp"
#include "edi_raw.hpp"
#include "edi_xml.hpp"

#include <algorithm>
#include <cctype>

namespace edi {

namespace {

std::string Lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
	return s;
}

// Skip a UTF-8 BOM and leading whitespace, then look for '<'.
bool LooksLikeXml(ByteView b) {
	size_t i = 0;
	if (b.size >= 3 && b.data[0] == 0xEF && b.data[1] == 0xBB && b.data[2] == 0xBF) {
		i = 3;
	}
	while (i < b.size && (b.data[i] == ' ' || b.data[i] == '\t' || b.data[i] == '\r' || b.data[i] == '\n')) {
		i++;
	}
	if (i < b.size && b.data[i] == '<') {
		return true;
	}
	// UTF-16 with BOM
	return b.size >= 2 && ((b.data[0] == 0xFF && b.data[1] == 0xFE) || (b.data[0] == 0xFE && b.data[1] == 0xFF));
}

[[noreturn]] void ThrowUnknown() {
	Diagnostic d;
	d.kind = DiagKind::Parse;
	d.rule = "detect.unknown";
	d.message = "not a supported business document (expected an e-invoice PDF or XML)";
	throw EdiError(std::move(d));
}

// The warning for bytes that were not valid UTF-8 (they became U+FFFD). Plain English, no rule in the text.
Diagnostic EncodingWarning(const XmlDocument &doc) {
	Diagnostic w;
	w.kind = DiagKind::Parse;
	w.severity = Severity::Warning;
	w.rule = "xml.encoding";
	w.location = "byte " + std::to_string(doc.first_invalid_byte);
	std::string what;
	const auto &enc = doc.declared_encoding;
	if (enc.empty()) {
		what = "the file has no encoding declaration, so UTF-8 is assumed, but it is probably Latin-1 or Windows-1252";
	} else if (enc == "utf-8" || enc == "utf8") {
		what = "the file declares UTF-8 but is probably Latin-1 or Windows-1252";
	} else {
		what = "the file declares the encoding '" + BoundedSnippet(enc) +
		       "', which is not supported, so it was read as UTF-8; it is probably Latin-1 or Windows-1252";
	}
	w.message = std::to_string(doc.invalid_utf8) + " invalid UTF-8 byte sequence(s) replaced by U+FFFD; " + what +
	            " (first at byte " + std::to_string(doc.first_invalid_byte) + ")";
	return w;
}

ParsedDocument FromXml(XmlDocument &&parsed, const ParseOptions &options, const ParseContext &ctx) {
	ParsedDocument out;
	auto tree = std::make_shared<const XmlDocument>(std::move(parsed));
	const XmlDocument &doc = *tree;
	if (options.keep_xml) {
		out.xml = tree;
	}
	out.detection = DetectXml(doc);
	if (doc.invalid_utf8 > 0) {
		out.warnings.push_back(EncodingWarning(doc));
	}
	if (options.include_raw) {
		out.raw_json = RawJson(doc);
	}
	const auto &d = out.detection;
	if (!options.map) {
		return out;
	}
	if (d.document_class == "invoice") {
		// CII D16B+ only: ZUGFeRD 1.0 (root CrossIndustryDocument, ram :12) is another schema.
		if (d.syntax == "cii" && doc.root.name == "CrossIndustryInvoice") {
			out.invoice = std::make_shared<const Invoice>(MapCiiInvoice(doc, out.warnings, &ctx));
		} else if (d.syntax == "ubl") {
			out.invoice = std::make_shared<const Invoice>(MapUblInvoice(doc, out.warnings, &ctx));
		}
		if (out.invoice && options.document_json) {
			out.document_json = InvoiceToJson(*out.invoice);
		}
	}
	if (!out.invoice && !d.document_class.empty()) {
		Diagnostic w;
		w.kind = DiagKind::Mapping;
		w.severity = Severity::Info;
		w.rule = "map.not_yet";
		w.message = "no mapping to the " + d.document_class + " class for " + d.format +
		            (d.version.empty() ? "" : " " + d.version) + " yet; raw is available";
		out.warnings.push_back(std::move(w));
	}
	return out;
}

} // namespace

bool IsEinvoiceAttachmentName(const std::string &name) {
	auto n = Lower(name);
	return n == "factur-x.xml" || n == "zugferd-invoice.xml" || n == "xrechnung.xml" || n == "order-x.xml";
}

std::vector<ParsedDocument> ParseDocuments(ByteView bytes, ParseContext &ctx, const ParseOptions &options) {
	ctx.CheckInput(bytes.size);
	std::vector<ParsedDocument> docs;

	if (LooksLikePdf(bytes)) {
		// An XML attached under another name with an Alternative/Data relationship (Factur-X style).
		auto is_related_xml = [](const PdfAttachment &a) {
			auto n = Lower(a.name);
			return n.size() > 4 && n.compare(n.size() - 4, 4, ".xml") == 0 &&
			       (a.relationship == "Alternative" || a.relationship == "Data");
		};
		// Rank candidates by metadata: the well-known e-invoice names in a fixed order, then any other
		// e-invoice name, then related xml. Only candidates are decoded (unrelated attachments cost no decode
		// budget), best rank first, each failing on its own: a bad or oversize candidate neither loses the
		// invoice nor eats the budget the better-ranked one needs.
		auto rank = [&](const PdfAttachment &meta) {
			static const char *const KNOWN[] = {"factur-x.xml", "zugferd-invoice.xml", "xrechnung.xml", "order-x.xml"};
			auto n = Lower(meta.name);
			for (int i = 0; i < 4; i++) {
				if (n == KNOWN[i]) {
					return i;
				}
			}
			return IsEinvoiceAttachmentName(meta.name) ? 4 : 5;
		};
		PdfSelection sel;
		sel.decode_if = [&](const PdfAttachment &meta) { return IsEinvoiceAttachmentName(meta.name) || is_related_xml(meta); };
		sel.rank = rank;
		auto pdf = ReadPdf(bytes, ctx, sel);
		const PdfAttachment *chosen = nullptr;
		std::vector<const PdfAttachment *> failed; // candidates that failed to decode, best rank first
		{
			std::vector<const PdfAttachment *> cands;
			for (auto &a : pdf.attachments) {
				if (sel.decode_if(a)) {
					cands.push_back(&a);
				}
			}
			std::stable_sort(cands.begin(), cands.end(),
			                 [&](const PdfAttachment *x, const PdfAttachment *y) { return rank(*x) < rank(*y); });
			for (auto *a : cands) {
				if (a->decoded) {
					chosen = chosen ? chosen : a;
				} else if (!a->decode_error.empty()) {
					failed.push_back(a);
				}
			}
		}
		if (!chosen && pdf.damaged) {
			// no readable invoice in a file that is itself broken: say that, not "no invoice" or a stream error
			Diagnostic d;
			d.kind = DiagKind::Pdf;
			d.severity = Severity::Error;
			d.rule = "pdf.damaged";
			d.location = "pdf:";
			d.message = "the PDF is damaged or truncated (" + pdf.damaged_reason +
			            ") and no embedded e-invoice could be found in what is left; get a complete copy of the file";
			throw EdiError(std::move(d));
		}
		if (!chosen && !failed.empty()) {
			// every candidate failed: report the best-ranked one's failure, never "no invoice"
			const auto &msg = failed.front()->decode_error; // "[rule] message"
			Diagnostic d;
			d.kind = DiagKind::Pdf;
			d.severity = Severity::Error;
			auto close = msg.find(']');
			d.rule = msg.size() > 2 && msg[0] == '[' && close != std::string::npos ? msg.substr(1, close - 1) : "pdf.malformed";
			d.location = "pdf:attachment " + BoundedSnippet(failed.front()->name);
			// the rule goes into d.rule (the DuckDB layer appends it once), the message keeps the text after it
			auto text = close != std::string::npos && close + 2 <= msg.size() ? msg.substr(close + 2) : msg;
			d.message = "invoice attachment '" + BoundedSnippet(failed.front()->name) + "' cannot be read: " + text;
			if (d.rule.compare(0, 6, "limit.") == 0) {
				d.kind = DiagKind::Limit;
			}
			throw EdiError(std::move(d));
		}
		if (!chosen) {
			ParsedDocument none;
			none.detection.format = "none";
			none.detection.container = "pdf";
			docs.push_back(std::move(none));
			return docs;
		}
		auto doc = FromXml(ParseXml(ByteView(chosen->content), ctx), options, ctx);
		doc.detection.container = "pdf";
		// In a PDF, a CII invoice is ZUGFeRD/Factur-X whatever its profile (incl. XRECHNUNG).
		if (doc.detection.syntax == "cii" && doc.detection.document_class == "invoice") {
			doc.detection.format = "zugferd";
		}
		if (!pdf.fx_conformance_level.empty() && !doc.detection.profile.empty()) {
			auto xmp = Lower(pdf.fx_conformance_level);
			xmp.erase(std::remove(xmp.begin(), xmp.end(), ' '), xmp.end());
			auto prof = Lower(doc.detection.profile);
			prof.erase(std::remove(prof.begin(), prof.end(), ' '), prof.end());
			if (xmp != prof && !(xmp == "comfort" && prof == "en16931")) {
				Diagnostic w;
				w.kind = DiagKind::Pdf;
				w.severity = Severity::Warning;
				w.rule = "pdf.xmp_profile";
				w.location = "pdf:xmp fx:ConformanceLevel";
				w.message = "XMP says conformance level '" + BoundedSnippet(pdf.fx_conformance_level) +
				            "', the XML says '" + BoundedSnippet(doc.detection.profile) + "'";
				doc.warnings.push_back(std::move(w));
			}
		}
		if (pdf.damaged) {
			Diagnostic w;
			w.kind = DiagKind::Pdf;
			w.severity = Severity::Warning;
			w.rule = "pdf.damaged";
			w.location = "pdf:";
			w.message = "the PDF is damaged or truncated (" + pdf.damaged_reason + "); the embedded invoice was recovered";
			doc.warnings.push_back(std::move(w));
		}
		if (pdf.hybrid_overrides > 0) {
			Diagnostic w;
			w.kind = DiagKind::Pdf;
			w.severity = Severity::Warning;
			w.rule = "pdf.hybrid_override";
			w.location = "pdf:xref";
			w.message = std::to_string(pdf.hybrid_overrides) +
			            " object(s) are free in the xref table but in use in its /XRefStm; read from the stream, "
			            "as PDF 1.5 readers do (readers that ignore /XRefStm see a different file)";
			doc.warnings.push_back(std::move(w));
		}
		for (auto *f : failed) {
			Diagnostic w;
			w.kind = DiagKind::Pdf;
			w.severity = Severity::Warning;
			w.rule = "pdf.attachment_skipped";
			w.location = "pdf:attachment " + BoundedSnippet(f->name);
			w.message = "candidate '" + BoundedSnippet(f->name) + "' could not be decoded, used '" +
			            BoundedSnippet(chosen->name) + "' instead: " + f->decode_error;
			doc.warnings.push_back(std::move(w));
		}
		docs.push_back(std::move(doc));
		return docs;
	}
	if (LooksLikeXml(bytes)) {
		docs.push_back(FromXml(ParseXml(bytes, ctx), options, ctx));
		return docs;
	}
	ThrowUnknown();
}

} // namespace edi
