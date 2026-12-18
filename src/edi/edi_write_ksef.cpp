// KSeF FA(3) writer (ADR 0009 decisions 1-9): complete, project (edi_project_ksef.cpp), serialise in the schema's
// element order, check against the FA(3) schema, read back and compare. See edi_write_ksef.hpp.

#include "edi_write_ksef.hpp"

#include "edi_decimal.hpp"
#include "edi_document.hpp"
#include "edi_map.hpp"
#include "edi_project_ksef.hpp"
#include "edi_validate.hpp"
#include "edi_write.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <algorithm>
#include <deque>
#include <map>

namespace edi {

namespace {

const char *const FA3_NS = "http://crd.gov.pl/wzor/2025/06/25/13775/";

// ---- serialiser --------------------------------------------------------------------------------------------------

void Address(XmlOut &x, const char *element, const KsefAddressOut &a) {
	if (a.l1.empty() && a.l2.empty()) {
		return;
	}
	x.Open(element);
	x.Leaf("KodKraju", a.country);
	x.Leaf("AdresL1", a.l1.empty() ? a.l2 : a.l1);
	if (!a.l1.empty()) {
		x.Leaf("AdresL2", a.l2);
	}
	x.Close();
}

void Contact(XmlOut &x, const KsefPartyOut &p, const char *email, const char *phone) {
	if (p.email.empty() && p.phone.empty()) {
		return;
	}
	x.Open("DaneKontaktowe");
	x.Leaf(email, p.email);
	x.Leaf(phone, p.phone);
	x.Close();
}

//! DaneIdentyfikacyjne of TPodmiot2 / TPodmiot3 (the choice, then Nazwa).
void Identity(XmlOut &x, const KsefIdOut &id) {
	x.Open("DaneIdentyfikacyjne");
	if (!id.nip.empty()) {
		x.Leaf("NIP", id.nip);
	} else if (!id.idwew.empty()) {
		x.Leaf("IDWew", id.idwew);
	} else if (!id.nr_vat_ue.empty()) {
		x.Leaf("KodUE", id.kod_ue);
		x.Leaf("NrVatUE", id.nr_vat_ue);
	} else if (!id.nr_id.empty()) {
		x.Leaf("KodKraju", id.kod_kraju);
		x.Leaf("NrID", id.nr_id);
	} else {
		x.Leaf("BrakID", "1");
	}
	x.Leaf("Nazwa", id.name);
	x.Close();
}

void Means(XmlOut &x, const KsefMeansOut &m) {
	if (!m.forma.empty()) {
		x.Leaf("FormaPlatnosci", m.forma);
	} else if (!m.opis.empty()) {
		x.Leaf("PlatnoscInna", "1");
		x.Leaf("OpisPlatnosci", m.opis);
	}
}

void Account(XmlOut &x, const char *element, const KsefAccountOut &a) {
	x.Open(element);
	x.Leaf("NrRB", a.nr_rb);
	x.Leaf("SWIFT", a.swift);
	x.Leaf("NazwaBanku", a.bank);
	x.Close();
}

std::string Serialise(const KsefProjection &p) {
	XmlOut x;
	x.Open("Faktura", {{"xmlns", FA3_NS}});
	x.Open("Naglowek");
	x.Leaf("KodFormularza", "FA", {{"kodSystemowy", "FA (3)"}, {"wersjaSchemy", "1-0E"}});
	x.Leaf("WariantFormularza", "3");
	x.Leaf("DataWytworzeniaFa", p.generated_at);
	x.Leaf("SystemInfo", p.system_info);
	x.Close();
	// Podmiot1
	x.Open("Podmiot1");
	x.Leaf("NrEORI", p.p1.eori);
	x.Open("DaneIdentyfikacyjne");
	x.Leaf("NIP", p.p1.id.nip);
	x.Leaf("Nazwa", p.p1.id.name);
	x.Close();
	Address(x, "Adres", p.p1.address);
	Contact(x, p.p1, "Email", "Telefon");
	x.Leaf("StatusInfoPodatnika", p.p1.status);
	x.Close();
	// Podmiot2
	x.Open("Podmiot2");
	x.Leaf("NrEORI", p.p2.eori);
	Identity(x, p.p2.id);
	Address(x, "Adres", p.p2.address);
	Contact(x, p.p2, "Email", "Telefon");
	x.Leaf("NrKlienta", p.p2.customer_number);
	x.Leaf("IDNabywcy", p.p2.buyer_id);
	x.Leaf("JST", p.p2.jst);
	x.Leaf("GV", p.p2.gv);
	x.Close();
	for (auto &o : p.p3) {
		x.Open("Podmiot3");
		x.Leaf("IDNabywcy", o.buyer_id);
		x.Leaf("NrEORI", o.eori);
		Identity(x, o.id);
		Address(x, "Adres", o.address);
		Contact(x, o, "Email", "Telefon");
		if (!o.rola.empty()) {
			x.Leaf("Rola", o.rola);
		} else {
			x.Leaf("RolaInna", "1");
			x.Leaf("OpisRoli", o.opis_roli);
		}
		x.Leaf("Udzial", o.udzial);
		x.Leaf("NrKlienta", o.customer_number);
		x.Close();
	}
	if (p.has_pu) {
		x.Open("PodmiotUpowazniony");
		x.Leaf("NrEORI", p.pu.eori);
		x.Open("DaneIdentyfikacyjne");
		x.Leaf("NIP", p.pu.id.nip);
		x.Leaf("Nazwa", p.pu.id.name);
		x.Close();
		Address(x, "Adres", p.pu.address);
		Contact(x, p.pu, "EmailPU", "TelefonPU");
		x.Leaf("RolaPU", p.pu.rola_pu);
		x.Close();
	}
	// Fa
	x.Open("Fa");
	x.Leaf("KodWaluty", p.currency);
	x.Leaf("P_1", p.p1_date);
	x.Leaf("P_1M", p.p1m);
	x.Leaf("P_2", p.p2_number);
	for (auto &wz : p.wz) {
		x.Leaf("WZ", wz);
	}
	if (!p.p6.empty()) {
		x.Leaf("P_6", p.p6);
	} else if (!p.p6_od.empty()) {
		x.Open("OkresFa");
		x.Leaf("P_6_Od", p.p6_od);
		x.Leaf("P_6_Do", p.p6_do);
		x.Close();
	}
	for (int b = 0; b < KSEF_BUCKETS; b++) {
		auto &o = p.buckets[b];
		if (!o.used) {
			continue;
		}
		auto &n = KsefBucket(b);
		x.Leaf(n.taxable, o.taxable);
		if (n.tax) {
			x.Leaf(n.tax, o.tax);
		}
		if (n.tax_pln) {
			x.Leaf(n.tax_pln, o.tax_pln);
		}
	}
	x.Leaf("P_15", p.p15);
	x.Leaf("KursWalutyZ", p.kurs_z);
	// Adnotacje
	auto &a = p.adn;
	x.Open("Adnotacje");
	x.Leaf("P_16", a.p16);
	x.Leaf("P_17", a.p17);
	x.Leaf("P_18", a.p18);
	x.Leaf("P_18A", a.p18a);
	x.Open("Zwolnienie");
	if (a.p19) {
		x.Leaf("P_19", "1");
		x.Leaf("P_19A", a.p19a);
		x.Leaf("P_19B", a.p19b);
		x.Leaf("P_19C", a.p19c);
	} else {
		x.Leaf("P_19N", "1");
	}
	x.Close();
	x.Open("NoweSrodkiTransportu");
	x.Leaf("P_22N", "1");
	x.Close();
	x.Leaf("P_23", a.p23);
	x.Open("PMarzy");
	if (!a.pmarzy.empty()) {
		x.Leaf("P_PMarzy", "1");
		x.Leaf("P_PMarzy_" + a.pmarzy, "1");
	} else {
		x.Leaf("P_PMarzyN", "1");
	}
	x.Close();
	x.Close();
	x.Leaf("RodzajFaktury", p.kind);
	if (!p.corrected.empty()) {
		x.Leaf("PrzyczynaKorekty", p.przyczyna);
		x.Leaf("TypKorekty", p.typ_korekty);
		for (auto &c : p.corrected) {
			x.Open("DaneFaKorygowanej");
			x.Leaf("DataWystFaKorygowanej", c.issue_date);
			x.Leaf("NrFaKorygowanej", c.number);
			if (!c.ksef_number.empty()) {
				x.Leaf("NrKSeF", "1");
				x.Leaf("NrKSeFFaKorygowanej", c.ksef_number);
			} else {
				x.Leaf("NrKSeFN", "1");
			}
			x.Close();
		}
		x.Leaf("OkresFaKorygowanej", p.okres_korygowanej);
	}
	for (auto &z : p.partial_advance) {
		x.Open("ZaliczkaCzesciowa");
		x.Leaf("P_6Z", z.date);
		x.Leaf("P_15Z", z.amount);
		x.Leaf("KursWalutyZW", z.exchange_rate);
		x.Close();
	}
	x.Leaf("FP", p.fp);
	x.Leaf("TP", p.tp);
	for (auto &n : p.notes) {
		x.Open("DodatkowyOpis");
		x.Leaf("NrWiersza", n.nr);
		x.Leaf("Klucz", n.key);
		x.Leaf("Wartosc", n.value);
		x.Close();
	}
	for (auto &z : p.advance_invoices) {
		x.Open("FakturaZaliczkowa");
		if (!z.ksef_number.empty()) {
			x.Leaf("NrKSeFFaZaliczkowej", z.ksef_number);
		} else {
			x.Leaf("NrKSeFZN", "1");
			x.Leaf("NrFaZaliczkowej", z.number);
		}
		x.Close();
	}
	x.Leaf("ZwrotAkcyzy", p.zwrot_akcyzy);
	for (auto &l : p.lines) {
		x.Open("FaWiersz");
		x.Leaf("NrWierszaFa", l.nr);
		x.Leaf("UU_ID", l.uu_id);
		x.Leaf("P_6A", l.p6a);
		x.Leaf("P_7", l.p7);
		x.Leaf("Indeks", l.indeks);
		x.Leaf("GTIN", l.gtin);
		x.Leaf("PKWiU", l.pkwiu);
		x.Leaf("CN", l.cn);
		x.Leaf("PKOB", l.pkob);
		x.Leaf("P_8A", l.p8a);
		x.Leaf("P_8B", l.p8b);
		x.Leaf("P_9A", l.p9a);
		x.Leaf("P_9B", l.p9b);
		x.Leaf("P_10", l.p10);
		x.Leaf("P_11", l.p11);
		x.Leaf("P_11A", l.p11a);
		x.Leaf("P_11Vat", l.p11vat);
		x.Leaf("P_12", l.p12);
		x.Leaf("P_12_XII", l.p12_xii);
		x.Leaf("P_12_Zal_15", l.zal15);
		x.Leaf("KwotaAkcyzy", l.akcyza);
		x.Leaf("GTU", l.gtu);
		x.Leaf("Procedura", l.procedura);
		x.Leaf("KursWaluty", l.kurs);
		x.Leaf("StanPrzed", l.stan_przed);
		x.Close();
	}
	if (p.rozliczenie) {
		x.Open("Rozliczenie");
		for (auto &o : p.obciazenia) {
			x.Open("Obciazenia");
			x.Leaf("Kwota", o.amount);
			x.Leaf("Powod", o.reason);
			x.Close();
		}
		x.Leaf("SumaObciazen", p.suma_obciazen);
		for (auto &o : p.odliczenia) {
			x.Open("Odliczenia");
			x.Leaf("Kwota", o.amount);
			x.Leaf("Powod", o.reason);
			x.Close();
		}
		x.Leaf("SumaOdliczen", p.suma_odliczen);
		x.Leaf("DoZaplaty", p.do_zaplaty);
		x.Leaf("DoRozliczenia", p.do_rozliczenia);
		x.Close();
	}
	if (p.platnosc()) {
		x.Open("Platnosc");
		if (!p.zaplacono_date.empty()) {
			x.Leaf("Zaplacono", "1");
			x.Leaf("DataZaplaty", p.zaplacono_date);
		} else if (!p.partial_payments.empty()) {
			x.Leaf("ZnacznikZaplatyCzesciowej", p.partial_flag);
			for (auto &z : p.partial_payments) {
				x.Open("ZaplataCzesciowa");
				x.Leaf("KwotaZaplatyCzesciowej", z.amount);
				x.Leaf("DataZaplatyCzesciowej", z.date);
				Means(x, z.means);
				x.Close();
			}
		}
		if (!p.termin.empty() || !p.termin_ilosc.empty()) {
			x.Open("TerminPlatnosci");
			x.Leaf("Termin", p.termin);
			if (!p.termin_ilosc.empty()) {
				x.Open("TerminOpis");
				x.Leaf("Ilosc", p.termin_ilosc);
				x.Leaf("Jednostka", p.termin_jednostka);
				x.Leaf("ZdarzeniePoczatkowe", p.termin_zdarzenie);
				x.Close();
			}
			x.Close();
		}
		Means(x, p.means);
		for (auto &acc : p.accounts) {
			Account(x, "RachunekBankowy", acc);
		}
		for (auto &acc : p.factor_accounts) {
			Account(x, "RachunekBankowyFaktora", acc);
		}
		if (!p.skonto_warunki.empty()) {
			x.Open("Skonto");
			x.Leaf("WarunkiSkonta", p.skonto_warunki);
			x.Leaf("WysokoscSkonta", p.skonto_wysokosc);
			x.Close();
		}
		x.Leaf("LinkDoPlatnosci", p.link);
		x.Leaf("IPKSeF", p.ipksef);
		x.Close();
	}
	if (!p.umowa.empty() || !p.zamowienie.empty()) {
		x.Open("WarunkiTransakcji");
		if (!p.umowa.empty()) {
			x.Open("Umowy");
			x.Leaf("NrUmowy", p.umowa);
			x.Close();
		}
		if (!p.zamowienie.empty()) {
			x.Open("Zamowienia");
			x.Leaf("NrZamowienia", p.zamowienie);
			x.Close();
		}
		x.Close();
	}
	x.Close(); // Fa
	if (!p.stopka.empty()) {
		x.Open("Stopka");
		for (auto &s : p.stopka) {
			x.Open("Informacje");
			x.Leaf("StopkaFaktury", s);
			x.Close();
		}
		x.Close();
	}
	return x.Finish();
}

// ---- read-back self-check ----------------------------------------------------------------------------------------

//! Paths the self-check does not compare one by one (decision 1's table): compared by a check of their own, or
//! read back in another form.
bool NotComparedOneByOne(const std::string &pattern) {
	auto *r = KsefRuleFor(pattern);
	return !r || r->compare != KsefCompare::Exact;
}

//! A KOR as the reader types it (decision 3 after the crew's F1): P_15 below zero is a 381 with positive amounts,
//! else a 384 as written. A 384 adding up below zero reads back as a 381, a zero-sum 381 as a 384 (its amounts
//! written negated); both are the same invoice.
Invoice NormalisedKor(Invoice inv) {
	Decimal total;
	Decimal::Parse(inv.totals.tax_inclusive, total);
	if ((inv.type_code == "384" && total.IsNegative()) || (inv.type_code == "381" && total.IsZero())) {
		inv.type_code = inv.type_code == "384" ? "381" : "384";
		NegateKsefAmounts(inv);
	}
	return inv;
}

std::vector<Diagnostic> SelfCheck(const Invoice &completed, const KsefProjection &projection, const std::string &xml) {
	std::vector<Diagnostic> problems;
	auto internal = [&](const std::string &at, const std::string &what) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = Severity::Error;
		d.rule = "write.internal";
		d.location = at;
		d.message = "the written FA(3) file does not read back as written: " + what +
		            "; this is a bug in erpl_edi, please report it";
		problems.push_back(std::move(d));
	};
	ParseContext ctx;
	std::vector<Diagnostic> found;
	Invoice back;
	XmlDocument doc;
	try {
		doc = ParseXml(ByteView(reinterpret_cast<const uint8_t *>(xml.data()), xml.size()), ctx);
		back = MapKsefInvoice(doc, found);
	} catch (EdiError &e) {
		internal("", e.diag.message);
		return problems;
	}
	// each bucket as written against what the VAT breakdown puts into it (decision 4; ADR 0005 decision 8): totals
	// that still match do not excuse an amount in the wrong bucket
	if (projection.kind != "ROZ") {
		static const char *const NS = "http://crd.gov.pl/wzor/2025/06/25/13775/";
		auto *fa = doc.root.child(NS, "Fa");
		auto text = [&](const char *name) {
			auto *n = name && fa ? fa->child(NS, name) : nullptr;
			return n ? n->text : std::string();
		};
		for (int b = 0; b < KSEF_BUCKETS; b++) {
			auto &want = projection.expected_buckets[b];
			auto &names = KsefBucket(b);
			const std::pair<const char *, std::string> parts[] = {{names.taxable, want.taxable}, {names.tax, want.tax}};
			for (auto &part : parts) {
				if (!part.first) {
					continue;
				}
				auto have = text(part.first);
				Decimal dw, dh;
				bool equal = want.used ? (Decimal::Parse(part.second, dw) && Decimal::Parse(have, dh) && dw == dh) || part.second == have
				                       : have.empty();
				if (!equal) {
					internal("vat_breakdown", std::string(part.first) + " is written as '" + BoundedSnippet(have) +
					                              "' but the VAT breakdown puts '" + part.second + "' into it");
				}
			}
		}
	}
	for (auto &d : found) {
		if (d.rule == "map.totals" || d.rule == "map.converted_kept" || d.rule == "map.value") {
			internal(d.location, d.message + " [" + d.rule + "]");
		}
	}
	std::map<std::string, std::string> expected, got;
	Invoice a = NormalisedKor(completed);
	VisitInvoiceStrings(a, [&](const std::string &path, std::string &value) { expected[path] = value; });
	VisitInvoiceStrings(back, [&](const std::string &path, std::string &value) { got[path] = value; });
	auto under_dropped = [&](const std::string &path) {
		for (auto &d : projection.dropped) {
			if (path.compare(0, d.size(), d) == 0 && (path.size() == d.size() || path[d.size()] == '.' || path[d.size()] == '[')) {
				return true;
			}
		}
		return false;
	};
	// FA(3) flags are 1 or absent: an explicit false reads back as absent (crew F5)
	auto same = [](const std::string &x, const std::string &y) {
		Decimal dx, dy;
		return x == y || (x == "false" && y.empty()) || (Decimal::Parse(x, dx) && Decimal::Parse(y, dy) && dx == dy);
	};
	for (auto &e : expected) {
		auto &path = e.first;
		if (e.second.empty() || !projection.carried.count(path) || projection.excused.count(path) ||
		    NotComparedOneByOne(KsefPattern(path)) || under_dropped(path)) {
			continue;
		}
		auto it = got.find(path);
		auto have = it == got.end() ? std::string() : it->second;
		if (!same(e.second, have)) {
			internal(path, path + " is '" + BoundedSnippet(e.second) + "' but reads back as '" + BoundedSnippet(have) + "'");
		}
	}
	// the sums the buckets carry (decision 4), and what Rozliczenie carries
	const std::pair<const char *, std::string Totals::*> TOTALS[] = {{"totals.tax_inclusive", &Totals::tax_inclusive},
	                                                                 {"totals.tax_exclusive", &Totals::tax_exclusive},
	                                                                 {"totals.prepaid", &Totals::prepaid},
	                                                                 {"totals.payable", &Totals::payable},
	                                                                 {"totals.tax_in_tax_currency", &Totals::tax_in_tax_currency}};
	for (auto &t : TOTALS) {
		auto &want = a.totals.*t.second;
		auto &have = back.totals.*t.second;
		if (!want.empty() && !same(want, have)) {
			internal(t.first, std::string(t.first) + " is '" + want + "' but reads back as '" + have + "'");
		}
	}
	// the paths with a comparison of their own (decision 1's table, crew F9)
	auto idx = [](const std::string &p, size_t i) { return p + "[" + std::to_string(i + 1) + "]"; };
	auto nrrb = [](const PaymentAccount &x) { return x.iban.empty() ? x.account_number : x.iban; };
	auto accounts = [&](const std::vector<PaymentAccount> &want, const std::vector<PaymentAccount> &have, const char *at) {
		for (size_t i = 0; i < want.size(); i++) {
			auto w = nrrb(want[i]), h = i < have.size() ? nrrb(have[i]) : std::string();
			auto field = idx(at, i) + (want[i].iban.empty() ? ".account_number" : ".iban");
			if (w != h && !under_dropped(field)) {
				internal(field, field + " is '" + BoundedSnippet(w) + "' but NrRB reads back as '" + BoundedSnippet(h) + "'");
			}
		}
	};
	accounts(a.payment.accounts, back.payment.accounts, "payment.accounts");
	accounts(a.ksef.payment.factor_accounts, back.ksef.payment.factor_accounts, "ksef.payment.factor_accounts");
	for (size_t i = 0; i < a.lines.size() && i < back.lines.size(); i++) {
		auto at = idx("lines", i);
		auto &want = a.lines[i];
		auto &have = back.lines[i];
		// the bucket stands for category, supply and oss (K services read back as AE, both np II)
		int bw = KsefLineBucket(a, want), bh = KsefLineBucket(back, have);
		if (bw >= 0 && bw != bh) {
			internal(at + ".vat.category", at + " is in bucket " + KsefBucket(bw).taxable + " but reads back in " +
			                                   (bh >= 0 ? KsefBucket(bh).taxable : "none"));
		}
		if (i < projection.lines.size()) {
			auto &out = projection.lines[i];
			const std::pair<const char *, const std::string *> schemes[] = {{"PKWiU", &out.pkwiu}, {"CN", &out.cn}, {"PKOB", &out.pkob}};
			for (auto &sc : schemes) {
				if (sc.second->empty()) {
					continue;
				}
				bool found = std::any_of(have.item.classifications.begin(), have.item.classifications.end(),
				                         [&](const Classification &c) { return c.scheme == sc.first && c.id == *sc.second; });
				if (!found) {
					internal(at + ".item.classifications", std::string(sc.first) + " " + BoundedSnippet(*sc.second) +
					                                           " does not read back");
				}
			}
		}
		if (!want.price.base_unit.empty() && projection.carried.count(at + ".price.base_unit") && have.unit != want.price.base_unit) {
			internal(at + ".price.base_unit", "the base unit " + BoundedSnippet(want.price.base_unit) +
			                                      " (the line's unit) reads back as " + BoundedSnippet(have.unit));
		}
	}
	if (back.lines.size() != completed.lines.size() || back.allowances_charges.size() != completed.allowances_charges.size()) {
		internal("lines", std::to_string(completed.lines.size()) + " lines and " +
		                      std::to_string(completed.allowances_charges.size()) + " allowances or charges read back as " +
		                      std::to_string(back.lines.size()) + " and " + std::to_string(back.allowances_charges.size()));
	}
	return problems;
}

} // namespace

