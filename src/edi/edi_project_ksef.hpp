#pragma once
// The FA(3) projection of a completed invoice (ADR 0009 decision 1, step 2): every value in the form it is written,
// in FA(3) terms. It classifies lines and converted allowances into buckets (decision 4) before aggregating, turns
// document allowances and charges into marked lines (decision 5), derives the annotations (decision 6), composes the
// addresses (decision 2), takes the NIPs (decision 7) and the payment means (decision 8), and applies the KOR signs
// (decision 3). The serialiser (edi_write_ksef.cpp) only writes what is here. No DuckDB.

#include "edi_core.hpp"
#include "edi_model.hpp"
#include "edi_write_ksef.hpp"

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace edi {

constexpr int KSEF_BUCKETS = 13;

//! The FA(3) element names of bucket b (0..12): P_13_x, P_14_x (nullptr when none), P_14_xW (nullptr when none).
struct KsefBucketNames {
	const char *taxable, *tax, *tax_pln;
};
const KsefBucketNames &KsefBucket(int b);

struct KsefAddressOut {
	std::string country, l1, l2;
	bool present() const {
		return !country.empty() || !l1.empty();
	}
};

//! DaneIdentyfikacyjne: one of NIP, IDWew (Podmiot3), KodUE+NrVatUE, KodKraju+NrID, BrakID.
struct KsefIdOut {
	std::string nip, idwew, kod_ue, nr_vat_ue, kod_kraju, nr_id, name;
	bool brak_id = false;
};

struct KsefPartyOut {
	std::string eori;
	KsefIdOut id;
	KsefAddressOut address;
	std::string email, phone;
	std::string status;                                // Podmiot1/StatusInfoPodatnika
	std::string customer_number, buyer_id, jst, gv;    // Podmiot2 (and NrKlienta, IDNabywcy of Podmiot3)
	std::string rola, opis_roli, udzial;               // Podmiot3
	std::string rola_pu;                               // PodmiotUpowazniony
};

struct KsefBucketOut {
	bool used = false;
	std::string taxable, tax, tax_pln;
};

struct KsefLineOut {
	std::string nr, uu_id, p6a, p7, indeks, gtin, pkwiu, cn, pkob, p8a, p8b, p9a, p9b, p10, p11, p11a, p11vat, p12,
	    p12_xii, zal15, akcyza, gtu, procedura, kurs, stan_przed;
};

struct KsefNoteOut {
	std::string nr, key, value;
};

//! FormaPlatnosci, or PlatnoscInna 1 with OpisPlatnosci.
struct KsefMeansOut {
	std::string forma, opis;
};

struct KsefPartialPaymentOut {
	std::string amount, date;
	KsefMeansOut means;
};

struct KsefAccountOut {
	std::string nr_rb, swift, bank;
};

struct KsefProjection {
	std::string generated_at, system_info; // xsd:dateTime in UTC; text
	KsefPartyOut p1, p2;
	std::vector<KsefPartyOut> p3;
	bool has_pu = false;
	KsefPartyOut pu;
	// Fa
	std::string currency, p1_date, p1m, p2_number, p6, p6_od, p6_do, p15, kurs_z, kind;
	std::vector<std::string> wz;
	KsefBucketOut buckets[KSEF_BUCKETS];
	//! What the invoice's VAT breakdown puts into each bucket, signed as written (decision 3); the read-back compares
	//! each written P_13_x/P_14_x with it. A final invoice (ROZ) writes what is still to pay instead: not filled.
	KsefBucketOut expected_buckets[KSEF_BUCKETS];
	struct {
		std::string p16, p17, p18, p18a, p19a, p19b, p19c, p23;
		bool p19 = false, p22n = true;
		std::string pmarzy; // "" = P_PMarzyN, else P_PMarzy_2 / _3_1 / _3_2 / _3_3 suffix ("2", "3_1", ...)
	} adn;
	std::string przyczyna, typ_korekty, okres_korygowanej;
	std::vector<PrecedingInvoice> corrected;
	std::vector<KsefPartialAdvance> partial_advance;
	std::string fp, tp, zwrot_akcyzy;
	std::vector<KsefNoteOut> notes;
	std::vector<KsefDocumentRef> advance_invoices;
	std::vector<KsefLineOut> lines;
	// Rozliczenie
	std::vector<KsefAmountReason> obciazenia, odliczenia;
	std::string suma_obciazen, suma_odliczen, do_zaplaty, do_rozliczenia;
	bool rozliczenie = false;
	// Platnosc
	std::string zaplacono_date;
	std::vector<KsefPartialPaymentOut> partial_payments;
	std::string partial_flag; // ZnacznikZaplatyCzesciowej: "1" paid in part, "2" paid in full in parts
	std::string termin, termin_ilosc, termin_jednostka, termin_zdarzenie;
	KsefMeansOut means;
	std::vector<KsefAccountOut> accounts, factor_accounts;
	std::string skonto_warunki, skonto_wysokosc, link, ipksef;
	bool platnosc() const {
		return !zaplacono_date.empty() || !partial_payments.empty() || !termin.empty() || !termin_ilosc.empty() ||
		       !means.forma.empty() || !means.opis.empty() || !accounts.empty() || !factor_accounts.empty() ||
		       !skonto_warunki.empty() || !link.empty() || !ipksef.empty();
	}
	// WarunkiTransakcji
	std::string umowa, zamowienie;
	std::vector<std::string> stopka; // Stopka/Informacje/StopkaFaktury

	// what the self-check excuses and what the sweep must not report
	std::set<std::string> carried;                 // model paths written (or derived from)
	std::vector<std::string> dropped;              // model paths left out (drop or allow_lossy)
	//! carried paths that read back in another form (decision 2 addresses, decision 8 means, a foreign VAT number as
	//! NrID, a price per base quantity): the read-back self-check does not compare them
	std::set<std::string> excused;
	size_t real_lines = 0;                         // lines before the converted allowances and charges
};

//! The projection of a completed invoice (CompleteInvoice ran with format ksef). Problems go to `problems`
//! (DiagKind::Write); errors stop the invoice.
//! Every amount a KOR carries with its sign negated (the reader's 381 rule, decision 3); edi_map_ksef.cpp.
void NegateKsefAmounts(Invoice &inv);

//! The FA(3) bucket of a line (decision 4), or a negative number when its VAT has none.
int KsefLineBucket(const Invoice &inv, const InvoiceLine &line);

KsefProjection ProjectKsef(const Invoice &completed, const KsefOptions &options, bool allow_lossy,
                           std::vector<Diagnostic> &problems);

//! The model path with list positions removed ("lines[2].item.name" -> "lines[].item.name").
std::string KsefPattern(const std::string &path);

} // namespace edi
