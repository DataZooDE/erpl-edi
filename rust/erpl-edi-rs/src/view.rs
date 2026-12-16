//! The view model: what the template prints, with every label chosen and every value formatted in Rust.
//!
//! Only values present in the invoice JSON appear; nothing is invented (no default texts, no computed amounts).
//! Every invoice string that reaches the page is recorded with its model path in `sources`, for the glyph pre-check.

use serde_json::{json, Map, Value};

use crate::fmt::{self, Lang};
use crate::labels::{self, Labels};
use crate::model::At;
use crate::options::Profile;

pub struct ViewOptions<'a> {
    pub lang: Lang,
    pub profile: Profile,
    pub accent: Option<&'a str>,
    pub footer: Option<&'a str>,
    pub logo_path: Option<&'a str>,
}

pub struct View {
    pub json: Value,
    /// (model path, text) of every invoice string on the page.
    pub sources: Vec<(String, String)>,
    pub line_count: usize,
    pub issue_date: Option<(i32, u8, u8)>,
}

struct B<'v> {
    lang: Lang,
    l: &'static Labels,
    currency: String,
    sources: Vec<(String, String)>,
    _p: std::marker::PhantomData<&'v ()>,
}

impl B<'_> {
    /// The text at `n`, recorded for the pre-check.
    fn t(&mut self, n: &At) -> Option<String> {
        let s = n.text()?;
        self.sources.push((n.path().to_string(), s.clone()));
        Some(s)
    }
    fn amount(&mut self, n: &At) -> Option<String> {
        self.t(n).map(|s| fmt::amount(&s, self.lang))
    }
    fn money(&mut self, n: &At) -> Option<String> {
        self.t(n).map(|s| fmt::money(&s, &self.currency, self.lang))
    }
    fn date(&mut self, n: &At) -> Option<String> {
        self.t(n).map(|s| fmt::date(&s, self.lang))
    }
    fn period(&mut self, n: &At, start: &str, end: &str) -> Option<String> {
        let a = self.t(&n.get(start));
        let b = self.t(&n.get(end));
        fmt::period(a.as_deref(), b.as_deref(), self.lang)
    }

    /// Address lines of a party: street lines, "postcode city", subdivision, country (only when it differs from
    /// the seller's, as DIN 5008 does for foreign addresses).
    fn address(&mut self, p: &At, home_country: Option<&str>) -> Vec<String> {
        let a = p.get("address");
        let mut out = Vec::new();
        for line in a.list("lines") {
            if let Some(s) = self.t(&line) {
                out.push(s);
            }
        }
        let pc = self.t(&a.get("postcode"));
        let city = self.t(&a.get("city"));
        let pc_city = [pc, city].into_iter().flatten().collect::<Vec<_>>().join(" ");
        if !pc_city.is_empty() {
            out.push(pc_city);
        }
        if let Some(s) = self.t(&a.get("subdivision")) {
            out.push(s);
        }
        let country = a.get("country");
        if let Some(c) = country.text() {
            if home_country != Some(c.as_str()) {
                self.t(&country);
                out.push(c);
            }
        }
        out
    }

    fn party_name(&mut self, p: &At) -> Option<String> {
        self.t(&p.get("name")).or_else(|| self.t(&p.get("trading_name")))
    }

    fn row(&self, rows: &mut Vec<Value>, label: &str, value: Option<String>) {
        if let Some(v) = value {
            rows.push(json!([label, v]));
        }
    }

    fn allowance_charge(&mut self, ac: &At) -> Value {
        let is_charge = ac.get("is_charge").flag();
        let kind = if is_charge { self.l.charge } else { self.l.allowance };
        let mut label = kind.to_string();
        if let Some(r) = self.t(&ac.get("reason")) {
            label.push_str(": ");
            label.push_str(&r);
        } else if let Some(c) = self.t(&ac.get("reason_code")) {
            label.push_str(&format!(" ({c})"));
        }
        let pct = self.t(&ac.get("percent")).map(|p| fmt::percent(&p, self.lang));
        let base = self.amount(&ac.get("base_amount"));
        match (pct, base) {
            (Some(p), Some(b)) => label.push_str(&format!(", {p} × {b}")),
            (Some(p), None) => label.push_str(&format!(", {p}")),
            _ => {}
        }
        let vat = self.t(&ac.get("vat_rate")).map(|r| fmt::percent(&r, self.lang));
        let cat = self.t(&ac.get("vat_category"));
        let vat = match (cat, vat) {
            (Some(c), Some(r)) => Some(format!("{c} {r}")),
            (c, r) => c.or(r),
        };
        let amount = self.t(&ac.get("amount")).map(|a| fmt::amount(&if is_charge { a } else { neg(&a) }, self.lang));
        json!({"label": label, "vat": vat, "amount": amount})
    }
}

