// KSeF FA(3) -> canonical invoice (ADR 0009 decisions 1-4, 7-9). Reads only from the ordered XmlDocument.
//
// FA(3) is not EN 16931: VAT is reported per rate bucket (P_13_x/P_14_x), corrections (KOR) carry signed differences,
// annotations have no EN 16931 term and there are no document-level allowances. The mapping:
//   - buckets -> vat_breakdown (decision 4, read in reverse); a bucket's rate comes from its lines' P_12, else (ZAL)
//     from Zamowienie/P_12Z, else from P_14/P_13 against the bucket's allowed rates; when none decides, map.ksef_rate;
//   - KOR with P_15 < 0 -> 381 with every amount negated, else (zero too) 384 as written; before-correction lines (StanPrzed)
//     are removed (quantity and net negated), so the lines add up to the buckets (decision 3);
//   - ROZ: vat_breakdown from the lines (full value), the buckets go to ksef.remaining, prepaid = full gross - P_15;
//   - FA(3) data without an EN 16931 term -> Invoice::ksef and the nested ksef fields (decision 9);
//   - elements without a column stay in raw, said once per element as Info map.not_carried.
// Amounts are copied as written (the SQL layer reports a value that is not a number, map.value).

#include "edi_decimal.hpp"
#include "edi_map.hpp"
#include "edi_project_ksef.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

namespace edi {
namespace {

const char *const FA3_NS = "http://crd.gov.pl/wzor/2025/06/25/13775/";
const char *const PREPAID_REASON = "Zap\xC5\x82" "acono wcze\xC5\x9Bniej (BT-113)"; // "Zapłacono wcześniej (BT-113)"

std::string Trim(const std::string &s) {
	size_t b = 0, e = s.size();
	auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
	while (b < e && ws(s[b])) {
		b++;
	}
	while (e > b && ws(s[e - 1])) {
		e--;
	}
	return s.substr(b, e - b);
}

//! A decimal string with its sign flipped, digits kept as written. Zero and text that is not a number stay.
std::string Neg(const std::string &s) {
	Decimal d;
	if (s.empty() || !Decimal::Parse(s, d) || d.IsZero()) {
		return s;
	}
	return s[0] == '-' ? s.substr(1) : s[0] == '+' ? "-" + s.substr(1) : "-" + s;
}

bool Dec(const std::string &s, Decimal &d) {
	return !s.empty() && Decimal::Parse(s, d);
}

Decimal Cent() {
	Decimal c;
	Decimal::Parse("0.01", c);
	return c;
}

std::string Flag(const std::string &v) { // etd:TWybor1_2: 1 yes, 2 no
	return v == "1" ? "true" : v == "2" ? "false" : std::string();
}

bool IsDigits(const std::string &s, size_t b, size_t e) {
	if (b >= e || e > s.size()) {
		return false;
	}
	for (size_t i = b; i < e; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
	}
	return true;
}

//! A VAT bucket of Fa (decision 4) and what it means in EN 16931 terms.
struct Bucket {
	const char *taxable; // P_13_x
	const char *tax;     // P_14_x, nullptr for buckets without tax
	const char *tax_pln; // P_14_xW
	const char *category;
	const char *fixed_rate; // the EN 16931 rate when the bucket fixes it ("" for O), nullptr when the lines give it
	std::vector<const char *> rates; // the P_12 values of the bucket
};

const Bucket BUCKETS[] = {
    {"P_13_1", "P_14_1", "P_14_1W", "S", nullptr, {"23", "22"}},
    {"P_13_2", "P_14_2", "P_14_2W", "S", nullptr, {"8", "7"}},
    {"P_13_3", "P_14_3", "P_14_3W", "S", nullptr, {"5"}},
    {"P_13_4", "P_14_4", "P_14_4W", "S", nullptr, {"4", "3"}},
    {"P_13_5", "P_14_5", nullptr, "S", nullptr, {}}, // OSS: the rate is P_12_XII
    {"P_13_6_1", nullptr, nullptr, "Z", "0", {"0 KR"}},
    {"P_13_6_2", nullptr, nullptr, "K", "0", {"0 WDT"}},
    {"P_13_6_3", nullptr, nullptr, "G", "0", {"0 EX"}},
    {"P_13_7", nullptr, nullptr, "E", "0", {"zw"}},
    {"P_13_8", nullptr, nullptr, "O", "", {"np I"}},
    {"P_13_9", nullptr, nullptr, "AE", "0", {"np II"}},
    {"P_13_10", nullptr, nullptr, "AE", "0", {"oo"}},
    {"P_13_11", nullptr, nullptr, "E", "0", {}}, // margin scheme: no P_12 on the lines
};
constexpr int BUCKET_OSS = 4, BUCKET_EXEMPT = 8, BUCKET_WDT = 6, BUCKET_NP2 = 10, BUCKET_MARGIN = 12;
constexpr int BUCKET_COUNT = int(sizeof(BUCKETS) / sizeof(BUCKETS[0]));

//! Index into BUCKETS for a line's P_12 / P_12_XII; -1 when the P_12 value is unknown. A line with neither is a
//! margin-scheme line.
int BucketOfLine(const std::string &p12, const std::string &p12_xii) {
	if (p12.empty()) {
		return p12_xii.empty() ? BUCKET_MARGIN : BUCKET_OSS;
	}
	for (int b = 0; b < BUCKET_COUNT; b++) {
		for (auto *r : BUCKETS[b].rates) {
			if (p12 == r) {
				return b;
			}
		}
	}
	return -1;
}

//! UNTDID 3035 for the Podmiot3 roles that have one we can name with certainty, as the CII reader uses them: 5 invoice
//! issuer (II), 6 payer (PR). The other roles (factor, recipient, original entity, additional buyer, JST and VAT group
//! members, employee) are KSEF-<n>; their number is in ksef.role_code.
std::string RoleOf(const std::string &rola) {
	if (rola == "5") {
		return "II";
	}
	if (rola == "6") {
		return "PR";
	}
	return "KSEF-" + rola;
}

//! FormaPlatnosci -> UNCL 4461 (decision 8, read side). 3 voucher and 5 credit have no code: their Polish name.
void MeansOf(const std::string &forma, std::string &code, std::string &text) {
	static const std::pair<const char *, const char *> CODES[] = {{"1", "10"}, {"2", "48"}, {"4", "20"}, {"6", "30"}, {"7", "68"}};
	for (auto &c : CODES) {
		if (forma == c.first) {
			code = c.second;
			return;
		}
	}
	text = forma == "3" ? "Bon" : forma == "5" ? "Kredyt" : forma;
}

//! xsd:dateTime -> "YYYY-MM-DD HH:MM:SS[.ffffff]" in UTC. Text that is not one is kept (the SQL layer says so).
std::string Utc(const std::string &s) {
	if (s.size() < 19 || s[10] != 'T' || !IsDigits(s, 0, 4) || !IsDigits(s, 5, 7) || !IsDigits(s, 8, 10) ||
	    !IsDigits(s, 11, 13) || !IsDigits(s, 14, 16) || !IsDigits(s, 17, 19) || s.compare(11, 2, "24") >= 0 ||
	    s.compare(14, 2, "60") >= 0 || s.compare(5, 2, "01") < 0 || s.compare(5, 2, "12") > 0 ||
	    s.compare(8, 2, "01") < 0 || s.compare(8, 2, "31") > 0) {
		return s; // the SQL layer reports text that is not a timestamp
	}
	std::string date = s.substr(0, 10), time = s.substr(11, 8), frac;
	size_t i = 19;
	if (i < s.size() && s[i] == '.') {
		size_t j = i + 1;
		while (j < s.size() && s[j] >= '0' && s[j] <= '9') {
			j++;
		}
		frac = s.substr(i, std::min<size_t>(j - i, 7)); // microseconds at most
		i = j;
	}
	std::string zone = s.substr(i);
	int offset = 0; // minutes east of UTC
	if (zone.size() == 6 && (zone[0] == '+' || zone[0] == '-') && zone[3] == ':' && IsDigits(zone, 1, 3) &&
	    IsDigits(zone, 4, 6) && zone.compare(1, 2, "14") <= 0 && zone.compare(4, 2, "60") < 0) {
		offset = (std::stoi(zone.substr(1, 2)) * 60 + std::stoi(zone.substr(4, 2))) * (zone[0] == '-' ? -1 : 1);
	} else if (!zone.empty() && zone != "Z") {
		return s;
	}
	if (!offset) {
		return date + " " + time + frac;
	}
	// shift by whole minutes, across days (civil-date arithmetic, H. Hinnant)
	int y = std::stoi(date.substr(0, 4)), mo = std::stoi(date.substr(5, 2)), d = std::stoi(date.substr(8, 2));
	int minutes = std::stoi(time.substr(0, 2)) * 60 + std::stoi(time.substr(3, 2)) - offset;
	y -= mo <= 2;
	int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
	int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	int days = era * 146097 + (yoe * 365 + yoe / 4 - yoe / 100 + doy) - 719468;
	while (minutes < 0) {
		minutes += 1440;
		days--;
	}
	days += minutes / 1440;
	minutes %= 1440;
	int z = days + 719468;
	era = (z >= 0 ? z : z - 146096) / 146097;
	int doe = z - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int mp = (5 * doy + 2) / 153, dd = doy - (153 * mp + 2) / 5 + 1, mm = mp + (mp < 10 ? 3 : -9);
	char buf[40];
	snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%s", yoe + era * 400 + (mm <= 2), mm, dd, minutes / 60,
	         minutes % 60, time.substr(6, 2).c_str());
	return buf + frac;
}

class Mapper {
public:
	Mapper(const XmlNode &root, std::vector<Diagnostic> &warnings, const ParseContext *cancel)
	    : root_(root), warnings_(warnings), cancel_(cancel) {}

