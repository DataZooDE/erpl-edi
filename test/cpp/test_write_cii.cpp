// Tests for WriteCii (ADR 0005). Three layers:
//  1. round trip over every sample file: read -> write -> read gives the same invoice, modulo `dropped`;
//  2. hand-written expectations: concrete XPath values written down by hand, never taken from the output;
//  3. `dropped` is complete and exact: an invoice with every field filled, written and read back.

#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_document.hpp"
#include "edi_map.hpp"
#include "edi_validate.hpp"
#include "edi_write.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <sstream>

using namespace edi;
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------------------------------------------
// Files, parsing, XPath-ish access to the written document
// ---------------------------------------------------------------------------------------------------------------
std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::vector<std::string> ListXml(const std::string &dir) {
	std::vector<std::string> out;
	if (!fs::exists(dir)) {
		return out;
	}
	for (auto &e : fs::recursive_directory_iterator(dir)) {
		if (e.is_regular_file() && e.path().extension() == ".xml") {
			out.push_back(e.path().string());
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

XmlDocument Parse(const std::string &xml) {
	ParseContext ctx;
	return ParseXml(ByteView(xml), ctx);
}

Invoice ReadBack(const std::string &xml, std::vector<Diagnostic> *warnings = nullptr) {
	auto doc = Parse(xml);
	std::vector<Diagnostic> w;
	auto inv = MapCiiInvoice(doc, w);
	if (warnings) {
		*warnings = w;
	}
	return inv;
}

const char *NsFor(const std::string &prefix) {
	if (prefix == "rsm") {
		return ns::CII_RSM;
	}
	if (prefix == "ram") {
		return ns::CII_RAM;
	}
	if (prefix == "udt") {
		return ns::CII_UDT;
	}
	if (prefix == "qdt") {
		return ns::CII_QDT;
	}
	FAIL("unknown prefix " << prefix);
	return "";
}

const std::string ABSENT = "(absent)";

//! One step "pfx:Name" or "pfx:Name[n]" (1-based) below `n`; nullptr if there is no such child.
const XmlNode *Step(const XmlNode &n, const std::string &step) {
	auto colon = step.find(':');
	auto br = step.find('[');
	std::string pfx = step.substr(0, colon);
	std::string name = step.substr(colon + 1, br == std::string::npos ? std::string::npos : br - colon - 1);
	size_t nth = br == std::string::npos ? 1 : std::stoul(step.substr(br + 1));
	size_t seen = 0;
	for (auto &c : n.children) {
		if (c.name == name && c.ns == NsFor(pfx) && ++seen == nth) {
			return &c;
		}
	}
	return nullptr;
}

std::vector<std::string> Split(const std::string &s, char sep) {
	std::vector<std::string> out;
	std::string cur;
	for (char c : s) {
		if (c == sep) {
			out.push_back(cur);
			cur.clear();
		} else {
			cur += c;
		}
	}
	out.push_back(cur);
	return out;
}

//! The node at a path below the root, e.g. "rsm:ExchangedDocument/ram:ID"; "" is the root.
const XmlNode *Node(const XmlDocument &doc, std::string path) {
	const XmlNode *cur = &doc.root;
	while (!path.empty() && path.back() == '/') {
		path.pop_back();
	}
	if (path.empty()) {
		return cur;
	}
	for (auto &s : Split(path, '/')) {
		cur = Step(*cur, s);
		if (!cur) {
			return nullptr;
		}
	}
	return cur;
}

//! Text of the element at `path`, or the value of the attribute when the path ends in "/@name"; ABSENT if missing.
std::string At(const XmlDocument &doc, std::string path) {
	std::string attr;
	auto at = path.rfind("/@");
	if (at != std::string::npos) {
		attr = path.substr(at + 2);
		path = path.substr(0, at);
	}
	auto *n = Node(doc, path);
	if (!n) {
		return ABSENT;
	}
	if (!attr.empty()) {
		auto *a = n->attr(attr.c_str());
		return a ? *a : ABSENT;
	}
	return n->text;
}

//! How many children named like the last step of `path` (no index) the parent has.
size_t Count(const XmlDocument &doc, const std::string &path) {
	auto slash = path.rfind('/');
	std::string parent = slash == std::string::npos ? "" : path.substr(0, slash);
	std::string last = slash == std::string::npos ? path : path.substr(slash + 1);
	auto *p = Node(doc, parent);
	if (!p) {
		return 0;
	}
	size_t n = 0;
	for (size_t i = 1; Step(*p, last + "[" + std::to_string(i) + "]"); i++) {
		n++;
	}
	return n;
}

//! Local names of the child elements of the node at `path`, comma separated, in document order.
std::string Children(const XmlDocument &doc, const std::string &path) {
	auto *n = Node(doc, path);
	if (!n) {
		return ABSENT;
	}
	std::string out;
	for (auto &c : n->children) {
		out += (out.empty() ? "" : ",") + c.name;
	}
	return out;
}

bool Has(const std::vector<std::string> &v, const std::string &x) {
	return std::find(v.begin(), v.end(), x) != v.end();
}

std::string Join(const std::vector<std::string> &v) {
	std::string out;
	for (auto &s : v) {
		out += (out.empty() ? "" : ", ") + s;
	}
	return out;
}

std::string Sorted(std::vector<std::string> v) {
	std::sort(v.begin(), v.end());
	return Join(v);
}

//! Every violation of the schema EDI would pick for this document, as text; empty when valid.
std::string Violations(const std::string &xml) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	auto det = DetectXml(doc);
	auto id = SchemaFor(det, doc);
	if (id.empty()) {
		return "no schema for this document";
	}
	auto *schema = xsd::FindSchema(id);
	REQUIRE(schema != nullptr);
	std::string out;
	size_t n = 0;
	for (auto &v : xsd::Validate(doc, *schema, ctx)) {
		if (n++ < 8) {
			out += "\n  [" + id + "] " + v.rule + " " + v.location + ": " + v.message;
		}
	}
	return out;
}

std::string FirstDiff(const std::string &a, const std::string &b) {
	size_t i = 0;
	while (i < a.size() && i < b.size() && a[i] == b[i]) {
		i++;
	}
	size_t from = i > 100 ? i - 100 : 0;
	return "first difference at " + std::to_string(i) + "\n  want: ..." + a.substr(from, 220) + "\n  got:  ..." +
	       b.substr(from, 220);
}

// ---------------------------------------------------------------------------------------------------------------
// A walk over every field of an Invoice, written once. The visitors fill it, prune it by `dropped` paths and list
// its filled leaves. Paths are the ones WriteCii reports: "seller.address.lines[2]", "lines[3].price.net".
// ---------------------------------------------------------------------------------------------------------------
std::string P(const std::string &p, const char *name) {
	return p.empty() ? name : p + "." + name;
}

template <class V, class T, class F>
void WalkList(const std::string &p, std::vector<T> &vec, V &v, F f) {
	v.Begin(p, vec);
	for (size_t i = 0; i < vec.size(); i++) {
		f(vec[i], p + "[" + std::to_string(i + 1) + "]");
	}
	v.End(p, vec);
}

template <class V>
void WalkStrings(const std::string &p, std::vector<std::string> &vec, V &v) {
	WalkList(p, vec, v, [&](std::string &s, const std::string &ep) { v.S(ep, s); });
}

template <class V>
void WalkScheme(const std::string &p, SchemeId &s, V &v) {
	v.S(P(p, "scheme"), s.scheme);
	v.S(P(p, "id"), s.id);
}

template <class V>
void WalkParty(const std::string &p, Party &x, V &v) {
	v.S(P(p, "name"), x.name);
	v.S(P(p, "trading_name"), x.trading_name);
	WalkList(P(p, "ids"), x.ids, v, [&](SchemeId &s, const std::string &ep) { WalkScheme(ep, s, v); });
	WalkScheme(P(p, "legal_id"), x.legal_id, v);
	v.S(P(p, "vat_id"), x.vat_id);
	v.S(P(p, "tax_number"), x.tax_number);
	v.S(P(p, "legal_info"), x.legal_info);
	WalkScheme(P(p, "electronic_address"), x.electronic_address, v);
	WalkStrings(P(p, "address.lines"), x.address.lines, v);
	v.S(P(p, "address.city"), x.address.city);
	v.S(P(p, "address.postcode"), x.address.postcode);
	v.S(P(p, "address.subdivision"), x.address.subdivision);
	v.S(P(p, "address.country"), x.address.country);
	v.S(P(p, "contact.name"), x.contact.name);
	v.S(P(p, "contact.phone"), x.contact.phone);
	v.S(P(p, "contact.email"), x.contact.email);
}

template <class V>
void WalkAc(const std::string &p, AllowanceCharge &a, V &v) {
	v.B(P(p, "is_charge"), a.is_charge);
	v.S(P(p, "amount"), a.amount);
	v.S(P(p, "base_amount"), a.base_amount);
	v.S(P(p, "percent"), a.percent);
	v.S(P(p, "reason"), a.reason);
	v.S(P(p, "reason_code"), a.reason_code);
	v.S(P(p, "vat_category"), a.vat_category);
	v.S(P(p, "vat_rate"), a.vat_rate);
}

template <class V>
void WalkNotes(const std::string &p, std::vector<Note> &notes, V &v) {
	WalkList(p, notes, v, [&](Note &n, const std::string &ep) {
		v.S(P(ep, "subject_code"), n.subject_code);
		v.S(P(ep, "text"), n.text);
	});
}

template <class V>
void WalkLine(const std::string &p, InvoiceLine &l, V &v) {
	v.S(P(p, "id"), l.id);
	v.S(P(p, "quantity"), l.quantity);
	v.S(P(p, "unit"), l.unit);
	v.S(P(p, "net_amount"), l.net_amount);
	v.S(P(p, "purchase_order_line_reference"), l.purchase_order_line_reference);
	v.S(P(p, "purchase_order_reference"), l.purchase_order_reference);
	v.S(P(p, "despatch_advice_reference"), l.despatch_advice_reference);
	v.S(P(p, "buyer_accounting_reference"), l.buyer_accounting_reference);
	v.S(P(p, "period_start"), l.period_start);
	v.S(P(p, "period_end"), l.period_end);
	WalkNotes(P(p, "notes"), l.notes, v);
	WalkScheme(P(p, "invoiced_object"), l.invoiced_object, v);
	v.S(P(p, "price.net"), l.price.net);
	v.S(P(p, "price.gross"), l.price.gross);
	v.S(P(p, "price.discount"), l.price.discount);
	v.S(P(p, "price.base_quantity"), l.price.base_quantity);
	v.S(P(p, "price.base_unit"), l.price.base_unit);
	v.S(P(p, "vat.category"), l.vat.category);
	v.S(P(p, "vat.rate"), l.vat.rate);
	v.S(P(p, "item.name"), l.item.name);
	v.S(P(p, "item.description"), l.item.description);
	v.S(P(p, "item.seller_item_id"), l.item.seller_item_id);
	v.S(P(p, "item.buyer_item_id"), l.item.buyer_item_id);
	WalkScheme(P(p, "item.standard_id"), l.item.standard_id, v);
	v.S(P(p, "item.origin_country"), l.item.origin_country);
	WalkList(P(p, "item.classifications"), l.item.classifications, v, [&](Classification &c, const std::string &ep) {
		v.S(P(ep, "scheme"), c.scheme);
		v.S(P(ep, "version"), c.version);
		v.S(P(ep, "id"), c.id);
	});
	WalkList(P(p, "item.attributes"), l.item.attributes, v, [&](ItemAttribute &a, const std::string &ep) {
		v.S(P(ep, "name"), a.name);
		v.S(P(ep, "value"), a.value);
	});
	WalkList(P(p, "allowances_charges"), l.allowances_charges, v,
	         [&](AllowanceCharge &a, const std::string &ep) { WalkAc(ep, a, v); });
	v.S(P(p, "parent_line_id"), l.parent_line_id);
}

template <class V>
void WalkInvoice(Invoice &inv, V &v) {
	WalkScheme("envelope.sender", inv.envelope.sender, v);
	WalkScheme("envelope.receiver", inv.envelope.receiver, v);
	v.S("envelope.control_reference", inv.envelope.control_reference);
	v.S("envelope.prepared_at", inv.envelope.prepared_at);
	v.B("envelope.test", inv.envelope.test);
	v.S("type_code", inv.type_code);
	v.S("number", inv.number);
	v.S("issue_date", inv.issue_date);
	v.S("due_date", inv.due_date);
	v.S("currency", inv.currency);
	v.S("tax_currency", inv.tax_currency);
	v.S("buyer_reference", inv.buyer_reference);
	v.S("specification_id", inv.specification_id);
	v.S("business_process", inv.business_process);
	v.S("tax_point_date", inv.tax_point_date);
	v.S("period_start", inv.period_start);
	v.S("period_end", inv.period_end);
	v.S("tax_point_code", inv.tax_point_code);
	v.S("purchase_order_reference", inv.purchase_order_reference);
	v.S("sales_order_reference", inv.sales_order_reference);
	v.S("contract_reference", inv.contract_reference);
	v.S("project_reference", inv.project_reference);
	v.S("tender_reference", inv.tender_reference);
	v.S("despatch_advice_reference", inv.despatch_advice_reference);
	v.S("receiving_advice_reference", inv.receiving_advice_reference);
	v.S("buyer_accounting_reference", inv.buyer_accounting_reference);
	WalkScheme("invoiced_object", inv.invoiced_object, v);
	WalkList("preceding_invoices", inv.preceding_invoices, v, [&](PrecedingInvoice &x, const std::string &ep) {
		v.S(P(ep, "number"), x.number);
		v.S(P(ep, "issue_date"), x.issue_date);
	});
	WalkNotes("notes", inv.notes, v);
	WalkParty("seller", inv.seller, v);
	WalkParty("buyer", inv.buyer, v);
	WalkParty("payee", inv.payee, v);
	WalkParty("tax_representative", inv.tax_representative, v);
	WalkList("other_parties", inv.other_parties, v, [&](OtherParty &o, const std::string &ep) {
		v.S(P(ep, "role"), o.role);
		WalkParty(P(ep, "party"), o.party, v);
	});
	WalkParty("delivery.party", inv.delivery.party, v);
	v.S("delivery.date", inv.delivery.date);
	auto &pay = inv.payment;
	v.S("payment.means_code", pay.means_code);
	v.S("payment.means_text", pay.means_text);
	v.S("payment.reference", pay.reference);
	WalkList("payment.accounts", pay.accounts, v, [&](PaymentAccount &a, const std::string &ep) {
		v.S(P(ep, "iban"), a.iban);
		v.S(P(ep, "account_number"), a.account_number);
		v.S(P(ep, "bic"), a.bic);
		v.S(P(ep, "name"), a.name);
	});
	v.S("payment.card_number", pay.card_number);
	v.S("payment.card_holder", pay.card_holder);
	v.S("payment.mandate_reference", pay.mandate_reference);
	v.S("payment.creditor_id", pay.creditor_id);
	v.S("payment.debtor_account", pay.debtor_account);
	v.S("payment.terms", pay.terms);
	WalkList("allowances_charges", inv.allowances_charges, v,
	         [&](AllowanceCharge &a, const std::string &ep) { WalkAc(ep, a, v); });
	WalkList("vat_breakdown", inv.vat_breakdown, v, [&](VatBreakdown &b, const std::string &ep) {
		v.S(P(ep, "category"), b.category);
		v.S(P(ep, "rate"), b.rate);
		v.S(P(ep, "taxable"), b.taxable);
		v.S(P(ep, "tax"), b.tax);
		v.S(P(ep, "exemption_reason"), b.exemption_reason);
		v.S(P(ep, "exemption_code"), b.exemption_code);
	});
	auto &t = inv.totals;
	v.S("totals.line_net", t.line_net);
	v.S("totals.allowances", t.allowances);
	v.S("totals.charges", t.charges);
	v.S("totals.tax_exclusive", t.tax_exclusive);
	v.S("totals.tax", t.tax);
	v.S("totals.tax_in_tax_currency", t.tax_in_tax_currency);
	v.S("totals.tax_inclusive", t.tax_inclusive);
	v.S("totals.prepaid", t.prepaid);
	v.S("totals.rounding", t.rounding);
	v.S("totals.payable", t.payable);
	WalkList("lines", inv.lines, v, [&](InvoiceLine &l, const std::string &ep) { WalkLine(ep, l, v); });
	WalkList("attachments", inv.attachments, v, [&](Attachment &a, const std::string &ep) {
		v.S(P(ep, "id"), a.id);
		v.S(P(ep, "description"), a.description);
		v.S(P(ep, "mime"), a.mime);
		v.S(P(ep, "filename"), a.filename);
		v.S(P(ep, "uri"), a.uri);
		v.S(P(ep, "content"), a.content);
	});
}

//! Is `path` the dropped path `d` or below it ("lines[2]" covers "lines[2].id" and "lines[2].notes[1].text")?
bool Covered(const std::string &path, const std::string &d) {
	if (path.compare(0, d.size(), d) != 0) {
		return false;
	}
	return path.size() == d.size() || path[d.size()] == '.' || path[d.size()] == '[';
}

//! Clears everything below the dropped paths and removes dropped list elements.
struct Prune {
	const std::vector<std::string> &dropped;
	bool Gone(const std::string &path) const {
		for (auto &d : dropped) {
			if (Covered(path, d)) {
				return true;
			}
		}
		return false;
	}
	void S(const std::string &p, std::string &s) {
		if (Gone(p)) {
			s.clear();
		}
	}
	void B(const std::string &p, bool &b) {
		if (Gone(p)) {
			b = false;
		}
	}
	template <class T>
	void Begin(const std::string &, std::vector<T> &) {
	}
	template <class T>
	void End(const std::string &p, std::vector<T> &vec) {
		if (Gone(p)) {
			vec.clear();
			return;
		}
		for (size_t i = vec.size(); i > 0; i--) {
			if (Has(dropped, p + "[" + std::to_string(i) + "]")) {
				vec.erase(vec.begin() + (i - 1));
			}
		}
	}
};

//! Lists the paths of filled leaves (a bool counts when true).
struct Leaves {
	std::vector<std::string> paths;
	void S(const std::string &p, std::string &s) {
		if (!s.empty()) {
			paths.push_back(p);
		}
	}
	void B(const std::string &p, bool &b) {
		if (b) {
			paths.push_back(p);
		}
	}
	template <class T>
	void Begin(const std::string &, std::vector<T> &) {
	}
	template <class T>
	void End(const std::string &, std::vector<T> &) {
	}
};

bool IsDateLeaf(const std::string &path) {
	std::string last = path.substr(path.rfind('.') == std::string::npos ? 0 : path.rfind('.') + 1);
	for (auto *n : {"issue_date", "due_date", "tax_point_date", "period_start", "period_end", "date"}) {
		if (last == n) {
			return true;
		}
	}
	return false;
}

//! Fills every field with a distinct value, every list with two elements (`lines`: three).
struct Fill {
	bool nasty; // text with & < > " and a newline in it
	int n = 0;
	int ac = 0;
	template <class T>
	void Begin(const std::string &p, std::vector<T> &vec) {
		vec.resize(p == "lines" ? 3 : 2);
	}
	template <class T>
	void End(const std::string &, std::vector<T> &) {
	}
	void B(const std::string &p, bool &b) {
		// allowances/charges alternate: charge, allowance, charge, ...; envelope.test is true
		b = p.find("is_charge") == std::string::npos || (ac++ % 2) == 0;
	}
	void S(const std::string &p, std::string &s) {
		n++;
		char buf[64];
		if (IsDateLeaf(p)) {
			snprintf(buf, sizeof buf, "2026-%02d-%02d", n % 12 + 1, n % 28 + 1);
			s = buf;
		} else if (p == "currency") {
			s = "EUR";
		} else if (p == "tax_currency") {
			s = "USD";
		} else if (p == "tax_point_code") {
			s = "35";
		} else if (p == "other_parties[1].role") {
			s = "II";
		} else if (p == "other_parties[2].role") {
			s = "IV";
		} else if (p.size() > 8 && p.compare(p.size() - 8, 8, ".content") == 0) {
			s.clear();
			for (int i = 0; i < 256; i++) {
				s += static_cast<char>((i + n) & 0xFF);
			}
		} else {
			s = "s" + std::to_string(n) + (nasty ? " a&b <c> \"q\"\nz" : "");
		}
	}
};

Invoice FullInvoice(bool nasty) {
	Invoice inv;
	Fill f;
	f.nasty = nasty;
	WalkInvoice(inv, f);
	// only the third line is a sub-line: lines 1 and 2 keep their other fields in a profile without sub-lines
	inv.lines[0].parent_line_id.clear();
	inv.lines[1].parent_line_id.clear();
	return inv;
}

//! Strips leading and trailing white space of every text (the CII reader trims all element text).
struct Trim {
	void S(const std::string &, std::string &s) {
		auto b = s.find_first_not_of(" \t\r\n");
		auto e = s.find_last_not_of(" \t\r\n");
		s = b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
	}
	void B(const std::string &, bool &) {
	}
	template <class T>
	void Begin(const std::string &, std::vector<T> &) {
	}
	template <class T>
	void End(const std::string &, std::vector<T> &) {
	}
};

std::string Prunable(Invoice inv, const std::vector<std::string> &dropped, bool trim = false) {
	inv.envelope = Envelope(); // provenance, like profile: never written, never reported, never read back
	Prune p {dropped};
	WalkInvoice(inv, p);
	if (trim) {
		Trim t;
		WalkInvoice(inv, t);
	}
	return InvoiceToJson(inv);
}

} // namespace

// ===============================================================================================================
// 1. Round trip over every sample file
// ===============================================================================================================
namespace {

//! Differences that are not the writer's fault: a value the reader normalises or the sample holds in a form the
//! model cannot keep apart. `file` is a substring of the sample's path; `path` is cleared in both invoices
//! before the comparison ("xsd" instead of a path: the output is not validated).
struct Exception {
	const char *file;
	const char *path;
	const char *reason;
};
const std::vector<Exception> EXCEPTIONS = {
    {"", "<trim>",
     "the CII reader trims the white space around every text; UBL notes, names and descriptions keep it (about 6 files)"},
};

bool MapAny(const XmlDocument &doc, Invoice &inv) {
	std::vector<Diagnostic> w;
	try {
		if (doc.root.name == "CrossIndustryInvoice" && doc.root.ns == ns::CII_RSM) {
			inv = MapCiiInvoice(doc, w);
			return true;
		}
		if ((doc.root.name == "Invoice" && doc.root.ns == ns::UBL_INVOICE) ||
		    (doc.root.name == "CreditNote" && doc.root.ns == ns::UBL_CREDITNOTE)) {
			inv = MapUblInvoice(doc, w);
			return true;
		}
	} catch (const EdiError &) {
	}
	return false;
}

//! The sample needs EXTENDED (or the XRechnung extension): sub-lines, other parties, a line's own order or notes.
bool NeedsExtended(const XmlDocument &doc, const Invoice &inv) {
	auto det = DetectXml(doc);
	if (det.syntax == "cii" && (det.profile.compare(0, 8, "EXTENDED") == 0 ||
	                            det.specification_id.find("extension") != std::string::npos)) {
		return true;
	}
	if (!inv.other_parties.empty()) {
		return true;
	}
	for (auto &l : inv.lines) {
		if (!l.parent_line_id.empty() || !l.purchase_order_reference.empty() || !l.despatch_advice_reference.empty() ||
		    l.notes.size() > 1) {
			return true;
		}
	}
	return false;
}

} // namespace

TEST_CASE("write cii: every sample file survives read -> write -> read", "[write][cii][roundtrip]") {
	std::vector<std::string> files;
	for (auto *dir : {"test/data/committed", "test/data/external/peppol-billing", "test/data/external/corpus-zf2"}) {
		for (auto &f : ListXml(dir)) {
			files.push_back(f);
		}
	}
	REQUIRE(files.size() > 100);

	size_t invoices = 0, skipped = 0, runs = 0, with_drops = 0, exceptions_used = 0;
	std::set<std::string> drop_kinds;
	std::vector<std::string> failures;
	for (auto &file : files) {
		XmlDocument doc;
		try {
			doc = Parse(Slurp(file));
		} catch (const EdiError &) {
			skipped++;
			continue;
		}
		Invoice inv;
		if (!MapAny(doc, inv)) {
			skipped++;
			continue;
		}
		invoices++;
		bool ext = NeedsExtended(doc, inv);
		for (bool extended : ext ? std::vector<bool> {true, false} : std::vector<bool> {false}) {
			runs++;
			std::string label = file + (extended ? " [extended]" : " [en16931]");
			Written w;
			try {
				w = WriteCii(inv, extended);
			} catch (const std::exception &e) {
				failures.push_back(label + ": WriteCii threw " + e.what());
				continue;
			}
			Invoice back;
			try {
				back = ReadBack(w.payload);
			} catch (const std::exception &e) {
				failures.push_back(label + ": the output does not parse or map: " + e.what());
				continue;
			}
			std::vector<std::string> dropped = w.dropped;
			for (auto &d : dropped) {
				std::string kind; // the path with the list indices taken out: "lines[].price.discount"
				for (size_t i = 0; i < d.size(); i++) {
					if (d[i] == '[') {
						kind += "[]";
						i = d.find(']', i);
					} else {
						kind += d[i];
					}
				}
				drop_kinds.insert(kind);
			}
			with_drops += dropped.empty() ? 0 : 1;
			bool check_xsd = true, trim = false;
			for (auto &ex : EXCEPTIONS) {
				if (file.find(ex.file) == std::string::npos) {
					continue;
				}
				if (std::string(ex.path) == "xsd") {
					check_xsd = false;
				} else if (std::string(ex.path) == "<trim>") {
					trim = true;
				} else {
					dropped.push_back(ex.path);
					std::vector<std::string> one {ex.path};
					Prune p {one};
					WalkInvoice(back, p);
				}
			}
			auto want = Prunable(inv, dropped), got = InvoiceToJson(back);
			if (want != got && trim && Prunable(inv, dropped, true) == got) {
				exceptions_used++; // only white space at the edges of a text
				want = got;
			}
			if (want != got) {
				failures.push_back(label + ": the invoice read back differs; dropped: [" + Join(w.dropped) + "]\n  " +
				                   FirstDiff(want, got));
			}
			if (check_xsd) {
				auto v = Violations(w.payload);
				if (!v.empty()) {
					failures.push_back(label + ": schema violations:" + v);
				}
			}
		}
	}
	WARN("write cii round trip: " << files.size() << " xml files, " << invoices << " invoices, " << skipped
	                              << " skipped (not an invoice), " << runs << " writes, " << with_drops
	                              << " with a non-empty dropped list (" << Join({drop_kinds.begin(), drop_kinds.end()})
	                              << "), " << EXCEPTIONS.size() << " listed exception kinds, needed by " << exceptions_used
	                              << " of the writes");
	for (auto &f : failures) {
		UNSCOPED_INFO(f);
	}
	CHECK(failures.size() == 0);
	CHECK(invoices > 80);
}

// ===============================================================================================================
// 2. By hand: concrete values at concrete paths
// ===============================================================================================================
namespace {

const std::string TX = "rsm:SupplyChainTradeTransaction/";
const std::string AGR = TX + "ram:ApplicableHeaderTradeAgreement/";
const std::string DLV = TX + "ram:ApplicableHeaderTradeDelivery/";
const std::string SET = TX + "ram:ApplicableHeaderTradeSettlement/";
const std::string SUM = SET + "ram:SpecifiedTradeSettlementHeaderMonetarySummation/";
const std::string LI1 = TX + "ram:IncludedSupplyChainTradeLineItem[1]/";

Invoice Base() {
	Invoice inv;
	inv.specification_id = "urn:cen.eu:en16931:2017";
	inv.type_code = "380";
	inv.number = "R-2026-1";
	inv.issue_date = "2026-01-31";
	inv.currency = "EUR";
	inv.seller.name = "Seller GmbH";
	inv.seller.address.country = "DE";
	inv.buyer.name = "Buyer AG";
	inv.buyer.address.country = "DE";
	InvoiceLine l;
	l.id = "1";
	l.quantity = "2";
	l.unit = "C62";
	l.net_amount = "100.00";
	l.price.net = "50.00";
	l.vat.category = "S";
	l.vat.rate = "19";
	l.item.name = "Widget";
	inv.lines.push_back(l);
	VatBreakdown b;
	b.category = "S";
	b.rate = "19";
	b.taxable = "100.00";
	b.tax = "19.00";
	inv.vat_breakdown.push_back(b);
	inv.totals.line_net = "100.00";
	inv.totals.tax_exclusive = "100.00";
	inv.totals.tax = "19.00";
	inv.totals.tax_inclusive = "119.00";
	inv.totals.payable = "119.00";
	return inv;
}

} // namespace

TEST_CASE("write cii: header, context and a plain invoice", "[write][cii]") {
	auto inv = Base();
	inv.business_process = "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0";
	inv.specification_id = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
	inv.buyer_reference = "04011000-12345-34";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	CHECK(w.payload.rfind("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n", 0) == 0);
	auto d = Parse(w.payload);
	CHECK(d.root.name == "CrossIndustryInvoice");
	CHECK(d.root.ns == ns::CII_RSM);
	CHECK(At(d, "rsm:ExchangedDocumentContext/ram:GuidelineSpecifiedDocumentContextParameter/ram:ID") ==
	      "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0");
	CHECK(At(d, "rsm:ExchangedDocumentContext/ram:BusinessProcessSpecifiedDocumentContextParameter/ram:ID") ==
	      "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0");
	CHECK(At(d, "rsm:ExchangedDocument/ram:ID") == "R-2026-1");
	CHECK(At(d, "rsm:ExchangedDocument/ram:TypeCode") == "380");
	CHECK(At(d, "rsm:ExchangedDocument/ram:IssueDateTime/udt:DateTimeString") == "20260131");
	CHECK(At(d, "rsm:ExchangedDocument/ram:IssueDateTime/udt:DateTimeString/@format") == "102");
	CHECK(At(d, AGR + "ram:BuyerReference") == "04011000-12345-34");
	CHECK(At(d, AGR + "ram:SellerTradeParty/ram:Name") == "Seller GmbH");
	CHECK(At(d, AGR + "ram:SellerTradeParty/ram:PostalTradeAddress/ram:CountryID") == "DE");
	CHECK(At(d, AGR + "ram:BuyerTradeParty/ram:Name") == "Buyer AG");
	CHECK(At(d, SET + "ram:InvoiceCurrencyCode") == "EUR");
	CHECK(At(d, SUM + "ram:LineTotalAmount") == "100.00");
	CHECK(At(d, SUM + "ram:TaxBasisTotalAmount") == "100.00");
	CHECK(At(d, SUM + "ram:GrandTotalAmount") == "119.00");
	CHECK(At(d, SUM + "ram:DuePayableAmount") == "119.00");
	CHECK(At(d, LI1 + "ram:AssociatedDocumentLineDocument/ram:LineID") == "1");
	CHECK(At(d, LI1 + "ram:SpecifiedTradeProduct/ram:Name") == "Widget");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeAgreement/ram:NetPriceProductTradePrice/ram:ChargeAmount") == "50.00");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeSettlement/ram:ApplicableTradeTax/ram:TypeCode") == "VAT");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeSettlement/ram:ApplicableTradeTax/ram:CategoryCode") == "S");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeSettlement/ram:ApplicableTradeTax/ram:RateApplicablePercent") == "19");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:TypeCode") == "VAT");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:CalculatedAmount") == "19.00");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:BasisAmount") == "100.00");
	// element order of the XSD, level by level
	CHECK(Children(d, "") == "ExchangedDocumentContext,ExchangedDocument,SupplyChainTradeTransaction");
	CHECK(Children(d, "rsm:ExchangedDocumentContext") ==
	      "BusinessProcessSpecifiedDocumentContextParameter,GuidelineSpecifiedDocumentContextParameter");
	CHECK(Children(d, TX) == "IncludedSupplyChainTradeLineItem,ApplicableHeaderTradeAgreement,"
	                         "ApplicableHeaderTradeDelivery,ApplicableHeaderTradeSettlement");
	CHECK(Children(d, SET) == "InvoiceCurrencyCode,ApplicableTradeTax,SpecifiedTradeSettlementHeaderMonetarySummation");
	CHECK(Children(d, LI1) == "AssociatedDocumentLineDocument,SpecifiedTradeProduct,SpecifiedLineTradeAgreement,"
	                          "SpecifiedLineTradeDelivery,SpecifiedLineTradeSettlement");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: a credit note is the same root with positive amounts", "[write][cii]") {
	auto inv = Base();
	inv.type_code = "381";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(d.root.name == "CrossIndustryInvoice"); // CII has one root; the type code carries the credit note
	CHECK(At(d, "rsm:ExchangedDocument/ram:TypeCode") == "381");
	CHECK(At(d, SUM + "ram:LineTotalAmount") == "100.00");
	CHECK(At(d, SUM + "ram:TaxTotalAmount") == "19.00");
	CHECK(At(d, SUM + "ram:DuePayableAmount") == "119.00");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeDelivery/ram:BilledQuantity") == "2");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeDelivery/ram:BilledQuantity/@unitCode") == "C62");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeSettlement/ram:SpecifiedTradeSettlementLineMonetarySummation/"
	                   "ram:LineTotalAmount") == "100.00");
	// a negative amount is written as it is: nothing is flipped or computed
	inv.type_code = "380";
	inv.lines[0].quantity = "-2";
	inv.lines[0].net_amount = "-100.00";
	auto d2 = Parse(WriteCii(inv, false).payload);
	CHECK(At(d2, LI1 + "ram:SpecifiedLineTradeDelivery/ram:BilledQuantity") == "-2");
	CHECK(At(d2, LI1 + "ram:SpecifiedLineTradeSettlement/ram:SpecifiedTradeSettlementLineMonetarySummation/"
	                    "ram:LineTotalAmount") == "-100.00");
}

