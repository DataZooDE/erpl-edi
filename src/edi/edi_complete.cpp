// ADR 0005: what happens to an invoice before it is written. Every rule cites where it comes from.
#include "edi_complete.hpp"

#include "edi_codelists.hpp"
#include "edi_decimal.hpp"
#include "edi_detect.hpp"
#include "edi_validate.hpp"
#include "edi_write.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <functional>
#include <map>
#include <set>

namespace edi {

namespace {

const char *const SPEC_EN16931 = "urn:cen.eu:en16931:2017";
const char *const SPEC_XRECHNUNG = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0";
const char *const SPEC_XRECHNUNG_EXT = "urn:cen.eu:en16931:2017#compliant#urn:xeinkauf.de:kosit:xrechnung_3.0#conformant#"
                                       "urn:xeinkauf.de:kosit:extension:xrechnung_3.0";
const char *const SPEC_FACTURX_EXTENDED = "urn:cen.eu:en16931:2017#conformant#urn:factur-x.eu:1p0:extended";
const char *const SPEC_PEPPOL = "urn:cen.eu:en16931:2017#compliant#urn:fdc:peppol.eu:2017:poacc:billing:3.0";
const char *const PEPPOL_PROCESS = "urn:fdc:peppol.eu:2017:poacc:billing:01:1.0";

std::string Idx(const std::string &path, size_t i) {
	return path + "[" + std::to_string(i + 1) + "]";
}

bool Blank(const std::string &s) {
	return s.find_first_not_of(" \t\r\n") == std::string::npos;
}

bool ContainsCI(const std::string &s, const std::string &part) {
	auto lower = [](std::string x) {
		for (auto &c : x) {
			c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
		}
		return x;
	};
	return lower(s).find(lower(part)) != std::string::npos;
}

// Every text field of the invoice with its model path, so that blank values, characters XML cannot hold and filled
// fields are handled in one place. Lists are visited by element.
void VisitParty(Party &p, const std::string &at, const std::function<void(const std::string &, std::string &)> &f) {
	f(at + ".name", p.name);
	f(at + ".trading_name", p.trading_name);
	for (size_t i = 0; i < p.ids.size(); i++) {
		f(Idx(at + ".ids", i) + ".scheme", p.ids[i].scheme);
		f(Idx(at + ".ids", i) + ".id", p.ids[i].id);
	}
	f(at + ".legal_id.scheme", p.legal_id.scheme);
	f(at + ".legal_id.id", p.legal_id.id);
	f(at + ".vat_id", p.vat_id);
	f(at + ".tax_number", p.tax_number);
	f(at + ".legal_info", p.legal_info);
	f(at + ".electronic_address.scheme", p.electronic_address.scheme);
	f(at + ".electronic_address.id", p.electronic_address.id);
	for (size_t i = 0; i < p.address.lines.size(); i++) {
		f(Idx(at + ".address.lines", i), p.address.lines[i]);
	}
	f(at + ".address.city", p.address.city);
	f(at + ".address.postcode", p.address.postcode);
	f(at + ".address.subdivision", p.address.subdivision);
	f(at + ".address.country", p.address.country);
	f(at + ".contact.name", p.contact.name);
	f(at + ".contact.phone", p.contact.phone);
	f(at + ".contact.email", p.contact.email);
}

void VisitAc(AllowanceCharge &a, const std::string &at, const std::function<void(const std::string &, std::string &)> &f) {
	f(at + ".amount", a.amount);
	f(at + ".base_amount", a.base_amount);
	f(at + ".percent", a.percent);
	f(at + ".reason", a.reason);
	f(at + ".reason_code", a.reason_code);
	f(at + ".vat_category", a.vat_category);
	f(at + ".vat_rate", a.vat_rate);
}

void VisitNotes(std::vector<Note> &notes, const std::string &at,
                const std::function<void(const std::string &, std::string &)> &f) {
	for (size_t i = 0; i < notes.size(); i++) {
		f(Idx(at, i) + ".subject_code", notes[i].subject_code);
		f(Idx(at, i) + ".text", notes[i].text);
	}
}

//! The KSeF fields (ADR 0009 decision 9): blank is absent, numbers and dates in canonical form, as for the rest.
void VisitKsef(Invoice &v, const std::function<void(const std::string &, std::string &)> &f) {
	using Fields = std::vector<std::pair<const char *, std::string *>>;
	auto each = [&](const std::string &at, const Fields &fields) {
		for (auto &x : fields) {
			f(at + "." + x.first, *x.second);
		}
	};
	auto vat = [&](const std::string &at, std::vector<KsefVatAmount> &list) {
		for (size_t i = 0; i < list.size(); i++) {
			auto &b = list[i];
			each(Idx(at, i), {{"category", &b.category}, {"rate", &b.rate}, {"taxable", &b.taxable}, {"tax", &b.tax}});
		}
	};
	for (size_t i = 0; i < v.preceding_invoices.size(); i++) {
		f(Idx("preceding_invoices", i) + ".ksef_number", v.preceding_invoices[i].ksef_number);
	}
	for (size_t i = 0; i < v.other_parties.size(); i++) {
		auto &k = v.other_parties[i].ksef;
		each(Idx("other_parties", i) + ".ksef", {{"role_code", &k.role_code}, {"role_text", &k.role_text}, {"share", &k.share},
		                                         {"customer_number", &k.customer_number}, {"buyer_id", &k.buyer_id}});
	}
	for (size_t i = 0; i < v.lines.size(); i++) {
		auto &k = v.lines[i].ksef;
		each(Idx("lines", i) + ".ksef",
		     {{"gtu", &k.gtu}, {"procedure", &k.procedure}, {"annex15", &k.annex15}, {"supply", &k.supply}, {"oss", &k.oss},
		      {"excise_amount", &k.excise_amount}, {"vat_amount", &k.vat_amount}, {"gross_price", &k.gross_price},
		      {"gross_amount", &k.gross_amount}, {"exchange_rate", &k.exchange_rate},
		      {"before_correction", &k.before_correction}});
	}
	auto &k = v.ksef;
	auto &a = k.annotations;
	each("ksef", {{"kind", &k.kind}, {"generated_at", &k.generated_at}, {"system_info", &k.system_info},
	              {"issue_place", &k.issue_place}, {"buyer_jst", &k.buyer_jst}, {"buyer_vat_group", &k.buyer_vat_group},
	              {"buyer_customer_number", &k.buyer_customer_number}, {"buyer_id", &k.buyer_id},
	              {"seller_status", &k.seller_status}, {"seller_eori", &k.seller_eori}, {"buyer_eori", &k.buyer_eori},
	              {"exchange_rate", &k.exchange_rate}, {"fiscal_receipt", &k.fiscal_receipt},
	              {"related_parties", &k.related_parties}, {"excise_refund", &k.excise_refund}});
	each("ksef.annotations", {{"cash_accounting", &a.cash_accounting}, {"self_billing", &a.self_billing},
	                          {"reverse_charge", &a.reverse_charge}, {"split_payment", &a.split_payment},
	                          {"triangular", &a.triangular}, {"new_transport", &a.new_transport},
	                          {"margin_scheme", &a.margin_scheme}, {"exemption_basis_act", &a.exemption_basis_act},
	                          {"exemption_basis_directive", &a.exemption_basis_directive},
	                          {"exemption_basis_other", &a.exemption_basis_other}});
	each("ksef.correction", {{"reason", &k.correction.reason}, {"type", &k.correction.type}, {"period", &k.correction.period}});
	for (size_t i = 0; i < k.advance.invoices.size(); i++) {
		auto &r = k.advance.invoices[i];
		each(Idx("ksef.advance.invoices", i), {{"number", &r.number}, {"ksef_number", &r.ksef_number}});
	}
	for (size_t i = 0; i < k.advance.partial.size(); i++) {
		auto &z = k.advance.partial[i];
		each(Idx("ksef.advance.partial", i), {{"date", &z.date}, {"amount", &z.amount}, {"exchange_rate", &z.exchange_rate}});
	}
	vat("ksef.advance.vat", k.advance.vat);
	vat("ksef.remaining", k.remaining);
	auto &p = k.payment;
	each("ksef.payment", {{"paid", &p.paid}, {"paid_date", &p.paid_date}, {"link", &p.link}, {"ipksef", &p.ipksef},
	                      {"discount_terms", &p.discount_terms}, {"discount_amount", &p.discount_amount}});
	for (size_t i = 0; i < p.partial.size(); i++) {
		auto &z = p.partial[i];
		each(Idx("ksef.payment.partial", i), {{"amount", &z.amount}, {"date", &z.date}, {"means", &z.means}});
	}
	for (size_t i = 0; i < p.factor_accounts.size(); i++) {
		auto &acc = p.factor_accounts[i];
		each(Idx("ksef.payment.factor_accounts", i),
		     {{"iban", &acc.iban}, {"account_number", &acc.account_number}, {"bic", &acc.bic}, {"name", &acc.name}});
	}
	for (auto *list : {&k.settlement.charges, &k.settlement.deductions}) {
		auto at = list == &k.settlement.charges ? "ksef.settlement.charges" : "ksef.settlement.deductions";
		for (size_t i = 0; i < list->size(); i++) {
			auto &e = (*list)[i];
			each(Idx(at, i), {{"amount", &e.amount}, {"reason", &e.reason}});
		}
	}
	for (size_t i = 0; i < k.vat_pln.size(); i++) {
		auto &b = k.vat_pln[i];
		each(Idx("ksef.vat_pln", i), {{"category", &b.category}, {"rate", &b.rate}, {"tax", &b.tax}});
	}
}

void VisitStrings(Invoice &v, const std::function<void(const std::string &, std::string &)> &f) {
	f("envelope.sender.scheme", v.envelope.sender.scheme);
	f("envelope.sender.id", v.envelope.sender.id);
	f("envelope.receiver.scheme", v.envelope.receiver.scheme);
	f("envelope.receiver.id", v.envelope.receiver.id);
	f("envelope.control_reference", v.envelope.control_reference);
	f("envelope.prepared_at", v.envelope.prepared_at);
	for (auto &x : std::vector<std::pair<const char *, std::string *>> {
	         {"type_code", &v.type_code}, {"number", &v.number}, {"issue_date", &v.issue_date}, {"due_date", &v.due_date},
	         {"currency", &v.currency}, {"tax_currency", &v.tax_currency}, {"buyer_reference", &v.buyer_reference},
	         {"specification_id", &v.specification_id}, {"business_process", &v.business_process},
	         {"tax_point_date", &v.tax_point_date}, {"period_start", &v.period_start}, {"period_end", &v.period_end},
	         {"tax_point_code", &v.tax_point_code}, {"purchase_order_reference", &v.purchase_order_reference},
	         {"sales_order_reference", &v.sales_order_reference}, {"contract_reference", &v.contract_reference},
	         {"project_reference", &v.project_reference}, {"tender_reference", &v.tender_reference},
	         {"despatch_advice_reference", &v.despatch_advice_reference},
	         {"receiving_advice_reference", &v.receiving_advice_reference},
	         {"buyer_accounting_reference", &v.buyer_accounting_reference},
	         {"invoiced_object.scheme", &v.invoiced_object.scheme}, {"invoiced_object.id", &v.invoiced_object.id}}) {
		f(x.first, *x.second);
	}
	for (size_t i = 0; i < v.preceding_invoices.size(); i++) {
		f(Idx("preceding_invoices", i) + ".number", v.preceding_invoices[i].number);
		f(Idx("preceding_invoices", i) + ".issue_date", v.preceding_invoices[i].issue_date);
	}
	VisitNotes(v.notes, "notes", f);
	VisitParty(v.seller, "seller", f);
	VisitParty(v.buyer, "buyer", f);
	VisitParty(v.payee, "payee", f);
	VisitParty(v.tax_representative, "tax_representative", f);
	for (size_t i = 0; i < v.other_parties.size(); i++) {
		f(Idx("other_parties", i) + ".role", v.other_parties[i].role);
		VisitParty(v.other_parties[i].party, Idx("other_parties", i) + ".party", f);
	}
	VisitParty(v.delivery.party, "delivery.party", f);
	f("delivery.date", v.delivery.date);
	auto &p = v.payment;
	f("payment.means_code", p.means_code);
	f("payment.means_text", p.means_text);
	f("payment.reference", p.reference);
	for (size_t i = 0; i < p.accounts.size(); i++) {
		auto at = Idx("payment.accounts", i);
		f(at + ".iban", p.accounts[i].iban);
		f(at + ".account_number", p.accounts[i].account_number);
		f(at + ".bic", p.accounts[i].bic);
		f(at + ".name", p.accounts[i].name);
	}
	f("payment.card.masked_number", p.card_number);
	f("payment.card.holder", p.card_holder);
	f("payment.mandate.reference", p.mandate_reference);
	f("payment.mandate.creditor_id", p.creditor_id);
	f("payment.mandate.debtor_account", p.debtor_account);
	f("payment.terms", p.terms);
	for (size_t i = 0; i < v.allowances_charges.size(); i++) {
		VisitAc(v.allowances_charges[i], Idx("allowances_charges", i), f);
	}
	for (size_t i = 0; i < v.vat_breakdown.size(); i++) {
		auto &b = v.vat_breakdown[i];
		auto at = Idx("vat_breakdown", i);
		f(at + ".category", b.category);
		f(at + ".rate", b.rate);
		f(at + ".taxable", b.taxable);
		f(at + ".tax", b.tax);
		f(at + ".exemption_reason", b.exemption_reason);
		f(at + ".exemption_code", b.exemption_code);
	}
	auto &t = v.totals;
	for (auto &x : std::vector<std::pair<const char *, std::string *>> {
	         {"line_net", &t.line_net}, {"allowances", &t.allowances}, {"charges", &t.charges},
	         {"tax_exclusive", &t.tax_exclusive}, {"tax", &t.tax}, {"tax_in_tax_currency", &t.tax_in_tax_currency},
	         {"tax_inclusive", &t.tax_inclusive}, {"prepaid", &t.prepaid}, {"rounding", &t.rounding},
	         {"payable", &t.payable}}) {
		f(std::string("totals.") + x.first, *x.second);
	}
	for (size_t i = 0; i < v.lines.size(); i++) {
		auto &l = v.lines[i];
		auto at = Idx("lines", i);
		for (auto &x : std::vector<std::pair<const char *, std::string *>> {
		         {"id", &l.id}, {"parent_line_id", &l.parent_line_id}, {"quantity", &l.quantity}, {"unit", &l.unit},
		         {"net_amount", &l.net_amount}, {"purchase_order_reference", &l.purchase_order_reference},
		         {"purchase_order_line_reference", &l.purchase_order_line_reference},
		         {"despatch_advice_reference", &l.despatch_advice_reference},
		         {"buyer_accounting_reference", &l.buyer_accounting_reference}, {"period_start", &l.period_start},
		         {"period_end", &l.period_end}, {"invoiced_object.scheme", &l.invoiced_object.scheme},
		         {"invoiced_object.id", &l.invoiced_object.id}, {"price.net", &l.price.net}, {"price.gross", &l.price.gross},
		         {"price.discount", &l.price.discount}, {"price.base_quantity", &l.price.base_quantity},
		         {"price.base_unit", &l.price.base_unit}, {"vat.category", &l.vat.category}, {"vat.rate", &l.vat.rate},
		         {"item.name", &l.item.name}, {"item.description", &l.item.description},
		         {"item.seller_item_id", &l.item.seller_item_id}, {"item.buyer_item_id", &l.item.buyer_item_id},
		         {"item.standard_id.scheme", &l.item.standard_id.scheme}, {"item.standard_id.id", &l.item.standard_id.id},
		         {"item.origin_country", &l.item.origin_country}}) {
			f(at + "." + x.first, *x.second);
		}
		VisitNotes(l.notes, at + ".notes", f);
		for (size_t k = 0; k < l.item.classifications.size(); k++) {
			auto c = Idx(at + ".item.classifications", k);
			f(c + ".scheme", l.item.classifications[k].scheme);
			f(c + ".version", l.item.classifications[k].version);
			f(c + ".id", l.item.classifications[k].id);
		}
		for (size_t k = 0; k < l.item.attributes.size(); k++) {
			auto c = Idx(at + ".item.attributes", k);
			f(c + ".name", l.item.attributes[k].name);
			f(c + ".value", l.item.attributes[k].value);
		}
		for (size_t k = 0; k < l.allowances_charges.size(); k++) {
			VisitAc(l.allowances_charges[k], Idx(at + ".allowances_charges", k), f);
		}
	}
	for (size_t i = 0; i < v.attachments.size(); i++) {
		auto at = Idx("attachments", i);
		auto &a = v.attachments[i];
		for (auto &x : std::vector<std::pair<const char *, std::string *>> {
		         {"id", &a.id}, {"description", &a.description}, {"mime", &a.mime}, {"filename", &a.filename}, {"uri", &a.uri}}) {
			f(at + "." + x.first, *x.second);
		}
	}
	VisitKsef(v, f);
}

// ---- absent list entries (a LEFT JOIN phantom line, an all-NULL struct) -------------------------------------------
template <class T, class Empty>
void DropAbsent(std::vector<T> &list, Empty empty) {
	list.erase(std::remove_if(list.begin(), list.end(), empty), list.end());
}

bool AcEmpty(const AllowanceCharge &a) {
	return a.amount.empty() && a.base_amount.empty() && a.percent.empty() && a.reason.empty() && a.reason_code.empty() &&
	       a.vat_category.empty() && a.vat_rate.empty();
}

bool LineEmpty(const InvoiceLine &l) {
	return l.id.empty() && l.quantity.empty() && l.unit.empty() && l.net_amount.empty() && l.price.net.empty() &&
	       l.price.gross.empty() && l.price.discount.empty() && l.price.base_quantity.empty() && l.vat.category.empty() &&
	       l.vat.rate.empty() && l.item.name.empty() && l.item.description.empty() && l.item.seller_item_id.empty() &&
	       l.item.buyer_item_id.empty() && l.item.standard_id.id.empty() && l.notes.empty() &&
	       l.allowances_charges.empty() && l.purchase_order_line_reference.empty() && l.purchase_order_reference.empty() &&
	       l.despatch_advice_reference.empty() && l.buyer_accounting_reference.empty() && l.invoiced_object.id.empty() &&
	       l.period_start.empty() && l.period_end.empty() && l.item.classifications.empty() && l.item.attributes.empty();
}

void DropAbsentEntries(Invoice &v) {
	auto scheme_empty = [](const SchemeId &s) { return s.id.empty() && s.scheme.empty(); };
	auto note_empty = [](const Note &n) { return n.text.empty() && n.subject_code.empty(); };
	auto party = [&](Party &p) {
		DropAbsent(p.ids, scheme_empty);
		DropAbsent(p.address.lines, [](const std::string &s) { return s.empty(); });
	};
	for (auto *p : {&v.seller, &v.buyer, &v.payee, &v.tax_representative, &v.delivery.party}) {
		party(*p);
	}
	for (auto &o : v.other_parties) {
		party(o.party);
	}
	DropAbsent(v.other_parties, [](const OtherParty &o) { return o.role.empty() && o.party.empty(); });
	DropAbsent(v.notes, note_empty);
	DropAbsent(v.preceding_invoices, [](const PrecedingInvoice &p) { return p.number.empty() && p.issue_date.empty(); });
	DropAbsent(v.payment.accounts, [](const PaymentAccount &a) {
		return a.iban.empty() && a.account_number.empty() && a.bic.empty() && a.name.empty();
	});
	DropAbsent(v.allowances_charges, AcEmpty);
	DropAbsent(v.vat_breakdown, [](const VatBreakdown &b) {
		return b.category.empty() && b.rate.empty() && b.taxable.empty() && b.tax.empty() && b.exemption_reason.empty() &&
		       b.exemption_code.empty();
	});
	DropAbsent(v.attachments, [](const Attachment &a) {
		return a.id.empty() && a.description.empty() && a.mime.empty() && a.filename.empty() && a.uri.empty() &&
		       a.content.empty();
	});
	for (auto &l : v.lines) {
		DropAbsent(l.notes, note_empty);
		DropAbsent(l.allowances_charges, AcEmpty);
		DropAbsent(l.item.classifications, [](const Classification &c) { return c.id.empty() && c.scheme.empty() && c.version.empty(); });
		DropAbsent(l.item.attributes, [](const ItemAttribute &a) { return a.name.empty() && a.value.empty(); });
	}
	DropAbsent(v.lines, LineEmpty);
}

// ---- the problem list ---------------------------------------------------------------------------------------------
class Problems {
public:
	explicit Problems(std::vector<Diagnostic> &out) : out_(out) {
	}
	void Add(const char *rule, const std::string &at, const std::string &message, Severity severity = Severity::Error) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = severity;
		d.rule = rule;
		d.location = at;
		d.message = message;
		out_.push_back(std::move(d));
	}
	void Missing(const std::string &at, const std::string &what) {
		Add("write.missing", at, what);
	}
	bool HasErrors() const {
		for (auto &d : out_) {
			if (d.severity == Severity::Error) {
				return true;
			}
		}
		return false;
	}

private:
	std::vector<Diagnostic> &out_;
};

// ---- text -------------------------------------------------------------------------------------------------------------
//! Why `s` cannot be XML 1.0 text, or "" if it can: invalid UTF-8 (overlong, truncated, surrogates, above U+10FFFF) or a
//! code point outside the Char production (controls other than tab, line feed and carriage return; U+FFFE, U+FFFF).
std::string NotXmlText(const std::string &s) {
	size_t i = 0;
	while (i < s.size()) {
		auto c = static_cast<unsigned char>(s[i]);
		uint32_t cp;
		size_t n;
		if (c < 0x80) {
			cp = c, n = 1;
		} else if (c >= 0xC2 && c <= 0xDF) {
			cp = c & 0x1F, n = 2;
		} else if (c >= 0xE0 && c <= 0xEF) {
			cp = c & 0x0F, n = 3;
		} else if (c >= 0xF0 && c <= 0xF4) {
			cp = c & 0x07, n = 4;
		} else {
			return "is not valid UTF-8 (byte " + std::to_string(i + 1) + ")";
		}
		if (i + n > s.size()) {
			return "is not valid UTF-8 (cut off at the end)";
		}
		for (size_t k = 1; k < n; k++) {
			auto cc = static_cast<unsigned char>(s[i + k]);
			if ((cc & 0xC0) != 0x80) {
				return "is not valid UTF-8 (byte " + std::to_string(i + k + 1) + ")";
			}
			cp = (cp << 6) | (cc & 0x3F);
		}
		if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) {
			return "is not valid UTF-8 (byte " + std::to_string(i + 1) + ")";
		}
		if (cp >= 0xD800 && cp <= 0xDFFF) {
			return "contains a UTF-16 surrogate (byte " + std::to_string(i + 1) + "), which is not a character";
		}
		if ((cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r') || cp == 0xFFFE || cp == 0xFFFF) {
			return "contains the character U+" + [&] {
				char b[8];
				std::snprintf(b, sizeof(b), "%04X", cp);
				return std::string(b);
			}() + ", which XML cannot hold";
		}
		i += n;
	}
	return "";
}

// ---- numbers and dates ----------------------------------------------------------------------------------------------
enum class Num { Amount, Quantity, Rate, Price, Percent };

//! The business term of a number or date field, for messages: "the net price (BT-146)".
std::string TermOf(const std::string &at) {
	auto ends = [&](const char *suffix) {
		auto n = std::string(suffix).size();
		return at.size() >= n && at.compare(at.size() - n, n, suffix) == 0;
	};
	static const std::pair<const char *, const char *> terms[] = {
	    {"issue_date", "the issue date (BT-2)"},
	    {"due_date", "the due date (BT-9)"},
	    {"tax_point_date", "the tax point date (BT-7)"},
	    {"delivery.date", "the delivery date (BT-72)"},
	    {"period_start", "the start of the period (BT-73, BT-134)"},
	    {"period_end", "the end of the period (BT-74, BT-135)"},
	    {"price.base_quantity", "the price base quantity (BT-149)"},
	    {"quantity", "the quantity (BT-129)"},
	    {"price.net", "the net price (BT-146)"},
	    {"price.gross", "the gross price (BT-148)"},
	    {"price.discount", "the price discount (BT-147)"},
	    {"vat.rate", "the VAT rate (BT-152)"},
	    {"vat_rate", "the VAT rate (BT-96, BT-103)"},
	    {".rate", "the VAT rate (BT-119)"},
	    {"percent", "the percentage (BT-94, BT-101, BT-138, BT-143)"},
	    {"base_amount", "the base amount (BT-93, BT-100, BT-137, BT-142)"},
	    {"net_amount", "the line net amount (BT-131)"},
	    {".taxable", "the taxable amount (BT-116)"},
	    {".tax", "the VAT amount (BT-117)"},
	    {"amount", "the amount"},
	};
	for (auto &t : terms) {
		if (ends(t.first)) {
			return t.second;
		}
	}
	if (at.rfind("totals.", 0) == 0) {
		return "the total " + at.substr(7);
	}
	return "the value";
}

//! Significant digits of a decimal text: 0.0612323740 has 8, 0.30000000000000004 has 17.
size_t SignificantDigits(const std::string &s) {
	std::string digits;
	auto point = s.find('.');
	for (char c : s) {
		if (c >= '0' && c <= '9') {
			digits += c;
		}
	}
	auto first = digits.find_first_not_of('0');
	if (first == std::string::npos) {
		return 0;
	}
	auto last = point == std::string::npos ? digits.size() - 1 : digits.find_last_not_of('0');
	return last - first + 1;
}

//! Parses a number field into its canonical text. Amounts have at most two places (BR-DEC-*). Other numbers may have
//! more (a price per kWh in KoSIT's 03.05a has 0.0612323740), but 15 or more significant digits are the noise of a
//! DOUBLE (0.1 + 0.2 = 0.30000000000000004), not a value anyone set.
bool Number(std::string &field, const std::string &at, const std::string &term, Num kind, Problems &pr,
            Decimal *out = nullptr) {
	if (field.empty()) {
		return false;
	}
	if (field.size() > 40) { // before parsing: arithmetic on a million digits would hang the check
		pr.Add("write.value", at, term + ": " + std::to_string(field.size()) + " characters is not a number an invoice can hold");
		return false;
	}
	Decimal d;
	if (!Decimal::Parse(field, d)) {
		if (field.find_first_of("eE") != std::string::npos && field.find_first_of("0123456789") != std::string::npos) {
			pr.Add("write.value", at,
			       term + ": " + field + " is a DOUBLE in scientific notation; use a DECIMAL column: CAST(x AS DECIMAL(18, 6))");
		} else {
			pr.Add("write.value", at,
			       term + ": '" + field + "' is not a number; write it with a point and no thousands separator, e.g. 1234.56");
		}
		return false;
	}
	if (kind == Num::Amount && d.Places() > 2) {
		pr.Add("write.value", at,
		       term + ": " + field + " has " + std::to_string(d.Places()) +
		           " decimal places, an amount may have two (BR-DEC); round it with round(x, 2)");
		return false;
	}
	if (kind != Num::Amount && d.Places() > 0 && SignificantDigits(field) >= 15) {
		pr.Add("write.value", at,
		       term + ": " + field + " has " + std::to_string(SignificantDigits(field)) +
		           " significant digits, the noise of a DOUBLE column; use a DECIMAL column: round(x, 4)::DECIMAL(18, 4)");
		return false;
	}
	field = d.ToString(kind == Num::Amount ? 2 : 0);
	if (out) {
		*out = d;
	}
	return true;
}

bool LeapYear(int y) {
	return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

//! YYYY-MM-DD, or a timestamp at midnight (a DATE column cast through TIMESTAMP).
void DateField(std::string &field, const std::string &at, const char *term, Problems &pr) {
	if (field.empty()) {
		return;
	}
	std::string d = field;
	if (d.size() > 10 && (d.compare(10, std::string::npos, " 00:00:00") == 0 || d.compare(10, std::string::npos, "T00:00:00") == 0)) {
		d = d.substr(0, 10);
	}
	bool ok = d.size() == 10 && d[4] == '-' && d[7] == '-';
	for (size_t i = 0; ok && i < 10; i++) {
		ok = i == 4 || i == 7 || (d[i] >= '0' && d[i] <= '9');
	}
	if (ok) {
		int y = std::stoi(d.substr(0, 4)), m = std::stoi(d.substr(5, 2)), day = std::stoi(d.substr(8, 2));
		static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
		ok = y >= 1900 && y <= 2999 && m >= 1 && m <= 12 && day >= 1 &&
		     day <= days[m - 1] + (m == 2 && LeapYear(y) ? 1 : 0);
	}
	if (!ok && field.size() > 10 && (field[10] == ' ' || field[10] == 'T')) { // a TIMESTAMP with a time of day
		pr.Add("write.value", at, std::string(term) + ": '" + field + "' has a time of day; an invoice date is a day: cast the "
		                          "column with ::DATE (for TIMESTAMPTZ first take it to your time zone with timezone('Europe/Berlin', x))");
		return;
	}
	if (!ok) {
		pr.Add("write.value", at, std::string(term) + ": '" + field + "' is not a date; write it as 2026-12-31 (a DATE column, or 'YYYY-MM-DD')");
		return;
	}
	field = d;
}

Decimal Dec(const std::string &s) {
	Decimal d;
	Decimal::Parse(s, d);
	return d;
}

const Decimal ZERO;
const Decimal HUNDRED(100);

//! An exact enough quotient for amounts that are rounded to cents afterwards.
Decimal Div(const Decimal &a, const Decimal &b) {
	return Decimal::Divide(a, b, 10);
}

// ---- code lists with a remedy ---------------------------------------------------------------------------------------
std::string Hint(CodeList list, const std::string &value) {
	switch (list) {
	case CodeList::Unit:
		return "; pieces are H87 or C62, hours HUR, days DAY, kilograms KGM, metres MTR, litres LTR, a flat rate LS";
	case CodeList::Country:
		return "; write the ISO 3166 code, e.g. DE, AT, FR";
	case CodeList::Currency:
		return "; write the ISO 4217 code, e.g. EUR, CHF, USD";
	case CodeList::VatCategory:
		return "; S standard rate, Z zero rate, E exempt, AE reverse charge, K intra-community, G export, O outside the scope";
	case CodeList::PaymentMeans:
		return "; 58 SEPA credit transfer, 59 SEPA direct debit, 30 credit transfer, 48 card, 10 cash";
	case CodeList::PeppolEas:
		return "; Peppol has no scheme for an email address: use the Peppol participant id, e.g. 0088 for a GLN, "
		       "9930 for a German VAT number, 0204 for a Leitweg-ID";
	case CodeList::Eas:
		return value.find('@') != std::string::npos ? "; for an email address the scheme is EM" : "; e.g. EM for an email address, 9930 for a German VAT number, 0204 for a Leitweg-ID";
	default:
		return "";
	}
}

//! True when the value is empty or in the list; otherwise reports write.code with the remedy.
bool Code(const std::string &value, CodeList list, const std::string &at, const char *term, Problems &pr) {
	if (value.empty() || InCodeList(list, value)) {
		return true;
	}
	auto &info = Info(list);
	pr.Add("write.code", at,
	       std::string(term) + ": '" + value + "' is not " + (std::string(info.what).rfind("ISO", 0) == 0 ? "an " : "a ") +
	           info.what + " (" + info.rule + ")" + Hint(list, value));
	return false;
}

//! XRechnung's Skonto line (BR-DE-18): #SKONTO#TAGE=n#PROZENT=n.nn#[BASISBETRAG=-n.nn#]
bool SkontoLine(const std::string &line) {
	std::string s = line;
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
		s.pop_back();
	}
	auto digits = [&](size_t &i, size_t min) {
		size_t n = 0;
		while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
			i++;
			n++;
		}
		return n >= min;
	};
	auto lit = [&](size_t &i, const char *t) {
		std::string x(t);
		if (s.compare(i, x.size(), x) != 0) {
			return false;
		}
		i += x.size();
		return true;
	};
	auto amount = [&](size_t &i) {
		return digits(i, 1) && lit(i, ".") && digits(i, 2) && (i < s.size() && s[i] == '#');
	};
	size_t i = 0;
	if (!lit(i, "#SKONTO#TAGE=") || !digits(i, 1) || !lit(i, "#PROZENT=") || !amount(i) || !lit(i, "#")) {
		return false;
	}
	if (i == s.size()) {
		return true;
	}
	if (!lit(i, "BASISBETRAG=")) {
		return false;
	}
	if (i < s.size() && s[i] == '-') {
		i++;
	}
	return amount(i) && lit(i, "#") && i == s.size();
}