	Invoice Run() {
		Invoice inv;
		auto *fa = C(&root_, "Fa");
		Header(inv, fa);
		Parties(inv);
		Lines(inv, fa);
		Buckets(inv, fa);
		Settlement(inv, fa);
		PaymentOf(inv, fa);
		References(inv, fa);
		Footer(inv);
		Signs(inv);
		Converted(inv);
		NotCarried();
		return inv;
	}

private:
	const XmlNode &root_;
	std::vector<Diagnostic> &warnings_;
	const ParseContext *cancel_;
	std::map<std::string, size_t> not_carried_; // element path -> count
	std::string kind_;
	bool kor_ = false, roz_ = false;
	std::vector<int> line_bucket_;       // per model line
	std::vector<std::string> line_rate_; // P_12 / P_12_XII per model line

	// ---- access -------------------------------------------------------------------------------------------------
	const XmlNode *C(const XmlNode *p, const char *local) const {
		return p ? p->child(FA3_NS, local) : nullptr;
	}
	std::vector<const XmlNode *> All(const XmlNode *p, const char *local) const {
		return p ? p->children_named(FA3_NS, local) : std::vector<const XmlNode *>();
	}
	std::string T(const XmlNode *p, const char *local) const {
		auto *n = C(p, local);
		return n ? Trim(n->text) : std::string();
	}

	void Warn(const std::string &loc, const std::string &msg, const char *rule, Severity sev = Severity::Warning) {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = sev;
		d.location = "/Faktura" + loc;
		d.rule = rule;
		d.message = msg;
		warnings_.push_back(std::move(d));
	}
	void Once(std::string &field, const std::string &value, const char *name, const std::string &loc) {
		if (!TakeOnce(field, value)) {
			Warn(loc, std::string(name) + REPEATED, "map.repeated");
		}
	}
	//! Elements without a column: counted, said once each at the end (Info map.not_carried).
	void Keep(const XmlNode *p, const char *local, const std::string &where) {
		size_t n = All(p, local).size();
		if (n) {
			not_carried_[where + "/" + local] += n;
		}
	}
	void NotCarried() {
		for (auto &e : not_carried_) {
			Warn(e.first,
			     e.first.substr(e.first.rfind('/') + 1) + " (" + std::to_string(e.second) +
			         "x) has no column in the invoice model; it is kept in raw",
			     "map.not_carried", Severity::Info);
		}
	}

