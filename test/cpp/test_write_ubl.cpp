// Tests for WriteUbl (ADR 0005). The expectations of the hand-written tests are XPath values written by hand from the
// UBL 2.1 syntax binding of EN 16931, never read back from the writer's output.

#include "catch.hpp"
#include "edi_complete.hpp"
#include "edi_core.hpp"
#include "edi_detect.hpp"
#include "edi_document.hpp"
#include "edi_map.hpp"
#include "edi_validate.hpp"
#include "edi_write.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

using namespace edi;
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------------------------------------------
// Field walker: one place that names every field of the model, used to flatten, clear a path and fill an invoice.
// A policy P has operator() overloads for std::string, bool, vector<std::string>, vector<T> and a struct T.
// ---------------------------------------------------------------------------------------------------------------
template <class P> void Each(SchemeId &x, P &p) {
	p("scheme", x.scheme);
	p("id", x.id);
}
template <class P> void Each(Address &x, P &p) {
	p("lines", x.lines);
	p("city", x.city);
	p("postcode", x.postcode);
	p("subdivision", x.subdivision);
	p("country", x.country);
}
template <class P> void Each(Contact &x, P &p) {
	p("name", x.name);
	p("phone", x.phone);
	p("email", x.email);
}
template <class P> void Each(Party &x, P &p) {
	p("name", x.name);
	p("trading_name", x.trading_name);
	p("ids", x.ids);
	p("legal_id", x.legal_id);
	p("vat_id", x.vat_id);
	p("tax_number", x.tax_number);
	p("legal_info", x.legal_info);
	p("electronic_address", x.electronic_address);
	p("address", x.address);
	p("contact", x.contact);
}
template <class P> void Each(AllowanceCharge &x, P &p) {
	p("is_charge", x.is_charge);
	p("amount", x.amount);
	p("base_amount", x.base_amount);
	p("percent", x.percent);
	p("reason", x.reason);
	p("reason_code", x.reason_code);
	p("vat_category", x.vat_category);
	p("vat_rate", x.vat_rate);
}
template <class P> void Each(PrecedingInvoice &x, P &p) {
	p("number", x.number);
	p("issue_date", x.issue_date);
}
template <class P> void Each(Note &x, P &p) {
	p("subject_code", x.subject_code);
	p("text", x.text);
}
template <class P> void Each(PaymentAccount &x, P &p) {
	p("iban", x.iban);
	p("account_number", x.account_number);
	p("bic", x.bic);
	p("name", x.name);
}
template <class P> void Each(Payment &x, P &p) {
	p("means_code", x.means_code);
	p("means_text", x.means_text);
	p("reference", x.reference);
	p("accounts", x.accounts);
	p("card_number", x.card_number);
	p("card_holder", x.card_holder);
	p("mandate_reference", x.mandate_reference);
	p("creditor_id", x.creditor_id);
	p("debtor_account", x.debtor_account);
	p("terms", x.terms);
}
template <class P> void Each(OtherParty &x, P &p) {
	p("role", x.role);
	p("party", x.party);
}
template <class P> void Each(Delivery &x, P &p) {
	p("party", x.party);
	p("date", x.date);
}
template <class P> void Each(VatBreakdown &x, P &p) {
	p("category", x.category);
	p("rate", x.rate);
	p("taxable", x.taxable);
	p("tax", x.tax);
	p("exemption_reason", x.exemption_reason);
	p("exemption_code", x.exemption_code);
}
template <class P> void Each(Totals &x, P &p) {
	p("line_net", x.line_net);
	p("allowances", x.allowances);
	p("charges", x.charges);
	p("tax_exclusive", x.tax_exclusive);
	p("tax", x.tax);
	p("tax_in_tax_currency", x.tax_in_tax_currency);
	p("tax_inclusive", x.tax_inclusive);
	p("prepaid", x.prepaid);
	p("rounding", x.rounding);
	p("payable", x.payable);
}
template <class P> void Each(ItemAttribute &x, P &p) {
	p("name", x.name);
	p("value", x.value);
}
template <class P> void Each(Classification &x, P &p) {
	p("scheme", x.scheme);
	p("version", x.version);
	p("id", x.id);
}
template <class P> void Each(Item &x, P &p) {
	p("name", x.name);
	p("description", x.description);
	p("seller_item_id", x.seller_item_id);
	p("buyer_item_id", x.buyer_item_id);
	p("standard_id", x.standard_id);
	p("origin_country", x.origin_country);
	p("classifications", x.classifications);
	p("attributes", x.attributes);
}
template <class P> void Each(Price &x, P &p) {
	p("net", x.net);
	p("gross", x.gross);
	p("discount", x.discount);
	p("base_quantity", x.base_quantity);
	p("base_unit", x.base_unit);
}
template <class P> void Each(LineVat &x, P &p) {
	p("category", x.category);
	p("rate", x.rate);
}
template <class P> void Each(InvoiceLine &x, P &p) {
	p("id", x.id);
	p("quantity", x.quantity);
	p("unit", x.unit);
	p("net_amount", x.net_amount);
	p("purchase_order_line_reference", x.purchase_order_line_reference);
	p("purchase_order_reference", x.purchase_order_reference);
	p("despatch_advice_reference", x.despatch_advice_reference);
	p("buyer_accounting_reference", x.buyer_accounting_reference);
	p("period_start", x.period_start);
	p("period_end", x.period_end);
	p("notes", x.notes);
	p("invoiced_object", x.invoiced_object);
	p("price", x.price);
	p("vat", x.vat);
	p("item", x.item);
	p("allowances_charges", x.allowances_charges);
	p("parent_line_id", x.parent_line_id);
}
template <class P> void Each(Attachment &x, P &p) {
	p("id", x.id);
	p("description", x.description);
	p("mime", x.mime);
	p("filename", x.filename);
	p("uri", x.uri);
	p("content", x.content);
}
template <class P> void Each(Envelope &x, P &p) {
	p("sender", x.sender);
	p("receiver", x.receiver);
	p("control_reference", x.control_reference);
	p("prepared_at", x.prepared_at);
	p("test", x.test);
}
template <class P> void Each(Invoice &x, P &p) {
	p("envelope", x.envelope);
	p("type_code", x.type_code);
	p("number", x.number);
	p("issue_date", x.issue_date);
	p("due_date", x.due_date);
	p("currency", x.currency);
	p("tax_currency", x.tax_currency);
	p("buyer_reference", x.buyer_reference);
	p("specification_id", x.specification_id);
	p("business_process", x.business_process);
	p("tax_point_date", x.tax_point_date);
	p("period_start", x.period_start);
	p("period_end", x.period_end);
	p("tax_point_code", x.tax_point_code);
	p("purchase_order_reference", x.purchase_order_reference);
	p("sales_order_reference", x.sales_order_reference);
	p("contract_reference", x.contract_reference);
	p("project_reference", x.project_reference);
	p("tender_reference", x.tender_reference);
	p("despatch_advice_reference", x.despatch_advice_reference);
	p("receiving_advice_reference", x.receiving_advice_reference);
	p("buyer_accounting_reference", x.buyer_accounting_reference);
	p("invoiced_object", x.invoiced_object);
	p("preceding_invoices", x.preceding_invoices);
	p("notes", x.notes);
	p("seller", x.seller);
	p("buyer", x.buyer);
	p("payee", x.payee);
	p("tax_representative", x.tax_representative);
	p("other_parties", x.other_parties);
	p("delivery", x.delivery);
	p("payment", x.payment);
	p("allowances_charges", x.allowances_charges);
	p("vat_breakdown", x.vat_breakdown);
	p("totals", x.totals);
	p("lines", x.lines);
	p("attachments", x.attachments);
}

//! Every non-empty leaf as path -> value ("lines[2].item.name", "seller.address.lines[1]"), true as "true".
struct Flat {
	std::string prefix;
	std::map<std::string, std::string> *out;
	void operator()(const char *n, std::string &s) {
		if (!s.empty()) {
			(*out)[prefix + n] = s;
		}
	}
	void operator()(const char *n, bool &b) {
		if (b) {
			(*out)[prefix + n] = "true";
		}
	}
	void operator()(const char *n, std::vector<std::string> &v) {
		for (size_t i = 0; i < v.size(); i++) {
			if (!v[i].empty()) {
				(*out)[prefix + n + "[" + std::to_string(i + 1) + "]"] = v[i];
			}
		}
	}
	template <class T> void operator()(const char *n, std::vector<T> &v) {
		for (size_t i = 0; i < v.size(); i++) {
			Flat c {prefix + n + "[" + std::to_string(i + 1) + "].", out};
			Each(v[i], c);
		}
	}
	template <class T> void operator()(const char *n, T &m) {
		Flat c {prefix + n + ".", out};
		Each(m, c);
	}
};