TEST_CASE("write cii: only the tax total carries a currency, a tax currency adds a second one", "[write][cii]") {
	auto inv = Base();
	inv.tax_currency = "USD";
	inv.totals.tax_in_tax_currency = "21.50";
	inv.totals.prepaid = "10.00";
	inv.totals.rounding = "0.01";
	inv.totals.allowances = "5.00";
	inv.totals.charges = "2.00";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(At(d, SET + "ram:TaxCurrencyCode") == "USD");
	CHECK(At(d, SET + "ram:InvoiceCurrencyCode") == "EUR");
	CHECK(Count(d, SUM + "ram:TaxTotalAmount") == 2);
	CHECK(At(d, SUM + "ram:TaxTotalAmount[1]") == "19.00");
	CHECK(At(d, SUM + "ram:TaxTotalAmount[1]/@currencyID") == "EUR");
	CHECK(At(d, SUM + "ram:TaxTotalAmount[2]") == "21.50");
	CHECK(At(d, SUM + "ram:TaxTotalAmount[2]/@currencyID") == "USD");
	for (auto *e : {"LineTotalAmount", "ChargeTotalAmount", "AllowanceTotalAmount", "TaxBasisTotalAmount", "RoundingAmount",
	                "GrandTotalAmount", "TotalPrepaidAmount", "DuePayableAmount"}) {
		INFO(e);
		CHECK(At(d, SUM + "ram:" + e + "/@currencyID") == ABSENT);
	}
	CHECK(At(d, SUM + "ram:ChargeTotalAmount") == "2.00");
	CHECK(At(d, SUM + "ram:AllowanceTotalAmount") == "5.00");
	CHECK(At(d, SUM + "ram:RoundingAmount") == "0.01");
	CHECK(At(d, SUM + "ram:TotalPrepaidAmount") == "10.00");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:CalculatedAmount/@currencyID") == ABSENT);
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeAgreement/ram:NetPriceProductTradePrice/ram:ChargeAmount/@currencyID") ==
	      ABSENT);
	CHECK(Children(d, SUM) == "LineTotalAmount,ChargeTotalAmount,AllowanceTotalAmount,TaxBasisTotalAmount,"
	                          "TaxTotalAmount,TaxTotalAmount,RoundingAmount,GrandTotalAmount,TotalPrepaidAmount,"
	                          "DuePayableAmount");
	CHECK(Violations(w.payload) == "");
	// the second total cannot be told from the first without a tax currency of its own: reported, not written
	inv.tax_currency.clear();
	auto w2 = WriteCii(inv, false);
	CHECK(Sorted(w2.dropped) == "totals.tax_in_tax_currency");
	CHECK(Count(Parse(w2.payload), SUM + "ram:TaxTotalAmount") == 1);
	inv.tax_currency = "EUR"; // the same currency as the invoice: the reader would read it as the invoice's tax total
	CHECK(Sorted(WriteCii(inv, false).dropped) == "totals.tax_in_tax_currency");
}