std::string SerialiseKsef(const KsefProjection &projection) {
	return Serialise(projection);
}

std::vector<Diagnostic> KsefReadBackCheck(const Invoice &completed, const KsefProjection &projection, const std::string &xml) {
	return SelfCheck(completed, projection, xml);
}

namespace {

using Cls = KsefPathClass;
using Cmp = KsefCompare;

//! One party's fields: what FA(3) has of a party (`written` ones), the rest not carried, each its own drop entry.
void Party(std::vector<KsefPathRule> &out, const char *prefix, Cls has, std::vector<std::string> written,
           std::vector<std::string> conditional = {}) {
	static const char *const FIELDS[] = {"name", "trading_name", "ids", "legal_id", "vat_id", "tax_number", "legal_info",
	                                     "electronic_address", "address.lines", "address.city", "address.postcode",
	                                     "address.subdivision", "address.country", "contact.name", "contact.phone",
	                                     "contact.email"};
	static std::deque<std::string> names; // the patterns live as long as the table (a deque never moves them)
	for (auto *f : FIELDS) {
		names.push_back(std::string(prefix) + "." + f);
		const char *pattern = names.back().c_str();
		std::string field = f;
		bool is_written = std::find(written.begin(), written.end(), field) != written.end();
		bool is_conditional = std::find(conditional.begin(), conditional.end(), field) != conditional.end();
		// the address lines, city, postcode and subdivision are AdresL1/AdresL2 (decision 2): not compared one by one
		auto cmp = field.compare(0, 8, "address.") == 0 && field != "address.country" ? Cmp::Excused : Cmp::Exact;
		if (is_conditional) {
			out.push_back({pattern, Cls::Conditional, true, cmp});
		} else if (is_written) {
			out.push_back({pattern, has, false, cmp});
		} else {
			out.push_back({pattern, Cls::NotCarried, true, Cmp::Excused});
		}
	}
}

std::vector<KsefPathRule> BuildRules() {
	static const std::vector<std::string> ADDRESS = {"address.lines", "address.city", "address.postcode",
	                                                 "address.subdivision", "address.country"};
	auto with = [](std::vector<std::string> a, std::vector<std::string> b) {
		a.insert(a.end(), b.begin(), b.end());
		return a;
	};
	std::vector<KsefPathRule> r = {
	    // header and references
	    {"specification_id", Cls::Routing, false, Cmp::Excused},
	    {"business_process", Cls::Routing, false, Cmp::Excused},
	    {"envelope", Cls::Routing, false, Cmp::Excused},
	    {"type_code", Cls::Written, false, Cmp::Exact}, // compared after the KOR normalisation (decision 3)
	    {"number", Cls::Written, false, Cmp::Exact},
	    {"issue_date", Cls::Written, false, Cmp::Exact},
	    {"due_date", Cls::Written, false, Cmp::Exact},
	    {"tax_point_date", Cls::NotCarried, true, Cmp::Excused},
	    {"tax_point_code", Cls::NotCarried, true, Cmp::Excused},
	    {"period_start", Cls::Conditional, false, Cmp::Exact}, // OkresFa, unless delivery.date is P_6
	    {"period_end", Cls::Conditional, false, Cmp::Exact},
	    {"currency", Cls::Written, false, Cmp::Exact},
	    {"tax_currency", Cls::Conditional, false, Cmp::Excused}, // another currency: P_14_xW are in PLN
	    {"buyer_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"purchase_order_reference", Cls::Written, false, Cmp::Exact},
	    {"sales_order_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"contract_reference", Cls::Written, false, Cmp::Exact},
	    {"project_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"tender_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"despatch_advice_reference", Cls::Written, false, Cmp::Exact},
	    {"receiving_advice_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"buyer_accounting_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"invoiced_object", Cls::NotCarried, true, Cmp::Excused},
	    {"preceding_invoices", Cls::Conditional, true, Cmp::Exact}, // a KOR's DaneFaKorygowanej
	    {"notes", Cls::Written, false, Cmp::Exact},
	    {"attachments", Cls::NotCarried, true, Cmp::Excused},
	    {"payee", Cls::NotCarried, true, Cmp::Excused}, // a factor is other_parties role 1 (Podmiot3), not BG-10
	    {"other_parties", Cls::Conditional, true, Cmp::Exact}, // Podmiot3 / PodmiotUpowazniony, in a role FA(3) has
	    {"delivery.date", Cls::Written, false, Cmp::Exact},
	    {"delivery.party", Cls::NotCarried, true, Cmp::Excused},
	    // payment (decision 8)
	    {"payment.means_code", Cls::Written, false, Cmp::Excused}, // 58 is written 6 and reads back 30
	    {"payment.means_text", Cls::Written, false, Cmp::Excused},
	    {"payment.reference", Cls::NotCarried, true, Cmp::Excused},
	    {"payment.accounts[].iban", Cls::Written, false, Cmp::Own}, // NrRB: an IBAN or another account number
	    {"payment.accounts[].account_number", Cls::Written, false, Cmp::Own},
	    {"payment.accounts[].bic", Cls::Written, false, Cmp::Exact},
	    {"payment.accounts[].name", Cls::Written, false, Cmp::Exact},
	    {"payment.card", Cls::NotCarried, true, Cmp::Excused},
	    {"payment.mandate", Cls::NotCarried, true, Cmp::Excused},
	    {"payment.terms", Cls::Written, false, Cmp::Exact}, // TerminOpis, or a note erpl-edi:v1:BT-20
	    // document allowances and charges: lines with a marker (decision 5)
	    {"allowances_charges", Cls::Written, false, Cmp::Exact},
	    // the buckets and P_15 (decision 4)
	    {"vat_breakdown", Cls::Derived, false, Cmp::Own},
	    {"totals", Cls::Derived, false, Cmp::Own},
	    {"totals.rounding", Cls::NotCarried, true, Cmp::Excused},
	    // lines
	    {"lines[].id", Cls::Written, false, Cmp::Exact},
	    {"lines[].parent_line_id", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].notes", Cls::Written, false, Cmp::Exact},
	    {"lines[].quantity", Cls::Written, false, Cmp::Exact},
	    {"lines[].unit", Cls::Written, false, Cmp::Exact},
	    {"lines[].net_amount", Cls::Written, false, Cmp::Exact},
	    {"lines[].purchase_order_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].purchase_order_line_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].despatch_advice_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].buyer_accounting_reference", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].invoiced_object", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].period_start", Cls::Conditional, true, Cmp::Exact}, // P_6A when it is the period's last day too
	    {"lines[].period_end", Cls::Conditional, true, Cmp::Exact},
	    {"lines[].price.net", Cls::Written, false, Cmp::Exact},
	    {"lines[].price.gross", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].price.discount", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].price.base_quantity", Cls::Written, false, Cmp::Exact},
	    {"lines[].price.base_unit", Cls::Conditional, true, Cmp::Own}, // when it is the line's unit
	    {"lines[].vat.category", Cls::Written, false, Cmp::Own},      // the line's bucket
	    {"lines[].vat.rate", Cls::Written, false, Cmp::Exact},
	    {"lines[].item.name", Cls::Written, false, Cmp::Exact},
	    {"lines[].item.description", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].item.seller_item_id", Cls::Written, false, Cmp::Exact},
	    {"lines[].item.buyer_item_id", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].item.standard_id", Cls::Conditional, true, Cmp::Exact}, // GTIN (scheme 0160)
	    {"lines[].item.origin_country", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].item.classifications", Cls::Conditional, true, Cmp::Own}, // one PKWiU, CN, PKOB without a version
	    {"lines[].item.attributes", Cls::NotCarried, true, Cmp::Excused},
	    {"lines[].allowances_charges", Cls::Conditional, true, Cmp::Exact}, // P_10; a line charge has no place
	    {"lines[].allowances_charges[].vat_category", Cls::Conditional, false, Cmp::Excused}, // the line's VAT
	    {"lines[].allowances_charges[].vat_rate", Cls::Conditional, false, Cmp::Excused},
	    {"lines[].ksef", Cls::Written, false, Cmp::Exact},
	    {"lines[].ksef.supply", Cls::Written, false, Cmp::Own}, // the line's bucket
	    {"lines[].ksef.oss", Cls::Written, false, Cmp::Own},
	    // ksef (decision 9)
	    {"ksef", Cls::Written, false, Cmp::Exact},
	    {"ksef.annotations.new_transport", Cls::Conditional, true, Cmp::Exact}, // true: no columns for the details
	    {"ksef.correction", Cls::Conditional, true, Cmp::Exact},                // a KOR's
	    {"ksef.advance.partial", Cls::Conditional, false, Cmp::Exact},          // ZAL
	    {"ksef.advance.vat", Cls::Conditional, false, Cmp::Own},                // ROZ: the buckets
	    {"ksef.remaining", Cls::Conditional, false, Cmp::Own},                  // ROZ: the buckets
	    {"ksef.vat_pln", Cls::Conditional, false, Cmp::Own},                    // another currency: P_14_xW
	    {"ksef.exchange_rate", Cls::Conditional, true, Cmp::Exact},             // another currency, or ZAL
	    {"ksef.payment.partial[].means", Cls::Written, false, Cmp::Excused},
	    {"ksef.payment.factor_accounts[].iban", Cls::Written, false, Cmp::Own},
	    {"ksef.payment.factor_accounts[].account_number", Cls::Written, false, Cmp::Own},
	};
	// Podmiot1, Podmiot2, PodmiotUpowazniony (tax representative), Podmiot3 (decision 7)
	Party(r, "seller", Cls::Written, with(ADDRESS, {"name", "vat_id", "tax_number", "legal_info", "contact.phone", "contact.email"}));
	Party(r, "buyer", Cls::Written, with(ADDRESS, {"name", "vat_id", "contact.phone", "contact.email"}), {});
	for (auto &x : r) { // the NIP or NrID of a buyer without a VAT id
		if (std::string(x.pattern) == "buyer.tax_number") {
			x = {x.pattern, Cls::Conditional, false, Cmp::Exact};
		}
	}
	Party(r, "tax_representative", Cls::Written,
	      with(ADDRESS, {"name", "vat_id", "tax_number", "contact.phone", "contact.email"}));
	Party(r, "other_parties[].party", Cls::Conditional,
	      with(ADDRESS, {"name", "vat_id", "tax_number", "contact.phone", "contact.email"}), {"ids"}); // ids: IDWew
	return r;
}

bool Covers(const std::string &rule, const std::string &pattern) {
	return pattern.compare(0, rule.size(), rule) == 0 &&
	       (pattern.size() == rule.size() || pattern[rule.size()] == '.' || pattern[rule.size()] == '[');
}

} // namespace