	// ---- header -------------------------------------------------------------------------------------------------
	void Header(Invoice &inv, const XmlNode *fa) {
		auto *hdr = C(&root_, "Naglowek");
		auto &k = inv.ksef;
		k.generated_at = Utc(T(hdr, "DataWytworzeniaFa"));
		k.system_info = T(hdr, "SystemInfo");
		inv.currency = T(fa, "KodWaluty");
		inv.issue_date = T(fa, "P_1");
		k.issue_place = T(fa, "P_1M");
		inv.number = T(fa, "P_2");
		inv.delivery.date = T(fa, "P_6");
		if (auto *okres = C(fa, "OkresFa")) {
			inv.period_start = T(okres, "P_6_Od");
			inv.period_end = T(okres, "P_6_Do");
		}
		kind_ = T(fa, "RodzajFaktury");
		k.kind = kind_;
		kor_ = kind_ == "KOR" || kind_ == "KOR_ZAL" || kind_ == "KOR_ROZ";
		roz_ = kind_ == "ROZ";
		auto *adn = C(fa, "Adnotacje");
		auto &a = k.annotations;
		a.cash_accounting = Flag(T(adn, "P_16"));
		a.self_billing = Flag(T(adn, "P_17"));
		a.reverse_charge = Flag(T(adn, "P_18"));
		a.split_payment = Flag(T(adn, "P_18A"));
		a.triangular = Flag(T(adn, "P_23"));
		if (auto *zw = C(adn, "Zwolnienie")) {
			a.exemption_basis_act = T(zw, "P_19A");
			a.exemption_basis_directive = T(zw, "P_19B");
			a.exemption_basis_other = T(zw, "P_19C");
		}
		if (auto *nst = C(adn, "NoweSrodkiTransportu")) {
			a.new_transport = C(nst, "P_22N") ? "false" : C(nst, "P_22") ? "true" : "";
			Keep(nst, "NowySrodekTransportu", "/Fa/Adnotacje/NoweSrodkiTransportu");
		}
		if (auto *pm = C(adn, "PMarzy")) {
			a.margin_scheme = C(pm, "P_PMarzy_2")     ? "travel"
			                  : C(pm, "P_PMarzy_3_1") ? "second_hand"
			                  : C(pm, "P_PMarzy_3_2") ? "art"
			                  : C(pm, "P_PMarzy_3_3") ? "antiques"
			                                          : "";
		}
		// type_code (decision 3): VAT 380 (389 when self-billed), ZAL 386, ROZ/UPR 380; KOR* by sign in Signs()
		if (kind_ == "ZAL") {
			inv.type_code = "386";
		} else if (kind_ == "VAT" && a.self_billing == "true") {
			inv.type_code = "389";
		} else if (!kor_) {
			inv.type_code = "380";
		}
		k.correction.reason = T(fa, "PrzyczynaKorekty");
		k.correction.type = T(fa, "TypKorekty");
		k.correction.period = T(fa, "OkresFaKorygowanej");
		for (auto *d : All(fa, "DaneFaKorygowanej")) {
			PrecedingInvoice p;
			p.number = T(d, "NrFaKorygowanej");
			p.issue_date = T(d, "DataWystFaKorygowanej");
			p.ksef_number = T(d, "NrKSeFFaKorygowanej");
			inv.preceding_invoices.push_back(std::move(p));
		}
		for (auto *z : All(fa, "FakturaZaliczkowa")) {
			k.advance.invoices.push_back({T(z, "NrFaZaliczkowej"), T(z, "NrKSeFFaZaliczkowej")});
		}
		for (auto *z : All(fa, "ZaliczkaCzesciowa")) {
			k.advance.partial.push_back({T(z, "P_6Z"), T(z, "P_15Z"), T(z, "KursWalutyZW")});
		}
		k.fiscal_receipt = T(fa, "FP") == "1" ? "true" : "";
		k.related_parties = T(fa, "TP") == "1" ? "true" : "";
		k.excise_refund = T(fa, "ZwrotAkcyzy") == "1" ? "true" : "";
		k.exchange_rate = T(fa, "KursWalutyZ");
		for (auto *d : All(fa, "DodatkowyOpis")) {
			if (C(d, "NrWiersza")) {
				continue; // a line note: Lines()
			}
			auto key = T(d, "Klucz");
			if (key == "erpl-edi:v1:BT-20") { // payment terms in free text, as the writer keeps them (crew F10)
				inv.payment.terms += (inv.payment.terms.empty() ? "" : "; ") + T(d, "Wartosc");
				continue;
			}
			inv.notes.push_back({key == "Uwagi" ? std::string() : key, T(d, "Wartosc")});
		}
		for (auto *n : {"NrFaKorygowany", "Podmiot1K", "Podmiot2K", "P_15ZK", "KursWalutyZK", "Zamowienie"}) {
			Keep(fa, n, "/Fa");
		}
		Keep(&root_, "Zalacznik", "");
	}

	// ---- parties ------------------------------------------------------------------------------------------------
	void AddressOf(const XmlNode *adr, Address &out, const std::string &loc) {
		if (!adr) {
			return;
		}
		out.country = T(adr, "KodKraju");
		auto l1 = T(adr, "AdresL1"), l2 = T(adr, "AdresL2");
		if (!l1.empty()) {
			out.lines.push_back(l1);
		}
		if (!l2.empty()) {
			out.lines.push_back(l2);
		}
		// decision 2: a Polish postcode only under a fixed format, ^\d{2}-\d{3} (.+)$
		if (out.country == "PL" && l2.size() > 7 && IsDigits(l2, 0, 2) && l2[2] == '-' && IsDigits(l2, 3, 6) &&
		    l2[6] == ' ' && l2.find_first_not_of(' ', 7) != std::string::npos) {
			out.postcode = l2.substr(0, 6);
			out.city = Trim(l2.substr(7));
		}
		Keep(adr, "GLN", loc);
	}

	void Contacts(const XmlNode *p, Contact &c, const std::string &loc, const char *email, const char *phone) {
		for (auto *dk : All(p, "DaneKontaktowe")) {
			Once(c.email, T(dk, email), "the e-mail address", loc + "/DaneKontaktowe/" + email);
			Once(c.phone, T(dk, phone), "the phone number", loc + "/DaneKontaktowe/" + phone);
		}
	}

	//! DaneIdentyfikacyjne of TPodmiot1/2/3: NIP, KodUE+NrVatUE, KodKraju+NrID, IDWew, BrakID (decision 7).
	void Identity(const XmlNode *di, Party &party) {
		party.name = T(di, "Nazwa");
		auto nip = T(di, "NIP");
		if (!nip.empty()) {
			party.vat_id = "PL" + nip;
			party.tax_number = nip;
		}
		auto vat_ue = T(di, "NrVatUE");
		if (!vat_ue.empty()) {
			party.vat_id = T(di, "KodUE") + vat_ue;
		}
		auto nrid = T(di, "NrID");
		if (!nrid.empty()) {
			party.tax_number = nrid;
		}
		auto idwew = T(di, "IDWew");
		if (!idwew.empty()) {
			party.ids.push_back({"IDWew", idwew});
		}
	}

	void PartyOf(const XmlNode *p, Party &party, const std::string &loc, const char *email = "Email",
	             const char *phone = "Telefon") {
		Identity(C(p, "DaneIdentyfikacyjne"), party);
		AddressOf(C(p, "Adres"), party.address, loc + "/Adres");
		Contacts(p, party.contact, loc, email, phone);
		Keep(p, "AdresKoresp", loc);
	}

