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

//! Paths the self-check does not compare one by one: the buckets are compared as totals (decision 4), and these
//! read back in another place or form (K services as AE, an IBAN-shaped account number, a line's base unit).
bool ComparedAsTotal(const std::string &pattern) {
	static const char *const PREFIXES[] = {"vat_breakdown", "totals.", "ksef.vat_pln", "ksef.remaining", "ksef.advance.vat",
	                                       "lines[].ksef.supply", "lines[].ksef.oss", "lines[].vat.category",
	                                       "lines[].item.classifications", "lines[].price.base_unit",
	                                       "lines[].allowances_charges[].vat_", "tax_currency",
	                                       "payment.accounts[].iban", "payment.accounts[].account_number",
	                                       "ksef.payment.factor_accounts[].iban",
	                                       "ksef.payment.factor_accounts[].account_number"};
	return std::any_of(std::begin(PREFIXES), std::end(PREFIXES),
	                   [&](const char *p) { return pattern.compare(0, std::char_traits<char>::length(p), p) == 0; });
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
		    ComparedAsTotal(KsefPattern(path)) || under_dropped(path)) {
			continue;
		}
		auto it = got.find(path);
		auto have = it == got.end() ? std::string() : it->second;
		if (!same(e.second, have)) {
			internal(path, path + " is '" + BoundedSnippet(e.second) + "' but reads back as '" + BoundedSnippet(have) + "'");
		}
	}
	// the sums the buckets carry (decision 4)
	const std::pair<const char *, std::string Totals::*> TOTALS[] = {{"totals.tax_inclusive", &Totals::tax_inclusive},
	                                                                 {"totals.payable", &Totals::payable},
	                                                                 {"totals.tax_in_tax_currency", &Totals::tax_in_tax_currency}};
	for (auto &t : TOTALS) {
		auto &want = a.totals.*t.second;
		auto &have = back.totals.*t.second;
		if (!want.empty() && !same(want, have)) {
			internal(t.first, std::string(t.first) + " is '" + want + "' but reads back as '" + have + "'");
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

const std::vector<std::string> &KsefDroppablePaths() {
	static const std::vector<std::string> paths {
	    "buyer_reference", "specification_id", "business_process", "tax_point_date", "tax_point_code",
	    "sales_order_reference", "project_reference", "tender_reference", "receiving_advice_reference",
	    "buyer_accounting_reference", "invoiced_object", "seller.trading_name", "seller.ids", "seller.legal_id",
	    "seller.electronic_address", "seller.contact.name", "buyer.trading_name", "buyer.ids", "buyer.legal_id",
	    "buyer.electronic_address", "buyer.contact.name", "buyer.legal_info", "payee", "tax_representative",
	    "other_parties", "delivery.party", "payment.reference", "payment.card", "payment.mandate", "payment.terms",
	    "attachments", "totals.rounding", "preceding_invoices", "ksef.exchange_rate", "ksef.annotations.new_transport",
	    "ksef.advance.invoices", "ksef.correction", "lines[].item.description", "lines[].item.buyer_item_id",
	    "lines[].item.origin_country", "lines[].item.attributes", "lines[].item.classifications",
	    "lines[].item.standard_id", "lines[].price.gross", "lines[].price.discount", "lines[].price.base_unit",
	    "lines[].allowances_charges", "lines[].period_start", "lines[].period_end", "lines[].purchase_order_reference",
	    "lines[].purchase_order_line_reference", "lines[].despatch_advice_reference",
	    "lines[].buyer_accounting_reference", "lines[].invoiced_object", "lines[].parent_line_id",
	    "lines[].ksef.exchange_rate"};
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
	return r;
}

// test scaffolding: the table comes with the feature commit
const std::vector<KsefPathRule> &KsefPathRules() {
	static const std::vector<KsefPathRule> none;
	return none;
}
const KsefPathRule *KsefRuleFor(const std::string &) {
	static const KsefPathRule none {"", KsefPathClass::Written, false, KsefCompare::Exact};
	return &none;
}
const KsefPathRule *KsefDropRuleFor(const std::string &) {
	return nullptr;
}
const char *ToString(KsefPathClass) {
	return "";
}

} // namespace edi
