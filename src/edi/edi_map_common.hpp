#pragma once

// Helpers shared by every class mapper (ADR 0008, decision 11): the EDI message context with its warnings, the date,
// time, party, item, note and envelope readers, the role picker (RoleParties), the specification id, the closed unit
// maps, and the UBL helpers (namespace ubl). The invoice, order, despatch and schedule mappers read the same way.

#include "edi_decimal.hpp"
#include "edi_groups.hpp"
#include "edi_map.hpp"
#include "edi_model.hpp"
#include "edi_segments.hpp"
#include "edi_xml.hpp"

#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace edi {

//! X12 segments whose first element is a code. Elsewhere it is data (N2, N3: names and addresses), which must not
//! become part of a warning's key.
bool X12Qualified(std::string_view tag);
bool Digits(std::string_view s);
//! CCYYMMDD with a month and day that exist in some month (the SQL layer rejects 30 February).
bool PlausibleDate(std::string_view v);

//! Shared state of one message: warnings, the segments read, the decimal mark.
class EdiCtx {
public:
	EdiCtx(const EdiMessage &m, char mark, bool x12, std::vector<Diagnostic> &warnings)
	    : msg(m), mark_(mark), x12_(x12), warnings_(warnings) {
	}
	const EdiMessage &msg;

	EdiSegmentRef Use(size_t i) {
		used_.insert(i);
		return msg.Seg(i);
	}
	//! "DTM+137", or only the tag where the first value is not a code.
	std::string Key(size_t i) const {
		auto s = msg.Seg(i);
		std::string tag(s.tag()), q(s.Qualifier());
		return q.empty() || (x12_ && !X12Qualified(tag)) ? tag : tag + "+" + q;
	}
	//! Counted from 0, like edi_segments().segment_index, so that the two can be joined.
	std::string Location(size_t i) const {
		return "segment " + std::to_string(i) + " " + Key(i);
	}
	void Warn(size_t i, const std::string &message, const char *rule = "map.value", Severity severity = Severity::Warning,
	          DiagKind kind = DiagKind::Mapping) {
		Diagnostic d;
		d.kind = kind;
		d.severity = severity;
		d.rule = rule;
		d.location = Location(i);
		d.message = message;
		bool money = d.rule == "map.totals" || d.rule == "map.totals_unchecked";
		if (money && money_++ < kMaxMoneyFindings) { // a few per invoice: never crowded out by the cap
			warnings_.push_back(std::move(d));
		} else {
			AddEdiDiagnostic(warnings_, std::move(d));
		}
	}
	//! A number as written in segment `i`; text that is not a number stays as written (the SQL layer reports it at its
	//! column). X12 numbers have no decimal comma. EDIFACT allows both marks in data (ISO 9735), but a mark other than
	//! the declared one can be a thousands separator ("1,234"), so reading it is said.
	std::string Number(size_t i, std::string_view text) {
		std::string out;
		if (text.empty() || (x12_ && text.find(',') != std::string_view::npos) || !EdiNumber(text, mark_, out)) {
			return std::string(text);
		}
		char other = mark_ == '.' ? ',' : '.';
		if (!x12_ && text.find(other) != std::string_view::npos) {
			Warn(i, "'" + std::string(text) + "' is read as " + out + ": its decimal mark is not the declared '" +
			            std::string(1, mark_) + "'; check that it is not a thousands separator");
		}
		return out;
	}
	//! A DTM the invoice has no column for can still hold an impossible date (staedi D93A: DTM+4:19999715). The
	//! reader says so, because it is the sender's mistake and nobody would look for it in raw.
	void ReportBadDates() {
		for (size_t i = 0; i < msg.SegmentCount(); i++) {
			auto s = msg.Seg(i);
			if (used_.count(i) || s.tag() != "DTM") {
				continue;
			}
			auto format = s.Get(0, 2), value = s.Get(0, 1);
			bool day_format = format == "102" || format == "203" || format == "204";
			if (day_format && !value.empty() && !PlausibleDate(value)) {
				used_.insert(i);
				Warn(i, "'" + std::string(value) + "' is not a date in format " + std::string(format) +
				            " (CCYYMMDD); the segment is in raw and in edi_segments()");
			}
		}
	}
	//! Every segment present and not read, as one warning per tag and qualifier; `model` names the class whose columns
	//! have no place for it.
	void ReportNotCarried(const char *model = "invoice") {
		static const std::set<std::string> structural {"UNH", "UNT", "UNS", "CNT", "ST", "SE", "CTT"};
		std::map<std::string, std::pair<size_t, size_t>> seen; // key -> (first index, count)
		for (size_t i = 0; i < msg.SegmentCount(); i++) {
			if (used_.count(i) || structural.count(std::string(msg.Seg(i).tag()))) {
				continue;
			}
			auto it = seen.emplace(Key(i), std::make_pair(i, size_t(0))).first;
			it->second.second++;
		}
		for (auto &k : seen) {
			auto n = k.second.second;
			Warn(k.second.first,
			     k.first + (n > 1 ? " (" + std::to_string(n) + "×)" : std::string()) +
			         " has no place in the " + std::string(model) + " columns; it is in raw and in edi_segments()",
			     "map.not_carried");
		}
	}

private:
	//! map.totals findings that bypass the cap; more (a hostile 830 with an SDQ mismatch per FST) go through it
	static constexpr size_t kMaxMoneyFindings = 20;
	size_t money_ = 0;
	char mark_;
	bool x12_;
	std::vector<Diagnostic> &warnings_;
	std::set<size_t> used_;
};