	void Parties(Invoice &inv) {
		auto &k = inv.ksef;
		auto *p1 = C(&root_, "Podmiot1");
		PartyOf(p1, inv.seller, "/Podmiot1");
		k.seller_eori = T(p1, "NrEORI");
		k.seller_status = T(p1, "StatusInfoPodatnika");
		auto *p2 = C(&root_, "Podmiot2");
		PartyOf(p2, inv.buyer, "/Podmiot2");
		k.buyer_eori = T(p2, "NrEORI");
		k.buyer_customer_number = T(p2, "NrKlienta");
		k.buyer_id = T(p2, "IDNabywcy");
		k.buyer_jst = Flag(T(p2, "JST"));
		k.buyer_vat_group = Flag(T(p2, "GV"));
		size_t n = 0;
		for (auto *p3 : All(&root_, "Podmiot3")) {
			n++;
			OtherParty o;
			PartyOf(p3, o.party, "/Podmiot3[" + std::to_string(n) + "]");
			auto rola = T(p3, "Rola");
			o.role = rola.empty() ? "KSEF-OTHER" : RoleOf(rola);
			o.ksef.role_code = rola;
			o.ksef.role_text = T(p3, "OpisRoli");
			o.ksef.share = T(p3, "Udzial");
			o.ksef.customer_number = T(p3, "NrKlienta");
			o.ksef.buyer_id = T(p3, "IDNabywcy");
			Keep(p3, "NrEORI", "/Podmiot3");
			inv.other_parties.push_back(std::move(o));
		}
		if (auto *pu = C(&root_, "PodmiotUpowazniony")) {
			auto rola = T(pu, "RolaPU");
			Party party;
			PartyOf(pu, party, "/PodmiotUpowazniony", "EmailPU", "TelefonPU");
			Keep(pu, "NrEORI", "/PodmiotUpowazniony");
			if (rola == "3") {
				inv.tax_representative = std::move(party);
			} else { // 1 enforcement authority, 2 bailiff: no EN 16931 role
				OtherParty o;
				o.role = "KSEF-PU-" + rola;
				o.ksef.role_code = "PU-" + rola;
				o.party = std::move(party);
				inv.other_parties.push_back(std::move(o));
			}
		}
	}

	// ---- lines --------------------------------------------------------------------------------------------------
	void Lines(Invoice &inv, const XmlNode *fa) {
		auto rows = All(fa, "FaWiersz");
		size_t n = 0;
		const bool margin_invoice = C(fa, "P_13_11") != nullptr;
		for (auto *w : rows) {
			n++;
			if (cancel_ && (n & 1023) == 0) {
				cancel_->CheckCancel();
			}
			const std::string loc = "/Fa/FaWiersz[" + std::to_string(n) + "]";
			InvoiceLine l;
			auto nr = T(w, "NrWierszaFa"), uuid = T(w, "UU_ID");
			l.id = uuid.empty() ? nr : uuid;
			l.period_start = l.period_end = T(w, "P_6A");
			l.item.name = T(w, "P_7");
			l.item.seller_item_id = T(w, "Indeks");
			auto gtin = T(w, "GTIN");
			if (!gtin.empty()) {
				l.item.standard_id = {"0160", gtin};
			}
			for (auto *scheme : {"PKWiU", "CN", "PKOB"}) {
				auto id = T(w, scheme);
				if (!id.empty()) {
					l.item.classifications.push_back({scheme, "", id});
				}
			}
			l.unit = T(w, "P_8A");
			l.quantity = T(w, "P_8B");
			l.price.net = T(w, "P_9A");
			l.net_amount = T(w, "P_11");
			auto &k = l.ksef;
			k.gross_price = T(w, "P_9B");
			k.gross_amount = T(w, "P_11A");
			k.vat_amount = T(w, "P_11Vat");
			k.excise_amount = T(w, "KwotaAkcyzy");
			k.gtu = T(w, "GTU");
			k.procedure = T(w, "Procedura");
			k.exchange_rate = T(w, "KursWaluty");
			k.annex15 = T(w, "P_12_Zal_15") == "1" ? "true" : "";
			k.before_correction = T(w, "StanPrzed") == "1" ? "true" : "";
			auto p12 = T(w, "P_12"), xii = T(w, "P_12_XII");
			int b = BucketOfLine(p12, xii);
			if (b == BUCKET_MARGIN && !margin_invoice) {
				b = -1; // no rate and no margin bucket: the line's VAT is not stated
			}
			line_bucket_.push_back(b);
			line_rate_.push_back(xii.empty() ? p12 : xii);
			if (b >= 0) {
				auto &bk = BUCKETS[b];
				l.vat.category = bk.category;
				l.vat.rate = bk.fixed_rate ? bk.fixed_rate : b == BUCKET_OSS ? xii : p12;
				k.supply = b == BUCKET_WDT ? "goods" : b == BUCKET_NP2 ? "services" : "";
				k.oss = b == BUCKET_OSS ? "true" : "";
				if (b == BUCKET_MARGIN) { // the margin scheme shows gross values
					if (l.net_amount.empty()) {
						l.net_amount = k.gross_amount;
					}
					if (l.price.net.empty()) {
						l.price.net = k.gross_price;
					}
				}
			} else if (!p12.empty()) {
				Warn(loc + "/P_12", "'" + BoundedSnippet(p12) + "' is not an FA(3) rate", "map.value");
			}
			LineAllowance(l, T(w, "P_10"), loc);
			if (k.before_correction == "true") { // the removal method: the lines add up to the difference
				l.quantity = Neg(l.quantity);
				l.net_amount = Neg(l.net_amount);
			}
			inv.lines.push_back(std::move(l));
		}
		// line notes: DodatkowyOpis with NrWiersza goes onto the first line with that number that is not a before
		// line (else the first with that number). One pass over the lines, then one lookup per note.
		std::map<std::string, size_t> target;
		for (size_t i = 0; i < rows.size(); i++) {
			auto nr = T(rows[i], "NrWierszaFa");
			auto it = target.find(nr);
			if (it == target.end()) {
				target.emplace(nr, i);
			} else if (inv.lines[it->second].ksef.before_correction == "true" && inv.lines[i].ksef.before_correction != "true") {
				it->second = i;
			}
		}
		for (auto *d : All(fa, "DodatkowyOpis")) {
			auto nr = T(d, "NrWiersza");
			if (nr.empty()) {
				continue;
			}
			auto it = target.find(nr);
			if (it == target.end()) {
				inv.notes.push_back({T(d, "Klucz"), T(d, "Wartosc")});
				Warn("/Fa/DodatkowyOpis", "NrWiersza " + BoundedSnippet(nr) + " names no FaWiersz; kept as a document note",
				     "map.value");
				continue;
			}
			auto key = T(d, "Klucz");
			inv.lines[it->second].notes.push_back({key == "Uwagi" ? std::string() : key, T(d, "Wartosc")});
		}
	}