//! A GS1 GLN (scheme 0088): digits with the GS1 check digit, as the Peppol Schematron computes it (u:gln).
bool Gln(const std::string &v) {
	if (v.size() < 2 || v.find_first_not_of("0123456789") != std::string::npos) {
		return false;
	}
	int sum = 0;
	for (size_t i = 0; i + 1 < v.size(); i++) { // from the right, weights 3, 1, 3, ... next to the check digit
		size_t from_right = v.size() - 2 - i;
		sum += (v[i] - '0') * (from_right % 2 == 0 ? 3 : 1);
	}
	return (10 - sum % 10) % 10 == v.back() - '0';
}

//! XR-EMAIL-REGEX of XRechnung: ^[^@\s]+@([^@.\s]+\.)+[^@.\s]+$ (after normalize-space).
bool EmailLike(const std::string &raw) {
	auto b = raw.find_first_not_of(" \t\r\n"), e = raw.find_last_not_of(" \t\r\n");
	if (b == std::string::npos) {
		return false;
	}
	std::string m = raw.substr(b, e - b + 1);
	auto at = m.find('@');
	if (at == 0 || at == std::string::npos || m.find('@', at + 1) != std::string::npos ||
	    m.find_first_of(" \t\r\n") != std::string::npos) {
		return false;
	}
	auto domain = m.substr(at + 1);
	size_t start = 0, parts = 0;
	while (true) {
		auto dot = domain.find('.', start);
		auto part = domain.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
		if (part.empty()) {
			return false;
		}
		parts++;
		if (dot == std::string::npos) {
			break;
		}
		start = dot + 1;
	}
	return parts >= 2;
}