//! EDIFACT 2379 date formats (ADR 0006, decision 8). Text that is not a valid date of its format stays as written; the
//! SQL layer turns it into NULL with map.value at the column.
std::string EdiDate(std::string_view value, std::string_view format);
//! A date for a rule (ADR 0012, edi_date): "YYYY-MM-DD" or "", never the text as written. `composite`: the value
//! element has more than one component, and `format` is the one after the value (101, 102, 203, 204, 303, 304; "" for
//! none). Otherwise `format` is not looked at and the value has 8 or 6 digits.
std::string EdiStrictDate(std::string_view value, std::string_view format, bool composite);
//! An X12 CCYYMMDD date as ISO; anything else stays as written.
std::string X12Date(std::string_view v);
std::string Join(std::initializer_list<std::string_view> parts);
//! Code list agency (3055) of a party id -> ISO 6523 ICD where there is one.
std::string PartyScheme(std::string_view agency);
//! Sets `field` once; a second, different value is map.repeated and the first is kept.
void Take(std::string &field, const std::string &value, EdiCtx &ctx, size_t seg, const char *name);

void ReadParty(const EdiGroup &nad, EdiCtx &ctx, Party &p);
void ReadX12Party(const EdiGroup &n1, EdiCtx &ctx, Party &p);
//! The interchange envelope of any document type.
void FillEnvelope(const EdiInterchange &ic, Envelope &envelope);
void FillEnvelope(const EdiInterchange &ic, Invoice &v);

//! Time of day from EDIFACT 2379 format 203/204 ("202608160700" -> "07:00") or an X12 HHMM / HHMMSS element; text that
//! is not a time stays as written.
std::string EdiTime(std::string_view value, std::string_view format);
std::string X12Time(std::string_view value);

//! LIN 7140 (C212: number and type), PIA and IMD of an EDIFACT line group into `item`: EN and SRV are GTINs
//! (scheme 0160), IN and BP the buyer's number, SA the seller's.
void ReadEdifactItem(const EdiGroup &lin, EdiCtx &ctx, Item &item);
//! The id pairs of an X12 LIN/IT1/PO1 from element `first` on: BP, IN buyer; VP, VN, SK seller; UP, EN, UK, UA GTIN
//! (scheme 0160). ON (customer order number) goes to `customer_order`, LT (lot) to `lot`, when those are given.
void ReadX12ItemPairs(const EdiSegmentRef &s, size_t first, Item &item, std::string *customer_order = nullptr,
                      std::string *lot = nullptr);

//! A unit from an X12 element into `unit` (UN/ECE Rec 20 through the closed map) and `source` (as written). A code
//! outside the map is kept as written, with one map.value per code in `warned` (decision 5).
void X12MappedUnit(EdiCtx &ctx, size_t at, const std::string &code, std::string &unit, std::string &source,
                   std::unordered_set<std::string> &warned);

//! The quantity of a line that is given in `parts` (QTY segments, C186: value and unit): added up when all are numbers in
//! one unit, else the first. Only the parts that are in `value` are used. `parts` must not be empty.
void ReadQuantityParts(EdiCtx &ctx, const std::vector<size_t> &parts, std::string &value, std::string *unit);

//! Parties by role code: the first party of each role a column wants fills it (Take, in order of preference), the
//! others are other_parties (Rest).
struct RoleParties {
	std::vector<std::pair<std::string, Party>> found;
	void Add(const std::string &role, Party p) {
		found.emplace_back(role, std::move(p));
	}
	//! The first party with one of `codes` (in order of preference), removed from the list.
	bool Take(std::initializer_list<const char *> codes, Party &into);
	//! The first party with `code`, left in the list ("" if none).
	const Party *Peek(const char *code) const;
	void Rest(std::vector<OtherParty> &other);
};

//! "ORDERS:D:96A:EAN008", "850:004010": the message type, version and association of an EDI message.
std::string EdiSpecificationId(const EdiMessage &m);
//! An EDIFACT FTX: subject code (4451) and the five texts of C108 joined.
Note EdiNote(const EdiSegmentRef &ftx);