	//! P_10: the line's discounts. As the sum of the line allowances when quantity x price - P_10 = P_11; per unit when
	//! only quantity x (price - P_10) = P_11 (as in the KSeF clients' own templates), with Info map.assumed.
	void LineAllowance(InvoiceLine &l, const std::string &p10, const std::string &loc) {
		if (p10.empty()) {
			return;
		}
		AllowanceCharge ac;
		ac.amount = p10;
		Decimal q, p, d, net;
		if (Dec(l.quantity, q) && Dec(l.price.net, p) && Dec(p10, d) && Dec(l.net_amount, net)) {
			Decimal total_form = (q * p - d - net).Abs(), unit_form = (q * (p - d) - net).Abs();
			if (Cent() < total_form && !(Cent() < unit_form)) {
				ac.amount = (q * d).ToString();
				Warn(loc + "/P_10",
				     "P_10 is read per unit: quantity x (P_9A - P_10) = P_11, while quantity x P_9A - P_10 does not; the "
				     "line allowance is quantity x P_10",
				     "map.assumed", Severity::Info);
			}
		}
		l.allowances_charges.push_back(std::move(ac));
	}

	// ---- buckets ------------------------------------------------------------------------------------------------
	void Buckets(Invoice &inv, const XmlNode *fa) {
		Decimal sum_taxable, sum_tax, sum_pln;
		bool any_pln = false;
		std::vector<VatBreakdown> buckets;
		for (int b = 0; b < BUCKET_COUNT; b++) {
			auto &bk = BUCKETS[b];
			auto *taxable = C(fa, bk.taxable);
			if (!taxable) {
				continue;
			}
			VatBreakdown v;
			v.category = bk.category;
			v.taxable = Trim(taxable->text);
			v.tax = bk.tax ? T(fa, bk.tax) : "";
			if (v.tax.empty()) {
				v.tax = "0";
			}
			v.rate = BucketRate(inv, fa, b, v);
			if (b == BUCKET_MARGIN) {
				auto &m = inv.ksef.annotations.margin_scheme;
				v.exemption_code = m == "travel"        ? "VATEX-EU-D"
				                   : m == "second_hand" ? "VATEX-EU-F"
				                   : m == "art"         ? "VATEX-EU-I"
				                   : m == "antiques"    ? "VATEX-EU-J"
				                                        : "";
			} else if (b == BUCKET_EXEMPT) {
				auto &a = inv.ksef.annotations;
				v.exemption_reason = !a.exemption_basis_act.empty()         ? a.exemption_basis_act
				                     : !a.exemption_basis_directive.empty() ? a.exemption_basis_directive
				                                                            : a.exemption_basis_other;
			}
			if (bk.tax_pln) {
				auto w = T(fa, bk.tax_pln);
				Decimal d;
				if (!w.empty()) {
					inv.ksef.vat_pln.push_back({v.category, v.rate, w});
					if (Dec(w, d)) {
						sum_pln = sum_pln + d;
						any_pln = true;
					}
				}
			}
			Decimal d;
			if (Dec(v.taxable, d)) {
				sum_taxable = sum_taxable + d;
			}
			if (Dec(v.tax, d)) {
				sum_tax = sum_tax + d;
			}
			buckets.push_back(std::move(v));
		}
		if (inv.currency != "PLN" && any_pln) { // decision 4: the tax in PLN is BT-111
			inv.tax_currency = "PLN";
			inv.totals.tax_in_tax_currency = sum_pln.ToString(2);
		}
		if (inv.ksef.exchange_rate.empty() && !inv.lines.empty()) { // the lines' common rate
			const auto &first = inv.lines.front().ksef.exchange_rate;
			bool same = !first.empty();
			for (auto &l : inv.lines) {
				same = same && l.ksef.exchange_rate == first;
			}
			if (same) {
				inv.ksef.exchange_rate = first;
			}
		}
		Decimal line_net;
		bool lines_ok = !inv.lines.empty();
		uint32_t places = 0; // the sum with as many decimals as the amounts are written with
		for (auto &l : inv.lines) {
			Decimal d;
			if (Dec(l.net_amount, d)) {
				line_net = line_net + d;
				auto dot = l.net_amount.find('.');
				places = std::max<uint32_t>(places, dot == std::string::npos ? 0 : uint32_t(l.net_amount.size() - dot - 1));
			} else {
				lines_ok = false;
			}
		}
		if (lines_ok) {
			inv.totals.line_net = line_net.ToString(places);
		}
		auto p15 = T(fa, "P_15");
		inv.totals.payable = p15;
		if (!roz_) {
			inv.vat_breakdown = std::move(buckets);
			inv.totals.tax_exclusive = sum_taxable.ToString(2);
			inv.totals.tax = sum_tax.ToString(2);
			inv.totals.tax_inclusive = p15;
			return;
		}
		// ROZ (decision 3, assumption to confirm): lines at full value, buckets at the remaining value
		for (auto &v : buckets) {
			inv.ksef.remaining.push_back({v.category, v.rate, v.taxable, v.tax});
		}
		inv.vat_breakdown = FromLines(inv);
		Decimal taxable, tax, remainder;
		for (auto &v : inv.vat_breakdown) {
			Decimal d;
			if (Dec(v.taxable, d)) {
				taxable = taxable + d;
			}
			if (Dec(v.tax, d)) {
				tax = tax + d;
			}
		}
		inv.totals.tax_exclusive = taxable.ToString(2);
		inv.totals.tax = tax.ToString(2);
		inv.totals.tax_inclusive = (taxable + tax).ToString(2);
		if (Dec(p15, remainder)) {
			inv.totals.prepaid = (taxable + tax - remainder).ToString(2);
		}
	}

