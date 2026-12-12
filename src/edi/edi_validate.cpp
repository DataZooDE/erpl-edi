#include "edi_validate.hpp"

#include "edi_document.hpp"
#include "edi_xsd.hpp"

namespace edi {

std::string SchemaFor(const Detection &d, const XmlDocument &doc) {
	if (d.syntax == "cii" && doc.root.name == "CrossIndustryInvoice") {
		const std::string &p = d.profile;
		if (p == "MINIMUM") {
			return "cii-minimum";
		}
		if (p == "BASIC WL") {
			return "cii-basic-wl";
		}
		if (p == "BASIC") {
			return "cii-basic";
		}
		if (p == "EN16931") {
			return "cii-en16931";
		}
		if (p == "XRECHNUNG") {
			return d.specification_id.find("extension") != std::string::npos ? "cii-extended" : "cii-en16931";
		}
		return "cii-extended"; // EXTENDED, EXTENDED-CTC-FR, or a CII invoice without a known profile
	}
	if (d.syntax == "ubl") {
		if (doc.root.name == "Invoice") {
			return "ubl-invoice";
		}
		if (doc.root.name == "CreditNote") {
			return "ubl-creditnote";
		}
	}
	return "";
}

std::string KnownSchemas() {
	std::string out;
	for (auto *s : xsd::AllSchemas()) {
		out += (out.empty() ? "" : ", ") + std::string(s->id);
	}
	return out;
}

namespace {
ValidationRow FromDiagnostic(const Diagnostic &d) {
	ValidationRow r;
	r.kind = d.kind == DiagKind::Limit ? "limit" : d.kind == DiagKind::Pdf ? "pdf" : d.kind == DiagKind::Io ? "io" : "syntax";
	r.severity = "error";
	r.location = d.location;
	r.rule = d.rule;
	r.message = d.message;
	return r;
}
} // namespace

namespace {
ValidationRow ErrorRowFor(const Diagnostic &w) {
	ValidationRow r;
	r.kind = "syntax";
	r.severity = "error";
	r.location = w.location;
	r.rule = w.rule;
	r.message = w.message;
	return r;
}
} // namespace

ValidationRow FindingFor(const Diagnostic &d) {
	return FromDiagnostic(d);
}

std::vector<DocumentValidation> ValidateDocuments(ByteView bytes, ParseContext &ctx, const std::string &schema,
                                                  size_t max_violations) {
	const xsd::Schema *forced = nullptr;
	if (!schema.empty()) {
		forced = xsd::FindSchema(schema);
		if (!forced) {
			Diagnostic d;
			d.kind = DiagKind::Parse;
			d.rule = "validate.schema";
			d.message = "unknown schema '" + BoundedSnippet(schema) + "' (known: " + KnownSchemas() + ")";
			throw EdiError(std::move(d));
		}
	}
	std::vector<DocumentValidation> out;
	std::vector<ParsedDocument> docs;
	try {
		ParseOptions opts;
		opts.include_raw = false;
		opts.keep_xml = true;
		opts.map = false; // validation needs the tree, not the canonical model
		docs = ParseDocuments(bytes, ctx, opts);
	} catch (const EdiError &e) {
		if (e.diag.rule == "limit.cancelled") {
			throw;
		}
		DocumentValidation v;
		v.file_level = true;
		v.rows.push_back(FromDiagnostic(e.diag));
		out.push_back(std::move(v));
		return out;
	}
	for (size_t i = 0; i < docs.size(); i++) {
		DocumentValidation v;
		v.document_index = i;
		for (auto &w : docs[i].warnings) {
			if (w.rule == "xml.encoding" && (!docs[i].xml || docs[i].xml->invalid_utf8 > 0)) {
				// libxml2/xmllint reject invalid UTF-8; reading repairs it, validation must not
				v.rows.push_back(ErrorRowFor(w));
			}
		}
		const auto &d = docs[i].detection;
		const xsd::Schema *s = forced;
		if (!s && docs[i].xml) {
			auto id = SchemaFor(d, *docs[i].xml);
			s = id.empty() ? nullptr : xsd::FindSchema(id);
		}
		if (!s || !docs[i].xml) {
			ValidationRow r;
			r.kind = "scope"; // information: not checked, not a violation
			r.severity = "info";
			r.rule = "xsd.no_schema";
			std::string what = d.format == "none"      ? "a PDF without an e-invoice attachment"
			                   : d.format == "unknown" ? "a document that is not a recognised e-invoice"
			                                           : d.format;
			if (!d.profile.empty()) {
				what += " " + d.profile;
			}
			r.message = "no XSD for " + what +
			            "; structural validation covers CII invoices (Factur-X/ZUGFeRD 2.x profiles, XRechnung) and "
			            "UBL 2.1 Invoice/CreditNote";
			v.rows.push_back(std::move(r));
			out.push_back(std::move(v));
			continue;
		}
		v.schema = s->id;
		xsd::ValidateOptions vo;
		vo.max_violations = max_violations;
		try {
			for (auto &viol : xsd::Validate(*docs[i].xml, *s, ctx, vo)) {
				ValidationRow r;
				r.kind = "xsd";
				r.severity = "error";
				r.location = std::move(viol.location);
				r.rule = std::move(viol.rule);
				r.message = std::move(viol.message);
				v.rows.push_back(std::move(r));
			}
		} catch (const EdiError &e) {
			if (e.diag.rule == "limit.cancelled") {
				throw;
			}
			v.rows.push_back(FromDiagnostic(e.diag));
		}
		out.push_back(std::move(v));
	}
	return out;
}

} // namespace edi