std::map<std::string, std::string> Leaves(Invoice inv) {
	std::map<std::string, std::string> m;
	Flat f {"", &m};
	Each(inv, f);
	return m;
}

struct Tok {
	std::string name;
	size_t idx = 0; // 1-based, 0: none
	bool operator<(const Tok &o) const {
		return std::tie(name, idx) < std::tie(o.name, o.idx);
	}
};

std::vector<Tok> Tokens(const std::string &path) {
	std::vector<Tok> r;
	size_t i = 0;
	while (i <= path.size()) {
		auto e = path.find('.', i);
		if (e == std::string::npos) {
			e = path.size();
		}
		auto part = path.substr(i, e - i);
		Tok t;
		auto b = part.find('[');
		if (b == std::string::npos) {
			t.name = part;
		} else {
			t.name = part.substr(0, b);
			t.idx = std::stoul(part.substr(b + 1));
		}
		r.push_back(t);
		i = e + 1;
	}
	return r;
}

//! Clears the value at a model path; for a list element removes it (the elements after it move up).
struct Clr {
	const std::vector<Tok> *t;
	size_t pos;
	bool Match(const char *n) const {
		return pos < t->size() && (*t)[pos].name == n;
	}
	bool Last() const {
		return pos + 1 == t->size();
	}
	void operator()(const char *n, std::string &s) {
		if (Match(n) && Last()) {
			s.clear();
		}
	}
	void operator()(const char *n, bool &b) {
		if (Match(n) && Last()) {
			b = false;
		}
	}
	template <class V> void ClearList(const char *n, V &v) {
		auto &tk = (*t)[pos];
		if (tk.idx == 0) {
			v.clear();
		} else if (tk.idx <= v.size()) {
			v.erase(v.begin() + (tk.idx - 1));
		}
		(void)n;
	}
	void operator()(const char *n, std::vector<std::string> &v) {
		if (Match(n) && Last()) {
			ClearList(n, v);
		}
	}
	template <class T> void operator()(const char *n, std::vector<T> &v) {
		if (!Match(n)) {
			return;
		}
		if (Last()) {
			ClearList(n, v);
		} else if ((*t)[pos].idx >= 1 && (*t)[pos].idx <= v.size()) {
			Clr c {t, pos + 1};
			Each(v[(*t)[pos].idx - 1], c);
		}
	}
	template <class T> void operator()(const char *n, T &m) {
		if (!Match(n)) {
			return;
		}
		if (Last()) {
			m = T();
		} else {
			Clr c {t, pos + 1};
			Each(m, c);
		}
	}
};

//! Removes every path of `paths` from the invoice (list elements from the highest index down, so that they do not shift).
void ClearPaths(Invoice &inv, std::vector<std::string> paths) {
	std::vector<std::vector<Tok>> toks;
	for (auto &p : paths) {
		toks.push_back(Tokens(p));
	}
	std::sort(toks.begin(), toks.end(), [](const std::vector<Tok> &a, const std::vector<Tok> &b) { return b < a; });
	for (auto &t : toks) {
		Clr c {&t, 0};
		Each(inv, c);
	}
}

bool Covers(const std::string &dropped, const std::string &leaf) {
	return leaf == dropped || leaf.compare(0, dropped.size() + 1, dropped + ".") == 0 ||
	       leaf.compare(0, dropped.size() + 1, dropped + "[") == 0;
}

// ---------------------------------------------------------------------------------------------------------------
// Reading what the writer wrote
// ---------------------------------------------------------------------------------------------------------------
struct Doc {
	XmlDocument xml;
	std::string schema;
	std::vector<std::string> violations;
	Invoice back;
	bool parsed = false;
};

Doc Read(const std::string &text) {
	Doc d;
	ParseContext ctx;
	d.xml = ParseXml(ByteView(text), ctx);
	d.parsed = true;
	auto det = DetectXml(d.xml);
	d.schema = SchemaFor(det, d.xml);
	if (const xsd::Schema *s = d.schema.empty() ? nullptr : xsd::FindSchema(d.schema)) {
		for (auto &v : xsd::Validate(d.xml, *s, ctx)) {
			d.violations.push_back(v.rule + " " + v.location + " " + v.message);
		}
	} else {
		d.violations.push_back("no schema for the output");
	}
	std::vector<Diagnostic> w;
	d.back = MapUblInvoice(d.xml, w);
	return d;
}

const char *NsFor(const std::string &prefix) {
	if (prefix == "cac") {
		return ns::UBL_CAC;
	}
	if (prefix == "cbc") {
		return ns::UBL_CBC;
	}
	return "";
}

//! "cac:Foo/cbc:Bar[2]/@attr" below the root: steps with an optional 1-based index; all matches when no index.
std::vector<const XmlNode *> Select(const XmlNode &root, const std::string &path, std::string *attr = nullptr) {
	std::vector<const XmlNode *> cur {&root};
	std::stringstream ss(path);
	std::string step;
	while (std::getline(ss, step, '/')) {
		if (step[0] == '@') {
			if (attr) {
				*attr = step.substr(1);
			}
			return cur;
		}
		size_t idx = 0;
		auto b = step.find('[');
		if (b != std::string::npos) {
			idx = std::stoul(step.substr(b + 1));
			step = step.substr(0, b);
		}
		auto colon = step.find(':');
		auto pfx = step.substr(0, colon), local = step.substr(colon + 1);
		std::vector<const XmlNode *> next;
		for (auto *n : cur) {
			auto all = n->children_named(NsFor(pfx), local.c_str());
			if (idx) {
				if (idx <= all.size()) {
					next.push_back(all[idx - 1]);
				}
			} else {
				next.insert(next.end(), all.begin(), all.end());
			}
		}
		cur = next;
	}
	return cur;
}

struct Out {
	Written w;
	Doc d;
	explicit Out(const Invoice &inv, bool ext = false) : w(WriteUbl(inv, ext)) {
		INFO(w.payload);
		REQUIRE(!w.payload.empty());
		d = Read(w.payload);
	}
	//! Text of the first match, or the attribute after "@"; "<none>" when there is no such node or attribute.
	std::string V(const std::string &path) const {
		std::string attr;
		auto r = Select(d.xml.root, path, &attr);
		if (r.empty()) {
			return "<none>";
		}
		if (!attr.empty()) {
			auto *a = r[0]->attr(attr.c_str());
			return a ? *a : "<none>";
		}
		return r[0]->text;
	}
	size_t N(const std::string &path) const {
		return Select(d.xml.root, path).size();
	}
	bool Has(const std::string &p) const {
		return std::find(w.dropped.begin(), w.dropped.end(), p) != w.dropped.end();
	}
	void Valid() const {
		INFO(w.payload);
		std::string all;
		for (auto &v : d.violations) {
			all += v + "\n";
		}
		INFO(all);
		CHECK(d.violations.empty());
	}
};

// A small valid invoice to start the hand-written tests from.
Invoice Base() {
	Invoice inv;
	inv.type_code = "380";
	inv.number = "R-1";
	inv.issue_date = "2026-01-15";
	inv.currency = "EUR";
	inv.specification_id = "urn:cen.eu:en16931:2017";
	inv.seller.name = "Seller GmbH";
	inv.seller.address.country = "DE";
	inv.buyer.name = "Buyer AG";
	inv.buyer.address.country = "DE";
	inv.totals.line_net = "100.00";
	inv.totals.tax_exclusive = "100.00";
	inv.totals.tax = "19.00";
	inv.totals.tax_inclusive = "119.00";
	inv.totals.payable = "119.00";
	VatBreakdown v;
	v.category = "S";
	v.rate = "19";
	v.taxable = "100.00";
	v.tax = "19.00";
	inv.vat_breakdown.push_back(v);
	InvoiceLine l;
	l.id = "1";
	l.quantity = "10";
	l.unit = "C62";
	l.net_amount = "100.00";
	l.price.net = "10.00";
	l.vat = {"S", "19"};
	l.item.name = "Widget";
	inv.lines.push_back(l);
	return inv;
}

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

// ---------------------------------------------------------------------------------------------------------------
// Test 1: every sample, read -> write -> read
// ---------------------------------------------------------------------------------------------------------------

//! Differences the reader's normalisation causes, not the writer: file name suffix, model path (cleared on both sides), why.
struct Exception {
	const char *file;
	const char *path;
	const char *reason;
};
const std::vector<Exception> EXCEPTIONS = {};

