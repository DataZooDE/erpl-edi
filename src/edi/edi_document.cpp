#include "edi_document.hpp"
#include "edi_groups.hpp"
#include "edi_structure.hpp"
#include "edi_tokenise.hpp"
#include "edi_segments.hpp"

#include "edi_map.hpp"
#include "edi_pdf.hpp"
#include "edi_raw.hpp"
#include "edi_xml.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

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

bool EqualsNoCase(const uint8_t *p, size_t n, const char *lit) {
	size_t len = std::strlen(lit);
	if (n < len) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (std::tolower(p[i]) != lit[i]) {
			return false;
		}
	}
	return true;
}

// First bytes after a BOM and whitespace.
size_t SkipLead(ByteView b) {
	size_t i = b.size >= 3 && b.data[0] == 0xEF && b.data[1] == 0xBB && b.data[2] == 0xBF ? 3 : 0;
	while (i < b.size && (b.data[i] == ' ' || b.data[i] == '\t' || b.data[i] == '\r' || b.data[i] == '\n')) {
		i++;
	}
	return i;
}

//! "<!DOCTYPE html" or "<html" at the start, also after an XML declaration and comments (XHTML): an HTML page
//! (a login wall, an error page), not XML to parse.
const char *HtmlStart(ByteView b) {
	size_t i = SkipLead(b);
	for (int guard = 0; guard < 16 && i + 4 <= b.size; guard++) {
		const char *end = nullptr;
		if (std::memcmp(b.data + i, "<?xm", 4) == 0) {
			end = "?>";
		} else if (std::memcmp(b.data + i, "<!--", 4) == 0) {
			end = "-->";
		} else {
			break;
		}
		auto *hit = std::search(b.data + i, b.data + std::min<size_t>(b.size, i + 4096), end, end + std::strlen(end));
		if (hit == b.data + std::min<size_t>(b.size, i + 4096)) {
			return nullptr;
		}
		i = static_cast<size_t>(hit - b.data) + std::strlen(end);
		while (i < b.size && (b.data[i] == ' ' || b.data[i] == '\t' || b.data[i] == '\r' || b.data[i] == '\n')) {
			i++;
		}
	}
	if (EqualsNoCase(b.data + i, b.size - i, "<!doctype html")) {
		return "<!DOCTYPE html";
	}
	if (EqualsNoCase(b.data + i, b.size - i, "<html")) {
		return "<html";
	}
	return nullptr;
}

bool LooksLikeText(ByteView b) {
	size_t n = std::min<size_t>(b.size, 512);
	for (size_t i = 0; i < n; i++) {
		uint8_t c = b.data[i];
		if (c == 0 || (c < 0x20 && c != '\t' && c != '\r' && c != '\n' && c != '\f')) {
			return false;
		}
	}
	return true;
}

// What the bytes are, in plain words, for detect.unknown. Echoes at most ~32 sanitised characters.
std::string DescribeBytes(ByteView b) {
	const uint8_t *p = b.data;
	size_t n = b.size;
	if (const char *html = HtmlStart(b)) {
		return std::string("an HTML page (starts with ") + html + ")";
	}
	if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) {
		return "a JPEG image";
	}
	if (n >= 8 && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
		return "a PNG image";
	}
	if (n >= 6 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) {
		return "a GIF image";
	}
	if (n >= 4 && std::memcmp(p, "PK\x03\x04", 4) == 0) {
		return "a ZIP archive or Office document (starts with PK)";
	}
	if (LooksLikeText(b)) {
		// a short prefix only: enough to recognise a CSV header or a note, not to copy its data into logs
		return "looks like plain text (starts with '" +
		       BoundedSnippet(std::string(reinterpret_cast<const char *>(p), std::min<size_t>(n, 17)), 16) + "')";
	}
	static const char HEX[] = "0123456789ABCDEF";
	std::string hex;
	for (size_t i = 0; i < n && i < 8; i++) {
		if (i) {
			hex += ' ';
		}
		hex += HEX[p[i] >> 4];
		hex += HEX[p[i] & 15];
	}
	return "unrecognised binary data (first bytes " + hex + (n > 8 ? " ..." : "") + ")";
}

[[noreturn]] void ThrowUnknown(ByteView bytes) {
	Diagnostic d;
	d.kind = DiagKind::Parse;
	d.rule = "detect.unknown";
	d.message = "not a supported business document: " + DescribeBytes(bytes) + "; expected an e-invoice PDF or XML";
	throw EdiError(std::move(d));
}