/// Allowances and prepaid amounts are subtracted: the page shows the negated decimal (x -> -x, -x -> x), so the
/// visible arithmetic matches the XML. Zero stays unsigned; a value that is not a plain decimal is left as it is.
fn neg(a: &str) -> String {
    let s = a.trim();
    let (minus, digits) = match s.strip_prefix('-') {
        Some(r) => (true, r),
        None => (false, s.strip_prefix('+').unwrap_or(s)),
    };
    let plain = !digits.is_empty() && digits.bytes().all(|b| b.is_ascii_digit() || b == b'.') && digits.bytes().any(|b| b.is_ascii_digit());
    if !plain || digits.bytes().all(|b| b == b'0' || b == b'.') {
        return a.to_string();
    }
    if minus {
        digits.to_string()
    } else {
        format!("-{digits}")
    }
}

pub fn build(inv: &Value, o: &ViewOptions) -> View {
    let lang = o.lang;
    let l = labels::labels(lang);
    let root = At::root(inv);
    let mut b = B {
        lang,
        l,
        currency: root.get("currency").text().unwrap_or_default(),
        sources: Vec::new(),
        _p: std::marker::PhantomData,
    };
    if !b.currency.is_empty() {
        b.sources.push(("currency".into(), b.currency.clone()));
    }

    let type_code = root.get("type_code").text().unwrap_or_default();
    let title = labels::title(&type_code, lang);
    let number = b.t(&root.get("number"));
    let issue_raw = root.get("issue_date").text();
    let issue_date = issue_raw.as_deref().and_then(fmt::ymd);

    // Seller and buyer
    let seller = root.get("seller");
    let buyer = root.get("buyer");
    let seller_country = seller.get("address").get("country").text();
    let seller_name = b.party_name(&seller);
    let seller_addr = b.address(&seller, None);
    let buyer_name = b.party_name(&buyer);
    let buyer_addr = b.address(&buyer, seller_country.as_deref());
    let mut sender = Vec::new();
    if let Some(n) = &seller_name {
        sender.push(n.clone());
    }
    sender.extend(seller_addr.iter().cloned());

    // Info block
    let mut info = Vec::new();
    b.row(&mut info, l.number, number.clone());
    let issue = b.date(&root.get("issue_date"));
    b.row(&mut info, l.date, issue);
    let due = b.date(&root.get("due_date"));
    b.row(&mut info, l.due, due);
    let period = b.period(&root, "period_start", "period_end");
    b.row(&mut info, l.period, period);
    let dd = b.date(&root.get("delivery").get("date"));
    b.row(&mut info, l.delivery_date, dd);
    let tp = b.date(&root.get("tax_point_date"));
    b.row(&mut info, l.tax_point_date, tp);
    let buyer_ref_label = if lang == Lang::De && o.profile == Profile::Xrechnung { l.leitweg } else { l.buyer_ref };
    let br = b.t(&root.get("buyer_reference"));
    b.row(&mut info, buyer_ref_label, br);
    for (key, label) in [
        ("purchase_order_reference", l.order),
        ("sales_order_reference", l.sales_order),
        ("contract_reference", l.contract),
        ("project_reference", l.project),
        ("tender_reference", l.tender),
        ("despatch_advice_reference", l.despatch),
        ("receiving_advice_reference", l.receiving),
        ("buyer_accounting_reference", l.accounting),
    ] {
        let v = b.t(&root.get(key));
        b.row(&mut info, label, v);
    }
    let obj = b.t(&root.get("invoiced_object").get("id"));
    b.row(&mut info, l.object, obj);
    for p in root.list("preceding_invoices") {
        let n = b.t(&p.get("number"));
        let d = b.date(&p.get("issue_date"));
        let v = match (n, d) {
            (Some(n), Some(d)) => Some(format!("{n} {} {d}", l.of_date)),
            (n, d) => n.or(d),
        };
        b.row(&mut info, l.preceding, v);
    }
    if let Some(first) = buyer.list("ids").first() {
        let v = b.t(&first.get("id"));
        b.row(&mut info, l.buyer_id, v);
    }
    let bv = b.t(&buyer.get("vat_id"));
    b.row(&mut info, l.buyer_vat, bv);

    // Contact of the seller (under the info block)
    let mut contact = Vec::new();
    let c = seller.get("contact");
    if let Some(n) = b.t(&c.get("name")) {
        contact.push(format!("{}: {n}", l.contact));
    }
    if let Some(p) = b.t(&c.get("phone")) {
        contact.push(format!("{} {p}", l.phone));
    }
    if let Some(e) = b.t(&c.get("email")) {
        contact.push(format!("{} {e}", l.email));
    }

    // Delivery address
    let delivery = root.get("delivery").get("party");
    let mut deliver_to = Vec::new();
    if let Some(n) = b.party_name(&delivery) {
        deliver_to.push(n);
    }
    deliver_to.extend(b.address(&delivery, seller_country.as_deref()));

    // Lines
    let lines = root.list("lines");
    let line_count = lines.len();
    let ids: Vec<Option<String>> = lines.iter().map(|x| x.get("id").text()).collect();
    let parents: Vec<Option<String>> = lines.iter().map(|x| x.get("parent_line_id").text()).collect();
    let depth = |i: usize| -> usize {
        // Follow parent ids; bounded so a cycle cannot loop.
        let mut d = 0;
        let mut cur = parents[i].clone();
        while let Some(p) = cur {
            if d >= 8 {
                break;
            }
            match ids.iter().position(|x| x.as_deref() == Some(p.as_str())) {
                Some(j) => {
                    d += 1;
                    cur = parents[j].clone();
                }
                None => break,
            }
        }
        d
    };
    let mut view_lines = Vec::with_capacity(lines.len());
    for (i, line) in lines.iter().enumerate() {
        let item = line.get("item");
        let pos = b.t(&line.get("id"));
        let name = b.t(&item.get("name"));
        let mut details: Vec<String> = Vec::new();
        if let Some(d) = b.t(&item.get("description")) {
            if Some(&d) != name.as_ref() {
                details.push(d);
            }
        }
        if let Some(x) = b.t(&item.get("seller_item_id")) {
            details.push(format!("{} {x}", l.item_no));
        }
        if let Some(x) = b.t(&item.get("buyer_item_id")) {
            details.push(format!("{} {x}", l.buyer_item_no));
        }
        if let Some(x) = b.t(&item.get("standard_id").get("id")) {
            let scheme = b.t(&item.get("standard_id").get("scheme"));
            details.push(match scheme {
                Some(s) => format!("{} {x} ({s})", l.std_id),
                None => format!("{} {x}", l.std_id),
            });
        }
        for a in item.list("attributes") {
            let n = b.t(&a.get("name"));
            let v = b.t(&a.get("value"));
            match (n, v) {
                (Some(n), Some(v)) => details.push(format!("{n}: {v}")),
                (n, v) => details.extend(n.or(v)),
            }
        }
        if let Some(x) = b.t(&item.get("origin_country")) {
            details.push(format!("{} {x}", l.origin));
        }
        if let Some(p) = b.period(line, "period_start", "period_end") {
            details.push(format!("{} {p}", l.period));
        }
        if let Some(x) = b.t(&line.get("purchase_order_line_reference")) {
            details.push(format!("{} {x}", l.order_line));
        }
        if let Some(x) = b.t(&line.get("purchase_order_reference")) {
            details.push(format!("{} {x}", l.order));
        }
        if let Some(x) = b.t(&line.get("despatch_advice_reference")) {
            details.push(format!("{} {x}", l.despatch));
        }
        if let Some(x) = b.t(&line.get("invoiced_object").get("id")) {
            details.push(format!("{} {x}", l.object));
        }
        if let Some(x) = b.t(&line.get("buyer_accounting_reference")) {
            details.push(format!("{} {x}", l.accounting));
        }
        for n in line.list("notes") {
            if let Some(t) = b.t(&n.get("text")) {
                if Some(&t) != name.as_ref() {
                    details.push(t);
                }
            }
        }
        let price = line.get("price");
        if let Some(bq) = b.t(&price.get("base_quantity")) {
            let bu = b.t(&price.get("base_unit")).map(|u| labels::unit(&u, lang)).unwrap_or_default();
            details.push(format!("{} {} {} {bu}", l.price, l.per, fmt::quantity(&bq, lang)).trim_end().to_string());
        }
        let mut acs = Vec::new();
        for ac in line.list("allowances_charges") {
            acs.push(b.allowance_charge(&ac));
        }
        let qty = b.t(&line.get("quantity")).map(|q| fmt::quantity(&q, lang));
        let unit = b.t(&line.get("unit")).map(|u| labels::unit(&u, lang));
        let net_price = b.amount(&price.get("net"));
        let vat_cat = b.t(&line.get("vat").get("category"));
        let vat_rate = b.t(&line.get("vat").get("rate")).map(|r| fmt::percent(&r, lang));
        let vat = match (vat_rate, vat_cat) {
            (Some(r), _) => Some(r),
            (None, c) => c,
        };
        let net = b.amount(&line.get("net_amount"));
        view_lines.push(json!({
            "pos": pos, "depth": depth(i), "name": name, "details": details, "acs": acs,
            "qty": qty, "unit": unit, "price": net_price, "vat": vat, "net": net,
        }));
    }

    // Document-level allowances and charges
    let mut doc_acs = Vec::new();
    for ac in root.list("allowances_charges") {
        doc_acs.push(b.allowance_charge(&ac));
    }

    // VAT breakdown
    let mut vat_rows = Vec::new();
    for v in root.list("vat_breakdown") {
        let cat = b.t(&v.get("category"));
        let rate = b.t(&v.get("rate")).map(|r| fmt::percent(&r, lang));
        let cat_label = cat.as_deref().and_then(|c| labels::vat_category(c, lang)).map(str::to_string);
        let label = [rate, cat_label.or(cat)].into_iter().flatten().collect::<Vec<_>>().join(" ");
        let basis = b.money(&v.get("taxable"));
        let tax = b.money(&v.get("tax"));
        let reason = b.t(&v.get("exemption_reason"));
        let code = b.t(&v.get("exemption_code"));
        let note = match (reason, code) {
            (Some(r), Some(c)) => Some(format!("{}: {r} ({c})", l.exemption)),
            (Some(r), None) => Some(format!("{}: {r}", l.exemption)),
            (None, Some(c)) => Some(format!("{}: {c}", l.exemption)),
            (None, None) => None,
        };
        vat_rows.push(json!({"label": label, "basis": basis, "tax": tax, "note": note}));
    }

    // Totals
    let t = root.get("totals");
    let mut totals = Vec::new();
    let mut total = |b: &mut B, key: &str, label: String, strong: bool, rule: bool, negate: bool| {
        if let Some(v) = b.t(&t.get(key)) {
            let v = fmt::money(&if negate { neg(&v) } else { v }, &b.currency, b.lang);
            totals.push(json!({"label": label, "value": v, "strong": strong, "rule": rule}));
        }
    };
    total(&mut b, "line_net", l.line_net.into(), false, false, false);
    total(&mut b, "allowances", l.allowances.into(), false, false, true);
    total(&mut b, "charges", l.charges.into(), false, false, false);
    total(&mut b, "tax_exclusive", l.tax_exclusive.into(), false, false, false);
    total(&mut b, "tax", l.tax_total.into(), false, false, false);
    if let Some(tc) = root.get("tax_currency").text() {
        if let Some(v) = b.t(&t.get("tax_in_tax_currency")) {
            b.sources.push(("tax_currency".into(), tc.clone()));
            totals.push(json!({"label": format!("{} {tc}", l.tax_in_currency),
                "value": fmt::money(&v, &tc, lang), "strong": false, "rule": false}));
        }
    }
    let mut total = |b: &mut B, key: &str, label: String, strong: bool, rule: bool, negate: bool| {
        if let Some(v) = b.t(&t.get(key)) {
            let v = fmt::money(&if negate { neg(&v) } else { v }, &b.currency, b.lang);
            totals.push(json!({"label": label, "value": v, "strong": strong, "rule": rule}));
        }
    };
    total(&mut b, "tax_inclusive", l.tax_inclusive.into(), true, true, false);
    total(&mut b, "prepaid", l.prepaid.into(), false, false, true);
    total(&mut b, "rounding", l.rounding.into(), false, false, false);
    total(&mut b, "payable", l.payable.into(), true, true, false);

    // Payment
    let pay = root.get("payment");
    let mut pay_rows = Vec::new();
    let means = b.t(&pay.get("means_text")).or_else(|| {
        let code = pay.get("means_code");
        let c = code.text()?;
        let s = labels::payment_means(&c, lang).map(str::to_string).unwrap_or(c);
        b.sources.push((code.path().to_string(), s.clone()));
        Some(s)
    });
    b.row(&mut pay_rows, l.means, means);
    let payee = root.get("payee");
    let payee_name = b.party_name(&payee);
    b.row(&mut pay_rows, l.payee, payee_name);
    for a in pay.list("accounts") {
        let n = b.t(&a.get("name"));
        b.row(&mut pay_rows, l.account_holder, n);
        let iban = b.t(&a.get("iban")).map(|s| fmt::iban(&s));
        b.row(&mut pay_rows, "IBAN", iban);
        let no = b.t(&a.get("account_number"));
        b.row(&mut pay_rows, l.account_no, no);
        let bic = b.t(&a.get("bic"));
        b.row(&mut pay_rows, "BIC", bic);
    }
    let r = b.t(&pay.get("reference"));
    b.row(&mut pay_rows, l.reference, r);
    let card = pay.get("card");
    let cn = b.t(&card.get("masked_number"));
    let ch = b.t(&card.get("holder"));
    let card_v = [cn, ch].into_iter().flatten().collect::<Vec<_>>().join(", ");
    b.row(&mut pay_rows, l.card, if card_v.is_empty() { None } else { Some(card_v) });
    let m = pay.get("mandate");
    let mr = b.t(&m.get("reference"));
    b.row(&mut pay_rows, l.mandate, mr);
    let cr = b.t(&m.get("creditor_id"));
    b.row(&mut pay_rows, l.creditor, cr);
    let da = b.t(&m.get("debtor_account")).map(|s| fmt::iban(&s));
    b.row(&mut pay_rows, l.debtor_account, da);
    let terms = b.t(&pay.get("terms"));
    let payment = if pay_rows.is_empty() && terms.is_none() {
        Value::Null
    } else {
        json!({"title": l.pay_title, "rows": pay_rows, "terms_label": l.terms, "terms": terms})
    };

    // Notes, other parties, attachments
    let mut notes = Vec::new();
    for n in root.list("notes") {
        if let Some(t) = b.t(&n.get("text")) {
            notes.push(t);
        }
    }
    let tr = root.get("tax_representative");
    if let Some(n) = b.party_name(&tr) {
        let mut s = format!("{}: {n}", l.tax_rep);
        if let Some(v) = b.t(&tr.get("vat_id")) {
            s.push_str(&format!(", {} {v}", l.vat_id));
        }
        notes.push(s);
    }
    let mut attachments = Vec::new();
    for a in root.list("attachments") {
        let name = b.t(&a.get("filename")).or_else(|| b.t(&a.get("id")));
        let desc = b.t(&a.get("description"));
        let s = [name, desc].into_iter().flatten().collect::<Vec<_>>().join(" – ");
        if !s.is_empty() {
            attachments.push(s);
        }
    }

    // Footer: seller address | legal details | contact and bank
    let mut col1 = sender.clone();
    if let Some(tn) = b.t(&seller.get("trading_name")) {
        if Some(&tn) != seller_name.as_ref() {
            col1.insert(1.min(col1.len()), tn);
        }
    }
    let mut col2 = Vec::new();
    if let Some(x) = b.t(&seller.get("legal_info")) {
        col2.push(x);
    }
    if let Some(x) = b.t(&seller.get("legal_id").get("id")) {
        col2.push(format!("{}: {x}", l.register));
    }
    if let Some(x) = b.t(&seller.get("vat_id")) {
        col2.push(format!("{} {x}", l.vat_id));
    }
    if let Some(x) = b.t(&seller.get("tax_number")) {
        col2.push(format!("{} {x}", l.tax_no));
    }
    let mut col3 = Vec::new();
    if let Some(x) = b.t(&seller.get("electronic_address").get("id")) {
        col3.push(x);
    }
    if let Some(a) = pay.list("accounts").first() {
        if let Some(x) = b.t(&a.get("iban")) {
            col3.push(format!("IBAN {}", fmt::iban(&x)));
        }
        if let Some(x) = b.t(&a.get("bic")) {
            col3.push(format!("BIC {x}"));
        }
    }

    let footer_text = o.footer.map(str::to_string);
    if let Some(f) = &footer_text {
        b.sources.push(("footer".into(), f.clone()));
    }
    let doc_title = match &number {
        Some(n) => format!("{title} {n}"),
        None => title.to_string(),
    };
    let mut m = Map::new();
    m.insert("lang".into(), json!(lang.code()));
    m.insert("accent".into(), json!(o.accent));
    m.insert("logo".into(), json!(o.logo_path));
    m.insert("title".into(), json!(title));
    m.insert("doc_title".into(), json!(doc_title));
    m.insert("author".into(), json!(seller_name.clone().unwrap_or_default()));
    m.insert("number".into(), json!(number));
    m.insert("sender_line".into(), json!(sender.join(" · ")));
    m.insert("seller".into(), json!({"name": seller_name, "lines": seller_addr}));
    m.insert("buyer".into(), json!({"name": buyer_name, "lines": buyer_addr}));
    m.insert("info".into(), json!(info));
    m.insert("contact".into(), json!(contact));
    m.insert("delivery".into(), if deliver_to.is_empty() { Value::Null } else { json!({"title": l.delivery_to, "lines": deliver_to}) });
    m.insert("head".into(), json!({"pos": l.pos, "desc": l.desc, "qty": l.qty, "unit": l.unit, "price": l.price,
        "vat": l.vat, "net": l.net}));
    m.insert("currency".into(), json!(b.currency));
    m.insert("lines".into(), json!(view_lines));
    m.insert("allowances".into(), if doc_acs.is_empty() { Value::Null } else { json!({"title": l.ac_title, "rows": doc_acs}) });
    m.insert("vat".into(), json!({"title": l.vat_title, "head": [l.category, l.basis, l.tax], "rows": vat_rows}));
    m.insert("totals".into(), json!(totals));
    m.insert("payment".into(), payment);
    m.insert("notes".into(), if notes.is_empty() { Value::Null } else { json!({"title": l.notes, "items": notes}) });
    m.insert("attachments".into(), if attachments.is_empty() { Value::Null } else { json!({"title": l.attachments, "items": attachments}) });
    m.insert("footer".into(), json!({"cols": [col1, col2, col3], "text": footer_text}));
    m.insert("page".into(), json!({"page": l.page, "of": l.page_of}));
    View { json: Value::Object(m), sources: b.sources, line_count, issue_date }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn neg_negates_the_decimal() {
        for (a, want) in [("10.00", "-10.00"), ("-10.00", "10.00"), ("+3.5", "-3.5"), (" 7 ", "-7"), ("0.00", "0.00"), ("-0", "-0"), ("x", "x"), ("", "")] {
            assert_eq!(neg(a), want, "{a:?}");
        }
    }

    fn opts(lang: Lang, profile: Profile) -> ViewOptions<'static> {
        ViewOptions { lang, profile, accent: None, footer: None, logo_path: None }
    }

    fn info_value<'a>(v: &'a Value, label: &str) -> Option<&'a str> {
        v["info"].as_array()?.iter().find(|r| r[0] == label).and_then(|r| r[1].as_str())
    }

    #[test]
    fn leitweg_id_only_for_xrechnung_in_german() {
        let inv = json!({"buyer_reference": "04011000-12345-03"});
        let x = build(&inv, &opts(Lang::De, Profile::Xrechnung)).json;
        assert_eq!(info_value(&x, "Leitweg-ID"), Some("04011000-12345-03"));
        let e = build(&inv, &opts(Lang::De, Profile::En16931)).json;
        assert_eq!(info_value(&e, "Käuferreferenz"), Some("04011000-12345-03"));
        let en = build(&inv, &opts(Lang::En, Profile::Xrechnung)).json;
        assert_eq!(info_value(&en, "Buyer reference"), Some("04011000-12345-03"));
        let fr = build(&inv, &opts(Lang::Fr, Profile::Extended)).json;
        assert_eq!(info_value(&fr, "Référence acheteur"), Some("04011000-12345-03"));
    }

    #[test]
    fn nothing_invented_for_an_empty_invoice() {
        let v = build(&json!({}), &opts(Lang::De, Profile::En16931));
        assert!(v.sources.is_empty());
        assert_eq!(v.json["info"], json!([]));
        assert_eq!(v.json["totals"], json!([]));
        assert_eq!(v.json["payment"], Value::Null);
        assert_eq!(v.json["title"], "Rechnung");
    }

    #[test]
    fn sources_carry_model_paths() {
        let inv = json!({"lines": [{"id": "1", "item": {"name": "a"}}, {"id": "2", "parent_line_id": "1",
            "item": {"name": "b", "description": "d"}}]});
        let v = build(&inv, &opts(Lang::De, Profile::En16931));
        let paths: Vec<&str> = v.sources.iter().map(|(p, _)| p.as_str()).collect();
        assert!(paths.contains(&"lines[2].item.name"), "{paths:?}");
        assert!(paths.contains(&"lines[2].item.description"), "{paths:?}");
        assert_eq!(v.json["lines"][1]["depth"], 1);
        assert_eq!(v.json["lines"][0]["depth"], 0);
    }

    #[test]
    fn payment_and_totals_are_formatted() {
        let inv = json!({"currency": "EUR", "payment": {"means_code": "58", "accounts": [{"iban": "DE79000000001234567890"}]},
            "totals": {"payable": "336.9", "prepaid": "10"}});
        let v = build(&inv, &opts(Lang::De, Profile::En16931)).json;
        assert_eq!(v["payment"]["rows"], json!([["Zahlungsart", "SEPA-Überweisung"], ["IBAN", "DE79 0000 0000 1234 5678 90"]]));
        assert_eq!(v["totals"][1]["value"], "336,90\u{a0}EUR");
        assert_eq!(v["totals"][0]["value"], "-10,00\u{a0}EUR");
    }
}