//! A schema violation that comes from the source and not from the writer: file name part, text of the violation, why.
struct XsdException {
	const char *file;
	const char *what;
	const char *reason;
};
const std::vector<XsdException> XSD_EXCEPTIONS = {
    {"factur-x-minimum.xml", "cac:InvoiceLine is required", "the MINIMUM profile has no lines; UBL needs one (nothing is invented)"},
    {"factur-x-basicwl.xml", "cac:InvoiceLine is required", "the BASIC WL profile has no lines; UBL needs one (nothing is invented)"},
};

//! The lines parent first, sub-lines depth first (the order the UBL reader gives); false when nothing moved.
bool DfsOrder(Invoice &inv) {
	auto &ls = inv.lines;
	std::vector<size_t> order;
	std::vector<bool> done(ls.size(), false);
	std::function<void(size_t)> add = [&](size_t i) {
		done[i] = true;
		order.push_back(i);
		for (size_t j = i + 1; j < ls.size(); j++) {
			if (!done[j] && !ls[j].parent_line_id.empty() && ls[j].parent_line_id == ls[i].id) {
				add(j);
			}
		}
	};
	for (size_t i = 0; i < ls.size(); i++) {
		if (ls[i].parent_line_id.empty()) {
			add(i);
		}
	}
	for (size_t i = 0; i < ls.size(); i++) { // orphans stay where they are, as top-level lines
		if (!done[i]) {
			add(i);
		}
	}
	bool moved = false;
	std::vector<InvoiceLine> r;
	for (size_t k = 0; k < order.size(); k++) {
		moved = moved || order[k] != k;
		r.push_back(ls[order[k]]);
	}
	ls = r;
	return moved;
}

std::vector<std::string> SampleFiles() {
	std::vector<std::string> out;
	for (const char *dir : {"test/data/committed", "test/data/external/peppol-billing", "test/data/external/corpus-zf2"}) {
		if (!fs::exists(dir)) {
			continue;
		}
		for (auto &e : fs::recursive_directory_iterator(dir)) {
			if (e.is_regular_file() && e.path().extension() == ".xml") {
				out.push_back(e.path().string());
			}
		}
	}
	std::sort(out.begin(), out.end());
	return out;
}

//! A sample that is not complete enough to write goes through WriteInvoice (completion, writer, schema check): written
//! and schema-valid, or refused with problems that name the field. Never a schema failure.
void ThroughTheWriters(const std::string &path, const Invoice &inv) {
	static const std::set<std::string> NAMED = {"write.missing", "write.total", "write.value", "write.code",
	                                            "write.not_carried"};
	for (const char *format : {"ubl", "xrechnung", "cii"}) {
		for (bool lossy : {false, true}) {
			INFO(path << " as " << format << (lossy ? " (allow_lossy)" : ""));
			auto o = WriteInvoice(inv, ParseWriteRequest(format, "", lossy));
			if (o.ok()) {
				CHECK(!o.payload.empty());
				continue;
			}
			CHECK(!o.problems.empty());
			for (auto &p : o.problems) {
				INFO(p.rule << " " << p.location << " " << p.message);
				CHECK(NAMED.count(p.rule) == 1);
				CHECK(!p.location.empty());
			}
		}
	}
}

} // namespace

TEST_CASE("UBL writer: every sample reads back as written, without a schema violation", "[write][ubl]") {
	size_t files = 0, skipped = 0, runs = 0, with_dropped = 0, exceptions_used = 0, reordered = 0, zf1 = 0;
	std::set<std::string> dropped_seen;
	auto samples = SampleFiles();
	REQUIRE(!samples.empty());
	for (auto &path : samples) {
		auto bytes = Slurp(path);
		ParseContext ctx;
		XmlDocument src;
		Invoice inv;
		Detection det;
		try {
			src = ParseXml(ByteView(bytes), ctx);
			det = DetectXml(src);
			if (det.document_class != "invoice" || (det.syntax != "cii" && det.syntax != "ubl")) {
				skipped++;
				continue;
			}
			std::vector<Diagnostic> w;
			inv = det.syntax == "ubl" ? MapUblInvoice(src, w) : MapCiiInvoice(src, w);
		} catch (const EdiError &) {
			skipped++;
			continue;
		}
		if (src.root.name == "CrossIndustryDocument") {
			// ZUGFeRD 1.0 is read only (ADR 0009, decision 11) and its samples are sparse (no line ids, no payable, no
			// payment means): the raw writer below is for completed invoices. What a user does is WriteInvoice.
			ThroughTheWriters(path, inv);
			zf1++;
			continue;
		}
		files++;
		bool has_sub = false;
		for (auto &l : inv.lines) {
			has_sub = has_sub || !l.parent_line_id.empty();
		}
		bool extended = det.profile.compare(0, 8, "EXTENDED") == 0 || det.specification_id.find("extension") != std::string::npos;
		bool ext = has_sub || extended;
		std::vector<bool> modes {ext};
		if (ext) {
			modes.push_back(false);
		}
		for (bool mode : modes) {
			runs++;
			INFO(path << " extension=" << mode);
			auto w = WriteUbl(inv, mode);
			REQUIRE(!w.payload.empty());
			Doc d;
			try {
				d = Read(w.payload);
			} catch (const EdiError &e) {
				FAIL("the output of " << path << " does not parse: " << e.what());
			}
			std::string all;
			for (auto &v : d.violations) {
				bool expected = false;
				for (auto &x : XSD_EXCEPTIONS) {
					expected = expected || (v.find(x.what) != std::string::npos && path.find(x.file) != std::string::npos);
				}
				if (!expected) {
					all += v + "\n";
				}
			}
			INFO(all);
			CHECK(all.empty());

			std::vector<std::string> clear = w.dropped;
			for (auto &x : EXCEPTIONS) {
				if (path.size() >= strlen(x.file) && path.compare(path.size() - strlen(x.file), strlen(x.file), x.file) == 0) {
					clear.push_back(x.path);
					exceptions_used++;
				}
			}
			if (!w.dropped.empty()) {
				with_dropped++;
				for (auto &p : w.dropped) {
					dropped_seen.insert(p.substr(0, p.find_first_of(".[")));
				}
			}
			auto a = inv, b = d.back;
			ClearPaths(a, w.dropped); // what the writer reports is gone from the source; the read-back has no such element
			std::vector<std::string> normalised;
			for (size_t i = 0; i < clear.size() - w.dropped.size(); i++) {
				normalised.push_back(clear[w.dropped.size() + i]);
			}
			ClearPaths(a, normalised);
			ClearPaths(b, normalised);
			if (mode && DfsOrder(a)) {
				reordered++; // a flat CII line list becomes a tree in UBL: the read-back has the lines parent first
			}
			auto ja = InvoiceToJson(a), jb = InvoiceToJson(b);
			std::string diff;
			if (ja != jb) {
				auto la = Leaves(a), lb = Leaves(b);
				for (auto &kv : la) {
					if (!lb.count(kv.first) || lb[kv.first] != kv.second) {
						diff += "  - " + kv.first + " = " + kv.second + (lb.count(kv.first) ? "  now: " + lb[kv.first] : "") + "\n";
					}
				}
				for (auto &kv : lb) {
					if (!la.count(kv.first)) {
						diff += "  + " + kv.first + " = " + kv.second + "\n";
					}
				}
			}
			INFO("differences:\n" << diff);
			CHECK(ja == jb);
		}
	}
	std::string seen;
	for (auto &s : dropped_seen) {
		seen += " " + s;
	}
	WARN("UBL round trip: " << files << " invoice files (" << skipped << " other files skipped), " << runs << " writes, "
	                         << with_dropped << " with dropped values (top-level fields:" << seen << "), "
	                         << EXCEPTIONS.size() << " listed exceptions (" << exceptions_used << " applied), " << reordered
	                         << " with sub-lines put in tree order (a CII line list is flat, a UBL one nested)");
	CHECK(files >= 100);
	CHECK(zf1 >= 3); // the three akretion ZUGFeRD 1.0 samples
}

// ---------------------------------------------------------------------------------------------------------------
// Test 2: by area, with expected values written by hand
// ---------------------------------------------------------------------------------------------------------------