// The warning for bytes that were not valid UTF-8 (they became U+FFFD). Plain English, no rule in the text.
Diagnostic EncodingWarning(const XmlDocument &doc) {
	Diagnostic w;
	w.kind = DiagKind::Parse;
	w.severity = Severity::Warning;
	w.rule = "xml.encoding";
	if (doc.invalid_utf8 == 0) {
		// declared in an encoding we do not decode, but every byte happened to be valid UTF-8
		w.location = "/";
		w.message = "the file declares the encoding '" + BoundedSnippet(doc.declared_encoding) +
		            "', which is not supported; it was read as UTF-8, so non-ASCII characters may be wrong";
		return w;
	}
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
	if (doc.invalid_utf8 > 0 || doc.unsupported_encoding) {
		out.warnings.push_back(EncodingWarning(doc));
	}
	if (options.include_raw) {
		out.raw_json = RawJson(doc);
	}
	const auto &d = out.detection;
	if (!options.map) {
		return out;
	}
	bool wanted = options.wanted_class.empty() || options.wanted_class == d.document_class;
	if (!wanted) {
		// another class than the reader's: not mapped; the note only when nothing could map it
	} else if (d.document_class == "invoice") {
		// CII D16B, and ZUGFeRD 1.0 (root CrossIndustryDocument, ram :12) through the reader's dialect.
		if (d.syntax == "cii" && (doc.root.name == "CrossIndustryInvoice" || doc.root.name == "CrossIndustryDocument")) {
			out.invoice = std::make_shared<const Invoice>(MapCiiInvoice(doc, out.warnings, &ctx));
		} else if (d.syntax == "ubl") {
			out.invoice = std::make_shared<const Invoice>(MapUblInvoice(doc, out.warnings, &ctx));
		} else if (d.syntax == "ksef" && d.version == "FA(3)") {
			out.invoice = std::make_shared<const Invoice>(MapKsefInvoice(doc, out.warnings, &ctx));
		}
		if (out.invoice && options.document_json) {
			out.document_json = InvoiceToJson(*out.invoice);
		}
	} else if (auto mapper = FindMapper(d.document_class, d.syntax)) {
		if (mapper->xml) { // the other classes, by (class, syntax) (ADR 0008, decision 2)
			out.model = std::make_shared<const ClassModel>(mapper->xml(doc, out.warnings));
			if (options.document_json) {
				out.document_json = ClassToJson(d.document_class, *out.model);
			}
		}
	}
	bool can_map = d.document_class == "invoice" ? (d.syntax == "ubl" || (d.syntax == "cii" && (doc.root.name == "CrossIndustryInvoice" ||
	                                                                                     doc.root.name == "CrossIndustryDocument")))
	                                             : FindMapper(d.document_class, d.syntax) != nullptr &&
	                                                   FindMapper(d.document_class, d.syntax)->xml != nullptr;
	if (!out.invoice && !out.model && !d.document_class.empty() && (wanted || !can_map)) {
		Diagnostic w;
		w.kind = DiagKind::Mapping;
		w.severity = Severity::Info;
		w.rule = "map.not_yet";
		if (d.syntax == "ksef" && d.version == "FA(2)") { // ADR 0009 "Out of scope"
			w.message = "FA(2) is detected and kept in raw; mapping is planned on request (read_document, or read_invoice "
			            "with include_raw := true)";
		} else {
			w.message = "no mapping to the " + d.document_class + " class for " + d.format +
			            (d.version.empty() ? "" : " " + d.version) +
			            " yet; its source tree is in the raw column (read_document, or read_invoice with include_raw := true)";
		}
		out.warnings.push_back(std::move(w));
	}
	return out;
}

//! A message type with a mapper for its class and syntax that is not parked by name (ADR 0008, Scope).
bool Mapped(const std::string &cls, const std::string &type, bool x12) {
	auto mapper = FindMapper(cls, x12 ? "x12" : "edifact");
	if (!mapper || !mapper->edi) {
		return false;
	}
	auto info = FindClass(cls);
	for (auto t : info->parked_types) {
		if (type == t) {
			return false;
		}
	}
	return true;
}