TEST_CASE("write cii: payment means - credit transfer with two accounts", "[write][cii]") {
	auto inv = Base();
	inv.payment.means_code = "58";
	inv.payment.means_text = "SEPA credit transfer";
	inv.payment.reference = "RF18 5390 0754 7034";
	inv.payment.accounts.push_back({"DE02120300000000202051", "", "BYLADEM1001", "Seller Konto"});
	inv.payment.accounts.push_back({"", "12345678", "", ""});
	inv.payment.terms = "Zahlbar in 14 Tagen";
	inv.due_date = "2026-02-14";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string PM = SET + "ram:SpecifiedTradeSettlementPaymentMeans";
	CHECK(At(d, SET + "ram:PaymentReference") == "RF18 5390 0754 7034");
	CHECK(Count(d, PM) == 2);
	CHECK(At(d, PM + "[1]/ram:TypeCode") == "58");
	CHECK(At(d, PM + "[1]/ram:Information") == "SEPA credit transfer");
	CHECK(At(d, PM + "[1]/ram:PayeePartyCreditorFinancialAccount/ram:IBANID") == "DE02120300000000202051");
	CHECK(At(d, PM + "[1]/ram:PayeePartyCreditorFinancialAccount/ram:AccountName") == "Seller Konto");
	CHECK(At(d, PM + "[1]/ram:PayeePartyCreditorFinancialAccount/ram:ProprietaryID") == ABSENT);
	CHECK(At(d, PM + "[1]/ram:PayeeSpecifiedCreditorFinancialInstitution/ram:BICID") == "BYLADEM1001");
	CHECK(At(d, PM + "[2]/ram:TypeCode") == "58");
	CHECK(At(d, PM + "[2]/ram:Information") == ABSENT);
	CHECK(At(d, PM + "[2]/ram:PayeePartyCreditorFinancialAccount/ram:IBANID") == ABSENT);
	CHECK(At(d, PM + "[2]/ram:PayeePartyCreditorFinancialAccount/ram:ProprietaryID") == "12345678");
	CHECK(At(d, PM + "[2]/ram:PayeeSpecifiedCreditorFinancialInstitution") == ABSENT);
	CHECK(Children(d, PM + "[1]") == "TypeCode,Information,PayeePartyCreditorFinancialAccount,"
	                                 "PayeeSpecifiedCreditorFinancialInstitution");
	const std::string PT = SET + "ram:SpecifiedTradePaymentTerms/";
	CHECK(At(d, PT + "ram:Description") == "Zahlbar in 14 Tagen");
	CHECK(At(d, PT + "ram:DueDateDateTime/udt:DateTimeString") == "20260214");
	CHECK(At(d, PT + "ram:DueDateDateTime/udt:DateTimeString/@format") == "102");
	CHECK(Children(d, SET) ==
	      "PaymentReference,InvoiceCurrencyCode,SpecifiedTradeSettlementPaymentMeans,SpecifiedTradeSettlementPaymentMeans,"
	      "ApplicableTradeTax,SpecifiedTradePaymentTerms,SpecifiedTradeSettlementHeaderMonetarySummation");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: payment means - card and direct debit", "[write][cii]") {
	auto inv = Base();
	inv.payment.means_code = "48";
	inv.payment.card_number = "1234";
	inv.payment.card_holder = "Erika Mustermann";
	auto d = Parse(WriteCii(inv, false).payload);
	const std::string PM = SET + "ram:SpecifiedTradeSettlementPaymentMeans[1]/";
	CHECK(Count(d, SET + "ram:SpecifiedTradeSettlementPaymentMeans") == 1);
	CHECK(At(d, PM + "ram:TypeCode") == "48");
	CHECK(At(d, PM + "ram:ApplicableTradeSettlementFinancialCard/ram:ID") == "1234");
	CHECK(At(d, PM + "ram:ApplicableTradeSettlementFinancialCard/ram:CardholderName") == "Erika Mustermann");
	CHECK(At(d, PM + "ram:PayeePartyCreditorFinancialAccount") == ABSENT);

	auto dd = Base();
	dd.payment.means_code = "59";
	dd.payment.mandate_reference = "MANDATE-77";
	dd.payment.creditor_id = "DE98ZZZ09999999999";
	dd.payment.debtor_account = "DE89370400440532013000";
	auto w = WriteCii(dd, false);
	CHECK(w.dropped.empty());
	auto d2 = Parse(w.payload);
	CHECK(At(d2, SET + "ram:CreditorReferenceID") == "DE98ZZZ09999999999");
	CHECK(At(d2, SET + "ram:SpecifiedTradePaymentTerms/ram:DirectDebitMandateID") == "MANDATE-77");
	CHECK(At(d2, SET + "ram:SpecifiedTradeSettlementPaymentMeans/ram:TypeCode") == "59");
	CHECK(At(d2, SET + "ram:SpecifiedTradeSettlementPaymentMeans/ram:PayerPartyDebtorFinancialAccount/ram:IBANID") ==
	      "DE89370400440532013000");
	CHECK(Children(d2, SET + "ram:SpecifiedTradeSettlementPaymentMeans") == "TypeCode,PayerPartyDebtorFinancialAccount");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: allowances and charges, at header and line", "[write][cii]") {
	auto inv = Base();
	AllowanceCharge a;
	a.amount = "10.00";
	a.base_amount = "100.00";
	a.percent = "10";
	a.reason = "Treuerabatt";
	a.reason_code = "95";
	a.vat_category = "S";
	a.vat_rate = "19";
	AllowanceCharge c;
	c.is_charge = true;
	c.amount = "5.00";
	c.reason = "Fracht";
	c.reason_code = "FC";
	c.vat_category = "E";
	c.vat_rate = "0";
	inv.allowances_charges = {a, c};
	AllowanceCharge la;
	la.amount = "1.50";
	la.reason = "Mengenrabatt";
	AllowanceCharge lc;
	lc.is_charge = true;
	lc.amount = "0.75";
	lc.reason_code = "ABL";
	inv.lines[0].allowances_charges = {la, lc};
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string AC = SET + "ram:SpecifiedTradeAllowanceCharge";
	CHECK(Count(d, AC) == 2);
	CHECK(At(d, AC + "[1]/ram:ChargeIndicator/udt:Indicator") == "false");
	CHECK(At(d, AC + "[1]/ram:CalculationPercent") == "10");
	CHECK(At(d, AC + "[1]/ram:BasisAmount") == "100.00");
	CHECK(At(d, AC + "[1]/ram:ActualAmount") == "10.00");
	CHECK(At(d, AC + "[1]/ram:ReasonCode") == "95");
	CHECK(At(d, AC + "[1]/ram:Reason") == "Treuerabatt");
	CHECK(At(d, AC + "[1]/ram:CategoryTradeTax/ram:TypeCode") == "VAT");
	CHECK(At(d, AC + "[1]/ram:CategoryTradeTax/ram:CategoryCode") == "S");
	CHECK(At(d, AC + "[1]/ram:CategoryTradeTax/ram:RateApplicablePercent") == "19");
	CHECK(Children(d, AC + "[1]") ==
	      "ChargeIndicator,CalculationPercent,BasisAmount,ActualAmount,ReasonCode,Reason,CategoryTradeTax");
	CHECK(Children(d, AC + "[1]/ram:CategoryTradeTax") == "TypeCode,CategoryCode,RateApplicablePercent");
	CHECK(At(d, AC + "[2]/ram:ChargeIndicator/udt:Indicator") == "true");
	CHECK(At(d, AC + "[2]/ram:ActualAmount") == "5.00");
	CHECK(At(d, AC + "[2]/ram:ReasonCode") == "FC");
	CHECK(At(d, AC + "[2]/ram:Reason") == "Fracht");
	CHECK(At(d, AC + "[2]/ram:CategoryTradeTax/ram:CategoryCode") == "E");
	CHECK(At(d, AC + "[2]/ram:CategoryTradeTax/ram:RateApplicablePercent") == "0");
	CHECK(At(d, AC + "[2]/ram:CalculationPercent") == ABSENT);
	const std::string LAC = LI1 + "ram:SpecifiedLineTradeSettlement/ram:SpecifiedTradeAllowanceCharge";
	CHECK(Count(d, LAC) == 2);
	CHECK(At(d, LAC + "[1]/ram:ChargeIndicator/udt:Indicator") == "false");
	CHECK(At(d, LAC + "[1]/ram:ActualAmount") == "1.50");
	CHECK(At(d, LAC + "[1]/ram:Reason") == "Mengenrabatt");
	CHECK(At(d, LAC + "[1]/ram:CategoryTradeTax") == ABSENT);
	CHECK(At(d, LAC + "[2]/ram:ChargeIndicator/udt:Indicator") == "true");
	CHECK(At(d, LAC + "[2]/ram:ActualAmount") == "0.75");
	CHECK(At(d, LAC + "[2]/ram:ReasonCode") == "ABL");
	CHECK(Children(d, LI1 + "ram:SpecifiedLineTradeSettlement") ==
	      "ApplicableTradeTax,SpecifiedTradeAllowanceCharge,SpecifiedTradeAllowanceCharge,"
	      "SpecifiedTradeSettlementLineMonetarySummation");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: line price with gross, discount and base quantity", "[write][cii]") {
	auto inv = Base();
	auto &p = inv.lines[0].price;
	p.gross = "55.00";
	p.discount = "5.00";
	p.net = "50.00";
	p.base_quantity = "10";
	p.base_unit = "KGM";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string AGRL = LI1 + "ram:SpecifiedLineTradeAgreement/";
	CHECK(At(d, AGRL + "ram:GrossPriceProductTradePrice/ram:ChargeAmount") == "55.00");
	CHECK(At(d, AGRL + "ram:GrossPriceProductTradePrice/ram:AppliedTradeAllowanceCharge/ram:ChargeIndicator/udt:Indicator") ==
	      "false");
	CHECK(At(d, AGRL + "ram:GrossPriceProductTradePrice/ram:AppliedTradeAllowanceCharge/ram:ActualAmount") == "5.00");
	CHECK(At(d, AGRL + "ram:NetPriceProductTradePrice/ram:ChargeAmount") == "50.00");
	CHECK(At(d, AGRL + "ram:NetPriceProductTradePrice/ram:BasisQuantity") == "10");
	CHECK(At(d, AGRL + "ram:NetPriceProductTradePrice/ram:BasisQuantity/@unitCode") == "KGM");
	CHECK(Children(d, AGRL) == "GrossPriceProductTradePrice,NetPriceProductTradePrice");
	CHECK(Violations(w.payload) == "");
	auto back = ReadBack(w.payload);
	CHECK(back.lines[0].price.gross == "55.00");
	CHECK(back.lines[0].price.discount == "5.00");
	CHECK(back.lines[0].price.base_quantity == "10");
	CHECK(back.lines[0].price.base_unit == "KGM");
	// a unit without a quantity has no element to sit on
	inv.lines[0].price.base_quantity.clear();
	CHECK(Sorted(WriteCii(inv, false).dropped) == "lines[1].price.base_unit");
}