//! An absolute URL: a scheme (letter, then letters, digits, +, -, .), "://", and something after it.
bool AbsoluteUrl(const std::string &u) {
	auto colon = u.find("://");
	if (colon == std::string::npos || colon == 0 || colon + 3 >= u.size() || !std::isalpha((unsigned char)u[0])) {
		return false;
	}
	for (size_t i = 0; i < colon; i++) {
		char c = u[i];
		if (!(std::isalnum((unsigned char)c) || c == '+' || c == '-' || c == '.')) {
			return false;
		}
	}
	return u.find_first_of(" \t\n") == std::string::npos;
}

//! XRechnung's codes for digital health applications (DiGA), accepted next to the ICD list.
bool Diga(const std::string &scheme) {
	return scheme == "XR01" || scheme == "XR02" || scheme == "XR03";
}

bool Fixed0(const std::string &category) { // categories whose VAT is always 0
	return category == "E" || category == "AE" || category == "K" || category == "G" || category == "O" || category == "Z";
}

std::string DefaultVatex(const std::string &category) {
	return category == "AE" ? "VATEX-EU-AE" : category == "K" ? "VATEX-EU-IC" : category == "G" ? "VATEX-EU-G"
	       : category == "O" ? "VATEX-EU-O" : "";
}

std::string RateKey(const std::string &category, const std::string &rate) {
	return category + "|" + (rate.empty() ? std::string() : Dec(rate).ToString());
}

// ---- the specification --------------------------------------------------------------------------------------------
bool CarriesMore(const std::string &spec) { // an extension or a national profile: replacing it loses meaning
	return ContainsCI(spec, "#conformant#") || ContainsCI(spec, "extended") || ContainsCI(spec, "extension") ||
	       ContainsCI(spec, "ctc-fr");
}