//! One row per message, across all interchanges (ADR 0006, decisions 6 and 8). Interchange warnings (UNZ count,
//! charset) go on every message of that interchange: each row is read on its own.
std::vector<ParsedDocument> FromEdi(ByteView bytes, ParseContext &ctx, const ParseOptions &options) {
	auto interchanges = ParseEdiInterchanges(bytes, ctx); // a file may hold EDIFACT and X12 interchanges
	std::vector<ParsedDocument> docs;
	std::vector<Diagnostic> orphans; // findings of interchanges without a message
	for (auto &ic : interchanges) {
		bool x12 = ic.syntax == EdiSyntax::X12;
		if (ic.messages.empty()) {
			orphans.insert(orphans.end(), ic.warnings.begin(), ic.warnings.end());
			continue;
		}
		for (auto &m : ic.messages) {
			ParsedDocument doc;
			doc.envelope_warnings = ic.warnings.size();
			doc.first_of_interchange = &m == &ic.messages.front();
			auto &d = doc.detection;
			d.format = d.syntax = x12 ? "x12" : "edifact";
			d.container = "edi";
			d.version = m.version;
			d.profile = m.association;
			d.document_class = EdiClass(m.type);
			d.root = m.type; // the message type (INVOIC, 810): what the root element is for XML
			doc.warnings = ic.warnings;
			doc.warnings.insert(doc.warnings.end(), m.warnings.begin(), m.warnings.end());
			if (doc.first_of_interchange) {
				doc.orphan_envelope_warnings = std::move(orphans);
				orphans.clear();
			}
			if (!m.failed) { // its own capped list, like the mapper's: envelope noise must not crowd out a structure error
				std::vector<Diagnostic> structure;
				CheckEdiStructure(m, structure);
				doc.warnings.insert(doc.warnings.end(), structure.begin(), structure.end());
			}
			if (m.failed) {
				doc.failed = true;
				doc.error = m.error;
				docs.push_back(std::move(doc));
				continue;
			}
			if (options.include_raw) {
				doc.raw_json = EdiRawJson(ic, m);
			}
			bool wanted = options.wanted_class.empty() || options.wanted_class == d.document_class;
			bool mappable = d.document_class == "invoice" || Mapped(d.document_class, m.type, x12);
			if (options.map && !wanted && mappable) {
				// another class than the reader's (crew F6): not mapped, no finding of that mapper
			} else if (options.map && d.document_class == "invoice") {
				std::vector<Diagnostic> mapped; // its own capped list: tokeniser noise must not crowd out mapping findings
				doc.invoice = std::make_shared<const Invoice>(x12 ? MapX12Invoice(ic, m, mapped)
				                                                  : MapEdifactInvoic(ic, m, mapped));
				doc.warnings.insert(doc.warnings.end(), mapped.begin(), mapped.end());
				if (options.document_json) {
					doc.document_json = InvoiceToJson(*doc.invoice);
				}
			} else if (options.map && Mapped(d.document_class, m.type, x12)) {
				std::vector<Diagnostic> mapped; // as for the invoice: its own capped list
				auto mapper = FindMapper(d.document_class, d.syntax);
				doc.model = std::make_shared<const ClassModel>(mapper->edi(ic, m, mapped));
				doc.warnings.insert(doc.warnings.end(), mapped.begin(), mapped.end());
				if (options.document_json) {
					doc.document_json = ClassToJson(d.document_class, *doc.model);
				}
			} else if (options.map) {
				Diagnostic w;
				w.kind = DiagKind::Mapping;
				w.severity = Severity::Info;
				w.rule = "map.not_yet";
				w.message = "no mapping for " + std::string(x12 ? "X12 " : "EDIFACT ") + m.type +
				            (d.document_class.empty() ? std::string() : " (" + d.document_class + ")") +
				            " yet; its segments are in the raw column and in edi_segments()";
				doc.warnings.push_back(std::move(w));
			}
			if (options.include_segments) {
				auto kept = std::make_shared<EdiSegments>();
				kept->scope = BuildScope(m, ic.syntax);
				kept->message = std::move(m); // last: raw, the mapping and the structure check have read it
				doc.segments = std::move(kept);
			}
			docs.push_back(std::move(doc));
		}
	}
	if (!docs.empty() && !orphans.empty()) { // empty interchanges after the last message
		auto &last = docs.back().orphan_envelope_warnings;
		last.insert(last.end(), orphans.begin(), orphans.end());
	}
	if (docs.empty()) { // an envelope without a message (UNB..UNZ, ISA..IEA): nothing to read
		Diagnostic e;
		e.kind = DiagKind::EdiSyntax;
		e.rule = "edi.syntax.no_message";
		bool x12 = !interchanges.empty() && interchanges.front().syntax == EdiSyntax::X12;
		e.message = std::string("the ") + (x12 ? "X12 interchange has no transaction set (ST..SE)"
		                                       : "EDIFACT interchange has no message (UNH..UNT)");
		throw EdiError(std::move(e));
	}
	return docs;
}

} // namespace