TEST_CASE("write cii: an attachment with binary content", "[write][cii]") {
	auto inv = Base();
	Attachment a;
	a.id = "ATT-1";
	a.description = "Delivery note";
	a.mime = "application/pdf";
	a.filename = "note 1.pdf";
	a.content = "Hello, CII!";
	Attachment b;
	b.id = "ATT-2";
	b.uri = "https://example.com/doc/2";
	Attachment bin;
	bin.id = "ATT-3";
	bin.mime = "application/octet-stream";
	bin.filename = "all.bin";
	for (int i = 0; i < 256; i++) {
		bin.content += static_cast<char>(i);
	}
	for (int i = 255; i >= 0; i--) {
		bin.content += static_cast<char>(i);
	}
	Attachment m, m2;
	m.id = "one";
	m.mime = "text/plain";
	m.filename = "m.txt";
	m.content = "M";
	m2 = m;
	m2.id = "two";
	m2.content = "Ma";
	inv.attachments = {a, b, bin, m, m2};
	inv.tender_reference = "TENDER-9";
	inv.invoiced_object = {"AAA", "OBJ-1"};
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string R = AGR + "ram:AdditionalReferencedDocument";
	CHECK(Count(d, R) == 7); // tender, invoiced object, five attachments
	CHECK(At(d, R + "[1]/ram:IssuerAssignedID") == "TENDER-9");
	CHECK(At(d, R + "[1]/ram:TypeCode") == "50");
	CHECK(At(d, R + "[2]/ram:IssuerAssignedID") == "OBJ-1");
	CHECK(At(d, R + "[2]/ram:TypeCode") == "130");
	CHECK(At(d, R + "[2]/ram:ReferenceTypeCode") == "AAA");
	CHECK(At(d, R + "[3]/ram:IssuerAssignedID") == "ATT-1");
	CHECK(At(d, R + "[3]/ram:TypeCode") == "916");
	CHECK(At(d, R + "[3]/ram:Name") == "Delivery note");
	CHECK(At(d, R + "[3]/ram:AttachmentBinaryObject") == "SGVsbG8sIENJSSE="); // base64("Hello, CII!")
	CHECK(At(d, R + "[3]/ram:AttachmentBinaryObject/@mimeCode") == "application/pdf");
	CHECK(At(d, R + "[3]/ram:AttachmentBinaryObject/@filename") == "note 1.pdf");
	CHECK(Children(d, R + "[3]") == "IssuerAssignedID,TypeCode,Name,AttachmentBinaryObject");
	CHECK(At(d, R + "[4]/ram:URIID") == "https://example.com/doc/2");
	CHECK(At(d, R + "[4]/ram:TypeCode") == "916");
	CHECK(At(d, R + "[4]/ram:AttachmentBinaryObject") == ABSENT);
	CHECK(At(d, R + "[6]/ram:AttachmentBinaryObject") == "TQ=="); // base64("M")
	CHECK(At(d, R + "[7]/ram:AttachmentBinaryObject") == "TWE="); // base64("Ma")
	CHECK(Violations(w.payload) == "");
	auto back = ReadBack(w.payload);
	REQUIRE(back.attachments.size() == 5);
	CHECK(back.attachments[0].content == "Hello, CII!");
	CHECK(back.attachments[2].content == bin.content); // every byte value, twice
	CHECK(back.attachments[2].content.size() == 512);
	CHECK(back.attachments[3].content == "M");
	CHECK(back.attachments[4].content == "Ma");
	CHECK(back.attachments[0].filename == "note 1.pdf");
	CHECK(back.attachments[1].uri == "https://example.com/doc/2");
	CHECK(back.tender_reference == "TENDER-9");
	CHECK(back.invoiced_object.id == "OBJ-1");
	CHECK(back.invoiced_object.scheme == "AAA");
}