const std::vector<KsefPathRule> &KsefPathRules() {
	static const std::vector<KsefPathRule> rules = BuildRules();
	return rules;
}

const KsefPathRule *KsefRuleFor(const std::string &pattern) {
	const KsefPathRule *best = nullptr;
	for (auto &r : KsefPathRules()) {
		size_t n = std::char_traits<char>::length(r.pattern);
		if (Covers(r.pattern, pattern) && (!best || n > std::char_traits<char>::length(best->pattern))) {
			best = &r;
		}
	}
	return best;
}

const KsefPathRule *KsefDropRuleFor(const std::string &pattern) {
	const KsefPathRule *best = nullptr;
	for (auto &r : KsefPathRules()) {
		size_t n = std::char_traits<char>::length(r.pattern);
		if (r.droppable && Covers(r.pattern, pattern) && (!best || n > std::char_traits<char>::length(best->pattern))) {
			best = &r;
		}
	}
	return best;
}

const char *ToString(KsefPathClass c) {
	switch (c) {
	case KsefPathClass::Written:
		return "written";
	case KsefPathClass::Conditional:
		return "conditional";
	case KsefPathClass::Derived:
		return "derived";
	case KsefPathClass::Routing:
		return "routing";
	case KsefPathClass::NotCarried:
		return "not_carried";
	}
	return "";
}