bool IsEinvoiceAttachmentName(const std::string &name) {
	auto n = Lower(name);
	return n == "factur-x.xml" || n == "zugferd-invoice.xml" || n == "xrechnung.xml" || n == "order-x.xml";
}

std::vector<ParsedDocument> ParseDocuments(ByteView bytes, ParseContext &ctx, const ParseOptions &options) {
	ctx.CheckInput(bytes.size);
	if (bytes.size == 0) {
		Diagnostic d;
		d.kind = DiagKind::Parse;
		d.rule = "read.empty";
		d.message = "the file is empty (0 bytes)";
		throw EdiError(std::move(d));
	}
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
		std::vector<const PdfAttachment *> usable; // candidates that decoded, best rank first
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
					usable.push_back(a);
					chosen = chosen ? chosen : a;
				} else if (!a->decode_error.empty()) {
					failed.push_back(a);
				}
			}
		}
		// In a damaged file a failed attachment is usually the truncation itself (pdf.damaged says "fetch it
		// again"), but a limit, an encryption or an unsupported filter is about the content: it keeps its rule,
		// so cutting a file's tail never turns a decompression bomb into an "incomplete download".
		auto failure_rule = [](const PdfAttachment *a) {
			const auto &m = a->decode_error;
			auto close = m.find(']');
			return m.size() > 2 && m[0] == '[' && close != std::string::npos ? m.substr(1, close - 1) : std::string();
		};
		bool content_failure = false;
		for (auto *f : failed) {
			auto r = failure_rule(f);
			content_failure |= r.compare(0, 6, "limit.") == 0 || r == "pdf.encrypted" || r == "pdf.unsupported_filter";
		}
		if (!chosen && !failed.empty() && (!pdf.damaged || content_failure)) {
			// every candidate failed: report the best-ranked one's failure (its own rule, e.g. limit.decoded_bytes,
			// also in a damaged file), never "no invoice"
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
			if (pdf.damaged) {
				d.message += " (the PDF is also damaged: " + pdf.damaged_reason + ")";
			}
			if (d.rule.compare(0, 6, "limit.") == 0) {
				d.kind = DiagKind::Limit;
			}
			throw EdiError(std::move(d));
		}
		if (!chosen && pdf.damaged) {
			// no readable invoice in a file that is itself broken: say that, not "no invoice" or a stream error
			Diagnostic d;
			d.kind = DiagKind::Pdf;
			d.severity = Severity::Error;
			d.rule = "pdf.damaged";
			d.location = "pdf:";
			d.message = "the PDF is damaged: " + pdf.damaged_reason +
			            "; no embedded e-invoice could be found in what is left; get a complete copy of the file";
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
			w.message = "the PDF is damaged: " + pdf.damaged_reason + "; the embedded invoice was recovered";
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
		if (usable.size() > 1) {
			Diagnostic w;
			w.kind = DiagKind::Pdf;
			w.severity = Severity::Warning;
			w.rule = "pdf.multiple_candidates";
			w.location = "pdf:attachments";
			std::string ignored;
			for (size_t i = 1; i < usable.size() && i <= 5; i++) {
				ignored += (i > 1 ? ", '" : "'") + BoundedSnippet(usable[i]->name) + "'";
			}
			if (usable.size() > 6) {
				ignored += " and " + std::to_string(usable.size() - 6) + " more";
			}
			w.message = "the PDF carries " + std::to_string(usable.size()) + " e-invoice attachments; read '" +
			            BoundedSnippet(chosen->name) + "', ignored " + ignored + " (see pdf_attachments() for all)";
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
	if (LooksLikeEdifact(bytes) || LooksLikeX12(bytes)) {
		return FromEdi(bytes, ctx, options);
	}
	if (LooksLikeXml(bytes) && !HtmlStart(bytes)) {
		docs.push_back(FromXml(ParseXml(bytes, ctx), options, ctx));
		return docs;
	}
	ThrowUnknown(bytes);
}

} // namespace edi