//! UBL helpers shared by the class mappers: text of cbc/cac children, parties, addresses and items.
namespace ubl {
std::string Trim(const std::string &s);
std::string Txt(const XmlNode *n);
std::string Cbc(const XmlNode *p, const char *local);
const XmlNode *Cac(const XmlNode *p, const char *local);
std::vector<const XmlNode *> CacAll(const XmlNode *p, const char *local);
std::string Attr(const XmlNode *n, const char *name);
Address AddressOf(const XmlNode *postal_address);
//! A cac:Party (name, ids, endpoint, legal entity, tax scheme, address, contact).
Party PartyOf(const XmlNode *party);
//! A cac:Item: name, description, seller, buyer and standard ids.
Item ItemOf(const XmlNode *item);
Address AddressOfLocation(const XmlNode *location);
} // namespace ubl

//! UN/ECE Rec 20 <-> X12 355, both ways (closed map); "" where there is no entry.
std::string X12UnitFor(const std::string &rec20);
std::string Rec20ForX12Unit(const std::string &x12);

// ---- totals (ADR 0006; ADR 0010 decision 10: one checker for EDI and LLM rows) ---------------------------------

//! An amount as the totals checker reads it: non-empty and a plain decimal (Decimal::Parse).
bool ParseAmount(const std::string &text, Decimal &d);

//! What CheckTotals compares, beyond the invoice's own columns: the tax when no total states it (the sum of the VAT
//! breakdown rows, or of X12 TXI*VA), and taxes other than VAT that the totals include (X12 TXI*ST).
struct TaxForCheck {
	Decimal vat, other;
	bool known = true;       // false: a tax amount is missing or not a number, so the tax relationships are not checked
	std::string why_unknown; // for map.totals_unchecked
};

//! The VAT the totals include: the stated total tax, else the sum of the breakdown rows (each must have an amount).
TaxForCheck StatedOrSummedTax(const Invoice &v);

//! Where CheckTotals sends a finding: the message, the rule (map.totals, warning; map.totals_unchecked, info).
using TotalsReport = std::function<void(const std::string &message, const char *rule, Severity severity)>;

//! The outcome of one totals relationship, for callers that weigh the operands (the LLM confidence).
enum class Relation { NotChecked, Holds, Fails };

struct TotalsOutcome {
	Relation lines = Relation::NotChecked;    // (1)
	Relation with_tax = Relation::NotChecked; // (2)
	Relation payable = Relation::NotChecked;  // (3)
	//! (3) compared against the computed total with tax, because none is stated: (2)'s operands are its operands.
	bool with_tax_computed = false;
};

//! The stated totals against the lines and against each other. Three relationships, each checked on its own when its
//! operands are known: (1) the lines = the line total; (2) line total - allowances + charges + VAT + other taxes = the
//! total with tax; (3) total with tax - prepaid + rounding = the amount due. Stated values are never corrected. A check
//! that cannot be made says why (info map.totals_unchecked), so no warning means checked and fine. `outcome`, if
//! given, receives which relationships held and which failed (the findings are the same either way).
//! `signs`: AsWritten (XML, EDI) uses every amount with its sign. Magnitudes (LLM rows, prompt invoice-v2) takes
//! allowances, charges and the prepaid amount without their sign and applies them in the direction of the document:
//! allowances reduce and charges increase the size of the line total (on a credit note printed with negative lines,
//! an allowance of 15.00 takes -150.00 to -135.00), the prepaid amount reduces the size of the total with tax.
enum class TotalsSigns { AsWritten, Magnitudes };
void CheckTotals(const Invoice &v, const TaxForCheck &tax, const TotalsReport &report,
                 TotalsOutcome *outcome = nullptr, TotalsSigns signs = TotalsSigns::AsWritten);

//! Whether CheckTotals reads the same from both invoices. Amounts are compared as numbers (100 = 100.00), text that is
//! not an amount as text; empty is not zero.
bool SameTotals(const Invoice &a, const Invoice &b);

//! Where CheckVatRows sends a finding: the 0-based row, the message, the rule, the severity.
using VatRowReport =
    std::function<void(size_t row, const std::string &message, const char *rule, Severity severity)>;

//! (4) Per VAT breakdown row (ADR 0010 decision 10): tax = taxable x rate / 100, rounded half away from zero to 2
//! places, within +-0.01; a larger difference is map.totals (warning). A row with some but not all of taxable, rate
//! and tax as amounts is map.totals_unchecked (info); a row with none of them is skipped. `outcome`, if given, gets
//! one entry per row. Only the LLM path runs it: EDI and XML results do not change (opt-in, see llm::CheckTotals).
void CheckVatRows(const Invoice &v, const VatRowReport &report, std::vector<Relation> *outcome = nullptr);

} // namespace edi
