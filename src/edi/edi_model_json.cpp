#include "edi_document.hpp"
#include "edi_fields.hpp"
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
	//! A tri-state flag of the model ("true", "false", "" absent).
	void flag(const char *key, const std::string &v) {
		if (v == "true" || v == "false") {
			Key(key);
			out_ += v;
		}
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
	template <class F>
	void listn(const char *key, size_t n, F &&fill) {
		if (n == 0) {
			return;
		}
		Key(key);
		out_ += '[';
		for (size_t i = 0; i < n; i++) {
			if (i) {
				out_ += ',';
			}
			Obj o(out_);
			fill(o, i);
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
		x.str("legal_info", p.legal_info);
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

//! One struct from its descriptor table (ADR 0008, decision 3), sparse as the invoice.
void FieldsObj(Obj &o, const FieldTable &table, const void *p) {
	for (auto &f : table.fields) {
		auto key = f.name.c_str();
		switch (f.type) {
		case FieldType::Boolean: {
			auto v = f.text(p);
			if (!v.empty()) {
				o.boolean(key, v == "true");
			}
			break;
		}
		case FieldType::TextList:
			o.strings(key, f.texts(p));
			break;
		case FieldType::Struct: {
			auto child = f.child(p);
			o.obj(key, [&](Obj &x) { FieldsObj(x, *f.table, child); });
			break;
		}
		case FieldType::StructList:
			o.listn(key, f.size(p), [&](Obj &x, size_t i) { FieldsObj(x, *f.table, f.at(p, i)); });
			break;
		default: // text, decimal, date, timestamp, integer: the exact text
			o.str(key, f.text(p));
		}
	}
}

void VatAmounts(Obj &o, const char *key, const std::vector<KsefVatAmount> &items) {
	o.list(key, items, [](Obj &x, const KsefVatAmount &v) {
		x.str("category", v.category);
		x.str("rate", v.rate);
		x.str("taxable", v.taxable);
		x.str("tax", v.tax);
	});
}

void AmountReasons(Obj &o, const char *key, const std::vector<KsefAmountReason> &items) {
	o.list(key, items, [](Obj &x, const KsefAmountReason &a) {
		x.str("amount", a.amount);
		x.str("reason", a.reason);
	});
}

//! The ksef column (ADR 0009 decision 9); omitted when empty, so other formats have NULL.
void KsefObj(Obj &o, const KsefInvoice &k) {
	o.obj("ksef", [&](Obj &x) {
		x.str("kind", k.kind);
		x.str("generated_at", k.generated_at);
		x.str("system_info", k.system_info);
		x.str("issue_place", k.issue_place);
		x.obj("annotations", [&](Obj &a) {
			auto &n = k.annotations;
			a.flag("cash_accounting", n.cash_accounting);
			a.flag("self_billing", n.self_billing);
			a.flag("reverse_charge", n.reverse_charge);
			a.flag("split_payment", n.split_payment);
			a.flag("triangular", n.triangular);
			a.flag("new_transport", n.new_transport);
			a.str("margin_scheme", n.margin_scheme);
			a.str("exemption_basis_act", n.exemption_basis_act);
			a.str("exemption_basis_directive", n.exemption_basis_directive);
			a.str("exemption_basis_other", n.exemption_basis_other);
		});
		x.flag("buyer_jst", k.buyer_jst);
		x.flag("buyer_vat_group", k.buyer_vat_group);
		x.str("buyer_customer_number", k.buyer_customer_number);
		x.str("buyer_id", k.buyer_id);
		x.str("seller_status", k.seller_status);
		x.str("seller_eori", k.seller_eori);
		x.str("buyer_eori", k.buyer_eori);
		x.obj("correction", [&](Obj &c) {
			c.str("reason", k.correction.reason);
			c.str("type", k.correction.type);
			c.str("period", k.correction.period);
		});
		x.obj("advance", [&](Obj &a) {
			a.list("invoices", k.advance.invoices, [](Obj &y, const KsefDocumentRef &r) {
				y.str("number", r.number);
				y.str("ksef_number", r.ksef_number);
			});
			a.list("partial", k.advance.partial, [](Obj &y, const KsefPartialAdvance &p) {
				y.str("date", p.date);
				y.str("amount", p.amount);
				y.str("exchange_rate", p.exchange_rate);
			});
			VatAmounts(a, "vat", k.advance.vat);
		});
		VatAmounts(x, "remaining", k.remaining);
		x.obj("payment", [&](Obj &p) {
			p.flag("paid", k.payment.paid);
			p.str("paid_date", k.payment.paid_date);
			p.list("partial", k.payment.partial, [](Obj &y, const KsefPartialPayment &z) {
				y.str("amount", z.amount);
				y.str("date", z.date);
				y.str("means", z.means);
			});
			p.str("link", k.payment.link);
			p.str("ipksef", k.payment.ipksef);
			p.list("factor_accounts", k.payment.factor_accounts, [](Obj &y, const PaymentAccount &a) {
				y.str("iban", a.iban);
				y.str("account_number", a.account_number);
				y.str("bic", a.bic);
				y.str("name", a.name);
			});
			p.str("discount_terms", k.payment.discount_terms);
			p.str("discount_amount", k.payment.discount_amount);
		});
		x.obj("settlement", [&](Obj &s) {
			AmountReasons(s, "charges", k.settlement.charges);
			AmountReasons(s, "deductions", k.settlement.deductions);
		});
		x.str("exchange_rate", k.exchange_rate);
		x.list("vat_pln", k.vat_pln, [](Obj &y, const KsefVatPln &v) {
			y.str("category", v.category);
			y.str("rate", v.rate);
			y.str("tax", v.tax);
		});
		x.flag("fiscal_receipt", k.fiscal_receipt);
		x.flag("related_parties", k.related_parties);
		x.flag("excise_refund", k.excise_refund);
	});
}

} // namespace

std::string FieldsToJson(const FieldTable &table, const void *object) {
	std::string out;
	{
		Obj o(out);
		FieldsObj(o, table, object);
	}
	return out;
}

std::string InvoiceToJson(const Invoice &inv) {
	std::string out;
	{
		Obj o(out);
		o.obj("envelope", [&](Obj &m) {
			SchemeObj(m, "sender", inv.envelope.sender);
			SchemeObj(m, "receiver", inv.envelope.receiver);
			m.str("control_reference", inv.envelope.control_reference);
			m.str("prepared_at", inv.envelope.prepared_at);
			if (inv.envelope.test) {
				m.boolean("test", true);
			}
		});
		o.str("specification_id", inv.specification_id);
		o.str("business_process", inv.business_process);
		o.str("type_code", inv.type_code);
		o.str("number", inv.number);
		o.str("issue_date", inv.issue_date);
		o.str("due_date", inv.due_date);
		o.str("tax_point_date", inv.tax_point_date);
		o.str("tax_point_code", inv.tax_point_code);
		o.str("period_start", inv.period_start);
		o.str("period_end", inv.period_end);
		o.str("currency", inv.currency);
		o.str("tax_currency", inv.tax_currency);
		o.str("buyer_reference", inv.buyer_reference);
		o.str("purchase_order_reference", inv.purchase_order_reference);
		o.str("sales_order_reference", inv.sales_order_reference);
		o.str("contract_reference", inv.contract_reference);
		o.str("project_reference", inv.project_reference);
		o.str("tender_reference", inv.tender_reference);
		o.str("despatch_advice_reference", inv.despatch_advice_reference);
		o.str("receiving_advice_reference", inv.receiving_advice_reference);
		o.str("buyer_accounting_reference", inv.buyer_accounting_reference);
		SchemeObj(o, "invoiced_object", inv.invoiced_object);
		o.list("preceding_invoices", inv.preceding_invoices, [](Obj &x, const PrecedingInvoice &p) {
			x.str("number", p.number);
			x.str("issue_date", p.issue_date);
			x.str("ksef_number", p.ksef_number);
		});
		o.list("notes", inv.notes, [](Obj &x, const Note &n) {
			x.str("subject_code", n.subject_code);
			x.str("text", n.text);
		});
		PartyObj(o, "seller", inv.seller);
		PartyObj(o, "buyer", inv.buyer);
		PartyObj(o, "payee", inv.payee);
		PartyObj(o, "tax_representative", inv.tax_representative);
		o.list("other_parties", inv.other_parties, [](Obj &x, const OtherParty &p) {
			x.str("role", p.role);
			PartyObj(x, "party", p.party);
			x.obj("ksef", [&](Obj &k) {
				k.str("role_code", p.ksef.role_code);
				k.str("role_text", p.ksef.role_text);
				k.str("share", p.ksef.share);
				k.str("customer_number", p.ksef.customer_number);
				k.str("buyer_id", p.ksef.buyer_id);
			});
		});
		o.obj("delivery", [&](Obj &d) {
			PartyObj(d, "party", inv.delivery.party);
			d.str("date", inv.delivery.date);
		});
		o.obj("payment", [&](Obj &p) {
			p.str("means_code", inv.payment.means_code);
			p.str("means_text", inv.payment.means_text);
			p.str("reference", inv.payment.reference);
			p.list("accounts", inv.payment.accounts, [](Obj &x, const PaymentAccount &a) {
				x.str("iban", a.iban);
				x.str("account_number", a.account_number);
				x.str("bic", a.bic);
				x.str("name", a.name);
			});
			p.obj("card", [&](Obj &c) {
				c.str("masked_number", inv.payment.card_number);
				c.str("holder", inv.payment.card_holder);
			});
			p.obj("mandate", [&](Obj &m) {
				m.str("reference", inv.payment.mandate_reference);
				m.str("creditor_id", inv.payment.creditor_id);
				m.str("debtor_account", inv.payment.debtor_account);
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
			x.list("notes", l.notes, [](Obj &y, const Note &n) {
				y.str("subject_code", n.subject_code);
				y.str("text", n.text);
			});
			x.str("quantity", l.quantity);
			x.str("unit", l.unit);
			x.str("net_amount", l.net_amount);
			x.str("purchase_order_reference", l.purchase_order_reference);
			x.str("purchase_order_line_reference", l.purchase_order_line_reference);
			x.str("despatch_advice_reference", l.despatch_advice_reference);
			x.str("buyer_accounting_reference", l.buyer_accounting_reference);
			SchemeObj(x, "invoiced_object", l.invoiced_object);
			x.str("period_start", l.period_start);
			x.str("period_end", l.period_end);
			x.obj("price", [&](Obj &p) {
				p.str("net", l.price.net);
				p.str("gross", l.price.gross);
				p.str("discount", l.price.discount);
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
				i.str("seller_item_id", l.item.seller_item_id);
				i.str("buyer_item_id", l.item.buyer_item_id);
				SchemeObj(i, "standard_id", l.item.standard_id);
				i.str("origin_country", l.item.origin_country);
				i.list("classifications", l.item.classifications, [](Obj &y, const Classification &s) {
					y.str("scheme", s.scheme);
					y.str("version", s.version);
					y.str("id", s.id);
				});
				i.list("attributes", l.item.attributes, [](Obj &y, const ItemAttribute &a) {
					y.str("name", a.name);
					y.str("value", a.value);
				});
			});
			AllowanceCharges(x, l.allowances_charges);
			x.obj("ksef", [&](Obj &k) {
				k.str("gtu", l.ksef.gtu);
				k.str("procedure", l.ksef.procedure);
				k.flag("annex15", l.ksef.annex15);
				k.str("supply", l.ksef.supply);
				k.flag("oss", l.ksef.oss);
				k.str("excise_amount", l.ksef.excise_amount);
				k.str("vat_amount", l.ksef.vat_amount);
				k.str("gross_price", l.ksef.gross_price);
				k.str("gross_amount", l.ksef.gross_amount);
				k.str("exchange_rate", l.ksef.exchange_rate);
				k.flag("before_correction", l.ksef.before_correction);
			});
		});
		o.list("attachments", inv.attachments, [](Obj &x, const Attachment &a) {
			x.str("id", a.id);
			x.str("description", a.description);
			x.str("mime", a.mime);
			x.str("filename", a.filename);
			x.str("uri", a.uri);
			x.blob("content", a.content);
		});
		KsefObj(o, inv.ksef);
	}
	return out;
}

} // namespace edi