TEST_CASE("write cii: notes with a subject code", "[write][cii]") {
	auto inv = Base();
	inv.notes = {{"AAI", "Allgemeine Information"}, {"", "ohne Code"}, {"REG", "HRB 12345"}};
	inv.lines[0].notes = {{"", "Zeilennotiz"}};
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string N = "rsm:ExchangedDocument/ram:IncludedNote";
	CHECK(Count(d, N) == 3);
	CHECK(At(d, N + "[1]/ram:Content") == "Allgemeine Information");
	CHECK(At(d, N + "[1]/ram:SubjectCode") == "AAI");
	CHECK(Children(d, N + "[1]") == "Content,SubjectCode");
	CHECK(At(d, N + "[2]/ram:Content") == "ohne Code");
	CHECK(At(d, N + "[2]/ram:SubjectCode") == ABSENT);
	CHECK(At(d, N + "[3]/ram:Content") == "HRB 12345");
	CHECK(At(d, N + "[3]/ram:SubjectCode") == "REG");
	CHECK(At(d, LI1 + "ram:AssociatedDocumentLineDocument/ram:IncludedNote/ram:Content") == "Zeilennotiz");
	CHECK(Children(d, "rsm:ExchangedDocument") == "ID,TypeCode,IssueDateTime,IncludedNote,IncludedNote,IncludedNote");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: sub-lines need EXTENDED and stay flat", "[write][cii]") {
	auto inv = Base();
	InvoiceLine child = inv.lines[0];
	child.id = "1.1";
	child.parent_line_id = "1";
	child.item.name = "Part of the widget";
	InvoiceLine second = inv.lines[0];
	second.id = "2";
	second.item.name = "Gadget";
	inv.lines = {inv.lines[0], child, second};
	inv.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";

	auto w = WriteCii(inv, true);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string LI = TX + "ram:IncludedSupplyChainTradeLineItem";
	CHECK(Count(d, LI) == 3);
	CHECK(At(d, LI + "[2]/ram:AssociatedDocumentLineDocument/ram:LineID") == "1.1");
	CHECK(At(d, LI + "[2]/ram:AssociatedDocumentLineDocument/ram:ParentLineID") == "1");
	CHECK(Children(d, LI + "[2]/ram:AssociatedDocumentLineDocument") == "LineID,ParentLineID");
	CHECK(At(d, LI + "[1]/ram:AssociatedDocumentLineDocument/ram:ParentLineID") == ABSENT);
	CHECK(At(d, LI + "[3]/ram:AssociatedDocumentLineDocument/ram:LineID") == "2");
	CHECK(Violations(w.payload) == "");

	inv.specification_id = "urn:cen.eu:en16931:2017";
	auto w2 = WriteCii(inv, false);
	CHECK(Sorted(w2.dropped) == "lines[2]");
	auto d2 = Parse(w2.payload);
	CHECK(Count(d2, LI) == 2);
	CHECK(At(d2, LI + "[1]/ram:AssociatedDocumentLineDocument/ram:LineID") == "1");
	CHECK(At(d2, LI + "[2]/ram:AssociatedDocumentLineDocument/ram:LineID") == "2");
	CHECK(At(d2, LI + "[2]/ram:SpecifiedTradeProduct/ram:Name") == "Gadget");
	CHECK(w2.payload.find("ParentLineID") == std::string::npos);
	CHECK(Violations(w2.payload) == "");
}