TEST_CASE("UBL writer: an invoice has the Invoice root, DueDate and ProjectReference", "[write][ubl]") {
	auto inv = Base();
	inv.due_date = "2026-02-14";
	inv.project_reference = "PRJ-7";
	inv.buyer_reference = "04011000-1234-34";
	Out o(inv);
	o.Valid();
	CHECK(o.d.xml.root.name == "Invoice");
	CHECK(o.d.xml.root.ns == "urn:oasis:names:specification:ubl:schema:xsd:Invoice-2");
	CHECK(o.V("cbc:CustomizationID") == "urn:cen.eu:en16931:2017");
	CHECK(o.V("cbc:ID") == "R-1");
	CHECK(o.V("cbc:IssueDate") == "2026-01-15");
	CHECK(o.V("cbc:DueDate") == "2026-02-14");
	CHECK(o.V("cbc:InvoiceTypeCode") == "380");
	CHECK(o.V("cbc:DocumentCurrencyCode") == "EUR");
	CHECK(o.V("cbc:BuyerReference") == "04011000-1234-34");
	CHECK(o.V("cac:ProjectReference/cbc:ID") == "PRJ-7");
	CHECK(o.N("cac:AdditionalDocumentReference") == 0);
	CHECK(o.N("cac:InvoiceLine") == 1);
	CHECK(o.V("cac:InvoiceLine/cbc:InvoicedQuantity") == "10");
	CHECK(o.V("cac:InvoiceLine/cbc:InvoicedQuantity/@unitCode") == "C62");
	CHECK(o.V("cac:InvoiceLine/cbc:LineExtensionAmount") == "100.00");
	CHECK(o.V("cac:InvoiceLine/cac:Item/cbc:Name") == "Widget");
	CHECK(o.V("cac:InvoiceLine/cac:Item/cac:ClassifiedTaxCategory/cbc:ID") == "S");
	CHECK(o.V("cac:InvoiceLine/cac:Item/cac:ClassifiedTaxCategory/cbc:Percent") == "19");
	CHECK(o.V("cac:InvoiceLine/cac:Item/cac:ClassifiedTaxCategory/cac:TaxScheme/cbc:ID") == "VAT");
	CHECK(o.V("cac:InvoiceLine/cac:Price/cbc:PriceAmount") == "10.00");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PartyLegalEntity/cbc:RegistrationName") == "Seller GmbH");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PostalAddress/cac:Country/cbc:IdentificationCode") == "DE");
	CHECK(o.V("cac:AccountingCustomerParty/cac:Party/cac:PartyLegalEntity/cbc:RegistrationName") == "Buyer AG");
	CHECK(o.w.dropped.empty());
}

TEST_CASE("UBL writer: a credit note has the CreditNote root and its own element names", "[write][ubl]") {
	auto inv = Base();
	inv.type_code = "381"; // credit note with positive amounts
	inv.due_date = "2026-02-14";
	inv.project_reference = "PRJ-7";
	inv.payment.means_code = "58";
	Out o(inv);
	o.Valid();
	CHECK(o.d.schema == "ubl-creditnote");
	CHECK(o.d.xml.root.name == "CreditNote");
	CHECK(o.d.xml.root.ns == "urn:oasis:names:specification:ubl:schema:xsd:CreditNote-2");
	CHECK(o.V("cbc:CreditNoteTypeCode") == "381");
	CHECK(o.N("cbc:InvoiceTypeCode") == 0);
	CHECK(o.N("cbc:DueDate") == 0); // BT-9 of a credit note: the payment means
	CHECK(o.V("cac:PaymentMeans/cbc:PaymentMeansCode") == "58");
	CHECK(o.V("cac:PaymentMeans/cbc:PaymentDueDate") == "2026-02-14");
	CHECK(o.N("cac:ProjectReference") == 0); // BT-11: an additional document reference of type 50
	CHECK(o.V("cac:AdditionalDocumentReference/cbc:ID") == "PRJ-7");
	CHECK(o.V("cac:AdditionalDocumentReference/cbc:DocumentTypeCode") == "50");
	CHECK(o.N("cac:InvoiceLine") == 0);
	REQUIRE(o.N("cac:CreditNoteLine") == 1);
	CHECK(o.V("cac:CreditNoteLine/cbc:CreditedQuantity") == "10"); // positive, as the model has it
	CHECK(o.V("cac:CreditNoteLine/cbc:CreditedQuantity/@unitCode") == "C62");
	CHECK(o.N("cac:CreditNoteLine/cbc:InvoicedQuantity") == 0);
	CHECK(o.V("cac:LegalMonetaryTotal/cbc:PayableAmount") == "119.00");
	CHECK(o.w.dropped.empty());
	// and it reads back as the same credit note
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
}

TEST_CASE("UBL writer: every credit note type code gives a CreditNote, other codes an Invoice", "[write][ubl]") {
	for (const char *t : {"81", "83", "381", "396", "532", "261", "262", "296", "308", "420", "458"}) {
		auto inv = Base();
		inv.type_code = t;
		auto w = WriteUbl(inv, false);
		INFO(t);
		CHECK(w.payload.find("<Invoice") == std::string::npos);
		CHECK(w.payload.find("<CreditNote") != std::string::npos);
	}
	for (const char *t : {"380", "384", "389", "326", "875", ""}) {
		auto inv = Base();
		inv.type_code = t;
		auto w = WriteUbl(inv, false);
		INFO(t);
		CHECK(w.payload.find("<CreditNote") == std::string::npos);
		CHECK(w.payload.find("<Invoice") != std::string::npos);
	}
}

TEST_CASE("UBL writer: every amount carries the invoice currency, the second tax total the tax currency", "[write][ubl]") {
	auto inv = Base();
	inv.currency = "EUR";
	inv.tax_currency = "SEK";
	inv.totals.tax_in_tax_currency = "205.50";
	inv.totals.allowances = "5.00";
	inv.totals.charges = "2.00";
	inv.totals.prepaid = "10.00";
	inv.totals.rounding = "0.01";
	AllowanceCharge ac;
	ac.amount = "5.00";
	ac.base_amount = "100.00";
	ac.percent = "5";
	inv.allowances_charges.push_back(ac);
	inv.lines[0].price.gross = "11.00";
	inv.lines[0].price.discount = "1.00";
	inv.lines[0].allowances_charges.push_back(ac);
	Out o(inv);
	o.Valid();
	CHECK(o.V("cbc:TaxCurrencyCode") == "SEK");
	REQUIRE(o.N("cac:TaxTotal") == 2);
	CHECK(o.V("cac:TaxTotal[1]/cbc:TaxAmount") == "19.00");
	CHECK(o.V("cac:TaxTotal[1]/cbc:TaxAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:TaxTotal[1]/cac:TaxSubtotal/cbc:TaxableAmount") == "100.00");
	CHECK(o.V("cac:TaxTotal[1]/cac:TaxSubtotal/cbc:TaxableAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:TaxTotal[1]/cac:TaxSubtotal/cbc:TaxAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:TaxTotal[2]/cbc:TaxAmount") == "205.50");
	CHECK(o.V("cac:TaxTotal[2]/cbc:TaxAmount/@currencyID") == "SEK");
	CHECK(o.N("cac:TaxTotal[2]/cac:TaxSubtotal") == 0);
	for (auto *e : {"LineExtensionAmount", "TaxExclusiveAmount", "TaxInclusiveAmount", "AllowanceTotalAmount", "ChargeTotalAmount",
	                "PrepaidAmount", "PayableRoundingAmount", "PayableAmount"}) {
		INFO(e);
		CHECK(o.V(std::string("cac:LegalMonetaryTotal/cbc:") + e + "/@currencyID") == "EUR");
	}
	CHECK(o.V("cac:LegalMonetaryTotal/cbc:AllowanceTotalAmount") == "5.00");
	CHECK(o.V("cac:LegalMonetaryTotal/cbc:ChargeTotalAmount") == "2.00");
	CHECK(o.V("cac:LegalMonetaryTotal/cbc:PrepaidAmount") == "10.00");
	CHECK(o.V("cac:LegalMonetaryTotal/cbc:PayableRoundingAmount") == "0.01");
	CHECK(o.V("cac:AllowanceCharge/cbc:Amount/@currencyID") == "EUR");
	CHECK(o.V("cac:AllowanceCharge/cbc:BaseAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:InvoiceLine/cbc:LineExtensionAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:InvoiceLine/cac:Price/cbc:PriceAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:InvoiceLine/cac:Price/cac:AllowanceCharge/cbc:Amount/@currencyID") == "EUR");
	CHECK(o.V("cac:InvoiceLine/cac:Price/cac:AllowanceCharge/cbc:BaseAmount/@currencyID") == "EUR");
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge/cbc:Amount/@currencyID") == "EUR");
	CHECK(o.w.dropped.empty());
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
}

