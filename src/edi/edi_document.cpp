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

ParsedDocument FromXml(const XmlDocument &doc, const ParseOptions &options) {
	ParsedDocument out;
	out.detection = DetectXml(doc);
	if (options.include_raw) {
		out.raw_json = RawJson(doc);
	}
	const auto &d = out.detection;
	if (d.document_class == "invoice") {
		// CII D16B+ only: ZUGFeRD 1.0 (root CrossIndustryDocument, ram :12) is another schema.
		if (d.syntax == "cii" && doc.root.name == "CrossIndustryInvoice") {
			out.document_json = InvoiceToJson(MapCiiInvoice(doc, out.warnings));
		} else if (d.syntax == "ubl") {
			out.document_json = InvoiceToJson(MapUblInvoice(doc, out.warnings));
		}
	}
	if (out.document_json.empty() && !d.document_class.empty()) {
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
		// Decode only candidates: other attachments (drawings, scans, archives) cost no decode
		// budget, so a large unrelated attachment cannot make the invoice unreadable.
		auto pdf = ReadPdf(bytes, ctx, [&](const PdfAttachment &meta) {
			return IsEinvoiceAttachmentName(meta.name) || is_related_xml(meta);
		});
		const PdfAttachment *chosen = nullptr;
		for (auto &a : pdf.attachments) {
			if (a.decoded && IsEinvoiceAttachmentName(a.name)) {
				chosen = &a;
				break;
			}
		}
		if (!chosen) {
			for (auto &a : pdf.attachments) {
				if (a.decoded && is_related_xml(a)) {
					chosen = &a;
					break;
				}
			}
		}
		if (!chosen) {
			ParsedDocument none;
			none.detection.format = "none";
			none.detection.container = "pdf";
			docs.push_back(std::move(none));
			return docs;
		}
		auto xml = ParseXml(ByteView(chosen->content), ctx);
		auto doc = FromXml(xml, options);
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
		docs.push_back(std::move(doc));
		return docs;
	}
	if (LooksLikeXml(bytes)) {
		docs.push_back(FromXml(ParseXml(bytes, ctx), options));
		return docs;
	}
	ThrowUnknown();
}

} // namespace edi