TEST_CASE("write cii: EXTENDED-only elements are written or reported", "[write][cii]") {
	auto inv = Base();
	inv.specification_id = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
	Party issuer;
	issuer.name = "Issuer Ltd";
	issuer.address.country = "GB";
	Party recipient;
	recipient.name = "Recipient SA";
	Party payer;
	payer.name = "Payer Inc";
	inv.other_parties = {{"II", issuer}, {"IV", recipient}, {"PR", payer}};
	inv.lines[0].purchase_order_reference = "PO-77";
	inv.lines[0].purchase_order_line_reference = "10";
	inv.lines[0].despatch_advice_reference = "DN-5";
	inv.lines[0].notes = {{"", "first"}, {"", "second"}};

	auto w = WriteCii(inv, true);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(At(d, SET + "ram:InvoicerTradeParty/ram:Name") == "Issuer Ltd");
	CHECK(At(d, SET + "ram:InvoicerTradeParty/ram:PostalTradeAddress/ram:CountryID") == "GB");
	CHECK(At(d, SET + "ram:InvoiceeTradeParty/ram:Name") == "Recipient SA");
	CHECK(At(d, SET + "ram:PayerTradeParty/ram:Name") == "Payer Inc");
	CHECK(Children(d, SET) == "InvoiceCurrencyCode,InvoicerTradeParty,InvoiceeTradeParty,PayerTradeParty,"
	                          "ApplicableTradeTax,SpecifiedTradeSettlementHeaderMonetarySummation");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID") ==
	      "PO-77");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:LineID") == "10");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeDelivery/ram:DespatchAdviceReferencedDocument/ram:IssuerAssignedID") ==
	      "DN-5");
	CHECK(Count(d, LI1 + "ram:AssociatedDocumentLineDocument/ram:IncludedNote") == 2);
	CHECK(Violations(w.payload) == "");
	auto back = ReadBack(w.payload);
	REQUIRE(back.other_parties.size() == 3);
	CHECK(back.other_parties[0].role == "II");
	CHECK(back.other_parties[1].role == "IV");
	CHECK(back.other_parties[2].role == "PR");
	CHECK(back.lines[0].purchase_order_reference == "PO-77");
	CHECK(back.lines[0].despatch_advice_reference == "DN-5");

	// without EXTENDED: reported by model path, and not written
	auto w2 = WriteCii(inv, false);
	CHECK(Sorted(w2.dropped) == Sorted({"other_parties", "lines[1].purchase_order_reference",
	                                    "lines[1].despatch_advice_reference", "lines[1].notes[2]"}));
	auto d2 = Parse(w2.payload);
	CHECK(At(d2, SET + "ram:InvoicerTradeParty") == ABSENT);
	CHECK(At(d2, SET + "ram:InvoiceeTradeParty") == ABSENT);
	CHECK(At(d2, SET + "ram:PayerTradeParty") == ABSENT);
	CHECK(At(d2, LI1 + "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID") == ABSENT);
	CHECK(At(d2, LI1 + "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:LineID") == "10");
	CHECK(At(d2, LI1 + "ram:SpecifiedLineTradeDelivery/ram:DespatchAdviceReferencedDocument") == ABSENT);
	CHECK(Count(d2, LI1 + "ram:AssociatedDocumentLineDocument/ram:IncludedNote") == 1);
	CHECK(At(d2, LI1 + "ram:AssociatedDocumentLineDocument/ram:IncludedNote/ram:Content") == "first");
}

TEST_CASE("write cii: a party role CII has no element for is reported by index", "[write][cii]") {
	auto inv = Base();
	Party x;
	x.name = "X";
	Party y = x;
	y.name = "Y";
	inv.other_parties = {{"II", x}, {"ZZ", y}, {"II", y}, {"", y}, {"PR", x}};
	auto w = WriteCii(inv, true);
	CHECK(Sorted(w.dropped) == Sorted({"other_parties[2]", "other_parties[3]", "other_parties[4]"}));
	auto d = Parse(w.payload);
	CHECK(Count(d, SET + "ram:InvoicerTradeParty") == 1);
	CHECK(At(d, SET + "ram:InvoicerTradeParty/ram:Name") == "X");
	CHECK(At(d, SET + "ram:PayerTradeParty/ram:Name") == "X");
}

TEST_CASE("write cii: tax point date and code go into every VAT row, as UNTDID 2475", "[write][cii]") {
	auto inv = Base();
	VatBreakdown z;
	z.category = "Z";
	z.rate = "0";
	z.taxable = "10.00";
	z.tax = "0.00";
	inv.vat_breakdown.push_back(z);
	inv.tax_point_date = "2026-03-15";
	const std::string T = SET + "ram:ApplicableTradeTax";
	// UNTDID 2005 (the model) -> UNTDID 2475 (CII)
	for (auto code : std::vector<std::pair<std::string, std::string>> {{"3", "5"}, {"35", "29"}, {"432", "72"}}) {
		inv.tax_point_code = code.first;
		auto w = WriteCii(inv, false);
		CHECK(w.dropped.empty());
		auto d = Parse(w.payload);
		INFO(code.first);
		// one TaxPointDate per invoice (CII-SR-461), in the first row; the code in every row
		CHECK(At(d, T + "[1]/ram:TaxPointDate/udt:DateString") == "20260315");
		CHECK(At(d, T + "[1]/ram:TaxPointDate/udt:DateString/@format") == "102");
		CHECK(At(d, T + "[2]/ram:TaxPointDate/udt:DateString") == ABSENT);
		for (auto row : {"[1]", "[2]"}) {
			CHECK(At(d, T + row + "/ram:DueDateTypeCode") == code.second);
		}
		CHECK(ReadBack(w.payload).tax_point_date == "2026-03-15");
		CHECK(Children(d, T + "[1]") ==
		      "CalculatedAmount,TypeCode,BasisAmount,CategoryCode,TaxPointDate,DueDateTypeCode,RateApplicablePercent");
		CHECK(Violations(w.payload) == "");
		CHECK(ReadBack(w.payload).tax_point_code == code.first);
	}
	// no breakdown row: nowhere to put them
	inv.vat_breakdown.clear();
	inv.tax_point_code = "35";
	auto w = WriteCii(inv, false);
	CHECK(Sorted(w.dropped) == Sorted({"tax_point_date", "tax_point_code"}));
	CHECK(w.payload.find("TaxPointDate") == std::string::npos);
	CHECK(w.payload.find("DueDateTypeCode") == std::string::npos);
}

TEST_CASE("write cii: dates are format 102, a date that is not YYYY-MM-DD is reported", "[write][cii]") {
	auto inv = Base();
	inv.due_date = "2026-02-28";
	inv.period_start = "2026-01-01";
	inv.period_end = "2026-01-31";
	inv.delivery.date = "2026-01-30";
	inv.preceding_invoices = {{"R-2025-9", "2025-12-24"}, {"R-2025-10", ""}};
	inv.lines[0].period_start = "2026-01-05";
	inv.lines[0].period_end = "2026-01-06";
	// one InvoiceReferencedDocument in the header (D16B, which KoSIT validates XRechnung CII against); EXTENDED holds more
	auto w = WriteCii(inv, true);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(At(d, SET + "ram:SpecifiedTradePaymentTerms/ram:DueDateDateTime/udt:DateTimeString") == "20260228");
	CHECK(At(d, SET + "ram:BillingSpecifiedPeriod/ram:StartDateTime/udt:DateTimeString") == "20260101");
	CHECK(At(d, SET + "ram:BillingSpecifiedPeriod/ram:StartDateTime/udt:DateTimeString/@format") == "102");
	CHECK(At(d, SET + "ram:BillingSpecifiedPeriod/ram:EndDateTime/udt:DateTimeString") == "20260131");
	CHECK(At(d, DLV + "ram:ActualDeliverySupplyChainEvent/ram:OccurrenceDateTime/udt:DateTimeString") == "20260130");
	CHECK(At(d, SET + "ram:InvoiceReferencedDocument[1]/ram:IssuerAssignedID") == "R-2025-9");
	CHECK(At(d, SET + "ram:InvoiceReferencedDocument[1]/ram:FormattedIssueDateTime/qdt:DateTimeString") == "20251224");
	CHECK(At(d, SET + "ram:InvoiceReferencedDocument[1]/ram:FormattedIssueDateTime/qdt:DateTimeString/@format") == "102");
	CHECK(At(d, SET + "ram:InvoiceReferencedDocument[2]/ram:IssuerAssignedID") == "R-2025-10");
	CHECK(At(d, SET + "ram:InvoiceReferencedDocument[2]/ram:FormattedIssueDateTime") == ABSENT);
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeSettlement/ram:BillingSpecifiedPeriod/ram:StartDateTime/udt:DateTimeString") ==
	      "20260105");
	CHECK(Violations(w.payload) == "");
	auto w1 = WriteCii(inv, false);
	CHECK(w1.dropped == std::vector<std::string> {"preceding_invoices[2]"});
	CHECK(At(Parse(w1.payload), SET + "ram:InvoiceReferencedDocument[2]/ram:IssuerAssignedID") == ABSENT);
	inv.preceding_invoices.pop_back();

	// the reader keeps a date it cannot convert as text; a document cannot hold it as format 102
	inv.due_date = "31.01.2026";
	inv.period_end = "2026-13-45";
	inv.preceding_invoices[0].issue_date = "20251224";
	auto w2 = WriteCii(inv, false);
	CHECK(Sorted(w2.dropped) == Sorted({"due_date", "period_end", "preceding_invoices[1].issue_date"}));
	auto d2 = Parse(w2.payload);
	CHECK(At(d2, SET + "ram:SpecifiedTradePaymentTerms") == ABSENT);
	CHECK(At(d2, SET + "ram:BillingSpecifiedPeriod/ram:EndDateTime") == ABSENT);
	CHECK(At(d2, SET + "ram:BillingSpecifiedPeriod/ram:StartDateTime/udt:DateTimeString") == "20260101");
}