TEST_CASE("UBL writer: a tax amount in a tax currency that cannot be told apart is dropped, not written", "[write][ubl]") {
	auto inv = Base();
	inv.totals.tax_in_tax_currency = "205.50"; // no tax currency
	Out o(inv);
	CHECK(o.Has("totals.tax_in_tax_currency"));
	CHECK(o.N("cac:TaxTotal") == 1);
	inv.tax_currency = "EUR"; // the same as the invoice currency: the reader would take it for BT-110
	Out o2(inv);
	CHECK(o2.Has("totals.tax_in_tax_currency"));
	CHECK(o2.N("cac:TaxTotal") == 1);
	CHECK(o2.V("cbc:TaxCurrencyCode") == "EUR");
}

TEST_CASE("UBL writer: payment means, two accounts, a card, a direct debit", "[write][ubl]") {
	SECTION("credit transfer with two accounts") {
		auto inv = Base();
		inv.payment.means_code = "58";
		inv.payment.means_text = "SEPA credit transfer";
		inv.payment.reference = "RF18 5390 0754 7034";
		inv.payment.accounts.push_back({"DE89370400440532013000", "", "COBADEFFXXX", "Seller GmbH"});
		inv.payment.accounts.push_back({"", "0532013000", "", "Second account"});
		inv.payment.terms = "Net 30 days\n2% within 10 days";
		Out o(inv);
		o.Valid();
		REQUIRE(o.N("cac:PaymentMeans") == 2);
		CHECK(o.V("cac:PaymentMeans[1]/cbc:PaymentMeansCode") == "58");
		CHECK(o.V("cac:PaymentMeans[1]/cbc:PaymentMeansCode/@name") == "SEPA credit transfer");
		CHECK(o.V("cac:PaymentMeans[1]/cbc:PaymentID") == "RF18 5390 0754 7034");
		CHECK(o.V("cac:PaymentMeans[1]/cac:PayeeFinancialAccount/cbc:ID") == "DE89370400440532013000");
		CHECK(o.V("cac:PaymentMeans[1]/cac:PayeeFinancialAccount/cbc:Name") == "Seller GmbH");
		CHECK(o.V("cac:PaymentMeans[1]/cac:PayeeFinancialAccount/cac:FinancialInstitutionBranch/cbc:ID") == "COBADEFFXXX");
		CHECK(o.V("cac:PaymentMeans[2]/cbc:PaymentMeansCode") == "58");
		CHECK(o.V("cac:PaymentMeans[2]/cac:PayeeFinancialAccount/cbc:ID") == "0532013000");
		CHECK(o.V("cac:PaymentMeans[2]/cac:PayeeFinancialAccount/cbc:Name") == "Second account");
		CHECK(o.N("cac:PaymentMeans[2]/cac:PayeeFinancialAccount/cac:FinancialInstitutionBranch") == 0);
		CHECK(o.N("cac:PaymentMeans[2]/cbc:PaymentID") == 0); // BT-83 once
		CHECK(o.V("cac:PaymentMeans[2]/cbc:PaymentMeansCode/@name") == "<none>"); // BT-82 once (UBL-SR-46)
		CHECK(o.N("cac:PaymentTerms") == 1);
		CHECK(o.V("cac:PaymentTerms/cbc:Note") == "Net 30 days\n2% within 10 days");
		CHECK(o.w.dropped.empty());
		CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
	}
	SECTION("an account with an IBAN and an account number: the IBAN is written, the number reported") {
		auto inv = Base();
		inv.payment.means_code = "30";
		inv.payment.accounts.push_back({"DE89370400440532013000", "0532013000", "", ""});
		Out o(inv);
		CHECK(o.V("cac:PaymentMeans/cac:PayeeFinancialAccount/cbc:ID") == "DE89370400440532013000");
		CHECK(o.Has("payment.accounts[1].account_number"));
		CHECK(!o.Has("payment.accounts[1].iban"));
	}
	SECTION("card payment") {
		auto inv = Base();
		inv.payment.means_code = "48";
		inv.payment.card_number = "123456xxxx1234";
		inv.payment.card_holder = "Erika Mustermann";
		Out o(inv);
		o.Valid();
		CHECK(o.V("cac:PaymentMeans/cbc:PaymentMeansCode") == "48");
		CHECK(o.V("cac:PaymentMeans/cac:CardAccount/cbc:PrimaryAccountNumberID") == "123456xxxx1234");
		CHECK(o.V("cac:PaymentMeans/cac:CardAccount/cbc:HolderName") == "Erika Mustermann");
		CHECK(o.V("cac:PaymentMeans/cac:CardAccount/cbc:NetworkID") == "mapped"); // mandatory in UBL, not in EN 16931
		CHECK(o.w.dropped.empty());
	}
	SECTION("direct debit: mandate, debited account, creditor identifier") {
		auto inv = Base();
		inv.payment.means_code = "59";
		inv.payment.mandate_reference = "MANDATE-1";
		inv.payment.debtor_account = "DE02120300000000202051";
		inv.payment.creditor_id = "DE98ZZZ09999999999";
		SECTION("with the seller") {
			Out o(inv);
			o.Valid();
			CHECK(o.V("cac:PaymentMeans/cbc:PaymentMeansCode") == "59");
			CHECK(o.V("cac:PaymentMeans/cac:PaymentMandate/cbc:ID") == "MANDATE-1");
			CHECK(o.V("cac:PaymentMeans/cac:PaymentMandate/cac:PayerFinancialAccount/cbc:ID") == "DE02120300000000202051");
			CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PartyIdentification/cbc:ID") == "DE98ZZZ09999999999");
			CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PartyIdentification/cbc:ID/@schemeID") == "SEPA");
			CHECK(o.w.dropped.empty());
			CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
		}
		SECTION("with a payee") {
			inv.payee.name = "Payee Bank";
			Out o(inv);
			o.Valid();
			CHECK(o.V("cac:PayeeParty/cac:PartyIdentification/cbc:ID") == "DE98ZZZ09999999999");
			CHECK(o.V("cac:PayeeParty/cac:PartyIdentification/cbc:ID/@schemeID") == "SEPA");
			CHECK(o.N("cac:AccountingSupplierParty/cac:Party/cac:PartyIdentification") == 0);
			// BT-59 is cac:PayeeParty/cac:PartyName/cbc:Name in the UBL binding (BR-17, UBL-SR-19 to 21)
			CHECK(o.V("cac:PayeeParty/cac:PartyName/cbc:Name") == "Payee Bank");
			CHECK(o.N("cac:PayeeParty/cac:PartyLegalEntity") == 0);
			CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
		}
		SECTION("with a payee legal id and a tax representative") {
			inv.payee.name = "Payee Bank";
			inv.payee.legal_id = {"0088", "4000001000005"};
			inv.tax_representative.name = "Steuervertreter GmbH";
			inv.tax_representative.vat_id = "DE111111111";
			inv.tax_representative.address.lines = {"Hauptstr. 1"};
			inv.tax_representative.address.city = "Berlin";
			inv.tax_representative.address.postcode = "10115";
			inv.tax_representative.address.country = "DE";
			Out o(inv);
			o.Valid();
			CHECK(o.V("cac:PayeeParty/cac:PartyName/cbc:Name") == "Payee Bank");
			CHECK(o.V("cac:PayeeParty/cac:PartyLegalEntity/cbc:CompanyID") == "4000001000005"); // BT-61
			CHECK(o.N("cac:PayeeParty/cac:PartyLegalEntity/cbc:RegistrationName") == 0);
			// BT-62 is cac:TaxRepresentativeParty/cac:PartyName/cbc:Name (BR-18)
			CHECK(o.V("cac:TaxRepresentativeParty/cac:PartyName/cbc:Name") == "Steuervertreter GmbH");
			CHECK(o.V("cac:TaxRepresentativeParty/cac:PartyTaxScheme/cbc:CompanyID") == "DE111111111");
			CHECK(o.N("cac:TaxRepresentativeParty/cac:PartyLegalEntity") == 0);
			CHECK(o.w.dropped.empty());
			CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
		}
	}
	SECTION("no payment data, no PaymentMeans") {
		Out o(Base());
		CHECK(o.N("cac:PaymentMeans") == 0);
		CHECK(o.N("cac:PaymentTerms") == 0);
	}
}

TEST_CASE("UBL writer: what lives in cac:PaymentMeans is reported when there is no payment means code", "[write][ubl]") {
	auto inv = Base();
	inv.payment.reference = "RF18";
	inv.payment.accounts.push_back({"DE89370400440532013000", "", "", ""});
	inv.payment.terms = "Net 30"; // PaymentTerms need no code
	Out o(inv);
	o.Valid();
	CHECK(o.N("cac:PaymentMeans") == 0);
	CHECK(o.V("cac:PaymentTerms/cbc:Note") == "Net 30");
	CHECK(o.Has("payment.reference"));
	CHECK(o.Has("payment.accounts[1]"));
	CHECK(o.w.dropped.size() == 2);
	SECTION("a price without a discount cannot hold its gross, a sales order needs the order id") {
		auto inv2 = Base();
		inv2.lines[0].price.gross = "12.00";
		inv2.sales_order_reference = "SO-1";
		Out o2(inv2);
		o2.Valid();
		CHECK(o2.N("cac:InvoiceLine/cac:Price/cac:AllowanceCharge") == 0);
		CHECK(o2.Has("lines[1].price.gross"));
		CHECK(o2.Has("sales_order_reference"));
		CHECK(o2.N("cac:OrderReference") == 0);
	}
}