	//! A bucket's rate: the lines' P_12 (when they agree), else Zamowienie/P_12Z, else P_14/P_13 against the bucket's
	//! rates within 0.01 of the tax; otherwise NULL with map.ksef_rate.
	std::string BucketRate(const Invoice &inv, const XmlNode *fa, int b, const VatBreakdown &v) {
		auto &bk = BUCKETS[b];
		if (bk.fixed_rate) {
			return bk.fixed_rate;
		}
		const std::string loc = std::string("/Fa/") + (bk.tax ? bk.tax : bk.taxable);
		std::string rate;
		bool conflict = false;
		for (size_t i = 0; i < inv.lines.size(); i++) {
			if (line_bucket_[i] == b) {
				conflict = conflict || (!rate.empty() && rate != line_rate_[i]);
				rate = line_rate_[i];
			}
		}
		if (conflict) {
			Warn(loc, std::string("the lines of bucket ") + bk.taxable + " have different rates; its rate is unknown",
			     "map.ksef_rate");
			return "";
		}
		if (!rate.empty()) {
			return rate;
		}
		std::string z;
		for (auto *zw : All(C(fa, "Zamowienie"), "ZamowienieWiersz")) {
			auto p12z = T(zw, "P_12Z"), xii = T(zw, "P_12Z_XII");
			if (BucketOfLine(p12z, xii) != b) {
				continue;
			}
			auto r = xii.empty() ? p12z : xii;
			conflict = conflict || (!z.empty() && z != r);
			z = r;
		}
		if (!z.empty() && !conflict) {
			return z;
		}
		Decimal taxable, tax;
		std::string match;
		int matches = 0;
		if (Dec(v.taxable, taxable) && Dec(v.tax, tax) && !taxable.IsZero()) {
			for (auto *r : bk.rates) {
				Decimal rd;
				Decimal::Parse(r, rd);
				if (!(Cent() < (Decimal::Divide(taxable * rd, Decimal(100), 2) - tax).Abs())) {
					match = r;
					matches++;
				}
			}
		}
		if (matches == 1) {
			return match;
		}
		Warn(loc,
		     std::string("the rate of bucket ") + bk.taxable +
		         " cannot be told: no line or order line names it, and P_14/P_13 fits " +
		         (matches ? "more than one" : "none") + " of its rates within 0.01",
		     "map.ksef_rate");
		return "";
	}

	//! ROZ: VAT per (category, rate) from the lines, the tax rounded per group.
	static std::vector<VatBreakdown> FromLines(const Invoice &inv) {
		std::vector<VatBreakdown> out;
		std::vector<Decimal> sums;
		for (auto &l : inv.lines) {
			Decimal d;
			if (!Dec(l.net_amount, d)) {
				continue;
			}
			size_t i = 0;
			while (i < out.size() && !(out[i].category == l.vat.category && out[i].rate == l.vat.rate)) {
				i++;
			}
			if (i == out.size()) {
				VatBreakdown v;
				v.category = l.vat.category;
				v.rate = l.vat.rate;
				out.push_back(v);
				sums.emplace_back();
			}
			sums[i] = sums[i] + d;
		}
		for (size_t i = 0; i < out.size(); i++) {
			out[i].taxable = sums[i].ToString(2);
			Decimal rate;
			out[i].tax = Dec(out[i].rate, rate) ? Decimal::Divide(sums[i] * rate, Decimal(100), 2).ToString(2) : "0";
		}
		return out;
	}

	// ---- settlement and payment ---------------------------------------------------------------------------------
	void Settlement(Invoice &inv, const XmlNode *fa) {
		auto *r = C(fa, "Rozliczenie");
		if (!r) {
			return;
		}
		Decimal prepaid, charges, deductions;
		bool has_prepaid = false, sums_ok = true;
		for (auto *o : All(r, "Obciazenia")) {
			inv.ksef.settlement.charges.push_back({T(o, "Kwota"), T(o, "Powod")});
			Decimal d;
			sums_ok &= Dec(T(o, "Kwota"), d);
			charges = charges + d;
		}
		for (auto *o : All(r, "Odliczenia")) {
			auto amount = T(o, "Kwota"), reason = T(o, "Powod");
			Decimal d;
			sums_ok &= Dec(amount, d);
			deductions = deductions + d;
			if (reason == PREPAID_REASON && !has_prepaid && sums_ok) {
				inv.totals.prepaid = amount;
				prepaid = d;
				has_prepaid = true;
				continue;
			}
			inv.ksef.settlement.deductions.push_back({amount, reason});
		}
		auto due = T(r, "DoZaplaty"), settle = T(r, "DoRozliczenia");
		if (!due.empty()) {
			inv.totals.payable = due;
		} else if (!settle.empty()) {
			inv.totals.payable = Neg(settle);
		}
		if (!sums_ok) {
			return; // a Kwota that is not a number: nothing to check against
		}
		// SumaObciazen / SumaOdliczen are the sums of their entries
		auto sum_check = [&](const char *name, const Decimal &sum) {
			Decimal stated;
			auto text = T(r, name);
			if (!text.empty() && Dec(text, stated) && stated != sum) {
				Warn(std::string("/Fa/Rozliczenie/") + name,
				     std::string(name) + " (" + BoundedSnippet(text) + ") is not the sum of its entries (" + sum.ToString(2) +
				         "); the entries are kept",
				     "map.totals");
			}
		};
		sum_check("SumaObciazen", charges);
		sum_check("SumaOdliczen", deductions);
		// schemat_FA(3), DoZaplaty: "Kwota należności do zapłaty równa polu P_15 powiększonemu o Obciazenia i
		// pomniejszonemu o Odliczenia"; DoRozliczenia is the overpaid amount, the same sum negated. Not for ROZ, whose
		// P_15 is the remainder and whose tax_inclusive is the full value.
		Decimal inclusive, payable;
		if (roz_ || !Dec(inv.totals.tax_inclusive, inclusive) || !Dec(inv.totals.payable, payable)) {
			return;
		}
		// (Signs() runs after this, so the amounts are still as written)
		auto expected = inclusive + charges - deductions;
		if (expected != payable) {
			Warn(due.empty() ? "/Fa/Rozliczenie/DoRozliczenia" : "/Fa/Rozliczenie/DoZaplaty",
			     "the amount due (" + BoundedSnippet(due.empty() ? Neg(settle) : due) + ") is not P_15 plus Obciazenia minus Odliczenia (" +
			         expected.ToString(2) + "); both values are kept",
			     "map.totals");
		}
	}

