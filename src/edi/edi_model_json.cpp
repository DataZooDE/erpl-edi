#include "edi_document.hpp"
#include "edi_raw.hpp"

namespace edi {

namespace {

class Obj {
public:
	explicit Obj(std::string &out) : out_(out) { out_ += '{'; }
	~Obj() { out_ += '}'; }

	void str(const char *key, const std::string &v) {
		if (v.empty()) {
			return;
		}
		Key(key);
		AppendJsonString(out_, v);
	}
	void boolean(const char *key, bool v) {
		Key(key);
		out_ += v ? "true" : "false";
	}
	template <class F>
	void obj(const char *key, F &&fill) {
		// Written into a buffer first so an all-empty object is omitted.
		std::string buf;
		{
			Obj o(buf);
			fill(o);
		}
		if (buf.size() > 2) {
			Key(key);
			out_ += buf;
		}
	}
	template <class T, class F>
	void list(const char *key, const std::vector<T> &items, F &&fill) {
		if (items.empty()) {
			return;
		}
		Key(key);
		out_ += '[';
		for (size_t i = 0; i < items.size(); i++) {
			if (i) {
				out_ += ',';
			}
			Obj o(out_);
			fill(o, items[i]);
		}
		out_ += ']';
	}
	void strings(const char *key, const std::vector<std::string> &items) {
		if (items.empty()) {
			return;
		}
		Key(key);
		out_ += '[';
		for (size_t i = 0; i < items.size(); i++) {
			if (i) {
				out_ += ',';
			}
			AppendJsonString(out_, items[i]);
		}
		out_ += ']';
	}
	void blob(const char *key, const std::string &bytes) {
		if (bytes.empty()) {
			return;
		}
		static const char *hex = "0123456789ABCDEF";
		std::string esc;
		esc.reserve(bytes.size());
		for (unsigned char c : bytes) {
			if (c >= 0x20 && c < 0x7F && c != '\\' && c != '\'') {
				esc += static_cast<char>(c);
			} else {
				esc += "\\x";
				esc += hex[c >> 4];
				esc += hex[c & 0xF];
			}
		}
		Key(key);
		AppendJsonString(out_, esc);
	}

private:
	void Key(const char *key) {
		if (!first_) {
			out_ += ',';
		}
		first_ = false;
		AppendJsonString(out_, key);
		out_ += ':';
	}
	std::string &out_;
	bool first_ = true;
};

void SchemeObj(Obj &o, const char *key, const SchemeId &s) {
	o.obj(key, [&](Obj &x) {
		x.str("scheme", s.scheme);
		x.str("id", s.id);
	});
}

void PartyObj(Obj &o, const char *key, const Party &p) {
	o.obj(key, [&](Obj &x) {
		x.str("name", p.name);
		x.str("trading_name", p.trading_name);
		x.list("ids", p.ids, [](Obj &y, const SchemeId &s) {
			y.str("scheme", s.scheme);
			y.str("id", s.id);
		});
		SchemeObj(x, "legal_id", p.legal_id);
		x.str("vat_id", p.vat_id);
		x.str("tax_number", p.tax_number);
		SchemeObj(x, "electronic_address", p.electronic_address);
		x.obj("address", [&](Obj &a) {
			a.strings("lines", p.address.lines);
			a.str("city", p.address.city);
			a.str("postcode", p.address.postcode);
			a.str("subdivision", p.address.subdivision);
			a.str("country", p.address.country);
		});
		x.obj("contact", [&](Obj &c) {
			c.str("name", p.contact.name);
			c.str("phone", p.contact.phone);
			c.str("email", p.contact.email);
		});
	});
}

void AllowanceCharges(Obj &o, const std::vector<AllowanceCharge> &acs) {
	o.list("allowances_charges", acs, [](Obj &x, const AllowanceCharge &a) {
		x.boolean("is_charge", a.is_charge);
		x.str("amount", a.amount);
		x.str("base_amount", a.base_amount);
		x.str("percent", a.percent);
		x.str("reason", a.reason);
		x.str("reason_code", a.reason_code);
		x.str("vat_category", a.vat_category);
		x.str("vat_rate", a.vat_rate);
	});
}

} // namespace

std::string InvoiceToJson(const Invoice &inv) {
	std::string out;
	{
		Obj o(out);
		o.obj("meta", [&](Obj &m) {
			m.str("sender", inv.meta.sender);
			m.str("receiver", inv.meta.receiver);
			m.str("control_ref", inv.meta.control_ref);
			m.str("prepared_at", inv.meta.prepared_at);
			if (inv.meta.test) {
				m.boolean("test", true);
			}
		});
		o.str("type_code", inv.type_code);
		o.str("number", inv.number);
		o.str("issue_date", inv.issue_date);
		o.str("due_date", inv.due_date);
		o.str("currency", inv.currency);
		o.str("tax_currency", inv.tax_currency);
		o.str("buyer_reference", inv.buyer_reference);
		o.str("order_reference", inv.order_reference);
		o.str("contract_reference", inv.contract_reference);
		o.str("project_reference", inv.project_reference);
		o.list("preceding_invoices", inv.preceding_invoices, [](Obj &x, const PrecedingInvoice &p) {
			x.str("number", p.number);
			x.str("issue_date", p.issue_date);
		});
		o.list("notes", inv.notes, [](Obj &x, const Note &n) {
			x.str("subject", n.subject);
			x.str("text", n.text);
		});
		PartyObj(o, "seller", inv.seller);
		PartyObj(o, "buyer", inv.buyer);
		PartyObj(o, "payee", inv.payee);
		PartyObj(o, "tax_representative", inv.tax_representative);
		o.obj("delivery", [&](Obj &d) {
			PartyObj(d, "party", inv.delivery.party);
			d.str("date", inv.delivery.date);
			d.str("period_start", inv.delivery.period_start);
			d.str("period_end", inv.delivery.period_end);
		});
		o.obj("payment", [&](Obj &p) {
			p.str("means_code", inv.payment.means_code);
			p.str("remittance", inv.payment.remittance);
			p.list("accounts", inv.payment.accounts, [](Obj &x, const PaymentAccount &a) {
				x.str("iban", a.iban);
				x.str("bic", a.bic);
				x.str("name", a.name);
			});
			p.obj("card", [&](Obj &c) {
				c.str("pan_last4", inv.payment.card_pan_last4);
				c.str("holder", inv.payment.card_holder);
			});
			p.obj("mandate", [&](Obj &m) {
				m.str("reference", inv.payment.mandate_reference);
				m.str("creditor_id", inv.payment.creditor_id);
				m.str("debtor_iban", inv.payment.debtor_iban);
			});
			p.str("terms", inv.payment.terms);
		});
		AllowanceCharges(o, inv.allowances_charges);
		o.list("vat_breakdown", inv.vat_breakdown, [](Obj &x, const VatBreakdown &v) {
			x.str("category", v.category);
			x.str("rate", v.rate);
			x.str("taxable", v.taxable);
			x.str("tax", v.tax);
			x.str("exemption_reason", v.exemption_reason);
			x.str("exemption_code", v.exemption_code);
		});
		o.obj("totals", [&](Obj &t) {
			t.str("line_net", inv.totals.line_net);
			t.str("allowances", inv.totals.allowances);
			t.str("charges", inv.totals.charges);
			t.str("tax_exclusive", inv.totals.tax_exclusive);
			t.str("tax", inv.totals.tax);
			t.str("tax_in_tax_currency", inv.totals.tax_in_tax_currency);
			t.str("tax_inclusive", inv.totals.tax_inclusive);
			t.str("prepaid", inv.totals.prepaid);
			t.str("rounding", inv.totals.rounding);
			t.str("payable", inv.totals.payable);
		});
		o.list("lines", inv.lines, [](Obj &x, const InvoiceLine &l) {
			x.str("id", l.id);
			x.str("parent_line_id", l.parent_line_id);
			x.str("note", l.note);
			x.str("quantity", l.quantity);
			x.str("unit", l.unit);
			x.str("net_amount", l.net_amount);
			x.str("order_line_reference", l.order_line_reference);
			x.str("period_start", l.period_start);
			x.str("period_end", l.period_end);
			x.obj("price", [&](Obj &p) {
				p.str("net", l.price.net);
				p.str("gross", l.price.gross);
				p.str("base_quantity", l.price.base_quantity);
				p.str("base_unit", l.price.base_unit);
			});
			x.obj("vat", [&](Obj &v) {
				v.str("category", l.vat.category);
				v.str("rate", l.vat.rate);
			});
			x.obj("item", [&](Obj &i) {
				i.str("name", l.item.name);
				i.str("description", l.item.description);
				i.str("seller_id", l.item.seller_id);
				i.str("buyer_id", l.item.buyer_id);
				SchemeObj(i, "standard_id", l.item.standard_id);
				i.str("origin_country", l.item.origin_country);
				i.list("classifications", l.item.classifications, [](Obj &y, const SchemeId &s) {
					y.str("scheme", s.scheme);
					y.str("id", s.id);
				});
				i.list("attributes", l.item.attributes, [](Obj &y, const ItemAttribute &a) {
					y.str("name", a.name);
					y.str("value", a.value);
				});
			});
			AllowanceCharges(x, l.allowances_charges);
			x.strings("sub_lines", l.sub_lines);
		});
		o.list("attachments", inv.attachments, [](Obj &x, const Attachment &a) {
			x.str("id", a.id);
			x.str("description", a.description);
			x.str("mime", a.mime);
			x.str("filename", a.filename);
			x.str("uri", a.uri);
			x.blob("content", a.content);
		});
	}
	return out;
}

} // namespace edi