TEST_CASE("UBL writer: allowances and charges at header and line", "[write][ubl]") {
	auto inv = Base();
	AllowanceCharge a; // header allowance with VAT
	a.amount = "10.00";
	a.base_amount = "100.00";
	a.percent = "10";
	a.reason = "Sondernachlass";
	a.reason_code = "95";
	a.vat_category = "S";
	a.vat_rate = "19";
	AllowanceCharge c; // header charge
	c.is_charge = true;
	c.amount = "4.50";
	c.reason = "Freight";
	c.reason_code = "FC";
	inv.allowances_charges = {a, c};
	AllowanceCharge la; // line allowance
	la.amount = "2.00";
	la.reason = "Line discount";
	la.reason_code = "95";
	AllowanceCharge lc;
	lc.is_charge = true;
	lc.amount = "1.00";
	lc.reason_code = "AA";
	inv.lines[0].allowances_charges = {la, lc};
	Out o(inv);
	o.Valid();
	REQUIRE(o.N("cac:AllowanceCharge") == 2);
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:ChargeIndicator") == "false");
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:AllowanceChargeReasonCode") == "95");
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:AllowanceChargeReason") == "Sondernachlass");
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:MultiplierFactorNumeric") == "10");
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:Amount") == "10.00");
	CHECK(o.V("cac:AllowanceCharge[1]/cbc:BaseAmount") == "100.00");
	CHECK(o.V("cac:AllowanceCharge[1]/cac:TaxCategory/cbc:ID") == "S");
	CHECK(o.V("cac:AllowanceCharge[1]/cac:TaxCategory/cbc:Percent") == "19");
	CHECK(o.V("cac:AllowanceCharge[1]/cac:TaxCategory/cac:TaxScheme/cbc:ID") == "VAT");
	CHECK(o.V("cac:AllowanceCharge[2]/cbc:ChargeIndicator") == "true");
	CHECK(o.V("cac:AllowanceCharge[2]/cbc:AllowanceChargeReasonCode") == "FC");
	CHECK(o.V("cac:AllowanceCharge[2]/cbc:Amount") == "4.50");
	CHECK(o.N("cac:AllowanceCharge[2]/cbc:BaseAmount") == 0);
	CHECK(o.N("cac:AllowanceCharge[2]/cac:TaxCategory") == 0);
	REQUIRE(o.N("cac:InvoiceLine/cac:AllowanceCharge") == 2);
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge[1]/cbc:ChargeIndicator") == "false");
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge[1]/cbc:AllowanceChargeReason") == "Line discount");
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge[1]/cbc:Amount") == "2.00");
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge[2]/cbc:ChargeIndicator") == "true");
	CHECK(o.V("cac:InvoiceLine/cac:AllowanceCharge[2]/cbc:AllowanceChargeReasonCode") == "AA");
	CHECK(o.w.dropped.empty());
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
}

TEST_CASE("UBL writer: the price discount is a price-level allowance, and a credit note line orders its elements", "[write][ubl]") {
	auto inv = Base();
	inv.type_code = "381";
	inv.lines[0].price.gross = "12.00";
	inv.lines[0].price.discount = "2.00";
	inv.lines[0].price.base_quantity = "1";
	inv.lines[0].price.base_unit = "C62";
	AllowanceCharge la;
	la.amount = "2.00";
	la.reason_code = "95";
	inv.lines[0].allowances_charges = {la};
	Out o(inv);
	o.Valid(); // CreditNoteLine puts TaxTotal before AllowanceCharge, Item before Price
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cbc:PriceAmount") == "10.00");
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cbc:BaseQuantity") == "1");
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cbc:BaseQuantity/@unitCode") == "C62");
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cac:AllowanceCharge/cbc:ChargeIndicator") == "false");
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cac:AllowanceCharge/cbc:Amount") == "2.00");
	CHECK(o.V("cac:CreditNoteLine/cac:Price/cac:AllowanceCharge/cbc:BaseAmount") == "12.00");
	CHECK(o.V("cac:CreditNoteLine/cac:AllowanceCharge/cbc:Amount") == "2.00");
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
}

TEST_CASE("UBL writer: an attachment with binary content comes back byte for byte", "[write][ubl]") {
	auto inv = Base();
	Attachment a;
	a.id = "ATT-1";
	a.description = "Timesheet";
	a.mime = "application/pdf";
	a.filename = "ts.pdf";
	a.content = std::string("\xFF\xFE\x00\x01", 4); // base64 "//4AAQ=="
	Attachment b;
	b.id = "ATT-2";
	b.uri = "https://example.com/ts.pdf";
	Attachment c;
	c.id = "ATT-3";
	c.mime = "text/csv";
	c.filename = "m.csv";
	c.content = "Man"; // base64 "TWFu"
	Attachment d;
	d.id = "ATT-4";
	d.mime = "image/png";
	d.filename = "z.png";
	for (int i = 0; i < 256; i++) { // every byte value, and a length that needs padding
		d.content += static_cast<char>(i);
	}
	d.content += "xy";
	inv.attachments = {a, b, c, d};
	Out o(inv);
	o.Valid();
	REQUIRE(o.N("cac:AdditionalDocumentReference") == 4);
	CHECK(o.V("cac:AdditionalDocumentReference[1]/cbc:ID") == "ATT-1");
	CHECK(o.V("cac:AdditionalDocumentReference[1]/cbc:DocumentDescription") == "Timesheet");
	CHECK(o.V("cac:AdditionalDocumentReference[1]/cac:Attachment/cbc:EmbeddedDocumentBinaryObject") == "//4AAQ==");
	CHECK(o.V("cac:AdditionalDocumentReference[1]/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@mimeCode") == "application/pdf");
	CHECK(o.V("cac:AdditionalDocumentReference[1]/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@filename") == "ts.pdf");
	CHECK(o.V("cac:AdditionalDocumentReference[2]/cac:Attachment/cac:ExternalReference/cbc:URI") == "https://example.com/ts.pdf");
	CHECK(o.N("cac:AdditionalDocumentReference[2]/cac:Attachment/cbc:EmbeddedDocumentBinaryObject") == 0);
	CHECK(o.V("cac:AdditionalDocumentReference[3]/cac:Attachment/cbc:EmbeddedDocumentBinaryObject") == "TWFu");
	REQUIRE(o.d.back.attachments.size() == 4);
	CHECK(o.d.back.attachments[0].content == a.content);
	CHECK(o.d.back.attachments[2].content == "Man");
	CHECK(o.d.back.attachments[3].content == d.content);
	CHECK(o.d.back.attachments[3].mime == "image/png");
	CHECK(o.d.back.attachments[1].uri == "https://example.com/ts.pdf");
	CHECK(o.w.dropped.empty());
}

TEST_CASE("UBL writer: notes with a subject code are written as #CODE#text", "[write][ubl]") {
	auto inv = Base();
	inv.notes = {{"ADU", "Es gelten unsere AGB."}, {"", "Plain note"}, {"REG", ""}};
	Note ln;
	ln.text = "Line note";
	inv.lines[0].notes = {ln};
	Out o(inv);
	o.Valid();
	REQUIRE(o.N("cbc:Note") == 3);
	CHECK(o.V("cbc:Note[1]") == "#ADU#Es gelten unsere AGB.");
	CHECK(o.V("cbc:Note[2]") == "Plain note");
	CHECK(o.V("cbc:Note[3]") == "#REG#");
	CHECK(o.V("cac:InvoiceLine/cbc:Note") == "Line note");
	CHECK(o.w.dropped.empty());
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));

	SECTION("a code the format cannot carry is reported, and the text is still written") {
		auto inv2 = Base();
		inv2.notes = {{"two words", "Text"}, {"WAYTOOLONGCODE", "Text 2"}};
		inv2.lines[0].notes = {{"LIN", "Line text"}}; // line notes have no subject code in UBL
		Out o2(inv2);
		CHECK(o2.V("cbc:Note[1]") == "Text");
		CHECK(o2.V("cbc:Note[2]") == "Text 2");
		CHECK(o2.V("cac:InvoiceLine/cbc:Note") == "Line text");
		CHECK(o2.Has("notes[1].subject_code"));
		CHECK(o2.Has("notes[2].subject_code"));
		CHECK(o2.Has("lines[1].notes[1].subject_code"));
		CHECK(o2.w.dropped.size() == 3);
	}
}