	void PaymentOf(Invoice &inv, const XmlNode *fa) {
		auto *pl = C(fa, "Platnosc");
		if (!pl) {
			return;
		}
		auto &k = inv.ksef.payment;
		// Zaplacono 1, or ZnacznikZaplatyCzesciowej 2: paid in full in two or more parts
		k.paid = T(pl, "Zaplacono") == "1" || T(pl, "ZnacznikZaplatyCzesciowej") == "2" ? "true" : "";
		k.paid_date = T(pl, "DataZaplaty");
		for (auto *z : All(pl, "ZaplataCzesciowa")) {
			std::string code, text;
			auto forma = T(z, "FormaPlatnosci");
			if (!forma.empty()) {
				MeansOf(forma, code, text);
			} else {
				text = T(z, "OpisPlatnosci");
			}
			k.partial.push_back({T(z, "KwotaZaplatyCzesciowej"), T(z, "DataZaplatyCzesciowej"), code.empty() ? text : code});
		}
		size_t n = 0;
		for (auto *t : All(pl, "TerminPlatnosci")) {
			n++;
			Once(inv.due_date, T(t, "Termin"), "the due date", "/Fa/Platnosc/TerminPlatnosci[" + std::to_string(n) + "]/Termin");
			if (auto *op = C(t, "TerminOpis")) {
				auto text = T(op, "Ilosc") + " " + T(op, "Jednostka") + " " + T(op, "ZdarzeniePoczatkowe");
				inv.payment.terms += (inv.payment.terms.empty() ? "" : "; ") + text;
			}
		}
		auto forma = T(pl, "FormaPlatnosci");
		if (!forma.empty()) {
			MeansOf(forma, inv.payment.means_code, inv.payment.means_text);
		} else if (T(pl, "PlatnoscInna") == "1") {
			// decision 8: "<code> <name>" as the writer puts it; any other text is the means text
			auto opis = T(pl, "OpisPlatnosci");
			size_t sp = opis.find(' ');
			auto head = opis.substr(0, sp);
			if ((head.size() <= 3 && IsDigits(head, 0, head.size())) || head == "ZZZ") {
				inv.payment.means_code = head;
				inv.payment.means_text = sp == std::string::npos ? "" : Trim(opis.substr(sp + 1));
			} else {
				inv.payment.means_text = opis;
			}
		}
		auto account = [&](const XmlNode *rb, const char *where) {
			PaymentAccount a;
			auto nr = T(rb, "NrRB");
			(LooksLikeIban(nr) ? a.iban : a.account_number) = nr;
			a.bic = T(rb, "SWIFT");
			a.name = T(rb, "NazwaBanku");
			Keep(rb, "RachunekWlasnyBanku", std::string("/Fa/Platnosc/") + where);
			Keep(rb, "OpisRachunku", std::string("/Fa/Platnosc/") + where);
			return a;
		};
		for (auto *rb : All(pl, "RachunekBankowy")) {
			inv.payment.accounts.push_back(account(rb, "RachunekBankowy"));
		}
		for (auto *rb : All(pl, "RachunekBankowyFaktora")) {
			k.factor_accounts.push_back(account(rb, "RachunekBankowyFaktora"));
		}
		if (auto *sk = C(pl, "Skonto")) {
			k.discount_terms = T(sk, "WarunkiSkonta");
			k.discount_amount = T(sk, "WysokoscSkonta");
		}
		k.link = T(pl, "LinkDoPlatnosci");
		k.ipksef = T(pl, "IPKSeF");
	}

	void References(Invoice &inv, const XmlNode *fa) {
		size_t n = 0;
		for (auto *wz : All(fa, "WZ")) {
			n++;
			Once(inv.despatch_advice_reference, Trim(wz->text), "the despatch advice (WZ)", "/Fa/WZ[" + std::to_string(n) + "]");
		}
		auto *wt = C(fa, "WarunkiTransakcji");
		if (!wt) {
			return;
		}
		n = 0;
		for (auto *u : All(wt, "Umowy")) {
			n++;
			Once(inv.contract_reference, T(u, "NrUmowy"), "the contract",
			     "/Fa/WarunkiTransakcji/Umowy[" + std::to_string(n) + "]/NrUmowy");
		}
		n = 0;
		for (auto *z : All(wt, "Zamowienia")) {
			n++;
			Once(inv.purchase_order_reference, T(z, "NrZamowienia"), "the purchase order",
			     "/Fa/WarunkiTransakcji/Zamowienia[" + std::to_string(n) + "]/NrZamowienia");
		}
		for (auto *e : {"NrPartiiTowaru", "WarunkiDostawy", "KursUmowny", "WalutaUmowna", "Transport", "PodmiotPosredniczacy"}) {
			Keep(wt, e, "/Fa/WarunkiTransakcji");
		}
	}

	void Footer(Invoice &inv) {
		auto *st = C(&root_, "Stopka");
		if (!st) {
			return;
		}
		for (auto *i : All(st, "Informacje")) {
			auto t = T(i, "StopkaFaktury");
			if (!t.empty()) {
				inv.seller.legal_info += (inv.seller.legal_info.empty() ? "" : "\n") + t;
			}
		}
		Keep(st, "Rejestry", "/Stopka");
	}

	// ---- converted allowances and charges (decision 5, read side) ------------------------------------------------
	//! "k=v;k=v" with %XX escapes; false when it is not one.
	static bool Fields(const std::string &text, std::map<std::string, std::string> &out) {
		size_t start = 0;
		while (start <= text.size()) {
			auto end = text.find(';', start);
			auto part = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
			auto eq = part.find('=');
			if (eq == std::string::npos) {
				return false;
			}
			std::string value;
			for (size_t i = eq + 1; i < part.size(); i++) {
				if (part[i] == '%' && i + 2 < part.size() + 0 && isxdigit((unsigned char)part[i + 1]) &&
				    isxdigit((unsigned char)part[i + 2])) {
					value += char(std::stoi(part.substr(i + 1, 2), nullptr, 16));
					i += 2;
				} else if (part[i] == '%') {
					return false;
				} else {
					value += part[i];
				}
			}
			out[part.substr(0, eq)] = value;
			if (end == std::string::npos) {
				break;
			}
			start = end + 1;
		}
		return true;
	}