void SetSpecification(Invoice &v, const WriteRequest &r, Problems &pr) {
	auto replace = [&](const std::string &with, bool keep_extension) {
		if (keep_extension && v.specification_id == SPEC_XRECHNUNG_EXT) {
			return;
		}
		if (!v.specification_id.empty() && v.specification_id != with && CarriesMore(v.specification_id)) {
			pr.Add("write.not_carried", "specification_id",
			       "specification_id (BT-24) '" + v.specification_id + "' names more than this format holds; it is written as " +
			           RequestName(r) + ", so content of that extension or profile may not fit",
			       r.allow_lossy ? Severity::Warning : Severity::Error);
		}
		v.specification_id = with;
	};
	switch (r.format) {
	case WriteFormat::XRechnung:
		if (r.zugferd && !v.specification_id.empty() && v.specification_id != SPEC_XRECHNUNG &&
		    v.specification_id != SPEC_XRECHNUNG_EXT) {
			pr.Add("write.not_carried", "specification_id",
			       "specification_id (BT-24) '" + v.specification_id + "' is not the ZUGFeRD profile xrechnung ('" +
			           SPEC_XRECHNUNG + "'), which is written instead; leave it out, or choose the profile it names",
			       r.allow_lossy ? Severity::Warning : Severity::Error);
			v.specification_id = SPEC_XRECHNUNG;
		}
		replace(SPEC_XRECHNUNG, true);
		if (v.business_process.empty()) {
			v.business_process = PEPPOL_PROCESS;
		}
		break;
	case WriteFormat::Peppol:
		replace(SPEC_PEPPOL, false);
		// PEPPOL-EN16931-R007: Peppol names its own process; one read from another format (Factur-X "S1") means nothing there
		if (!v.business_process.empty() && v.business_process != PEPPOL_PROCESS) {
			pr.Add("write.value", "business_process",
			       "business_process (BT-23) '" + v.business_process + "' is written as the Peppol billing process " +
			           PEPPOL_PROCESS + " (PEPPOL-EN16931-R007)",
			       Severity::Warning);
		}
		v.business_process = PEPPOL_PROCESS;
		break;
	case WriteFormat::Ubl:
	case WriteFormat::Cii:
		if (r.zugferd) { // the profile decides (ADR 0007 decision 2): a row naming another is told, not overruled silently
			const bool extended = r.profile == ZugferdProfile::Extended;
			const std::string with = extended ? SPEC_FACTURX_EXTENDED : SPEC_EN16931;
			const auto &spec = v.specification_id;
			// the same profile: another revision's name for EXTENDED, or EN 16931, which EXTENDED holds entirely
			bool same = spec.empty() || spec == with ||
			            (extended && (ContainsCI(spec, "extended") || spec == SPEC_EN16931));
			// a smaller Factur-X profile: its content fits, the PDF names the larger one
			bool smaller = ContainsCI(spec, "factur-x.eu") &&
			               (ContainsCI(spec, ":basic") || ContainsCI(spec, ":minimum"));
			if (smaller) {
				pr.Add("write.not_carried", "specification_id",
				       "specification_id (BT-24) '" + spec + "' is a smaller Factur-X profile; the invoice is written as " +
				           ProfileName(r.profile) + " ('" + with + "')",
				       Severity::Warning);
			} else if (!same) {
				pr.Add("write.not_carried", "specification_id",
				       "specification_id (BT-24) '" + spec + "' is not the ZUGFeRD profile " + ProfileName(r.profile) +
				           " ('" + with + "'), which is written instead; leave it out, or choose the profile it names",
				       r.allow_lossy ? Severity::Warning : Severity::Error);
			}
			v.specification_id = with;
			break;
		}
		// Plain EN 16931, so that no validator applies the rules of a CIUS (XRechnung, Peppol) that were not checked
		// here. The one extension kept is CII EXTENDED (Factur-X, ZUGFeRD), which the CII writer holds.
		if (r.format == WriteFormat::Cii && ContainsCI(v.specification_id, "extended")) {
			break;
		}
		replace(SPEC_EN16931, false);
		break;
	case WriteFormat::Edifact:
	case WriteFormat::X12:
	case WriteFormat::Ksef:
		break; // no specification identifier in EDI or KSeF: routing metadata, reported by the writer (decision 15)
	}
}

// ---- computing and checking amounts -------------------------------------------------------------------------------
//! A given amount must equal the computed one (to the cent, or within `tolerance`); an absent one is filled.
void Settle(std::string &field, const Decimal &computed, const std::string &at, const std::string &term,
            const std::string &how, Problems &pr, const Decimal &tolerance = ZERO, Severity severity = Severity::Error) {
	auto value = computed.Round(2);
	if (field.empty()) {
		field = value.ToString(2);
		return;
	}
	auto given = Dec(field);
	if (tolerance < (given - value).Abs()) {
		pr.Add("write.total", at,
		       term + " is " + given.ToString(2) + ", but " + how + " gives " + value.ToString(2) +
		           "; correct the input, or leave " + at + " NULL and it is computed",
		       severity);
	}
}

//! What a target requires beyond the arithmetic, number forms and code lists that bind every target (ADR 0006
//! decision 16). Built once from the request: the rules below read it instead of comparing formats.
struct CompletionPolicy {
	bool en16931;        // EN 16931's business rules (BR-*): the XML formats; EDIFACT and X12 have none
	bool xrechnung;      // XRechnung's own rules (BR-DE-*)
	bool peppol;         // Peppol BIS's own rules
	bool strict_amounts; // PEPPOL-EN16931-R040..R042 are fatal (Peppol and XRechnung), else a warning
	bool untdid_reasons; // allowance and charge reasons are UNTDID 5189 / 7161; X12 has its own 1300 codes
	bool ksef;           // KSeF FA(3) (ADR 0009): Polish units and classifications, free note keys, settlement entries

	static CompletionPolicy For(const WriteRequest &r) {
		CompletionPolicy p;
		p.ksef = r.format == WriteFormat::Ksef;
		p.en16931 = !IsEdi(r.format) && !p.ksef;
		p.xrechnung = r.format == WriteFormat::XRechnung;
		p.peppol = r.format == WriteFormat::Peppol;
		p.strict_amounts = p.xrechnung || p.peppol;
		p.untdid_reasons = r.format != WriteFormat::X12;
		return p;
	}
};

//! PEPPOL-EN16931-R040/R041/R042: amount = base * percent / 100, and base and percent come together. Peppol and
//! XRechnung enforce them (fatal in both Schematrons); plain EN 16931 does not, so there a mismatch is a warning.
//! The reason code is checked against UNTDID 5189 / 7161 except for X12 (its 1300 codes, which the 810 writer checks);
//! a reason is required by EN 16931 only (EDI's ALC and SAC need neither a reason nor a code).
void AllowanceAmount(AllowanceCharge &a, const std::string &at, Problems &pr, const CompletionPolicy &policy) {
	const bool peppol = policy.strict_amounts, untdid = policy.untdid_reasons, en = policy.en16931;
	if (!a.base_amount.empty() && !a.percent.empty()) {
		Settle(a.amount, Div(Dec(a.base_amount) * Dec(a.percent), HUNDRED), at + ".amount",
		       a.is_charge ? "the charge" : "the allowance", "base_amount × percent / 100 (PEPPOL-EN16931-R040)", pr,
		       ZERO, peppol ? Severity::Error : Severity::Warning);
	} else if (peppol && (!a.base_amount.empty() || !a.percent.empty())) {
		pr.Missing(at + (a.percent.empty() ? ".percent" : ".base_amount"),
		           "base_amount and percent of an allowance or charge come together (PEPPOL-EN16931-R041, R042)");
	}
	if (a.amount.empty()) {
		pr.Missing(at + ".amount", "an allowance or charge needs its amount (BR-31, BR-36, BR-41, BR-43)");
	}
	if (en && a.reason.empty() && a.reason_code.empty()) {
		pr.Missing(at + ".reason", std::string("an ") + (a.is_charge ? "charge" : "allowance") +
		                               " needs a reason or a reason_code (BR-33, BR-38, BR-42, BR-44)");
	}
	if (untdid) {
		Code(a.reason_code, a.is_charge ? CodeList::ChargeReason : CodeList::AllowanceReason, at + ".reason_code",
		     a.is_charge ? "charge reason code (BT-105)" : "allowance reason code (BT-98)", pr);
	}
}

} // namespace

const char *FormatName(WriteFormat f) {
	switch (f) {
	case WriteFormat::XRechnung:
		return "xrechnung";
	case WriteFormat::Peppol:
		return "peppol";
	case WriteFormat::Ubl:
		return "ubl";
	case WriteFormat::Cii:
		return "cii";
	case WriteFormat::Edifact:
		return "edifact";
	case WriteFormat::X12:
		return "x12";
	case WriteFormat::Ksef:
		return "ksef";
	}
	return "";
}

std::string RequestName(const WriteRequest &r) {
	return r.zugferd ? "zugferd" : FormatName(r.format);
}

const char *ProfileName(ZugferdProfile p) {
	switch (p) {
	case ZugferdProfile::En16931:
		return "en16931";
	case ZugferdProfile::XRechnung:
		return "xrechnung";
	case ZugferdProfile::Extended:
		return "extended";
	}
	return "";
}

WriteRequest ParseWriteRequest(const std::string &format, const std::string &syntax, bool allow_lossy,
                               const std::string &profile) {
	WriteRequest r;
	r.allow_lossy = allow_lossy;
	auto usage = [](const std::string &message) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.rule = "write.usage";
		d.message = message;
		throw EdiError(d);
	};
	if (format == "xrechnung") {
		r.format = WriteFormat::XRechnung;
	} else if (format == "peppol") {
		r.format = WriteFormat::Peppol;
	} else if (format == "ubl") {
		r.format = WriteFormat::Ubl;
	} else if (format == "cii") {
		r.format = WriteFormat::Cii;
	} else if (format == "edifact" || format == "x12" || format == "ksef") {
		r.format = format == "edifact" ? WriteFormat::Edifact : format == "x12" ? WriteFormat::X12 : WriteFormat::Ksef;
		if (!syntax.empty()) {
			usage("syntax is an option of format xrechnung only, not of " + format);
		}
		if (!profile.empty()) {
			usage("profile is an option of format zugferd only, not of " + format);
		}
		return r;
	} else if (format == "zugferd") {
		r.zugferd = true;
		std::string p;
		for (char c : profile) {
			p += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		if (p.empty() || p == "en16931") {
			r.profile = ZugferdProfile::En16931;
		} else if (p == "xrechnung") {
			r.profile = ZugferdProfile::XRechnung;
		} else if (p == "extended") {
			r.profile = ZugferdProfile::Extended;
		} else {
			usage("unknown profile '" + profile + "'; the ZUGFeRD profiles are en16931, xrechnung, extended "
			      "(MINIMUM and BASIC WL are not invoices)");
		}
		if (!syntax.empty() && syntax != "cii") {
			usage("format zugferd is written as cii, not as " + syntax);
		}
		r.format = r.profile == ZugferdProfile::XRechnung ? WriteFormat::XRechnung : WriteFormat::Cii;
		r.syntax = WriteSyntax::Cii;
		return r;
	} else {
		usage("unknown format '" + format + "'; the formats are xrechnung, peppol, ubl, cii, zugferd, edifact, x12 and ksef");
	}
	if (!profile.empty()) {
		usage("profile is an option of format zugferd only, not of " + format);
	}
	r.syntax = r.format == WriteFormat::Cii ? WriteSyntax::Cii : WriteSyntax::Ubl;
	if (syntax.empty()) {
		return r;
	}
	if (syntax != "ubl" && syntax != "cii") {
		usage("unknown syntax '" + syntax + "'; it is ubl or cii");
	}
	auto want = syntax == "cii" ? WriteSyntax::Cii : WriteSyntax::Ubl;
	if (r.format != WriteFormat::XRechnung && want != r.syntax) {
		usage(std::string("format ") + FormatName(r.format) + " is written as " + (r.syntax == WriteSyntax::Cii ? "cii" : "ubl") +
		      " only; syntax '" + syntax + "' is for xrechnung");
	}
	r.syntax = want;
	return r;
}

bool UsesExtension(const Invoice &v, const WriteRequest &r) {
	if (r.syntax == WriteSyntax::Ubl) {
		return v.specification_id == SPEC_XRECHNUNG_EXT;
	}
	// CII has no sub-lines in XRechnung: its BR-CO-10 sums every line item. Only Factur-X EXTENDED carries them.
	return ContainsCI(v.specification_id, "extended");
}