TEST_CASE("write cii: parties, identifiers, address, contact", "[write][cii]") {
	auto inv = Base();
	auto &s = inv.seller;
	s.name = "Seller GmbH";
	s.trading_name = "Seller Shop";
	s.ids = {{"", "SELLER-1"}, {"0088", "4012345000009"}, {"0060", "123456789"}};
	s.legal_id = {"0002", "552 081 317"};
	s.vat_id = "DE123456789";
	s.tax_number = "201/113/40209";
	s.legal_info = "Amtsgericht Berlin HRB 1234";
	s.electronic_address = {"EM", "seller@example.com"};
	s.address.lines = {"Hauptstr. 1", "Hinterhaus", "3. OG"};
	s.address.city = "Berlin";
	s.address.postcode = "10115";
	s.address.subdivision = "BE";
	s.address.country = "DE";
	s.contact = {"Erika Mustermann", "+49 30 1234", "erika@example.com"};
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string S = AGR + "ram:SellerTradeParty/";
	CHECK(At(d, S + "ram:ID") == "SELLER-1");
	CHECK(At(d, S + "ram:GlobalID[1]") == "4012345000009");
	CHECK(At(d, S + "ram:GlobalID[1]/@schemeID") == "0088");
	CHECK(At(d, S + "ram:GlobalID[2]/@schemeID") == "0060");
	CHECK(At(d, S + "ram:Name") == "Seller GmbH");
	CHECK(At(d, S + "ram:Description") == "Amtsgericht Berlin HRB 1234");
	CHECK(At(d, S + "ram:SpecifiedLegalOrganization/ram:ID") == "552 081 317");
	CHECK(At(d, S + "ram:SpecifiedLegalOrganization/ram:ID/@schemeID") == "0002");
	CHECK(At(d, S + "ram:SpecifiedLegalOrganization/ram:TradingBusinessName") == "Seller Shop");
	CHECK(At(d, S + "ram:DefinedTradeContact/ram:PersonName") == "Erika Mustermann");
	CHECK(At(d, S + "ram:DefinedTradeContact/ram:TelephoneUniversalCommunication/ram:CompleteNumber") == "+49 30 1234");
	CHECK(At(d, S + "ram:DefinedTradeContact/ram:EmailURIUniversalCommunication/ram:URIID") == "erika@example.com");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:PostcodeCode") == "10115");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:LineOne") == "Hauptstr. 1");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:LineTwo") == "Hinterhaus");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:LineThree") == "3. OG");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:CityName") == "Berlin");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:CountryID") == "DE");
	CHECK(At(d, S + "ram:PostalTradeAddress/ram:CountrySubDivisionName") == "BE");
	CHECK(At(d, S + "ram:URIUniversalCommunication/ram:URIID") == "seller@example.com");
	CHECK(At(d, S + "ram:URIUniversalCommunication/ram:URIID/@schemeID") == "EM");
	CHECK(At(d, S + "ram:SpecifiedTaxRegistration[1]/ram:ID") == "DE123456789");
	CHECK(At(d, S + "ram:SpecifiedTaxRegistration[1]/ram:ID/@schemeID") == "VA");
	CHECK(At(d, S + "ram:SpecifiedTaxRegistration[2]/ram:ID") == "201/113/40209");
	CHECK(At(d, S + "ram:SpecifiedTaxRegistration[2]/ram:ID/@schemeID") == "FC");
	CHECK(Children(d, S) == "ID,GlobalID,GlobalID,Name,Description,SpecifiedLegalOrganization,DefinedTradeContact,"
	                        "PostalTradeAddress,URIUniversalCommunication,SpecifiedTaxRegistration,"
	                        "SpecifiedTaxRegistration");
	CHECK(Children(d, S + "ram:PostalTradeAddress") ==
	      "PostcodeCode,LineOne,LineTwo,LineThree,CityName,CountryID,CountrySubDivisionName");
	CHECK(Violations(w.payload) == "");

	// the other party roles of EN 16931
	inv.payee.name = "Payee Bank";
	inv.tax_representative.name = "Tax Rep";
	inv.tax_representative.vat_id = "AT U12345678";
	inv.delivery.party.name = "Warehouse 4";
	inv.delivery.party.address.city = "Hamburg";
	inv.delivery.party.address.country = "DE";
	auto d2 = Parse(WriteCii(inv, false).payload);
	CHECK(At(d2, SET + "ram:PayeeTradeParty/ram:Name") == "Payee Bank");
	CHECK(At(d2, AGR + "ram:SellerTaxRepresentativeTradeParty/ram:Name") == "Tax Rep");
	CHECK(At(d2, AGR + "ram:SellerTaxRepresentativeTradeParty/ram:SpecifiedTaxRegistration/ram:ID/@schemeID") == "VA");
	CHECK(At(d2, DLV + "ram:ShipToTradeParty/ram:Name") == "Warehouse 4");
	CHECK(At(d2, DLV + "ram:ShipToTradeParty/ram:PostalTradeAddress/ram:CityName") == "Hamburg");
	CHECK(Children(d2, AGR) == "SellerTradeParty,BuyerTradeParty,SellerTaxRepresentativeTradeParty");

	// four address lines: CII has three; the contact, the empty party and a scheme without an identifier
	inv.seller.address.lines = {"a", "b", "c", "d", "e"};
	inv.buyer.legal_id = {"0002", ""};
	inv.payee.electronic_address = {"EM", ""};
	auto w3 = WriteCii(inv, false);
	CHECK(Sorted(w3.dropped) ==
	      Sorted({"seller.address.lines[4]", "seller.address.lines[5]", "buyer.legal_id.scheme",
	              "payee.electronic_address.scheme"}));
}

TEST_CASE("write cii: line items, products, identifiers and VAT", "[write][cii]") {
	auto inv = Base();
	auto &l = inv.lines[0];
	l.item.description = "Long description";
	l.item.seller_item_id = "S-1";
	l.item.buyer_item_id = "B-1";
	l.item.standard_id = {"0160", "4012345000009"};
	l.item.origin_country = "FR";
	l.item.classifications = {{"STI", "", "C1"}, {"TST", "v1", "C2"}};
	l.item.attributes = {{"Colour", "blue"}, {"Size", "XL"}};
	l.buyer_accounting_reference = "ACC-4711";
	l.invoiced_object = {"AWV", "OBJ-9"};
	l.period_start = "2026-01-01";
	l.period_end = "2026-01-31";
	l.purchase_order_line_reference = "20";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	const std::string P = LI1 + "ram:SpecifiedTradeProduct/";
	CHECK(At(d, P + "ram:GlobalID") == "4012345000009");
	CHECK(At(d, P + "ram:GlobalID/@schemeID") == "0160");
	CHECK(At(d, P + "ram:SellerAssignedID") == "S-1");
	CHECK(At(d, P + "ram:BuyerAssignedID") == "B-1");
	CHECK(At(d, P + "ram:Description") == "Long description");
	CHECK(At(d, P + "ram:ApplicableProductCharacteristic[1]/ram:Description") == "Colour");
	CHECK(At(d, P + "ram:ApplicableProductCharacteristic[1]/ram:Value") == "blue");
	CHECK(At(d, P + "ram:ApplicableProductCharacteristic[2]/ram:Value") == "XL");
	CHECK(At(d, P + "ram:DesignatedProductClassification[1]/ram:ClassCode") == "C1");
	CHECK(At(d, P + "ram:DesignatedProductClassification[1]/ram:ClassCode/@listID") == "STI");
	CHECK(At(d, P + "ram:DesignatedProductClassification[1]/ram:ClassCode/@listVersionID") == ABSENT);
	CHECK(At(d, P + "ram:DesignatedProductClassification[2]/ram:ClassCode/@listVersionID") == "v1");
	CHECK(At(d, P + "ram:OriginTradeCountry/ram:ID") == "FR");
	CHECK(Children(d, P) == "GlobalID,SellerAssignedID,BuyerAssignedID,Name,Description,ApplicableProductCharacteristic,"
	                        "ApplicableProductCharacteristic,DesignatedProductClassification,"
	                        "DesignatedProductClassification,OriginTradeCountry");
	CHECK(At(d, LI1 + "ram:SpecifiedLineTradeAgreement/ram:BuyerOrderReferencedDocument/ram:LineID") == "20");
	const std::string ST = LI1 + "ram:SpecifiedLineTradeSettlement/";
	CHECK(At(d, ST + "ram:BillingSpecifiedPeriod/ram:EndDateTime/udt:DateTimeString") == "20260131");
	CHECK(At(d, ST + "ram:AdditionalReferencedDocument/ram:IssuerAssignedID") == "OBJ-9");
	CHECK(At(d, ST + "ram:AdditionalReferencedDocument/ram:TypeCode") == "130");
	CHECK(At(d, ST + "ram:AdditionalReferencedDocument/ram:ReferenceTypeCode") == "AWV");
	CHECK(At(d, ST + "ram:ReceivableSpecifiedTradeAccountingAccount/ram:ID") == "ACC-4711");
	CHECK(Children(d, ST) == "ApplicableTradeTax,BillingSpecifiedPeriod,SpecifiedTradeSettlementLineMonetarySummation,"
	                         "AdditionalReferencedDocument,ReceivableSpecifiedTradeAccountingAccount");
	CHECK(Violations(w.payload) == "");

	// a classification without a code and a standard identifier scheme without an identifier cannot be written
	l.item.classifications.push_back({"ZZZ", "9", ""});
	l.item.standard_id.id.clear();
	CHECK(Sorted(WriteCii(inv, false).dropped) ==
	      Sorted({"lines[1].item.classifications[3]", "lines[1].item.standard_id.scheme"}));
}