const std::vector<std::string> &KsefDroppablePaths() {
	static const std::vector<std::string> paths = [] {
		std::vector<std::string> out;
		for (auto &r : KsefPathRules()) {
			if (r.droppable) {
				out.push_back(r.pattern);
			}
		}
		return out;
	}();
	return paths;
}

bool KsefDroppable(const std::string &path) {
	auto &all = KsefDroppablePaths();
	return std::find(all.begin(), all.end(), path) != all.end();
}

bool ValidNip(const std::string &nip) {
	static const int WEIGHTS[] = {6, 5, 7, 2, 3, 4, 5, 6, 7};
	if (nip.size() != 10 || nip.find_first_not_of("0123456789") != std::string::npos) {
		return false;
	}
	// TNrNIP: [1-9]((\d[1-9])|([1-9]\d))\d{7}
	if (nip[0] == '0' || (nip[1] == '0' && nip[2] == '0')) {
		return false;
	}
	int sum = 0;
	for (int i = 0; i < 9; i++) {
		sum += WEIGHTS[i] * (nip[i] - '0');
	}
	return sum % 11 == nip[9] - '0'; // a remainder of 10 is no check digit: such a number is never issued
}

WriteOutcome WriteKsefInvoice(Invoice inv, const WriteRequest &request, const KsefOptions &options) {
	WriteOutcome r;
	// envelope is provenance, like profile (ADR 0011 decision 9): not checked, written or reported; the outcome keeps it
	Envelope provenance = std::move(inv.envelope);
	inv.envelope = Envelope();
	auto fail = [&](const char *rule, const std::string &at, const std::string &message) {
		Diagnostic d;
		d.kind = DiagKind::Write;
		d.severity = Severity::Error;
		d.rule = rule;
		d.location = at;
		d.message = message;
		r.problems.push_back(std::move(d));
	};
	auto errors = [&]() {
		return std::any_of(r.problems.begin(), r.problems.end(), [](const Diagnostic &d) { return d.severity == Severity::Error; });
	};
	if (request.format != WriteFormat::Ksef) {
		fail("write.usage", "", "WriteKsefInvoice writes ksef");
		return r;
	}
	for (auto &d : options.drop) {
		if (!KsefDroppable(d)) {
			fail("write.usage", "drop", "'" + BoundedSnippet(d) + "' is not a path drop can name (one FA(3) has no place for)");
		}
	}
	if (errors()) {
		return r;
	}
	r.problems = CompleteInvoice(inv, request);
	if (errors()) {
		return r;
	}
	auto projection = ProjectKsef(inv, options, request.allow_lossy, r.problems);
	if (errors()) {
		return r;
	}
	auto xml = Serialise(projection);
	ParseContext ctx;
	auto doc = ParseXml(ByteView(reinterpret_cast<const uint8_t *>(xml.data()), xml.size()), ctx);
	if (auto *schema = xsd::FindSchema("ksef-fa3")) {
		for (auto &v : xsd::Validate(doc, *schema, ctx)) {
			fail("write.schema", v.location,
			     "the written document breaks the FA(3) schema: " + v.message + " [" + v.rule +
			         "]; this is a bug in erpl_edi, please report it");
		}
	} else {
		fail("write.schema", "", "no schema to check the written document against (ksef-fa3)");
	}
	if (errors()) {
		return r;
	}
	auto check = SelfCheck(inv, projection, xml);
	r.problems.insert(r.problems.end(), check.begin(), check.end());
	if (errors()) {
		return r;
	}
	r.payload = std::move(xml);
	r.dropped = std::move(projection.dropped);
	r.invoice = std::move(inv);
	r.invoice.envelope = std::move(provenance);
	return r;
}

} // namespace edi