std::vector<Diagnostic> CompleteInvoice(Invoice &v, const WriteRequest &r) {
	std::vector<Diagnostic> out;
	Problems pr(out);
	const auto policy = CompletionPolicy::For(r);

	// 1. blank is absent; characters XML 1.0 cannot hold are an error (never repeated: the value may be anything)
	VisitStrings(v, [&](const std::string &at, std::string &s) {
		if (Blank(s)) {
			s.clear();
			return;
		}
		auto why = NotXmlText(s);
		if (!why.empty()) {
			pr.Add("write.value", at, "the text " + why + "; remove it or fix the encoding at the source");
		}
	});
	DropAbsentEntries(v);

	// 2. the form of every number and date
	VisitStrings(v, [&](const std::string &at, std::string &s) {
		auto ends = [&](const char *suffix) {
			auto n = std::string(suffix).size();
			return at.size() >= n && at.compare(at.size() - n, n, suffix) == 0;
		};
		auto has = [&](const char *part) { return at.find(part) != std::string::npos; };
		if (ends("_date") || ends(".date") || ends("period_start") || ends("period_end")) {
			DateField(s, at, TermOf(at).c_str(), pr);
		} else if (ends("quantity") || ends("base_quantity")) {
			Number(s, at, TermOf(at), Num::Quantity, pr);
		} else if (ends(".rate") || ends("vat_rate")) {
			Decimal d;
			if (Number(s, at, TermOf(at), Num::Rate, pr, &d) && ZERO < d && d < Decimal(1)) {
				pr.Add("write.value", at, TermOf(at) + ": " + s + " means " + s + " %; for 19 % write 19");
			}
		} else if (ends("percent")) {
			Number(s, at, TermOf(at), Num::Percent, pr);
		} else if (has("price.net") || has("price.gross") || has("price.discount")) {
			Number(s, at, TermOf(at), Num::Price, pr);
		} else if (has("discount_amount")) {
			// KSeF Skonto/WysokoscSkonta: text as written ("2%")
		} else if (has("totals.") || ends("amount") || ends("base_amount") || ends(".taxable") || ends(".tax")) {
			Number(s, at, TermOf(at), Num::Amount, pr);
		}
	});
	if (pr.HasErrors()) {
		return out; // sums over values that did not parse would only add noise
	}

	// 3. the document
	SetSpecification(v, r, pr);
	if (v.number.empty()) {
		pr.Missing("number", "the invoice has no number (BT-1, BR-02)");
	}
	if (v.issue_date.empty()) {
		pr.Missing("issue_date", "the invoice has no issue date (BT-2, BR-03)");
	}
	if (v.currency.empty()) {
		pr.Missing("currency", "the invoice has no currency (BT-5, BR-05); e.g. EUR");
	}
	Code(v.currency, CodeList::Currency, "currency", "currency (BT-5)", pr);
	Code(v.tax_currency, CodeList::Currency, "tax_currency", "tax currency (BT-6)", pr);
	if (!v.tax_currency.empty() && v.tax_currency == v.currency) {
		pr.Add("write.value", "tax_currency", "tax_currency (BT-6) equals the invoice currency; leave it NULL (PEPPOL-EN16931-R005)");
	}
	Code(v.tax_point_code, CodeList::TaxPointCode, "tax_point_code", "tax point code (BT-8): 3 invoice date, 35 delivery, 432 payment;", pr);
	if (!v.tax_point_code.empty() && !v.tax_point_date.empty()) {
		pr.Add("write.value", "tax_point_code", "tax_point_date (BT-7) and tax_point_code (BT-8) exclude each other (BR-CO-03); keep one");
	}
	Code(v.invoiced_object.scheme, CodeList::ReferenceScheme, "invoiced_object.scheme", "invoiced object scheme (BT-18-1)", pr);
	for (size_t i = 0; !policy.ksef && i < v.notes.size(); i++) { // KSeF: DodatkowyOpis/Klucz is free text
		Code(v.notes[i].subject_code, CodeList::NoteSubject, Idx("notes", i) + ".subject_code", "note subject (BT-21)", pr);
	}
	for (size_t i = 0; i < v.preceding_invoices.size(); i++) {
		if (v.preceding_invoices[i].number.empty()) {
			pr.Missing(Idx("preceding_invoices", i) + ".number", "a preceding invoice needs its number (BT-25, BR-55)");
		}
	}
	if (!v.period_start.empty() && !v.period_end.empty() && v.period_end < v.period_start) {
		pr.Add("write.value", "period_end", "the billing period ends before it starts (BR-29)");
	}
	if (policy.xrechnung && v.buyer_reference.empty()) {
		pr.Missing("buyer_reference", "XRechnung needs the buyer reference (BT-10, BR-DE-15): for public buyers the "
		                              "Leitweg-ID, otherwise the reference the buyer asked for");
	}
	// Peppol's German rules apply when both postal addresses are in Germany (supplierCountryIsDE, customerCountryIsDE)
	const bool peppol_de = policy.peppol && v.seller.address.country == "DE" && v.buyer.address.country == "DE";
	if (policy.peppol) {
		if (peppol_de && v.buyer_reference.empty()) {
			pr.Missing("buyer_reference", "Peppol needs the buyer reference when seller and buyer are in Germany (BT-10, "
			                              "DE-R-015): for public buyers the Leitweg-ID");
		} else if (v.buyer_reference.empty() && v.purchase_order_reference.empty()) {
			pr.Missing("buyer_reference", "Peppol needs a buyer reference (BT-10) or a purchase order reference (BT-13) "
			                              "(PEPPOL-EN16931-R003)");
		}
		if (v.notes.size() > 1 && !peppol_de) {
			pr.Add("write.value", "notes", "Peppol allows one invoice note unless seller and buyer are in Germany "
			                               "(PEPPOL-EN16931-R002); join them into one");
		}
		if (peppol_de && v.seller.contact.name.empty() && v.seller.contact.phone.empty() && v.seller.contact.email.empty()) {
			pr.Missing("seller.contact", "Peppol needs a seller contact when seller and buyer are in Germany (BG-6, DE-R-002)");
		}
		if (peppol_de && v.payment.means_code.empty()) {
			pr.Missing("payment.means_code", "Peppol needs payment instructions when seller and buyer are in Germany (BG-16, "
			                                 "DE-R-001); e.g. 58 for a SEPA credit transfer");
		}
	}

	// 4. parties
	auto party = [&](const Party &p, const std::string &at, const char *who, bool required) {
		if (p.empty()) {
			if (required) {
				pr.Missing(at, std::string("the invoice has no ") + who);
			}
			return;
		}
		Code(p.address.country, CodeList::Country, at + ".address.country", "country", pr);
		for (size_t i = 0; policy.en16931 && i < p.ids.size(); i++) {
			if (p.ids[i].scheme != "SEPA" && !(policy.xrechnung && Diga(p.ids[i].scheme))) {
				Code(p.ids[i].scheme, CodeList::Icd, Idx(at + ".ids", i) + ".scheme", "identifier scheme (ISO 6523 ICD)", pr);
			}
		}
		if (policy.en16931) { // EDI writes the scheme as given, or names it as not carried
			Code(p.legal_id.scheme, CodeList::Icd, at + ".legal_id.scheme", "legal registration scheme (ISO 6523 ICD)", pr);
		}
		if (policy.en16931 && !p.vat_id.empty() && (p.vat_id.size() < 3 || !InCodeList(CodeList::VatPrefix, p.vat_id.substr(0, 2)))) {
			pr.Add("write.value", at + ".vat_id", "a VAT identifier starts with its country code, in capitals: DE123456789, "
			                                      "ATU12345678, EL for Greece (BT-31, BT-48, BT-63, BR-CO-09)");
		}
		Code(p.electronic_address.scheme, policy.peppol ? CodeList::PeppolEas : CodeList::Eas, at + ".electronic_address.scheme",
		     "electronic address scheme (EAS)", pr);
		if (policy.peppol) { // PEPPOL-COMMON-R040
			auto gln = [&](const SchemeId &id, const std::string &where) {
				if (id.scheme == "0088" && !id.id.empty() && !Gln(id.id)) {
					pr.Add("write.value", where, "'" + id.id + "' is not a GLN: Peppol checks the GS1 check digit of scheme 0088 "
					                             "(PEPPOL-COMMON-R040)");
				}
			};
			gln(p.electronic_address, at + ".electronic_address.id");
			gln(p.legal_id, at + ".legal_id.id");
			for (size_t i = 0; i < p.ids.size(); i++) {
				gln(p.ids[i], Idx(at + ".ids", i) + ".id");
			}
		}
		if (!p.electronic_address.id.empty() && p.electronic_address.scheme.empty()) {
			pr.Missing(at + ".electronic_address.scheme", "an electronic address needs its scheme (BR-62, BR-63); for an "
			                                              "email address it is EM");
		}
	};
	party(v.seller, "seller", "seller (BG-4)", true);
	party(v.buyer, "buyer", "buyer (BG-7)", true);
	party(v.payee, "payee", "payee", false);
	party(v.tax_representative, "tax_representative", "tax representative", false);
	party(v.delivery.party, "delivery.party", "delivery party", false);
	if (!v.seller.empty()) {
		if (v.seller.name.empty()) {
			pr.Missing("seller.name", "the seller has no name (BT-27, BR-06)");
		}
		if (policy.en16931 && v.seller.address.country.empty()) {
			pr.Missing("seller.address.country", "the seller's address has no country (BT-40, BR-09)");
		}
	}
	if (!v.buyer.empty()) {
		if (v.buyer.name.empty() && !policy.ksef) { // FA(3) Podmiot2/DaneIdentyfikacyjne/Nazwa is optional
			pr.Missing("buyer.name", "the buyer has no name (BT-44, BR-07)");
		}
		if (policy.en16931 && v.buyer.address.country.empty()) {
			pr.Missing("buyer.address.country", "the buyer's address has no country (BT-55, BR-11)");
		}
	}
	if (!v.payee.empty() && v.payee.name.empty()) {
		pr.Missing("payee.name", "a payee needs a name (BT-59, BR-17)");
	}
	if (!v.tax_representative.empty()) {
		if (v.tax_representative.name.empty()) {
			pr.Missing("tax_representative.name", "a tax representative needs a name (BT-62, BR-18)");
		}
		if (v.tax_representative.vat_id.empty()) {
			pr.Missing("tax_representative.vat_id", "a tax representative needs a VAT number (BT-63, BR-56)");
		}
	}
	if (policy.xrechnung) { // BR-DE-2 to -9
		auto need = [&](const std::string &value, const std::string &at, const char *what) {
			if (value.empty()) {
				pr.Missing(at, std::string("XRechnung needs ") + what);
			}
		};
		need(v.seller.address.city, "seller.address.city", "the seller's city (BT-37, BR-DE-3)");
		need(v.seller.address.postcode, "seller.address.postcode", "the seller's post code (BT-38, BR-DE-4)");
		need(v.seller.contact.name, "seller.contact.name", "a contact at the seller: name (BT-41, BR-DE-5)");
		need(v.seller.contact.phone, "seller.contact.phone", "a contact at the seller: phone (BT-42, BR-DE-6)");
		need(v.seller.contact.email, "seller.contact.email", "a contact at the seller: email (BT-43, BR-DE-7)");
		auto &ph = v.seller.contact.phone;
		if (!ph.empty() && std::count_if(ph.begin(), ph.end(), [](char c) { return c >= '0' && c <= '9'; }) < 3) {
			pr.Add("write.value", "seller.contact.phone", "a phone number has at least three digits (BT-42, BR-DE-27)",
			       Severity::Warning);
		}
		if (!v.seller.contact.email.empty() && !EmailLike(v.seller.contact.email)) {
			pr.Add("write.value", "seller.contact.email", "an email address looks like name@domain.example (BT-43, BR-DE-28)",
			       Severity::Warning);
		}
		need(v.buyer.address.city, "buyer.address.city", "the buyer's city (BT-52, BR-DE-8)");
		need(v.buyer.address.postcode, "buyer.address.postcode", "the buyer's post code (BT-53, BR-DE-9)");
		auto &dp = v.delivery.party.address;
		if (!dp.lines.empty() || !dp.city.empty() || !dp.postcode.empty() || !dp.country.empty()) {
			need(dp.city, "delivery.party.address.city", "the city of a delivery address (BT-77, BR-DE-10)");
			need(dp.postcode, "delivery.party.address.postcode", "the post code of a delivery address (BT-78, BR-DE-11)");
		}
	}
	if (policy.xrechnung || policy.peppol) { // PEPPOL-EN16931-R010, R020
		auto ea = [&](const Party &p, const char *at, const char *what) {
			if (!p.empty() && p.electronic_address.id.empty()) {
				pr.Missing(std::string(at) + ".electronic_address",
				           std::string(what) + (policy.peppol ? "; the Peppol participant id, e.g. {'scheme': '0088', 'id': '<GLN>'}"
				                                       : "; an email address works: {'scheme': 'EM', 'id': 'invoices@example.com'}"));
			}
		};
		ea(v.seller, "seller", "the seller needs an electronic address (BT-34, PEPPOL-EN16931-R020)");
		ea(v.buyer, "buyer", "the buyer needs an electronic address (BT-49, PEPPOL-EN16931-R010)");
	}
	for (size_t i = 0; i < v.other_parties.size(); i++) {
		auto at = Idx("other_parties", i);
		party(v.other_parties[i].party, at + ".party", "party", false);
	}

	// 5. lines: ids, tree, values
	if (policy.en16931 && v.lines.empty()) {
		pr.Missing("lines", "the invoice has no lines (BG-25, BR-16); with a LEFT JOIN, build them with "
		                    "list(...) FILTER (line.pos IS NOT NULL)");
	}
	bool all_ids_empty = std::all_of(v.lines.begin(), v.lines.end(), [](const InvoiceLine &l) { return l.id.empty(); });
	// Line ids need not be unique (BR-21 asks for one, the XRechnung extension samples repeat them in other branches):
	// a parent is the nearest line before the sub-line with that id, else the first after it.
	std::map<std::string, std::vector<size_t>> ids;
	for (size_t i = 0; i < v.lines.size(); i++) {
		auto &l = v.lines[i];
		if (all_ids_empty) {
			l.id = std::to_string(i + 1);
		} else if (l.id.empty()) {
			pr.Missing(Idx("lines", i) + ".id", "a line has no id while others have one (BT-126, BR-21); give all or none");
		}
		if (!l.id.empty()) {
			ids[l.id].push_back(i);
		}
	}
	// the parent is the nearest preceding line with that id; -2 when the only ones come later (the writers and readers
	// keep the line order, so a parent after its sub-line would be read as another tree)
	auto parent_of = [&](size_t i) -> long {
		auto it = ids.find(v.lines[i].parent_line_id);
		if (it == ids.end()) {
			return -1;
		}
		long best = -1;
		for (auto k : it->second) {
			if (k < i) {
				best = static_cast<long>(k);
			}
		}
		return best < 0 ? -2 : best;
	};
	std::vector<bool> sub_line(v.lines.size(), false);
	for (size_t i = 0; i < v.lines.size(); i++) { // sub-lines: the parent exists, no cycle
		if (v.lines[i].parent_line_id.empty()) {
			continue;
		}
		sub_line[i] = true;
		std::set<size_t> seen {i};
		for (size_t at = i; !v.lines[at].parent_line_id.empty();) {
			auto parent = parent_of(at);
			if (parent == -2) {
				pr.Add("write.value", Idx("lines", at) + ".parent_line_id",
				       "parent line '" + v.lines[at].parent_line_id + "' comes after this line; order the lines so that "
				       "a parent comes before its sub-lines");
				break;
			}
			if (parent < 0) {
				pr.Add("write.value", Idx("lines", at) + ".parent_line_id",
				       "parent line '" + v.lines[at].parent_line_id + "' does not exist");
				break;
			}
			if (!seen.insert(static_cast<size_t>(parent)).second) {
				pr.Add("write.value", Idx("lines", i) + ".parent_line_id",
				       "the parent lines form a cycle through '" + v.lines[at].parent_line_id + "'");
				break;
			}
			at = static_cast<size_t>(parent);
		}
	}

	Decimal line_sum;
	for (size_t i = 0; i < v.lines.size(); i++) {
		auto &l = v.lines[i];
		auto at = Idx("lines", i);
		// a sub-line may be a group with only its amount (XRechnung extension), a KSeF line (FaWiersz) only its P_11;
		// EN 16931 lines need all of these
		const bool bare = sub_line[i] || policy.ksef;
		if (l.quantity.empty() && !bare) {
			pr.Missing(at + ".quantity", "a line needs its quantity (BT-129, BR-22)");
		}
		if (policy.en16931 && l.unit.empty() && !sub_line[i]) { // the extension samples have sub-lines without a unit
			pr.Missing(at + ".unit", "a line needs its unit (BT-130, BR-23); pieces are H87 or C62, hours HUR");
		}
		if (!policy.ksef) { // KSeF: P_8A is the unit as text ("szt.", "kpl.")
			Code(l.unit, CodeList::Unit, at + ".unit", "unit (BT-130)", pr);
			Code(l.price.base_unit, CodeList::Unit, at + ".price.base_unit", "unit of the price base quantity (BT-150)", pr);
		}
		if (!l.price.base_unit.empty() && !l.unit.empty() && l.price.base_unit != l.unit) {
			pr.Add("write.value", at + ".price.base_unit", "the price's unit differs from the line's unit (PEPPOL-EN16931-R130)");
		}
		if (policy.en16931 && l.item.name.empty()) {
			pr.Missing(at + ".item.name", "a line needs the item's name (BT-153, BR-25)");
		}
		Code(l.item.origin_country, CodeList::Country, at + ".item.origin_country", "country of origin (BT-159)", pr);
		if (!(policy.xrechnung && Diga(l.item.standard_id.scheme))) {
			Code(l.item.standard_id.scheme, CodeList::Icd, at + ".item.standard_id.scheme", "item identifier scheme (BT-157-1)", pr);
		}
		if (!l.item.standard_id.id.empty() && l.item.standard_id.scheme.empty()) {
			pr.Missing(at + ".item.standard_id.scheme", "a standard item id needs its scheme (BR-64); for a GTIN it is 0160");
		}
		for (size_t k = 0; k < l.item.classifications.size(); k++) {
			auto c = Idx(at + ".item.classifications", k);
			if (!policy.ksef) { // KSeF: PKWiU, CN, PKOB
				Code(l.item.classifications[k].scheme, CodeList::ItemClassification, c + ".scheme",
				     "classification scheme (BT-158-1)", pr);
			}
			if (l.item.classifications[k].scheme.empty()) {
				pr.Missing(c + ".scheme", "a classification needs its scheme (BR-65)");
			}
		}
		Code(l.invoiced_object.scheme, CodeList::ReferenceScheme, at + ".invoiced_object.scheme", "object scheme (BT-128-1)", pr);
		for (size_t k = 0; !policy.ksef && k < l.notes.size(); k++) {
			Code(l.notes[k].subject_code, CodeList::NoteSubject, Idx(at + ".notes", k) + ".subject_code", "note subject", pr);
		}
		if (!l.period_start.empty() && !l.period_end.empty() && l.period_end < l.period_start) {
			pr.Add("write.value", at + ".period_end", "the line's period ends before it starts (BR-30)");
		}
		// price: net = gross - discount (PEPPOL-EN16931-R046)
		if (!l.price.gross.empty() && !l.price.discount.empty()) {
			auto net = Dec(l.price.gross) - Dec(l.price.discount);
			if (l.price.net.empty()) {
				l.price.net = net.ToString();
			} else if (Dec(l.price.net) != net) {
				pr.Add("write.total", at + ".price.net", "the net price is " + l.price.net + ", gross minus discount is " +
				                                             net.ToString() + " (PEPPOL-EN16931-R046)");
			}
		}
		if (l.price.net.empty() && !bare) {
			pr.Missing(at + ".price.net", "a line needs its net price (BT-146, BR-26): write {'net': price}");
		} else if (Dec(l.price.net).IsNegative()) {
			pr.Add("write.value", at + ".price.net", "a price cannot be negative (BR-27); make the quantity negative instead");
		}
		if (!l.price.base_quantity.empty() && !(ZERO < Dec(l.price.base_quantity))) {
			pr.Add("write.value", at + ".price.base_quantity", "the price base quantity must be above zero (PEPPOL-EN16931-R121)");
		}
		for (size_t k = 0; k < l.item.attributes.size(); k++) { // BR-54
			auto &a = l.item.attributes[k];
			auto where = Idx(at + ".item.attributes", k);
			if (a.name.empty()) {
				pr.Missing(where + ".name", "an item attribute needs its name (BT-160, BR-54); give it or leave the attribute out");
			}
			if (a.value.empty()) {
				pr.Missing(where + ".value", "item attribute '" + a.name + "' needs its value (BT-161, BR-54); give it or leave "
				                             "the attribute out");
			}
		}
		// VAT of the line
		if (policy.en16931 && l.vat.category.empty()) {
			pr.Missing(at + ".vat.category", "a line needs its VAT category (BT-151, BR-CO-04): S standard rate, Z zero, E exempt, "
			                                 "AE reverse charge, K intra-community, G export, O outside the scope");
		}
		Code(l.vat.category, CodeList::VatCategory, at + ".vat.category", "VAT category (BT-151)", pr);
		if (l.vat.category == "O" && !l.vat.rate.empty() && Dec(l.vat.rate).IsZero()) {
			l.vat.rate.clear(); // a reader gives 0 where the document has none
		}
		if (l.vat.category == "O" && !l.vat.rate.empty()) {
			pr.Add("write.value", at + ".vat.rate", "a line outside the scope of VAT (O) has no rate (BR-O-05); leave it NULL");
		} else if (l.vat.rate.empty() && Fixed0(l.vat.category)) {
			l.vat.rate = "0";
		} else if (l.vat.rate.empty() && !l.vat.category.empty() && l.vat.category != "O") {
			pr.Missing(at + ".vat.rate", "a line needs its VAT rate (BT-152), e.g. 19");
		}
		if (Fixed0(l.vat.category) && l.vat.category != "O" && !l.vat.rate.empty() && !Dec(l.vat.rate).IsZero()) {
			pr.Add("write.value", at + ".vat.rate", "VAT category " + l.vat.category + " has rate 0, not " + l.vat.rate);
		}
		if (l.vat.category == "O" && l.vat.rate == "0") {
			l.vat.rate.clear();
		}
		// line allowances and charges, then the net amount (PEPPOL-EN16931-R120, R044: no charge on the price)
		Decimal adjust;
		for (size_t k = 0; k < l.allowances_charges.size(); k++) {
			auto &a = l.allowances_charges[k];
			auto where = Idx(at + ".allowances_charges", k);
			AllowanceAmount(a, where, pr, policy);
			adjust = adjust + (a.is_charge ? Dec(a.amount) : -Dec(a.amount));
			// a line allowance has no VAT of its own in EN 16931: one that is given must be the line's
			if (Code(a.vat_category, CodeList::VatCategory, where + ".vat_category", "VAT category", pr) &&
			    !a.vat_category.empty() && a.vat_category != l.vat.category) {
				pr.Add("write.value", where + ".vat_category", "a line allowance or charge has the VAT category of its line (" +
				                                               l.vat.category + "), not " + a.vat_category + "; leave it NULL");
			}
			if (!a.vat_rate.empty() && !l.vat.rate.empty() && Dec(a.vat_rate) != Dec(l.vat.rate)) {
				pr.Add("write.value", where + ".vat_rate", "a line allowance or charge has the VAT rate of its line (" +
				                                           l.vat.rate + "), not " + a.vat_rate + "; leave it NULL");
			}
		}
		if (!l.quantity.empty() && !l.price.net.empty()) {
			Decimal base = l.price.base_quantity.empty() ? Decimal(1) : Dec(l.price.base_quantity);
			if (!base.IsZero()) {
				auto computed = Dec(l.quantity) * Decimal::Divide(Dec(l.price.net), base, 10) + adjust;
				// PEPPOL-EN16931-R120; EN 16931 has no such rule (gross price samples differ), so elsewhere a warning
				Settle(l.net_amount, computed, at + ".net_amount", "the line's net amount (BT-131)",
				       "quantity × net price / base quantity ± allowances and charges (PEPPOL-EN16931-R120)", pr,
				       Dec("0.02"), policy.peppol ? Severity::Error : Severity::Warning);
			}
		}
		if (l.net_amount.empty() && bare && (l.quantity.empty() || l.price.net.empty())) {
			pr.Missing(at + ".net_amount", std::string(sub_line[i] ? "a sub-line" : "a line") +
			                                   " without quantity and price needs its net amount (BT-131)");
		}
		if (l.parent_line_id.empty() && !l.net_amount.empty()) {
			line_sum = line_sum + Dec(l.net_amount);
		}
	}

	// 6. document allowances and charges
	Decimal allowances, charges;
	for (size_t i = 0; i < v.allowances_charges.size(); i++) {
		auto &a = v.allowances_charges[i];
		auto at = Idx("allowances_charges", i);
		AllowanceAmount(a, at, pr, policy);
		(a.is_charge ? charges : allowances) = (a.is_charge ? charges : allowances) + Dec(a.amount);
		if (policy.en16931 && a.vat_category.empty()) {
			pr.Missing(at + ".vat_category", "a document allowance or charge needs its VAT category (BT-95, BT-102, BR-32, BR-37)");
		}
		Code(a.vat_category, CodeList::VatCategory, at + ".vat_category", "VAT category", pr);
		if (a.vat_category == "O" && !a.vat_rate.empty() && Dec(a.vat_rate).IsZero()) {
			a.vat_rate.clear();
		}
		if (a.vat_rate.empty() && Fixed0(a.vat_category) && a.vat_category != "O") {
			a.vat_rate = "0";
		} else if (a.vat_rate.empty() && !a.vat_category.empty() && a.vat_category != "O") {
			pr.Missing(at + ".vat_rate", "a document allowance or charge in VAT category " + a.vat_category +
			                                 " needs its VAT rate (BT-96, BT-103), e.g. 19");
		}
	}

	// 7. VAT breakdown per category and rate: computed from lines and document allowances, given rows matched
	struct Group {
		std::string category, rate;
		Decimal taxable;
		bool used = false;
	};
	std::map<std::string, Group> groups;
	auto add = [&](const std::string &category, const std::string &rate, const Decimal &amount) {
		// EN 16931 requires the category (checked above); EDI groups a rate without one under its rate (decision 16)
		if (category.empty() && (policy.en16931 || rate.empty())) {
			return;
		}
		auto &g = groups[RateKey(category, rate)];
		g.category = category;
		g.rate = rate.empty() ? rate : Dec(rate).ToString();
		g.taxable = g.taxable + amount;
	};
	for (auto &l : v.lines) {
		if (l.parent_line_id.empty() && !l.net_amount.empty()) {
			add(l.vat.category, l.vat.rate, Dec(l.net_amount));
		}
	}
	for (auto &a : v.allowances_charges) {
		if (!a.amount.empty()) {
			add(a.vat_category, a.vat_rate, a.is_charge ? Dec(a.amount) : -Dec(a.amount));
		}
	}
	// KSeF: an advance invoice (ZAL) may have no lines; its buckets are the given breakdown, as written
	const bool given_breakdown = policy.ksef && v.lines.empty() && v.allowances_charges.empty();
	if (!pr.HasErrors() && !given_breakdown) {
		for (size_t i = 0; i < v.vat_breakdown.size(); i++) {
			auto &b = v.vat_breakdown[i];
			auto at = Idx("vat_breakdown", i);
			if (b.category == "O" && !b.rate.empty() && Dec(b.rate).IsZero()) {
				b.rate.clear(); // a reader gives 0 where the document has none
			}
			if (b.rate.empty() && Fixed0(b.category) && b.category != "O") {
				b.rate = "0";
			}
			auto it = groups.find(RateKey(b.category, b.rate));
			if (it == groups.end() || it->second.used) {
				pr.Add("write.total", at, "no line or document allowance has VAT category " + b.category +
				                              (b.rate.empty() ? "" : " at " + b.rate + " %") +
				                              "; a breakdown row needs them, or leave vat_breakdown NULL and it is computed");
				continue;
			}
			it->second.used = true;
		}
		for (auto &g : groups) { // rows nobody gave
			if (!g.second.used) {
				VatBreakdown b;
				b.category = g.second.category;
				b.rate = g.second.rate;
				v.vat_breakdown.push_back(b);
			}
		}
	}
	Decimal tax_sum;
	for (size_t i = 0; i < v.vat_breakdown.size(); i++) {
		auto &b = v.vat_breakdown[i];
		auto at = Idx("vat_breakdown", i);
		auto it = groups.find(RateKey(b.category, b.rate));
		if (it == groups.end()) {
			if (given_breakdown) { // a KSeF advance invoice: its buckets as written
				tax_sum = tax_sum + Dec(b.tax);
			}
			continue;
		}
		Settle(b.taxable, it->second.taxable, at + ".taxable", "the taxable amount of VAT " + b.category,
		       "the lines and document allowances and charges of that category", pr);
		if (Fixed0(b.category)) {
			Settle(b.tax, ZERO, at + ".tax", "the VAT of category " + b.category, "the category (always 0)", pr);
		} else {
			Settle(b.tax, Div(Dec(b.taxable) * Dec(b.rate), HUNDRED), at + ".tax", "the VAT at " + b.rate + " %",
			       "taxable × rate / 100", pr, Decimal(1) - Dec("0.01")); // BR-CO-17: less than one unit
		}
		if (b.category == "O") {
			b.rate = "0"; // the breakdown states it (BR-DE-14 needs a rate); the lines have none (BR-O-05)
		}
		if (policy.en16931 && b.exemption_code.empty()) { // EDI has no exemption code: none is made up
			b.exemption_code = DefaultVatex(b.category);
		}
		Code(b.exemption_code, CodeList::Vatex, at + ".exemption_code", "exemption reason code (BT-121)", pr);
		if (policy.en16931 && b.category == "E" && b.exemption_reason.empty() && b.exemption_code.empty()) {
			pr.Missing(at + ".exemption_reason",
			           "exempt VAT (E) needs the reason (BT-120, BR-E-10): give a vat_breakdown row "
			           "{'category': 'E', 'rate': 0, 'exemption_reason': '...'}; its amounts are computed");
		}
		if (!Fixed0(b.category) && (!b.exemption_reason.empty() || !b.exemption_code.empty())) {
			pr.Add("write.value", at + ".exemption_reason", "VAT category " + b.category + " has no exemption reason (BR-S-10)");
		}
		tax_sum = tax_sum + Dec(b.tax);
	}

	// 8. totals (BR-CO-10 to BR-CO-16)
	auto &t = v.totals;
	if (!v.lines.empty()) {
		Settle(t.line_net, line_sum, "totals.line_net", "the sum of the lines (BT-106)", "adding the top-level lines", pr);
	}
	// a computed 0 without allowances (charges) is left out; a given one is kept, as the document had it
	const bool allowances_given = !t.allowances.empty(), charges_given = !t.charges.empty();
	if (!v.allowances_charges.empty() || !t.allowances.empty()) {
		Settle(t.allowances, allowances, "totals.allowances", "the sum of allowances (BT-107)", "adding the allowances", pr);
	}
	if (!v.allowances_charges.empty() || !t.charges.empty()) {
		Settle(t.charges, charges, "totals.charges", "the sum of charges (BT-108)", "adding the charges", pr);
	}
	if (!allowances_given && t.allowances == "0.00" && allowances.IsZero() && std::none_of(v.allowances_charges.begin(), v.allowances_charges.end(),
	                                                                   [](const AllowanceCharge &a) { return !a.is_charge; })) {
		t.allowances.clear();
	}
	if (!charges_given && t.charges == "0.00" && std::none_of(v.allowances_charges.begin(), v.allowances_charges.end(),
	                                        [](const AllowanceCharge &a) { return a.is_charge; })) {
		t.charges.clear();
	}
	Decimal given_taxable;
	for (auto &b : v.vat_breakdown) {
		given_taxable = given_taxable + Dec(b.taxable);
	}
	if (given_breakdown) {
		Settle(t.tax_exclusive, given_taxable, "totals.tax_exclusive", "the total without VAT (BT-109)",
		       "adding the VAT breakdown (an advance invoice without lines)", pr);
	} else {
		Settle(t.tax_exclusive, Dec(t.line_net) - allowances + charges, "totals.tax_exclusive",
		       "the total without VAT (BT-109)", "lines − allowances + charges", pr);
	}
	Settle(t.tax, tax_sum, "totals.tax", "the VAT total (BT-110)", "adding the VAT breakdown", pr);
	Settle(t.tax_inclusive, Dec(t.tax_exclusive) + Dec(t.tax), "totals.tax_inclusive", "the total with VAT (BT-112)",
	       "total without VAT + VAT", pr);
	// KSeF: Rozliczenie's other charges and deductions change the amount due (FA(3) DoZaplaty = P_15 + Obciazenia -
	// Odliczenia); the prepaid amount is one of the Odliczenia
	Decimal settlement;
	if (policy.ksef) {
		for (auto &c : v.ksef.settlement.charges) {
			settlement = settlement + Dec(c.amount);
		}
		for (auto &d : v.ksef.settlement.deductions) {
			settlement = settlement - Dec(d.amount);
		}
	}
	Settle(t.payable, Dec(t.tax_inclusive) - Dec(t.prepaid) + Dec(t.rounding) + settlement, "totals.payable",
	       "the amount due (BT-115)",
	       policy.ksef ? "total with VAT − prepaid + rounding + ksef.settlement charges − deductions"
	                   : "total with VAT − prepaid + rounding",
	       pr);
	if (!v.tax_currency.empty() && t.tax_in_tax_currency.empty()) {
		pr.Missing("totals.tax_in_tax_currency", "with a tax currency the VAT total in that currency is needed (BT-111, BR-53); "
		                                         "it cannot be computed, there is no exchange rate");
	}
	if (!t.tax_in_tax_currency.empty() && v.tax_currency.empty()) {
		pr.Missing("tax_currency", "totals.tax_in_tax_currency needs tax_currency (BT-6)");
	}
	if (!t.tax_in_tax_currency.empty() && !t.tax.empty() && Dec(t.tax_in_tax_currency).IsNegative() != Dec(t.tax).IsNegative() &&
	    !Dec(t.tax).IsZero()) {
		pr.Add("write.value", "totals.tax_in_tax_currency", "the VAT total in the tax currency has another sign than the VAT total (PEPPOL-EN16931-R055)");
	}

	// 9. document type and the sign of the amount due
	bool negative = !t.payable.empty() && Dec(t.payable).IsNegative();
	if (v.type_code.empty()) {
		if (negative) {
			pr.Missing("type_code", "the amount due is " + t.payable + " and the type code is NULL: for a credit note set "
			                        "type_code 381 and write the amounts positive; for a negative invoice set type_code 380");
		} else {
			v.type_code = "380";
		}
	}
	Code(v.type_code, CodeList::DocumentType, "type_code", "document type (BT-3)", pr);
	if (policy.xrechnung) {
		static const std::set<std::string> allowed {"326", "380", "384", "389", "381", "875", "876", "877"};
		if (!v.type_code.empty() && !allowed.count(v.type_code)) {
			pr.Add("write.code", "type_code", "XRechnung allows the document types 326, 380, 381, 384, 389, 875, 876, 877 (BR-DE-17)");
		}
	}
	if (policy.peppol) {
		static const std::set<std::string> allowed {"71",  "80",  "81",  "82",  "83",  "84",  "102", "218", "219", "331", "380", "381",
		                                            "382", "383", "386", "388", "393", "395", "396", "532", "553", "575", "623", "780",
		                                            "817", "870", "875", "876", "877"};
		if (!v.type_code.empty() && !allowed.count(v.type_code)) {
			pr.Add("write.code", "type_code", "'" + v.type_code + "' is not a Peppol BIS Billing 3.0 document type (PEPPOL-EN16931-P0100, P0101)");
		}
	}
	if (negative && IsCreditNoteType(v.type_code)) {
		pr.Add("write.value", "totals.payable", "a credit note with a negative amount due reverses the credit; credit note "
		                                        "amounts are positive", Severity::Warning);
	}
	if (v.type_code == "384" && v.preceding_invoices.empty() && policy.xrechnung) {
		pr.Add("write.missing", "preceding_invoices", "a corrected invoice (384) should name the invoice it corrects (BR-DE-26)",
		       Severity::Warning);
	}

	// 10. VAT numbers the categories need (BR-S-02, BR-AE-02/03, BR-K-02, BR-G-02, BR-Z-02, BR-E-02)
	std::set<std::string> categories;
	for (auto &b : v.vat_breakdown) {
		categories.insert(b.category);
	}
	bool seller_vat = !v.seller.vat_id.empty() || !v.tax_representative.vat_id.empty();
	for (auto &c : policy.en16931 ? categories : std::set<std::string>()) {
		if ((c == "S" || c == "Z" || c == "E" || c == "AE" || c == "K" || c == "G" || c == "L" || c == "M") && !seller_vat &&
		    v.seller.tax_number.empty()) {
			pr.Missing("seller.vat_id", "VAT category " + c + " needs the seller's VAT number or tax number (BT-31, BT-32; BR-" + c +
			                                "-02, BR-DE-16)");
		}
		if ((c == "AE" || c == "K") && v.buyer.vat_id.empty() && !(c == "AE" && !v.buyer.legal_id.id.empty())) {
			pr.Missing("buyer.vat_id", "VAT category " + c + " needs the buyer's VAT number (BT-48, BR-" + c + "-02)");
		}
		if (c == "K" && v.delivery.party.address.country.empty()) {
			pr.Missing("delivery.party.address.country", "an intra-community supply (K) needs the country it was delivered to (BT-80, BR-IC-12)");
		}
	}

	// 11. payment (BR-49, BR-50, BR-61, BR-CO-25, BR-DE-1, BR-DE-23 to -25, BR-DE-30, -31, PEPPOL-EN16931-R061)
	auto &p = v.payment;
	Code(p.means_code, CodeList::PaymentMeans, "payment.means_code", "payment means code (BT-81)", pr);
	bool has_payment = !p.means_code.empty() || !p.accounts.empty() || !p.card_number.empty() || !p.mandate_reference.empty() ||
	                   !p.reference.empty();
	if (policy.en16931 && has_payment && p.means_code.empty()) {
		pr.Missing("payment.means_code", "payment data needs its means code (BT-81, BR-49); 58 SEPA credit transfer, "
		                                 "59 SEPA direct debit, 30 credit transfer, 48 card");
	}
	if (policy.xrechnung && p.means_code.empty()) {
		pr.Missing("payment.means_code", "XRechnung needs payment instructions (BG-16, BR-DE-1); for a bank transfer: "
		                                 "{'means_code': '58', 'accounts': [{'iban': 'DE…'}]}");
	}
	const std::string &m = p.means_code;
	bool transfer = m == "30" || m == "58", card = m == "48" || m == "54" || m == "55", debit = m == "59";
	if (policy.en16931 && transfer && p.accounts.empty()) {
		pr.Missing("payment.accounts", "a credit transfer (" + m + ") needs the account to pay to (BT-84, BR-61, BR-DE-23)");
	}
	for (size_t i = 0; i < p.accounts.size(); i++) {
		if (p.accounts[i].iban.empty() && p.accounts[i].account_number.empty()) {
			pr.Missing(Idx("payment.accounts", i) + ".iban", "an account needs its IBAN or account number (BT-84, BR-50)");
		}
	}
	if (policy.xrechnung && (transfer || card || debit)) {
		bool accounts = !p.accounts.empty(), has_card = !p.card_number.empty(), mandate = !p.mandate_reference.empty() ||
		                                                                                   !p.debtor_account.empty();
		if ((transfer && (has_card || mandate)) || (card && (accounts || mandate)) || (debit && (accounts || has_card))) {
			pr.Add("write.value", "payment", "with means code " + m + " XRechnung allows only the matching payment data: "
			                                 "accounts for 30/58, a card for 48/54/55, a mandate for 59 (BR-DE-23 to BR-DE-25)");
		}
		if (card && !has_card) {
			pr.Missing("payment.card.masked_number", "a card payment needs the card's last digits (BT-87, BR-DE-24)");
		}
	}
	if (debit) {
		if (p.mandate_reference.empty() && (policy.xrechnung || policy.peppol)) {
			pr.Missing("payment.mandate.reference", "a direct debit needs the mandate reference (BT-89, PEPPOL-EN16931-R061)");
		}
		if (policy.xrechnung && p.creditor_id.empty()) {
			pr.Missing("payment.mandate.creditor_id", "a direct debit needs the creditor identifier (BT-90, BR-DE-30)");
		}
		if (policy.xrechnung && p.debtor_account.empty()) {
			pr.Missing("payment.mandate.debtor_account", "a direct debit needs the debited account (BT-91, BR-DE-31)");
		}
	}
	if (!p.card_number.empty()) {
		std::string digits;
		for (char c : p.card_number) {
			if (c >= '0' && c <= '9') {
				digits += c;
			}
		}
		if (digits.size() > 10) {
			pr.Add("write.value", "payment.card.masked_number",
			       "this is not a masked card number: an invoice may carry at most the first six and last four digits (BT-87); "
			       "write e.g. right(number, 4)");
		}
	}
	if (policy.en16931 && !t.payable.empty() && ZERO < Dec(t.payable) && v.due_date.empty() && p.terms.empty()) {
		// EN 16931 BR-CO-25, which the pinned Schematron does not test: a warning, a recipient may still ask for it
		pr.Add("write.missing", "due_date", "with an amount due, the invoice should have a due date or payment terms (BT-9, "
		                                    "BT-20, BR-CO-25)",
		       Severity::Warning);
	}

	// XRechnung payment terms: a line starting with '#' is Skonto, in its fixed form, and the terms end with a line
	// break after it (BR-DE-18). A reader trims that line break, so it is put back.
	if ((policy.xrechnung || peppol_de) && !p.terms.empty()) { // BR-DE-18, and DE-R-018 in Peppol
		bool skonto = false;
		size_t start = 0;
		while (start <= p.terms.size()) {
			auto end = p.terms.find('\n', start);
			auto line = p.terms.substr(start, end == std::string::npos ? std::string::npos : end - start);
			auto first = line.find_first_not_of(" \t\r");
			if (first != std::string::npos && line[first] == '#') {
				skonto = true;
				if (!SkontoLine(line.substr(first))) {
					pr.Add("write.value", "payment.terms",
					       "XRechnung reads a terms line that starts with '#' as Skonto, written as #SKONTO#TAGE=14#PROZENT=2.00# "
					       "(optionally #BASISBETRAG=100.00# before the end); this one is not (BR-DE-18, DE-R-018)");
				}
			}
			if (end == std::string::npos) {
				break;
			}
			start = end + 1;
		}
		if (skonto && p.terms.back() != '\n') {
			p.terms += '\n';
		}
	}

	// 12. attachments (BR-52, BR-DE-22, BR-CL-24)
	std::set<std::string> filenames;
	for (size_t i = 0; i < v.attachments.size(); i++) {
		auto &a = v.attachments[i];
		auto at = Idx("attachments", i);
		if (a.id.empty()) {
			pr.Missing(at + ".id", "an attachment needs its reference (BT-122, BR-52)");
		}
		if (a.content.empty() && (!a.mime.empty() || !a.filename.empty())) { // an empty BT-125
			pr.Add("write.missing", at + ".content",
			       "the attachment has a type or file name but no content (BT-125); Peppol rejects empty elements "
			       "(PEPPOL-EN16931-R008)",
			       policy.peppol ? Severity::Error : Severity::Warning);
		}
		if (policy.xrechnung && !a.uri.empty() && !AbsoluteUrl(a.uri)) {
			pr.Add("write.value", at + ".uri", "XRechnung needs an absolute URL with its scheme, e.g. https://… (BT-124, BR-TMP-2)");
		}
		if (!a.content.empty()) {
			Code(a.mime, CodeList::Mime, at + ".mime", "attachment type (BT-125-1)", pr);
			if (a.mime.empty()) {
				pr.Missing(at + ".mime", "attached content needs its MIME type, e.g. application/pdf (BT-125-1)");
			}
			if (a.filename.empty()) {
				pr.Missing(at + ".filename", "attached content needs a file name (BT-125-2)");
			} else if (!filenames.insert(a.filename).second && policy.xrechnung) {
				pr.Add("write.value", at + ".filename", "two attachments are named '" + a.filename + "' (BR-DE-22)");
			}
		}
	}
	return out;
}

