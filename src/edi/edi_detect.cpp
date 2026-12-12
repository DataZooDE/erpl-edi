#include "edi_detect.hpp"

#include <algorithm>
#include <cctype>
#include <regex>

namespace edi {

namespace {

const char *const ZF1_RSM = "urn:ferd:CrossIndustryDocument:invoice:1p0";
const char *const ZF1_RAM = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:12";
const char *const CIO_RSM = "urn:un:unece:uncefact:data:SCRDMCCBDACIOMessageStructure:100";
const char *const CIO_RAM = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:128";
const char *const UBL_PREFIX = "urn:oasis:names:specification:ubl:schema:xsd:";

bool Contains(const std::string &s, const char *needle) {
	return s.find(needle) != std::string::npos;
}

bool EndsWith(const std::string &s, const std::string &suffix) {
	return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string Lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
	return s;
}

std::string XrechnungVersion(const std::string &id) {
	static const std::regex re("xrechnung_([0-9]+(\\.[0-9]+)?)");
	std::smatch m;
	return std::regex_search(id, m, re) ? m[1].str() : "";
}

// Profile suffix of a Factur-X / ZUGFeRD 2.x / Order-X guideline (the part after the last ':').
std::string ProfileFromSuffix(const std::string &id) {
	auto pos = id.rfind(':');
	std::string tail = Lower(pos == std::string::npos ? id : id.substr(pos + 1));
	if (tail == "minimum") {
		return "MINIMUM";
	}
	if (tail == "basicwl") {
		return "BASIC WL";
	}
	if (tail == "basic") {
		return "BASIC";
	}
	if (tail == "en16931") {
		return "EN16931";
	}
	if (tail == "comfort") {
		return "COMFORT";
	}
	if (tail == "extended") {
		return "EXTENDED";
	}
	if (tail == "extended-ctc-fr") {
		return "EXTENDED-CTC-FR";
	}
	return "";
}

std::string GuidelineId(const XmlNode &root, const char *rsm, const char *ram, const char *context_name) {
	auto ctx = root.child(rsm, context_name);
	if (!ctx) {
		return "";
	}
	auto g = ctx->path({{ram, "GuidelineSpecifiedDocumentContextParameter"}, {ram, "ID"}});
	return g ? g->text : "";
}

} // namespace

void ClassifyCiiGuideline(const std::string &g, Detection &d) {
	d.specification_id = g;
	if (Contains(Lower(g), "xrechnung")) {
		d.format = "xrechnung";
		d.profile = "XRECHNUNG";
		d.version = XrechnungVersion(g);
		return;
	}
	if (Contains(g, "urn:factur-x.eu:1p0:") || Contains(g, "urn.cpro.gouv.fr:1p0:extended-ctc-fr")) {
		d.format = "zugferd";
		d.version = "1.0";
		d.profile = ProfileFromSuffix(g);
		return;
	}
	if (Contains(g, "urn:zugferd.de:2p0:")) {
		d.format = "zugferd";
		d.version = "2.0";
		d.profile = ProfileFromSuffix(g);
		return;
	}
	if (g == "urn:cen.eu:en16931:2017") {
		d.format = "zugferd";
		d.profile = "EN16931";
		return;
	}
	if (Contains(g, "peppol.eu:2017:poacc:billing:3.0")) {
		d.format = "peppol";
		d.profile = "BIS Billing 3.0";
		d.version = "3.0";
		return;
	}
	d.format = "cii";
	d.profile = g.rfind("urn:cen.eu:en16931:2017", 0) == 0 ? "EN16931" : "";
}

void ClassifyUblCustomization(const std::string &c, Detection &d) {
	d.specification_id = c;
	if (Contains(Lower(c), "xrechnung")) {
		d.format = "xrechnung";
		d.profile = "XRECHNUNG";
		d.version = XrechnungVersion(c);
		return;
	}
	if (Contains(c, "peppol.eu:2017:poacc:billing:3.0")) {
		d.format = "peppol";
		d.profile = "BIS Billing 3.0";
		d.version = "3.0";
		return;
	}
	if (Contains(c, "peppol.eu:poacc:trns:") || Contains(c, "peppol.eu:2017:poacc:")) {
		d.format = "peppol";
		d.version = "3.0";
		return;
	}
	d.format = "ubl";
	if (Contains(c, "extended-ctc-fr")) {
		d.profile = "EXTENDED-CTC-FR";
	} else if (c.rfind("urn:cen.eu:en16931:2017", 0) == 0) {
		d.profile = "EN16931";
	}
}

Detection DetectXml(const XmlDocument &doc) {
	Detection d;
	d.container = "xml";
	const auto &root = doc.root;
	d.root = (root.ns.empty() ? "" : "{" + BoundedSnippet(root.ns.str(), 70) + "}") + BoundedSnippet(root.name, 40);

	if (root.ns == ns::CII_RSM && root.name == "CrossIndustryInvoice") {
		d.syntax = "cii";
		d.document_class = "invoice";
		ClassifyCiiGuideline(GuidelineId(root, ns::CII_RSM, ns::CII_RAM, "ExchangedDocumentContext"), d);
		return d;
	}
	if (root.ns == ZF1_RSM && root.name == "CrossIndustryDocument") {
		d.syntax = "cii";
		d.document_class = "invoice";
		d.format = "zugferd";
		d.version = "1.0";
		auto g = GuidelineId(root, ZF1_RSM, ZF1_RAM, "SpecifiedExchangedDocumentContext");
		d.specification_id = g;
		d.profile = ProfileFromSuffix(g);
		return d;
	}
	if (root.ns == CIO_RSM && root.name == "SCRDMCCBDACIOMessageStructure") {
		// Order-X wraps the order in this message structure.
		d.syntax = "cii";
		d.document_class = "order";
		d.format = "order-x";
		auto g = GuidelineId(root, CIO_RSM, CIO_RAM, "ExchangedDocumentContext");
		d.specification_id = g;
		d.version = "1.0";
		d.profile = ProfileFromSuffix(g);
		return d;
	}
	if (root.ns.rfind(UBL_PREFIX, 0) == 0) {
		d.syntax = "ubl";
		static const std::pair<const char *, const char *> classes[] = {
		    {"Invoice", "invoice"},
		    {"CreditNote", "invoice"},
		    {"Order", "order"},
		    {"OrderResponse", "order_response"},
		    {"OrderChange", "order_change"},
		    {"DespatchAdvice", "despatch_advice"},
		    {"ReceiptAdvice", "receiving_advice"},
		};
		for (auto &c : classes) {
			if (root.name == c.first && EndsWith(root.ns, std::string(c.first) + "-2")) {
				d.document_class = c.second;
			}
		}
		auto cust = root.child(ns::UBL_CBC, "CustomizationID");
		ClassifyUblCustomization(cust ? cust->text : "", d);
		return d;
	}
	if (root.name == "Faktura" && Contains(root.ns, "crd.gov.pl/wzor/")) {
		d.syntax = "ksef";
		d.format = "ksef";
		d.document_class = "invoice";
		d.version = Contains(root.ns, "2025/06/25/13775") ? "FA(3)" : Contains(root.ns, "2023/06/29/12648") ? "FA(2)" : "";
		return d;
	}
	d.format = "unknown";
	return d;
}

std::string DescribeUnknownXml(const Detection &d) {
	std::string what = "well-formed XML, but not a supported business document";
	if (d.root.empty()) {
		return what;
	}
	std::string name = d.root, uri;
	if (name[0] == '{') {
		auto close = name.find('}');
		if (close != std::string::npos) {
			uri = name.substr(1, close - 1);
			name = name.substr(close + 1);
		}
	}
	what += " (root element <" + name + ">";
	if (!uri.empty()) {
		what += " in namespace '" + uri + "'";
	}
	return what + ")";
}

} // namespace edi