TEST_CASE("write cii: header references, VAT breakdown rows, delivery", "[write][cii]") {
	auto inv = Base();
	inv.purchase_order_reference = "PO-1";
	inv.sales_order_reference = "SO-2";
	inv.contract_reference = "CON-3";
	inv.project_reference = "PRJ-4";
	inv.despatch_advice_reference = "DA-5";
	inv.receiving_advice_reference = "RA-6";
	inv.buyer_accounting_reference = "BA-7";
	inv.vat_breakdown[0].exemption_reason = "Reverse charge";
	inv.vat_breakdown[0].exemption_code = "vatex-eu-ae";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(At(d, AGR + "ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID") == "PO-1");
	CHECK(At(d, AGR + "ram:SellerOrderReferencedDocument/ram:IssuerAssignedID") == "SO-2");
	CHECK(At(d, AGR + "ram:ContractReferencedDocument/ram:IssuerAssignedID") == "CON-3");
	CHECK(At(d, AGR + "ram:SpecifiedProcuringProject/ram:ID") == "PRJ-4");
	CHECK(At(d, AGR + "ram:SpecifiedProcuringProject/ram:Name") == "Project reference");
	CHECK(Children(d, AGR) == "SellerTradeParty,BuyerTradeParty,SellerOrderReferencedDocument,"
	                          "BuyerOrderReferencedDocument,ContractReferencedDocument,SpecifiedProcuringProject");
	CHECK(At(d, DLV + "ram:DespatchAdviceReferencedDocument/ram:IssuerAssignedID") == "DA-5");
	CHECK(At(d, DLV + "ram:ReceivingAdviceReferencedDocument/ram:IssuerAssignedID") == "RA-6");
	CHECK(At(d, SET + "ram:ReceivableSpecifiedTradeAccountingAccount/ram:ID") == "BA-7");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:ExemptionReason") == "Reverse charge");
	CHECK(At(d, SET + "ram:ApplicableTradeTax/ram:ExemptionReasonCode") == "vatex-eu-ae");
	CHECK(Children(d, SET + "ram:ApplicableTradeTax") ==
	      "CalculatedAmount,TypeCode,ExemptionReason,BasisAmount,CategoryCode,ExemptionReasonCode,RateApplicablePercent");
	CHECK(Violations(w.payload) == "");
}

TEST_CASE("write cii: the envelope is provenance, like profile: neither written nor reported", "[write][cii]") {
	auto inv = Base();
	CHECK(WriteCii(inv, false).dropped.empty());
	inv.envelope.test = true;
	CHECK(WriteCii(inv, true).dropped.empty());
	inv.envelope.test = false;
	inv.envelope.sender = {"ZZ", "SENDER"};
	inv.envelope.control_reference = "0815";
	auto w = WriteCii(inv, true);
	CHECK(w.dropped.empty());
	CHECK(w.payload.find("SENDER") == std::string::npos);
	CHECK(w.payload.find("0815") == std::string::npos);
}

TEST_CASE("write cii: an empty invoice is a well-formed shell, nothing invented", "[write][cii]") {
	auto w = WriteCii(Invoice(), false);
	CHECK(w.dropped.empty());
	auto d = Parse(w.payload);
	CHECK(d.root.name == "CrossIndustryInvoice");
	CHECK(At(d, "rsm:ExchangedDocument/ram:ID") == ABSENT);
	CHECK(At(d, "rsm:ExchangedDocument/ram:TypeCode") == ABSENT);
	CHECK(w.payload.find("VAT") == std::string::npos);
	CHECK(InvoiceToJson(ReadBack(w.payload)) == InvoiceToJson(Invoice()));
}

TEST_CASE("write cii: text and attributes are escaped, newlines kept", "[write][cii]") {
	auto inv = Base();
	inv.seller.name = "M\xC3\xBCller & <S\xC3\xB6hne> \"x\"\nline2";
	inv.notes = {{"AAI", "a < b && c > d\r\nnext"}};
	Attachment a;
	a.id = "id & <1>";
	a.mime = "text/plain";
	a.filename = "a\"b&c<d>.txt";
	a.content = "x";
	inv.attachments = {a};
	inv.lines[0].item.name = "]]> <![CDATA[ not & markup";
	auto w = WriteCii(inv, false);
	CHECK(w.dropped.empty());
	CHECK(w.payload.find("M\xC3\xBCller &amp; &lt;S\xC3\xB6hne&gt; \"x\"\nline2") != std::string::npos);
	CHECK(w.payload.find("filename=\"a&quot;b&amp;c&lt;d&gt;.txt\"") != std::string::npos);
	CHECK(w.payload.find("]]&gt; &lt;![CDATA[ not &amp; markup") != std::string::npos);
	auto d = Parse(w.payload);
	CHECK(At(d, AGR + "ram:SellerTradeParty/ram:Name") == "M\xC3\xBCller & <S\xC3\xB6hne> \"x\"\nline2");
	CHECK(At(d, "rsm:ExchangedDocument/ram:IncludedNote/ram:Content") == "a < b && c > d\r\nnext");
	CHECK(At(d, AGR + "ram:AdditionalReferencedDocument/ram:IssuerAssignedID") == "id & <1>");
	CHECK(At(d, AGR + "ram:AdditionalReferencedDocument/ram:AttachmentBinaryObject/@filename") == "a\"b&c<d>.txt");
	CHECK(At(d, LI1 + "ram:SpecifiedTradeProduct/ram:Name") == "]]> <![CDATA[ not & markup");
}

TEST_CASE("write cii: every text field survives & < > \" and a newline", "[write][cii]") {
	auto inv = FullInvoice(true);
	for (bool extended : {true, false}) {
		auto w = WriteCii(inv, extended);
		INFO(std::string(extended ? "extended" : "en16931"));
		ReadBack(w.payload); // well-formed
		auto back = ReadBack(w.payload);
		CHECK(Prunable(inv, w.dropped) == InvoiceToJson(back));
	}
	CHECK(InvoiceToJson(inv).find("a&b <c> \\\"q\\\"\\nz") != std::string::npos); // the sentinel is what we think it is
}

// ===============================================================================================================
// 3. `dropped` is complete and exact
// ===============================================================================================================
TEST_CASE("write cii: dropped lists exactly what did not come back (every field filled)", "[write][cii][dropped]") {
	const std::vector<std::string> sublines_etc = {"other_parties",
	                                               "lines[1].purchase_order_reference",
	                                               "lines[1].despatch_advice_reference",
	                                               "lines[1].notes[2]",
	                                               "lines[2].purchase_order_reference",
	                                               "lines[2].despatch_advice_reference",
	                                               "lines[2].notes[2]",
	                                               "lines[3]",
	                                               "preceding_invoices[2]", // one InvoiceReferencedDocument (D16B)
	                                               "buyer.ids[2]"}; // one buyer identifier, BT-46 (FX-SCH-A-000164)
	for (bool nasty : {false, true}) {
		auto inv = FullInvoice(nasty);
		// the sentinel invoice is what the walk says: 3 lines, every list of two, nothing empty
		Leaves all;
		WalkInvoice(inv, all);
		CHECK(all.paths.size() > 300);
		REQUIRE(inv.lines.size() == 3);
		for (bool extended : {true, false}) {
			INFO(std::string(extended ? "extended" : "en16931") + (nasty ? ", nasty text" : ""));
			auto w = WriteCii(inv, extended);
			std::vector<std::string> want; // the envelope is provenance: not reported
			if (!extended) {
				want.insert(want.end(), sublines_etc.begin(), sublines_etc.end());
			}
			CHECK(Sorted(w.dropped) == Sorted(want));

			auto back = ReadBack(w.payload);
			// 1. what was not reported came back, and nothing else did
			auto left = Prunable(inv, w.dropped), got = InvoiceToJson(back);
			CHECK(left == got);
			if (left != got) {
				WARN(FirstDiff(left, got));
			}
			// 2. nothing reported came back, leaf by leaf; every reported path names a filled value
			Leaves in, out;
			WalkInvoice(inv, in);
			WalkInvoice(back, out);
			for (auto &d : w.dropped) {
				bool filled = false;
				for (auto &p : in.paths) {
					filled = filled || Covered(p, d);
				}
				INFO("dropped " << d);
				CHECK(filled);
				for (auto &p : out.paths) {
					INFO("came back: " << p);
					CHECK(!Covered(p, d));
				}
			}
			// 3. every leaf not covered by a reported path is back (same path: the dropped elements are the last ones);
			// the envelope is provenance, like profile, and neither written nor reported (ADR 0011 decision 9)
			for (auto &p : in.paths) {
				if (p.rfind("envelope.", 0) == 0) {
					continue;
				}
				bool reported = false;
				for (auto &d : w.dropped) {
					reported = reported || Covered(p, d);
				}
				if (!reported) {
					INFO("lost without a report: " << p);
					CHECK(std::find(out.paths.begin(), out.paths.end(), p) != out.paths.end());
				}
			}
		}
	}
}

TEST_CASE("write cii: a path that is reported is never also written", "[write][cii][dropped]") {
	// each case: a model with one filled value the document cannot hold; the value must not appear in the XML
	auto check = [](Invoice inv, bool extended, const std::string &dropped, const std::string &value) {
		auto w = WriteCii(inv, extended);
		INFO(dropped);
		CHECK(Has(w.dropped, dropped));
		CHECK(w.payload.find(value) == std::string::npos);
	};
	{
		auto inv = Base();
		inv.envelope.control_reference = "CTRL-REF-1"; // provenance: not written, and not reported either
		auto w = WriteCii(inv, true);
		CHECK(!Has(w.dropped, "envelope"));
		CHECK(w.payload.find("CTRL-REF-1") == std::string::npos);
	}
	{
		auto inv = Base();
		Party other;
		other.name = "Other Name";
		inv.other_parties = {{"II", other}};
		check(inv, false, "other_parties", "Other Name");
	}
	{
		auto inv = Base();
		inv.lines[0].parent_line_id = "1";
		inv.lines[0].item.name = "SubWidgetName";
		check(inv, false, "lines[1]", "SubWidgetName");
	}
	{
		auto inv = Base();
		inv.due_date = "someday";
		check(inv, false, "due_date", "someday");
	}
}

TEST_CASE("write cii: the buyer has one identifier (BT-46) outside EXTENDED; Factur-X EN 16931 FX-SCH-A-000164",
          "[write][cii]") {
	auto inv = Base();
	inv.buyer.ids = {{"0088", "4000001000005"}, {"0060", "792820524"}};
	auto en = WriteCii(inv, false);
	CHECK(en.dropped == std::vector<std::string> {"buyer.ids[2]"});
	auto d = Parse(en.payload);
	CHECK(At(d, AGR + "ram:BuyerTradeParty/ram:GlobalID") == "4000001000005");
	CHECK(Children(d, AGR + "ram:BuyerTradeParty").find("GlobalID,GlobalID") == std::string::npos);
	// an ID without a scheme and a GlobalID are still two identifiers
	inv.buyer.ids = {{"", "K-1001"}, {"0088", "4000001000005"}};
	CHECK(WriteCii(inv, false).dropped == std::vector<std::string> {"buyer.ids[2]"});
	// EXTENDED holds every one
	inv.buyer.ids = {{"0088", "4000001000005"}, {"0060", "792820524"}};
	auto ext = WriteCii(inv, true);
	CHECK(ext.dropped.empty());
	CHECK(Children(Parse(ext.payload), AGR + "ram:BuyerTradeParty").find("GlobalID,GlobalID") != std::string::npos);
	// the seller (BT-29) may have several
	inv.seller.ids = {{"0088", "4000001000012"}, {"0060", "123456789"}};
	CHECK(WriteCii(inv, false).dropped == std::vector<std::string> {"buyer.ids[2]"});
}