	//! The markers erpl_edi writes (DodatkowyOpis with NrWiersza, Klucz erpl-edi:v1:BG-20/BG-21/BG-27) turned back into
	//! what they stand for, when the line still says what the marker says; otherwise the line stays as it is, with
	//! Info map.converted_kept. Runs after Signs(): amounts are in model terms (a 381 is positive).
	void Converted(Invoice &inv) {
		std::vector<bool> remove(inv.lines.size(), false);
		Decimal removed_net;
		for (size_t i = 0; i < inv.lines.size(); i++) {
			auto &l = inv.lines[i];
			const std::string loc = "/Fa/FaWiersz[" + std::to_string(i + 1) + "]";
			std::vector<AllowanceCharge> line_markers;
			bool line_marker_bad = false;
			std::vector<Note> kept;
			for (auto &n : l.notes) {
				const bool doc_marker = n.subject_code == "erpl-edi:v1:BG-20" || n.subject_code == "erpl-edi:v1:BG-21";
				const bool line_marker = n.subject_code == "erpl-edi:v1:BG-27";
				std::map<std::string, std::string> f;
				if (!(doc_marker || line_marker) || !Fields(n.text, f)) {
					kept.push_back(n);
					continue;
				}
				AllowanceCharge ac;
				ac.is_charge = n.subject_code == "erpl-edi:v1:BG-21";
				ac.reason = f["reason"];
				ac.reason_code = f["code"];
				ac.base_amount = f["base"];
				ac.percent = f["percent"];
				if (line_marker) {
					ac.amount = f["amount"];
					line_markers.push_back(ac);
					continue;
				}
				// a document allowance or charge: quantity -1 (allowance) or 1 (charge), the amount as the price, the
				// line amount their product, no line allowance, not a before line
				Decimal q, p, net;
				std::string why;
				if (!Dec(l.quantity, q) || q != Decimal(ac.is_charge ? 1 : -1)) {
					why = "P_8B is " + BoundedSnippet(l.quantity) + ", not " + (ac.is_charge ? "1" : "-1");
				} else if (!Dec(l.price.net, p) || !Dec(l.net_amount, net) || q * p != net) {
					why = "P_9A " + BoundedSnippet(l.price.net) + " is not the amount of P_11 " + BoundedSnippet(l.net_amount);
				} else if (!l.allowances_charges.empty() || l.ksef.before_correction == "true" || l.vat.category.empty()) {
					why = "the line has P_10, StanPrzed or no P_12";
				}
				if (!why.empty()) {
					Warn(loc, "the line carries an erpl_edi " + std::string(ac.is_charge ? "charge" : "allowance") +
					              " marker, but " + why + "; it is kept as a line",
					     "map.converted_kept", Severity::Info);
					kept.push_back(n);
					continue;
				}
				ac.amount = l.price.net;
				ac.vat_category = l.vat.category;
				ac.vat_rate = l.vat.rate;
				inv.allowances_charges.push_back(ac);
				remove[i] = true;
				removed_net = removed_net + net;
				Warn(loc, std::string("line ") + std::to_string(i + 1) + " is the document " +
				              (ac.is_charge ? "charge" : "allowance") + " erpl_edi wrote as a line (BG-" +
				              (ac.is_charge ? "21" : "20") + "); it is read as one",
				     "map.converted", Severity::Info);
			}
			if (!line_markers.empty() && !remove[i]) {
				Decimal sum, p10;
				bool ok = l.allowances_charges.size() == 1 && Dec(l.allowances_charges[0].amount, p10);
				for (auto &m : line_markers) {
					Decimal d;
					ok = ok && Dec(m.amount, d);
					sum = sum + d;
				}
				if (ok && sum == p10) {
					l.allowances_charges = line_markers;
				} else {
					line_marker_bad = true;
				}
			}
			if (line_marker_bad) {
				Warn(loc + "/P_10", "the line carries erpl_edi line allowance markers that do not add up to P_10; P_10 is kept",
				     "map.converted_kept", Severity::Info);
				for (auto &n : l.notes) {
					if (n.subject_code == "erpl-edi:v1:BG-27") {
						kept.push_back(n);
					}
				}
			}
			l.notes = std::move(kept);
		}
		if (removed_net.IsZero() && std::none_of(remove.begin(), remove.end(), [](bool b) { return b; })) {
			return;
		}
		std::vector<InvoiceLine> lines;
		for (size_t i = 0; i < inv.lines.size(); i++) {
			if (!remove[i]) {
				lines.push_back(std::move(inv.lines[i]));
			}
		}
		inv.lines = std::move(lines);
		Decimal line_net, allowances, charges;
		if (Dec(inv.totals.line_net, line_net)) {
			inv.totals.line_net = (line_net - removed_net).ToString(2);
		}
		for (auto &ac : inv.allowances_charges) {
			Decimal d;
			Dec(ac.amount, d);
			(ac.is_charge ? charges : allowances) = (ac.is_charge ? charges : allowances) + d;
		}
		if (!allowances.IsZero()) {
			inv.totals.allowances = allowances.ToString(2);
		}
		if (!charges.IsZero()) {
			inv.totals.charges = charges.ToString(2);
		}
	}

	// ---- KOR signs (decision 3) ---------------------------------------------------------------------------------
	void Signs(Invoice &inv) {
		if (!kor_) {
			return;
		}
		// below zero a 381 with positive amounts; zero (a data-only or balanced correction) and above a 384 (crew F1)
		Decimal p15;
		bool credit = Dec(inv.totals.tax_inclusive, p15) && p15.IsNegative();
		inv.type_code = credit ? "381" : "384";
		if (credit) {
			NegateKsefAmounts(inv);
		}
	}
};

} // namespace

void NegateKsefAmounts(Invoice &inv) {
	{
		for (auto &l : inv.lines) {
			l.quantity = Neg(l.quantity);
			l.net_amount = Neg(l.net_amount);
			for (auto &ac : l.allowances_charges) {
				ac.amount = Neg(ac.amount);
			}
			for (auto *s : {&l.ksef.gross_amount, &l.ksef.vat_amount, &l.ksef.excise_amount}) {
				*s = Neg(*s);
			}
		}
		for (auto &v : inv.vat_breakdown) {
			v.taxable = Neg(v.taxable);
			v.tax = Neg(v.tax);
		}
		for (auto &v : inv.ksef.remaining) {
			v.taxable = Neg(v.taxable);
			v.tax = Neg(v.tax);
		}
		for (auto &v : inv.ksef.vat_pln) {
			v.tax = Neg(v.tax);
		}
		for (auto *list : {&inv.ksef.settlement.charges, &inv.ksef.settlement.deductions}) {
			for (auto &e : *list) {
				e.amount = Neg(e.amount);
			}
		}
		auto &t = inv.totals;
		for (auto *s : {&t.line_net, &t.tax_exclusive, &t.tax, &t.tax_in_tax_currency, &t.tax_inclusive, &t.prepaid, &t.payable}) {
			*s = Neg(*s);
		}
	}
}

Invoice MapKsefInvoice(const XmlDocument &doc, std::vector<Diagnostic> &warnings, const ParseContext *cancel) {
	const auto &r = doc.root;
	if (r.name != "Faktura" || r.ns != FA3_NS) {
		Diagnostic d;
		d.kind = DiagKind::Mapping;
		d.severity = Severity::Error;
		d.location = "/" + r.name;
		d.rule = "map.root";
		d.message = "document root is not a KSeF FA(3) Faktura (namespace http://crd.gov.pl/wzor/2025/06/25/13775/)";
		throw EdiError(std::move(d));
	}
	return Mapper(r, warnings, cancel).Run();
}

} // namespace edi