bool WriteOutcome::ok() const {
	return !payload.empty() && std::none_of(problems.begin(), problems.end(), [](const Diagnostic &d) { return d.severity == Severity::Error; });
}

void VisitInvoiceStrings(Invoice &inv, const std::function<void(const std::string &, std::string &)> &visit) {
	VisitStrings(inv, visit);
}

WriteOutcome WriteInvoice(Invoice inv, const WriteRequest &request) {
	WriteOutcome r;
	// envelope is provenance, like profile (ADR 0011 decision 9): not checked, written or reported; the outcome keeps it
	Envelope provenance = std::move(inv.envelope);
	inv.envelope = Envelope();
	r.problems = CompleteInvoice(inv, request);
	Problems pr(r.problems);
	if (pr.HasErrors()) {
		return r;
	}
	bool extension = UsesExtension(inv, request);
	auto written = request.syntax == WriteSyntax::Ubl ? WriteUbl(inv, extension) : WriteCii(inv, extension);
	for (auto &path : written.dropped) {
		pr.Add("write.not_carried", path,
		       std::string(path) + " has a value that " + RequestName(request) +
		           (extension ? "" : " without its extension") + " cannot hold" +
		           (request.allow_lossy ? "; it was left out (allow_lossy)" : "; leave it NULL, or pass allow_lossy := true to leave it out"),
		       request.allow_lossy ? Severity::Warning : Severity::Error);
	}
	if (pr.HasErrors()) {
		return r;
	}
	ParseContext ctx;
	auto doc = ParseXml(ByteView(reinterpret_cast<const uint8_t *>(written.payload.data()), written.payload.size()), ctx);
	auto detection = DetectXml(doc);
	auto schema_id = SchemaFor(detection, doc);
	if (auto *schema = xsd::FindSchema(schema_id)) {
		for (auto &v : xsd::Validate(doc, *schema, ctx)) {
			pr.Add("write.schema", v.location, "the written document breaks the " + schema_id + " schema: " + v.message +
			                                       " [" + v.rule + "]; this is a bug in erpl_edi, please report it");
		}
	} else {
		pr.Add("write.schema", "", "no schema to check the written document against (" + schema_id + ")");
	}
	if (!pr.HasErrors()) {
		r.payload = std::move(written.payload);
		r.dropped = std::move(written.dropped);
		r.invoice = std::move(inv);
		r.invoice.envelope = std::move(provenance);
	}
	return r;
}