TEST_CASE("UBL writer: sub-lines nest under their parent with the XRechnung extension, else they are dropped", "[write][ubl]") {
	auto mk = [](const char *type) {
		auto inv = Base();
		inv.type_code = type;
		inv.lines.clear();
		for (auto &row : std::vector<std::pair<const char *, const char *>> {{"A", ""}, {"A.1", "A"}, {"A.1.1", "A.1"}, {"A.2", "A"}, {"B", ""}}) {
			InvoiceLine l;
			l.id = row.first;
			l.parent_line_id = row.second;
			l.quantity = "1";
			l.unit = "C62";
			l.net_amount = "10.00";
			l.item.name = std::string("Item ") + row.first;
			inv.lines.push_back(l);
		}
		return inv;
	};
	SECTION("invoice, extension on") {
		auto inv = mk("380");
		Out o(inv, true);
		o.Valid();
		REQUIRE(o.N("cac:InvoiceLine") == 2);
		CHECK(o.V("cac:InvoiceLine[1]/cbc:ID") == "A");
		CHECK(o.V("cac:InvoiceLine[2]/cbc:ID") == "B");
		REQUIRE(o.N("cac:InvoiceLine[1]/cac:SubInvoiceLine") == 2);
		CHECK(o.V("cac:InvoiceLine[1]/cac:SubInvoiceLine[1]/cbc:ID") == "A.1");
		CHECK(o.V("cac:InvoiceLine[1]/cac:SubInvoiceLine[1]/cac:SubInvoiceLine/cbc:ID") == "A.1.1");
		CHECK(o.V("cac:InvoiceLine[1]/cac:SubInvoiceLine[2]/cbc:ID") == "A.2");
		CHECK(o.V("cac:InvoiceLine[1]/cac:SubInvoiceLine[2]/cbc:InvoicedQuantity") == "1");
		CHECK(o.N("cac:InvoiceLine[2]/cac:SubInvoiceLine") == 0);
		CHECK(o.w.dropped.empty());
		CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv)); // parent first, sub-lines depth first, as in the model
	}
	SECTION("credit note, extension on") {
		auto inv = mk("381");
		Out o(inv, true);
		o.Valid();
		REQUIRE(o.N("cac:CreditNoteLine") == 2);
		CHECK(o.V("cac:CreditNoteLine[1]/cac:SubCreditNoteLine[1]/cbc:ID") == "A.1");
		CHECK(o.V("cac:CreditNoteLine[1]/cac:SubCreditNoteLine[1]/cac:SubCreditNoteLine/cbc:ID") == "A.1.1");
		CHECK(o.V("cac:CreditNoteLine[1]/cac:SubCreditNoteLine[2]/cbc:CreditedQuantity") == "1");
		CHECK(o.w.dropped.empty());
		CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
	}
	SECTION("extension off: the sub-lines are reported by index") {
		auto inv = mk("380");
		Out o(inv, false);
		o.Valid();
		CHECK(o.N("cac:InvoiceLine") == 2);
		CHECK(o.N("cac:InvoiceLine/cac:SubInvoiceLine") == 0);
		std::set<std::string> got(o.w.dropped.begin(), o.w.dropped.end());
		CHECK(got == std::set<std::string> {"lines[2]", "lines[3]", "lines[4]"});
	}
	SECTION("a sub-line whose parent does not exist is written as a line, its parent id is reported") {
		auto inv = Base();
		InvoiceLine l = inv.lines[0];
		l.id = "2";
		l.parent_line_id = "99";
		inv.lines.push_back(l);
		Out o(inv, true);
		CHECK(o.N("cac:InvoiceLine") == 2);
		CHECK(o.V("cac:InvoiceLine[2]/cbc:ID") == "2");
		CHECK(o.Has("lines[2].parent_line_id"));
		CHECK(o.w.dropped.size() == 1);
	}
}

TEST_CASE("UBL writer: a value that has no place in UBL is reported", "[write][ubl]") {
	auto inv = Base();
	inv.envelope.control_reference = "ICR-1";
	OtherParty op;
	op.role = "DP";
	op.party.name = "Dock";
	inv.other_parties = {op, op};
	inv.lines[0].despatch_advice_reference = "DA-1"; // cac:DespatchLineReference needs a LineID the model does not have
	inv.delivery.party.vat_id = "DE123";
	inv.delivery.party.name = "Warehouse";
	inv.delivery.party.ids = {{"0088", "4000"}, {"0060", "123"}};
	Out o(inv, true);
	CHECK(!o.Has("envelope")); // provenance, like profile: not written and not reported
	CHECK(o.w.payload.find("ICR-1") == std::string::npos);
	CHECK(o.Has("other_parties"));
	CHECK(o.Has("lines[1].despatch_advice_reference"));
	CHECK(o.Has("delivery.party.vat_id"));
	CHECK(o.Has("delivery.party.ids[2]"));
	CHECK(!o.Has("delivery.party.name"));
	CHECK(!o.Has("delivery.party.ids[1]"));
	CHECK(o.V("cac:Delivery/cac:DeliveryParty/cac:PartyName/cbc:Name") == "Warehouse");
	CHECK(o.V("cac:Delivery/cac:DeliveryLocation/cbc:ID") == "4000");
	CHECK(o.V("cac:Delivery/cac:DeliveryLocation/cbc:ID/@schemeID") == "0088");
}

TEST_CASE("UBL writer: a line's order number without its order line is reported, not written", "[write][ubl]") {
	// cac:OrderLineReference requires cbc:LineID (UBL 2.1 XSD), and the line's own order number lives inside it
	SECTION("order number only") {
		auto inv = Base();
		inv.lines[0].purchase_order_reference = "PO-9";
		Out o(inv, true);
		CHECK(o.N("cac:InvoiceLine/cac:OrderLineReference") == 0);
		CHECK(o.Has("lines[1].purchase_order_reference"));
	}
	SECTION("order line and order number") {
		auto inv = Base();
		inv.lines[0].purchase_order_reference = "PO-9";
		inv.lines[0].purchase_order_line_reference = "10";
		Out o(inv, true);
		CHECK(o.V("cac:InvoiceLine/cac:OrderLineReference/cbc:LineID") == "10");
		CHECK(o.V("cac:InvoiceLine/cac:OrderLineReference/cac:OrderReference/cbc:ID") == "PO-9");
		CHECK(!o.Has("lines[1].purchase_order_reference"));
	}
}

TEST_CASE("UBL writer: text that needs escaping is escaped everywhere and comes back unchanged", "[write][ubl]") {
	const std::string nasty = "a & b < c > d \"e\" 'f'\nnext line";
	auto inv = Base();
	inv.number = "R&1<2>";
	inv.buyer_reference = nasty;
	inv.notes = {{"", nasty}, {"S&C", nasty}};
	inv.seller.name = nasty;
	inv.seller.trading_name = "T & \"Co\"";
	inv.seller.address.lines = {"Str. <1>", "Zusatz & \"Mehr\"", "Zeile\n3"};
	inv.seller.address.city = "A&B";
	inv.seller.contact = {"<n>", "&1", "a&b@example.com"};
	inv.seller.electronic_address = {"E&M", "a\"b@x"};
	inv.payment.terms = nasty;
	inv.payment.means_code = "58";
	inv.payment.reference = nasty;
	inv.payment.accounts.push_back({"DE89370400440532013000", "", "B&C", nasty});
	inv.lines[0].item.name = nasty;
	inv.lines[0].item.description = "<![CDATA[x]]>";
	inv.lines[0].item.attributes = {{"n&m", "v\"<"}};
	inv.lines[0].unit = "C\"62";
	inv.lines[0].notes = {{"", nasty}};
	Attachment a;
	a.id = "A&1";
	a.description = nasty;
	a.mime = "a/b&c";
	a.filename = "f\"<>&.txt";
	a.content = "&<>";
	inv.attachments = {a};
	Out o(inv);
	// the document is well-formed (it parsed in Out) and holds the text as written
	CHECK(o.V("cbc:ID") == "R&1<2>");
	CHECK(o.V("cbc:BuyerReference") == nasty);
	CHECK(o.V("cbc:Note[1]") == nasty);
	CHECK(o.V("cbc:Note[2]") == "#S&C#" + nasty);
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PartyName/cbc:Name") == "T & \"Co\"");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PostalAddress/cbc:StreetName") == "Str. <1>");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PostalAddress/cbc:AdditionalStreetName") == "Zusatz & \"Mehr\"");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cac:PostalAddress/cac:AddressLine/cbc:Line") == "Zeile\n3");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cbc:EndpointID/@schemeID") == "E&M");
	CHECK(o.V("cac:AccountingSupplierParty/cac:Party/cbc:EndpointID") == "a\"b@x");
	CHECK(o.V("cac:InvoiceLine/cbc:InvoicedQuantity/@unitCode") == "C\"62");
	CHECK(o.V("cac:InvoiceLine/cac:Item/cbc:Description") == "<![CDATA[x]]>");
	CHECK(o.V("cac:AdditionalDocumentReference/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@filename") == "f\"<>&.txt");
	CHECK(o.V("cac:AdditionalDocumentReference/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@mimeCode") == "a/b&c");
	// no raw special character outside of markup: every '&' starts an entity
	for (size_t i = 0; i < o.w.payload.size(); i++) {
		if (o.w.payload[i] == '&') {
			CHECK(o.w.payload.compare(i, 5, "&amp;") * o.w.payload.compare(i, 4, "&lt;") * o.w.payload.compare(i, 4, "&gt;") *
			          o.w.payload.compare(i, 6, "&quot;") * o.w.payload.compare(i, 5, "&#10;") ==
			      0);
		}
	}
	CHECK(o.w.dropped.empty());
	CHECK(InvoiceToJson(o.d.back) == InvoiceToJson(inv));
}