WriteOutcome WriteEdiInvoice(Invoice inv, const WriteRequest &request, const EdiWriteEnvelope &envelope) {
	WriteOutcome r;
	// the invoice's envelope is provenance, like profile (ADR 0011 decision 9): the interchange is addressed by
	// `envelope` (the COPY options); the read one is not checked, written or reported, and the outcome keeps it
	Envelope provenance = std::move(inv.envelope);
	inv.envelope = Envelope();
	Problems pr(r.problems);
	const auto target = request.format == WriteFormat::X12 ? EdiTarget::X12 : EdiTarget::Edifact;
	if (!IsEdi(request.format)) {
		pr.Add("write.usage", "", std::string("WriteEdiInvoice writes edifact or x12, not ") + RequestName(request));
		return r;
	}
	for (auto &problem : CheckEnvelope(target, envelope)) { // the COPY layer checked them: here only a guard
		pr.Add("write.usage", "envelope", problem);
	}
	if (pr.HasErrors()) {
		return r;
	}
	auto completed = CompleteInvoice(inv, request);
	r.problems.insert(r.problems.end(), completed.begin(), completed.end());
	if (pr.HasErrors()) {
		return r;
	}
	auto written = target == EdiTarget::X12 ? WriteX12(inv, envelope, request.allow_lossy)
	                                        : WriteEdifact(inv, envelope, request.allow_lossy);
	r.problems.insert(r.problems.end(), written.problems.begin(), written.problems.end());
	if (pr.HasErrors()) {
		return r;
	}
	for (auto &d : SelfCheckEdi(target, inv, written)) {
		r.problems.push_back(d);
	}
	if (!pr.HasErrors()) {
		r.payload = std::move(written.payload);
		r.dropped = std::move(written.dropped);
		r.invoice = std::move(inv);
		r.invoice.envelope = std::move(provenance);
	}
	return r;
}

} // namespace edi