// ---------------------------------------------------------------------------------------------------------------
// Test 3: `dropped` is complete and exact
// ---------------------------------------------------------------------------------------------------------------

namespace {

//! Fills every field with a distinct value, every list with two elements.
struct Fill {
	std::string prefix;
	int *counter;
	bool special;
	std::string Next(const char *n) {
		auto v = prefix + n + "_" + std::to_string(++*counter);
		if (special) {
			v += (*counter % 2 ? "&<>\"'" : "&amp;\nx");
		}
		return v;
	}
	void operator()(const char *n, std::string &s) {
		s = Next(n);
	}
	void operator()(const char *n, bool &b) {
		b = true;
		(void)n;
	}
	void operator()(const char *n, std::vector<std::string> &v) {
		v = {Next(n), Next(n)};
	}
	template <class T> void operator()(const char *n, std::vector<T> &v) {
		v.assign(2, T());
		for (size_t i = 0; i < 2; i++) {
			Fill c {prefix + n + std::to_string(i + 1) + ".", counter, special};
			Each(v[i], c);
		}
	}
	template <class T> void operator()(const char *n, T &m) {
		Fill c {prefix + n + ".", counter, special};
		Each(m, c);
	}
};

Invoice Sentinel(const std::string &type, bool special) {
	Invoice inv;
	int counter = 0;
	Fill f {"", &counter, special};
	Each(inv, f);
	inv.type_code = type;
	inv.currency = "EUR";
	inv.tax_currency = "SEK";
	inv.issue_date = "2026-03-01";
	inv.due_date = "2026-03-31";
	inv.tax_point_date = "2026-03-02";
	inv.period_start = "2026-03-03";
	inv.period_end = "2026-03-04";
	inv.tax_point_code = "35";
	inv.delivery.date = "2026-03-05";
	for (size_t i = 0; i < 2; i++) {
		inv.preceding_invoices[i].issue_date = "2026-02-0" + std::to_string(i + 1);
		inv.lines[i].period_start = "2026-03-01";
		inv.lines[i].period_end = "2026-03-02";
	}
	for (auto &n : inv.notes) {
		n.subject_code = n.subject_code.substr(0, 3) + std::to_string(counter++ % 100);
		for (auto &c : n.subject_code) {
			if (!isalnum(static_cast<unsigned char>(c))) {
				c = 'Q';
			}
		}
	}
	inv.payment.accounts[0].iban = "DE89370400440532013000";
	inv.payment.accounts[1].iban = "DE02120300000000202051";
	for (auto &a : inv.payment.accounts) {
		a.account_number = "ACCT-" + std::to_string(counter++);
	}
	inv.payment.card_number = "1234xxxx5678";
	for (auto &l : inv.lines) {
		for (auto &n : l.notes) {
			n.subject_code.clear(); // line notes have no subject code in UBL: tested on its own
		}
	}
	inv.lines[0].parent_line_id.clear();
	inv.lines[1].parent_line_id.clear();
	inv.lines[0].id = "L1";
	inv.lines[1].id = "L2";
	inv.lines.push_back(inv.lines[1]);
	inv.lines.push_back(inv.lines[1]);
	inv.lines[2].id = "L2.1";
	inv.lines[2].parent_line_id = "L2";
	inv.lines[3].id = "L2.1.1";
	inv.lines[3].parent_line_id = "L2.1";
	for (size_t i = 2; i < 4; i++) { // distinct values in the copies
		inv.lines[i].item.name += "_copy" + std::to_string(i);
		inv.lines[i].item.description += "_copy" + std::to_string(i);
		inv.lines[i].quantity += "_copy" + std::to_string(i);
		inv.lines[i].net_amount += "_copy" + std::to_string(i);
	}
	for (auto &a : inv.attachments) {
		a.content = std::string("\x00\x01\xFF", 3) + a.id;
	}
	return inv;
}

//! The contract of `dropped`: what did not come back is in it, and what is in it did not come back.
void CheckDropped(const Invoice &inv, bool ext) {
	auto w = WriteUbl(inv, ext);
	INFO("extension=" << ext << " type=" << inv.type_code);
	REQUIRE(!w.payload.empty());
	auto d = Read(w.payload);
	auto content = inv;
	content.envelope = Envelope(); // provenance, like profile: not written and not reported
	auto before = Leaves(content), after = Leaves(d.back);
	std::vector<std::string> not_back, wrongly_dropped, invented;
	for (auto &kv : before) {
		bool back = after.count(kv.first) && after[kv.first] == kv.second;
		bool reported = false;
		for (auto &p : w.dropped) {
			reported = reported || Covers(p, kv.first);
		}
		if (!back && !reported) {
			not_back.push_back(kv.first + " = " + kv.second);
		}
		if (back && reported) {
			wrongly_dropped.push_back(kv.first);
		}
	}
	for (auto &kv : after) {
		if (!before.count(kv.first) || before[kv.first] != kv.second) {
			// a value that is in the output without being the input's (a moved element is both missing and invented)
			invented.push_back(kv.first + " = " + kv.second);
		}
	}
	std::string drops;
	for (auto &p : w.dropped) {
		drops += p + "\n";
	}
	INFO("dropped:\n" << drops);
	for (auto &s : not_back) {
		INFO("not back and not reported: " << s);
		CHECK(false);
	}
	CHECK(not_back.empty());
	CHECK(wrongly_dropped.empty());
	for (auto &p : wrongly_dropped) {
		INFO("written and reported: " << p);
		CHECK(false);
	}
	CHECK(invented.empty());
	for (auto &s : invented) {
		INFO("not in the input: " << s);
		CHECK(false);
	}
	// every path in dropped names something that was filled (no noise)
	for (auto &p : w.dropped) {
		bool filled = false;
		for (auto &kv : before) {
			filled = filled || Covers(p, kv.first);
		}
		INFO("dropped but not filled: " << p);
		CHECK(filled);
	}
}

} // namespace

TEST_CASE("UBL writer: dropped lists exactly the filled values that did not come back", "[write][ubl]") {
	for (const char *type : {"380", "381"}) {
		for (bool special : {false, true}) {
			for (bool ext : {false, true}) {
				INFO("special text=" << special);
				CheckDropped(Sentinel(type, special), ext);
			}
		}
	}
}

TEST_CASE("UBL writer: the sentinel invoice reports what UBL cannot hold, and only that", "[write][ubl]") {
	auto inv = Sentinel("380", false);
	auto w = WriteUbl(inv, true);
	std::set<std::string> got(w.dropped.begin(), w.dropped.end());
	CHECK(!got.count("envelope"));
	CHECK(got.count("other_parties"));
	CHECK(got.count("lines[1].despatch_advice_reference"));
	CHECK(got.count("payment.accounts[1].account_number"));
	CHECK(got.count("delivery.party.vat_id"));
	CHECK(!got.count("lines[3]")); // with the extension the sub-lines are written
	auto w2 = WriteUbl(inv, false);
	std::set<std::string> got2(w2.dropped.begin(), w2.dropped.end());
	CHECK(got2.count("lines[3]"));
	CHECK(got2.count("lines[4]"));
	CHECK(!got2.count("lines[2]"));
}
