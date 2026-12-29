// The ANSI X12 tokeniser (ADR 0006, decisions 1-6 and 9). Expected values were read by hand from the committed
// samples (the segment each value comes from is quoted); synthetic files are built so that the expected value is
// known from how the input is constructed, never from parser output.
#include "catch.hpp"
#include "test_timing.hpp"
#include "edi_core.hpp"
#include "edi_segments.hpp"
#include "edi_tokenise.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>

using namespace edi;

namespace {
using edi_test::Budget;
using edi_test::Seconds;

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

const char *const STUPIDEDI = "test/data/committed/stupidedi/004010__IN810__pass__1.edi";
const char *const SIMPLE810 = "test/data/committed/staedi/simple810.edi";
const char *const DUAL = "test/data/committed/staedi/invoice810_po850_dual.edi";
const char *const EDINET = "test/data/committed/edinet/x12.810a.edi";

std::vector<EdiInterchange> Parse(const std::string &bytes, Limits limits = Limits()) {
	ParseContext ctx(limits);
	return ParseX12(ByteView(bytes), ctx);
}

Diagnostic Refusal(const std::string &bytes) {
	ParseContext ctx;
	try {
		ParseX12(ByteView(bytes), ctx);
	} catch (EdiError &e) {
		return e.diag;
	}
	FAIL("expected EdiError");
	return Diagnostic();
}

//! The error of the failed message `index` of a file that is read without a file error (ADR 0006, decision 6).
Diagnostic MessageError(const std::string &bytes, size_t index = 0) {
	auto ics = Parse(bytes);
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() > index);
	REQUIRE(ics[0].messages[index].failed);
	return ics[0].messages[index].error;
}


std::string Pad(std::string s, size_t width) {
	s.resize(width, ' ');
	return s;
}

//! A fixed-width ISA (105 bytes) plus the terminator `term`. ISA11 is `isa11`, ISA16 `comp`.
std::string Isa(const std::string &term = "~", char isa11 = 'U', const std::string &version = "00401", char comp = ':',
                const std::string &control = "000000001") {
	std::string s = "ISA*00*" + Pad("", 10) + "*00*" + Pad("", 10) + "*ZZ*" + Pad("SENDER", 15) + "*ZZ*" +
	                Pad("RECEIVER", 15) + "*240131*1230*" + isa11 + "*" + version + "*" + control + "*0*P*" + comp;
	REQUIRE(s.size() == 105);
	return s + term;
}

//! ISA .. GS, `body`, GE, IEA with correct counts and references (one group, control 1).
std::string File(const std::string &body, const std::string &isa = Isa()) {
	return isa + "GS*IN*S*R*20240131*1230*1*X*004010~" + body + "GE*1*1~IEA*1*000000001~";
}

std::string Ok(const std::string &ref, int extra_segments = 1) {
	// ST, BIG, SE = 3 segments; `extra_segments` more are added by the caller via body text
	return "ST*810*" + ref + "~BIG*20240131*INV1~SE*" + std::to_string(2 + extra_segments) + "*" + ref + "~";
}

std::vector<size_t> Indices(const EdiMessage &m, const std::string &tag) {
	std::vector<size_t> out;
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		if (m.Seg(i).tag() == tag) {
			out.push_back(i);
		}
	}
	return out;
}

std::string Tags(const EdiMessage &m) {
	std::string s;
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		s += (s.empty() ? "" : " ") + std::string(m.Seg(i).tag());
	}
	return s;
}

bool HasRule(const std::vector<Diagnostic> &d, const std::string &rule) {
	for (auto &x : d) {
		if (x.rule == rule) {
			return true;
		}
	}
	return false;
}

size_t CountRule(const std::vector<Diagnostic> &d, const std::string &rule) {
	size_t n = 0;
	for (auto &x : d) {
		n += x.rule == rule;
	}
	return n;
}

std::string ImpliedOrEmpty(std::string_view text, int places) {
	std::string out;
	return ImpliedDecimal(text, places, out) ? out : "";
}

} // namespace

// ---- committed samples, read by hand ----------------------------------------------------------------------------

TEST_CASE("x12: stupidedi IN810 (unpadded ISA with | * > ~)", "[x12]") {
	// ISA|00|810BK4010 |00|          |ZZ|111111         |ZZ|2222222        |211118|0752|U|00401|005639689|0|T|>~
	auto file = Slurp(STUPIDEDI);
	auto ics = Parse(file);
	REQUIRE(ics.size() == 1);
	auto &ic = ics[0];
	CHECK(ic.syntax == EdiSyntax::X12);
	CHECK(ic.separators.element == '|');
	CHECK(ic.separators.component == '>');
	CHECK(ic.separators.segment == '~');
	CHECK(ic.separators.repetition == 0); // ISA11 = U, ISA12 = 00401
	CHECK(ic.separators.release == 0);
	CHECK(ic.envelope.present);
	CHECK(ic.envelope.sender_qualifier == "ZZ");
	CHECK(ic.envelope.sender == "111111");
	CHECK(ic.envelope.receiver_qualifier == "ZZ");
	CHECK(ic.envelope.receiver == "2222222");
	CHECK(ic.envelope.prepared_date == "2021-11-18"); // ISA09 211118
	CHECK(ic.envelope.prepared_time == "07:52");      // ISA10 0752
	CHECK(ic.envelope.control_reference == "005639689");
	CHECK(ic.envelope.syntax_version == "00401");
	CHECK(ic.envelope.test); // ISA15 T
	CHECK(ic.envelope.charset.empty());
	CHECK(ic.warnings.empty());
	CHECK(Tags(ic.envelope_segments) == "ISA GS GE IEA");
	CHECK(ic.envelope_segments.Seg(0).offset() == 0);

	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	CHECK_FALSE(m.failed);
	CHECK(m.type == "810");          // ST|810|5639689
	CHECK(m.reference == "5639689");
	CHECK(m.version == "004010");    // GS|IN|111111|2222222|20211118|0752|5639689|X|004010
	CHECK(m.association.empty());
	CHECK(m.warnings.empty());
	CHECK(m.SegmentCount() == 13); // SE|13|5639689: ST..SE inclusive
	CHECK(m.offset == file.find("ST|810"));
	CHECK(m.Seg(0).offset() == file.find("ST|810"));

	// TDS|28566~ is N2: 285.66, kept as text "28566" by the tokeniser
	auto tds = Indices(m, "TDS");
	REQUIRE(tds.size() == 1);
	CHECK(m.Seg(tds[0]).Get(0) == "28566");
	CHECK(ImpliedOrEmpty(m.Seg(tds[0]).Get(0), 2) == "285.66");

	// IT1||4||70||||EN|9781501331978|GC|01   and   IT1||1||5.66||||EN|9780316154680|GC|02
	auto it1 = Indices(m, "IT1");
	REQUIRE(it1.size() == 2);
	auto first = m.Seg(it1[0]);
	CHECK_FALSE(first.Has(0));   // IT101 empty
	CHECK(first.Get(1) == "4");  // IT102 quantity
	CHECK_FALSE(first.Has(2));   // IT103 unit: empty in this file
	CHECK(first.Get(3) == "70"); // IT104 unit price
	CHECK(first.Get(7) == "EN"); // IT106 qualifier
	CHECK(first.Get(8) == "9781501331978");
	CHECK(first.ElementCount() == 11);
	auto second = m.Seg(it1[1]);
	CHECK(second.Get(1) == "1");
	CHECK(second.Get(3) == "5.66");
	CHECK(second.Get(8) == "9780316154680");
	// PID|F||||Retail Buying From Basics to Fashion
	auto pid = Indices(m, "PID");
	REQUIRE(pid.size() == 2);
	CHECK(m.Seg(pid[0]).Get(0) == "F");
	CHECK(m.Seg(pid[0]).Get(4) == "Retail Buying From Basics to Fashion");
	CHECK(m.Seg(pid[1]).Get(4) == "When You Are Engulfed in Flames");
}

TEST_CASE("x12: staedi simple810 holds two transaction sets", "[x12]") {
	// ISA*00*..*ZZ*SENDERISA      *ZZ*RECEIVERISA    *960807*1548*U*00401*000000020*0*T*>~
	// ST*810*000000001 ... SE*32*000000001 ; ST*810*000000002 ... SE*22*000000002 ; GE*2*1 ; IEA*1*000000020
	auto ics = Parse(Slurp(SIMPLE810));
	REQUIRE(ics.size() == 1);
	auto &ic = ics[0];
	CHECK(ic.separators.element == '*');
	CHECK(ic.separators.component == '>');
	CHECK(ic.envelope.sender == "SENDERISA");
	CHECK(ic.envelope.receiver == "RECEIVERISA");
	CHECK(ic.envelope.prepared_date == "1996-08-07");
	CHECK(ic.envelope.prepared_time == "15:48");
	CHECK(ic.envelope.control_reference == "000000020");
	CHECK(ic.warnings.empty());
	CHECK(Tags(ic.envelope_segments) == "ISA GS GE IEA");

	REQUIRE(ic.messages.size() == 2);
	auto &a = ic.messages[0];
	auto &b = ic.messages[1];
	CHECK(a.type == "810");
	CHECK(b.type == "810");
	CHECK(a.reference == "000000001");
	CHECK(b.reference == "000000002");
	CHECK(a.version == "004010"); // GS*IN*SENDERDEPT*007326879*19960807*1548*1*X*004010
	CHECK(a.SegmentCount() == 32);
	CHECK(b.SegmentCount() == 22);
	CHECK(a.warnings.empty());
	CHECK(b.warnings.empty());
	CHECK(b.offset > a.offset);

	// TDS*255438 in both, IT1 counts 7 and 2, BIG*19971211*00001**A99999-01 / BIG*19971215*00001**A99999-04
	CHECK(ImpliedOrEmpty(a.Seg(Indices(a, "TDS")[0]).Get(0), 2) == "2554.38");
	CHECK(ImpliedOrEmpty(b.Seg(Indices(b, "TDS")[0]).Get(0), 2) == "2554.38");
	CHECK(Indices(a, "IT1").size() == 7);
	CHECK(Indices(b, "IT1").size() == 2);
	auto big_a = a.Seg(Indices(a, "BIG")[0]);
	CHECK(big_a.Get(0) == "19971211");
	CHECK(big_a.Get(1) == "00001");
	CHECK_FALSE(big_a.Has(2));
	CHECK(big_a.Get(3) == "A99999-01");
	CHECK(b.Seg(Indices(b, "BIG")[0]).Get(3) == "A99999-04");
	// IT1**16*CA*12.34**UA*002840022222
	auto it = a.Seg(Indices(a, "IT1")[0]);
	CHECK(it.Get(1) == "16");
	CHECK(it.Get(2) == "CA");
	CHECK(it.Get(3) == "12.34");
	CHECK(it.Get(5) == "UA");
	CHECK(it.Get(6) == "002840022222");
}

TEST_CASE("x12: staedi invoice810_po850_dual: an 810 pair and an 850 in two groups", "[x12]") {
	// ISA .. GS*IN..*004010 ST 810 ST 810 GE*2*1 GS*PO*..*165*X*003010 ST*850*000191240 .. SE*17 GE*1*165 IEA*2*000000020
	auto ics = Parse(Slurp(DUAL));
	REQUIRE(ics.size() == 1);
	auto &ic = ics[0];
	CHECK(ic.warnings.empty());
	CHECK(Tags(ic.envelope_segments) == "ISA GS GE GS GE IEA");
	REQUIRE(ic.messages.size() == 3);
	CHECK(ic.messages[0].type == "810");
	CHECK(ic.messages[1].type == "810");
	CHECK(ic.messages[2].type == "850");
	CHECK(ic.messages[2].reference == "000191240");
	CHECK(ic.messages[0].version == "004010");
	CHECK(ic.messages[2].version == "003010");
	CHECK(ic.messages[2].SegmentCount() == 17);
	CHECK(Indices(ic.messages[2], "PO1").size() == 4);
	// BEG*00*NE*S115921858*1017760*040317
	auto beg = ic.messages[2].Seg(Indices(ic.messages[2], "BEG")[0]);
	CHECK(beg.Get(2) == "S115921858");
	for (auto &m : ic.messages) {
		CHECK_FALSE(m.failed);
		CHECK(m.warnings.empty());
	}
}

TEST_CASE("x12: edinet 810a: BOM, tabs, short ISA", "[x12]") {
	// <BOM>ISA*00* *00* *ZZ*ABCMUSICSUPPLY *ZZ*ARIBAEDI*030910*1059*U*00401*000000001*0*T*>~   (fields not padded)
	// every following segment is indented with tabs/spaces; ST*810*0001 .. SE*64*0001; GE*1*1; IEA*1*000000001
	auto file = Slurp(EDINET);
	REQUIRE(file.compare(0, 3, "\xEF\xBB\xBF") == 0);
	REQUIRE(LooksLikeX12(ByteView(file)));
	auto ics = Parse(file);
	REQUIRE(ics.size() == 1);
	auto &ic = ics[0];
	CHECK(ic.separators.element == '*');
	CHECK(ic.separators.component == '>');
	CHECK(ic.separators.segment == '~');
	CHECK(ic.envelope.sender == "ABCMUSICSUPPLY");
	CHECK(ic.envelope.receiver == "ARIBAEDI");
	CHECK(ic.envelope.prepared_date == "2003-09-10");
	CHECK(ic.envelope.prepared_time == "10:59");
	CHECK(ic.envelope.control_reference == "000000001");
	CHECK(ic.envelope.test);
	CHECK(ic.warnings.empty());
	CHECK(ic.envelope_segments.Seg(0).offset() == 3); // offsets are in the original bytes, after the BOM
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	CHECK(m.type == "810");
	CHECK(m.reference == "0001");
	CHECK(m.SegmentCount() == 64);
	CHECK(m.warnings.empty());
	CHECK(m.Seg(0).tag() == "ST");
	CHECK(m.Seg(63).tag() == "SE");
	CHECK(ImpliedOrEmpty(m.Seg(Indices(m, "TDS")[0]).Get(0), 2) == "365.96"); // TDS*36596
	auto it1 = Indices(m, "IT1");
	REQUIRE(it1.size() == 2);
	// IT1*1*2*EA*99.99**VP*ID001
	auto first = m.Seg(it1[0]);
	CHECK(first.Get(0) == "1");
	CHECK(first.Get(1) == "2");
	CHECK(first.Get(2) == "EA");
	CHECK(first.Get(3) == "99.99");
	CHECK_FALSE(first.Has(4));
	CHECK(first.Get(5) == "VP");
	CHECK(first.Get(6) == "ID001");
	CHECK(m.Seg(it1[1]).Get(3) == "79.99");
	// BIG*20030310*DO091003TESTINV01*20030910*DO091003***DI*00
	auto big = m.Seg(Indices(m, "BIG")[0]);
	CHECK(big.Get(1) == "DO091003TESTINV01");
	CHECK(big.Get(6) == "DI");
}

TEST_CASE("x12: none of the committed samples has a count or reference mismatch", "[x12]") {
	// counted by hand (non-blank segments between ST and SE, inclusive): stupidedi 13, simple810 32 and 22, dual 32,
	// 22 and 17, edinet 64; every SE01 and SE02 agrees with ST, GE and IEA agree with GS and ISA too.
	for (auto path : {STUPIDEDI, SIMPLE810, DUAL, EDINET}) {
		for (auto &ic : Parse(Slurp(path))) {
			CHECK(ic.warnings.empty());
			for (auto &m : ic.messages) {
				CHECK(m.warnings.empty());
			}
		}
	}
}

// ---- envelope checks --------------------------------------------------------------------------------------------

TEST_CASE("x12: SE count and reference mismatches warn, the message is still delivered", "[x12]") {
	// ST, BIG, SE = 3 segments but SE01 says 5; SE02 0002 against ST02 0001
	auto ics = Parse(File("ST*810*0001~BIG*20240131*INV1~SE*5*0002~"));
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 1);
	auto &m = ics[0].messages[0];
	CHECK_FALSE(m.failed);
	CHECK(m.SegmentCount() == 3);
	CHECK(CountRule(m.warnings, "edi.syntax.count") == 1);
	CHECK(CountRule(m.warnings, "edi.syntax.reference") == 1);
	for (auto &w : m.warnings) {
		CHECK(w.kind == DiagKind::EdiSyntax);
		CHECK(w.severity == Severity::Warning);
	}
}

TEST_CASE("x12: GE and IEA counts and references", "[x12]") {
	// GE says 2 sets (there is 1) and control 9 (GS06 is 1); IEA says 3 groups (1) and 000000002 (ISA13 000000001)
	auto ics = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~" + Ok("0001") + "GE*2*9~IEA*3*000000002~");
	REQUIRE(ics.size() == 1);
	auto &w = ics[0].warnings;
	CHECK(CountRule(w, "edi.syntax.count") == 2);
	CHECK(CountRule(w, "edi.syntax.reference") == 2);
	CHECK(ics[0].messages[0].warnings.empty());
}

TEST_CASE("x12: GS08 splits into version and association", "[x12]") {
	auto ics = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010X348~" + Ok("0001") + "GE*1*1~IEA*1*000000001~");
	REQUIRE(ics[0].messages.size() == 1);
	CHECK(ics[0].messages[0].version == "004010");
	CHECK(ics[0].messages[0].association == "X348");
}

TEST_CASE("x12: ISA09 pivot: 00-69 is 20xx, 70-99 is 19xx; invalid dates stay empty", "[x12]") {
	auto isa = [](const std::string &date) {
		auto s = Isa();
		auto pos = s.find("*240131*");
		s.replace(pos + 1, 6, date);
		return File(Ok("0001"), s);
	};
	CHECK(Parse(isa("690101"))[0].envelope.prepared_date == "2069-01-01");
	CHECK(Parse(isa("700101"))[0].envelope.prepared_date == "1970-01-01");
	CHECK(Parse(isa("240230"))[0].envelope.prepared_date == "");
	CHECK(Parse(isa("24AB01"))[0].envelope.prepared_date == "");
}

TEST_CASE("x12: no IEA is a warning, the messages are delivered", "[x12]") {
	auto ics = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~" + Ok("0001") + "GE*1*1~");
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].messages.size() == 1);
	CHECK_FALSE(ics[0].messages[0].failed);
	CHECK(HasRule(ics[0].warnings, "edi.syntax.truncated"));
}

TEST_CASE("x12: several interchanges in one file", "[x12]") {
	auto first = File(Ok("0001"), Isa("~", 'U', "00401", ':', "000000001"));
	auto second = Isa("~", 'U', "00401", ':', "000000002") + "GS*PO*S*R*20240131*1230*7*X*004010~" +
	              "ST*850*0007~BEG*00*NE*P1~SE*3*0007~GE*1*7~IEA*1*000000002~\n";
	auto ics = Parse(first + "\r\n" + second);
	REQUIRE(ics.size() == 2);
	CHECK(ics[0].envelope.control_reference == "000000001");
	CHECK(ics[1].envelope.control_reference == "000000002");
	CHECK(ics[0].messages[0].type == "810");
	CHECK(ics[1].messages[0].type == "850");
	CHECK(ics[1].messages[0].offset == (first + "\r\n" + second).find("ST*850"));
	CHECK(ics[0].warnings.empty());
	CHECK(ics[1].warnings.empty());
}

// ---- separators and quirks (ADR 0006 decision 5) ----------------------------------------------------------------

TEST_CASE("x12: newline as the only terminator, with CRLF", "[x12]") {
	auto isa = Isa("\r\n");
	std::string body = "GS*IN*S*R*20240131*1230*1*X*004010\r\nST*810*0001\r\nBIG*20240131*INV1\r\nSE*3*0001\r\n"
	                   "GE*1*1\r\nIEA*1*000000001\r\n";
	auto ics = Parse(isa + body);
	REQUIRE(ics.size() == 1);
	auto &ic = ics[0];
	CHECK(ic.separators.segment == '\n');
	CHECK(ic.warnings.empty());
	REQUIRE(ic.messages.size() == 1);
	CHECK(ic.messages[0].SegmentCount() == 3);
	CHECK(ic.messages[0].warnings.empty());
	CHECK(ic.messages[0].Seg(1).Get(1) == "INV1"); // no CR left in the value
	// the same with LF only
	auto lf = Parse(Isa("\n") + "GS*IN*S*R*20240131*1230*1*X*004010\nST*810*0001\nBIG*20240131*INV1\nSE*3*0001\n"
	                            "GE*1*1\nIEA*1*000000001\n");
	REQUIRE(lf.size() == 1);
	CHECK(lf[0].messages[0].Seg(1).Get(1) == "INV1");
	CHECK(lf[0].warnings.empty());
}

TEST_CASE("x12: line breaks inside a segment are dropped with one warning per message", "[x12]") {
	auto ics = Parse(File("ST*810*0001~BIG*2024\r\n0131*INV\n1~REF*AB\r\nCD~SE*4*0001~"));
	REQUIRE(ics[0].messages.size() == 1);
	auto &m = ics[0].messages[0];
	CHECK_FALSE(m.failed);
	CHECK(m.Seg(1).Get(0) == "20240131");
	CHECK(m.Seg(1).Get(1) == "INV1");
	CHECK(m.Seg(2).Get(0) == "ABCD");
	CHECK(CountRule(m.warnings, "edi.syntax.line_breaks") == 1);
	CHECK(m.warnings.size() == 1);
	CHECK(ics[0].warnings.empty());
}

TEST_CASE("x12: line breaks only after the terminators are not a warning", "[x12]") {
	auto ics = Parse(File("ST*810*0001~\r\nBIG*20240131*INV1~\n\n  SE*3*0001~\r\n"));
	CHECK(ics[0].messages[0].warnings.empty());
	CHECK(ics[0].warnings.empty());
}

TEST_CASE("x12: ISA11 as repetition separator from 00501, with components and repetitions", "[x12]") {
	// REF*AB^CD:EF^GH : element 0 has repetitions (AB) (CD:EF) (GH)
	auto ics = Parse(File("ST*810*0001~REF*AB^CD:EF^GH~SE*3*0001~", Isa("~", '^', "00501")));
	auto &ic = ics[0];
	CHECK(ic.separators.repetition == '^');
	CHECK(ic.warnings.empty());
	auto ref = ic.messages[0].Seg(1);
	CHECK(ref.RepetitionCount(0) == 3);
	CHECK(ref.Get(0, 0, 0) == "AB");
	CHECK(ref.Get(0, 0, 1) == "CD");
	CHECK(ref.Get(0, 1, 1) == "EF");
	CHECK(ref.Get(0, 0, 2) == "GH");
	CHECK(ref.ComponentCount(0, 1) == 2);
	CHECK(ref.Get(0, 5, 0) == "");
}

TEST_CASE("x12: before 00501 ISA11 is a repetition separator only if it is not U", "[x12]") {
	CHECK(Parse(File(Ok("0001"), Isa("~", 'U', "00401")))[0].separators.repetition == 0);
	CHECK(Parse(File(Ok("0001"), Isa("~", '^', "00401")))[0].separators.repetition == '^');
	// U is a letter, never a separator, whatever the version
	CHECK(Parse(File(Ok("0001"), Isa("~", 'U', "00501")))[0].separators.repetition == 0);
}

TEST_CASE("x12: ISA11 equal to another separator: no repetition separator, warning", "[x12]") {
	// ISA11 = ':' = ISA16
	auto ics = Parse(File("ST*810*0001~REF*AB:CD~SE*3*0001~", Isa("~", ':', "00501", ':')));
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].separators.repetition == 0);
	CHECK(CountRule(ics[0].warnings, "edi.syntax.separator") == 1);
	CHECK(ics[0].warnings[0].severity == Severity::Warning);
	CHECK(ics[0].messages[0].Seg(1).Get(0, 1) == "CD"); // the component separator still works
	// ISA11 = '~' = the terminator
	auto term = Parse(File(Ok("0001"), Isa("~", '~', "00501", ':')));
	CHECK(term[0].separators.repetition == 0);
	CHECK(HasRule(term[0].warnings, "edi.syntax.separator"));
}

TEST_CASE("x12: BOM before ISA is stripped before the fixed offsets", "[x12]") {
	auto plain = File(Ok("0001"));
	auto ics = Parse("\xEF\xBB\xBF" + plain);
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].separators.element == '*');
	CHECK(ics[0].envelope.sender == "SENDER");
	CHECK(ics[0].envelope_segments.Seg(0).offset() == 3);
	CHECK(ics[0].messages[0].offset == plain.find("ST*810") + 3);
	CHECK(ics[0].warnings.empty());
	// blank lines and spaces between BOM and ISA are fine too
	CHECK(Parse("\xEF\xBB\xBF \r\n\t" + plain).size() == 1);
}

TEST_CASE("x12: an ISA of 90 bytes is read by its element separators", "[x12]") {
	// fields not padded: 90 bytes including the terminator
	std::string isa = "ISA*00*          *00*          *ZZ*SENDER*ZZ*RECEIVER*240131*1230*U*00401*000000001*0*P*:~";
	REQUIRE(isa.size() < 106);
	auto ics = Parse(File(Ok("0001"), isa));
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].envelope.sender == "SENDER");
	CHECK(ics[0].envelope.receiver == "RECEIVER");
	CHECK(ics[0].envelope.prepared_date == "2024-01-31");
	CHECK(ics[0].messages.size() == 1);
	CHECK(ics[0].warnings.empty());
}

TEST_CASE("x12: an ISA whose separators cannot be found is a file error", "[x12]") {
	// only 5 element separators
	auto d = Refusal("ISA*00*          *00*          *ZZ*SENDER~GS*IN~");
	CHECK(d.kind == DiagKind::EdiSyntax);
	CHECK(d.rule == "edi.syntax.separator");
	// the file ends inside the ISA
	d = Refusal(Isa().substr(0, 60));
	CHECK(d.rule == "edi.syntax.separator");
	// element separator equal to the segment terminator
	auto same = Isa("*");
	d = Refusal(same);
	CHECK(d.rule == "edi.syntax.separator");
	// does not start with ISA at all
	d = Refusal("UNB+UNOC:3+A+B+240131:1230+1'");
	CHECK(d.kind == DiagKind::EdiSyntax);
	CHECK(d.rule == "edi.syntax.separator");
	d = Refusal("");
	CHECK(d.kind == DiagKind::EdiSyntax);
}

TEST_CASE("x12: LooksLikeX12", "[x12]") {
	auto looks = [](const std::string &s) { return LooksLikeX12(ByteView(s)); };
	CHECK(looks(File(Ok("0001"))));
	CHECK(looks("\xEF\xBB\xBF" + File(Ok("0001"))));
	CHECK(looks(" \r\n\tISA|00|"));
	CHECK(looks("ISA*"));
	CHECK_FALSE(looks("ISAB"));
	CHECK_FALSE(looks("ISA"));
	CHECK_FALSE(looks("ISA "));
	CHECK_FALSE(looks("IS"));
	CHECK_FALSE(looks(""));
	CHECK_FALSE(looks("UNB+UNOC:3+A+B"));
	CHECK_FALSE(looks("<?xml version=\"1.0\"?>"));
	CHECK_FALSE(looks("xISA*00*"));
}

// ---- messages that are not whole -------------------------------------------------------------------------------

TEST_CASE("x12: a transaction set without SE fails, the next one is read", "[x12]") {
	auto ics = Parse(File("ST*810*0001~BIG*20240131*INV1~ST*810*0002~BIG*20240131*INV2~SE*3*0002~"));
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 2);
	auto &bad = ics[0].messages[0];
	CHECK(bad.failed);
	CHECK(bad.error.kind == DiagKind::EdiSyntax);
	CHECK(bad.error.severity == Severity::Error);
	CHECK(bad.error.rule == "edi.syntax.truncated");
	CHECK(bad.reference == "0001");
	CHECK(bad.offset == File("").find("GE*1*1")); // File("") is ISA GS GE IEA: the ST follows the GS
	auto &good = ics[0].messages[1];
	CHECK_FALSE(good.failed);
	CHECK(good.reference == "0002");
	CHECK(good.SegmentCount() == 3);
	CHECK(good.warnings.empty());
}

TEST_CASE("x12: truncation by GE, by IEA and by end of file", "[x12]") {
	auto by_ge = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~ST*810*0001~BIG*1*2~GE*1*1~IEA*1*000000001~");
	REQUIRE(by_ge[0].messages.size() == 1);
	CHECK(by_ge[0].messages[0].failed);
	CHECK(by_ge[0].messages[0].error.rule == "edi.syntax.truncated");
	CHECK(by_ge[0].warnings.empty()); // the GE and IEA themselves are fine
	CHECK(Tags(by_ge[0].envelope_segments) == "ISA GS GE IEA");

	auto by_eof = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~ST*810*0001~BIG*1*2~SE*3*00");
	REQUIRE(by_eof.size() == 1);
	REQUIRE(by_eof[0].messages.size() == 1);
	CHECK(by_eof[0].messages[0].failed); // the SE has no terminator: it is not trusted
	CHECK(by_eof[0].messages[0].error.rule == "edi.syntax.truncated");
}

TEST_CASE("x12: a bad tag fails its message only", "[x12]") {
	for (std::string bad : {"BI*1~", "big*1~", "BIGG*1~", "B-G*1~", "*1~", "X*1~"}) {
		INFO(bad);
		auto ics = Parse(File("ST*810*0001~" + bad + "SE*3*0001~" + Ok("0002")));
		REQUIRE(ics[0].messages.size() == 2);
		auto &m = ics[0].messages[0];
		if (bad == "BI*1~") { // two letters are a valid tag
			CHECK_FALSE(m.failed);
			continue;
		}
		CHECK(m.failed);
		CHECK(m.error.rule == "edi.syntax.tag");
		CHECK(m.error.kind == DiagKind::EdiSyntax);
		CHECK_FALSE(ics[0].messages[1].failed);
		CHECK(ics[0].messages[1].reference == "0002");
	}
}

TEST_CASE("x12: segments outside a transaction set are kept as envelope segments", "[x12]") {
	// TA1 is an acknowledgement segment between ISA and GS
	auto ics = Parse(Isa() + "TA1*000000001*240131*1230*A*000~GS*IN*S*R*20240131*1230*1*X*004010~" + Ok("0001") +
	                 "GE*1*1~IEA*1*000000001~");
	CHECK(Tags(ics[0].envelope_segments) == "ISA TA1 GS GE IEA");
	CHECK(ics[0].messages.size() == 1);
}

// ---- character set (decision 4) -----------------------------------------------------------------------------------

TEST_CASE("x12: UTF-8 stays UTF-8, ASCII and non-ASCII, without warnings", "[x12]") {
	auto ics = Parse(File("ST*810*0001~N1*ST*Caf\xC3\xA9 M\xC3\xBCller~SE*3*0001~"));
	CHECK(ics[0].messages[0].Seg(1).Get(1) == "Caf\xC3\xA9 M\xC3\xBCller");
	CHECK(ics[0].warnings.empty());
	CHECK(ics[0].messages[0].warnings.empty());
}

TEST_CASE("x12: bytes that are not UTF-8 are read as Windows-1252, one warning per interchange", "[x12]") {
	// 0x9F is U+0178 (Y with diaeresis) in Windows-1252; 0xE9 is e-acute; 0x80 is the euro sign
	auto file = File("ST*810*0001~N1*ST*AB\x9F~REF*ZZ*caf\xE9 \x80~SE*4*0001~");
	auto ics = Parse(file);
	REQUIRE(ics.size() == 1);
	auto &m = ics[0].messages[0];
	CHECK(m.Seg(1).Get(1) == "AB\xC5\xB8");
	CHECK(m.Seg(2).Get(1) == "caf\xC3\xA9 \xE2\x82\xAC");
	CHECK(CountRule(ics[0].warnings, "edi.syntax.charset") == 1);
	CHECK(ics[0].warnings[0].severity == Severity::Warning);
	CHECK(ics[0].warnings[0].kind == DiagKind::EdiSyntax);
	// offsets stay those of the original bytes
	CHECK(m.Seg(1).offset() == file.find("N1*ST"));
	CHECK(m.Seg(2).offset() == file.find("REF*ZZ"));
	CHECK(m.SegmentCount() == 4);
	CHECK(m.Seg(3).tag() == "SE");
	CHECK(m.Seg(2).tag() == "REF");
}

TEST_CASE("x12: the charset decision is per interchange", "[x12]") {
	auto ascii = File(Ok("0001"), Isa("~", 'U', "00401", ':', "000000001"));
	auto latin = Isa("~", 'U', "00401", ':', "000000002") + "GS*IN*S*R*20240131*1230*1*X*004010~" +
	             "ST*810*0002~N1*ST*J\xFC" "rgen~SE*3*0002~GE*1*1~IEA*1*000000002~";
	auto ics = Parse(ascii + latin);
	REQUIRE(ics.size() == 2);
	CHECK(ics[0].warnings.empty());
	CHECK(CountRule(ics[1].warnings, "edi.syntax.charset") == 1);
	CHECK(ics[1].messages[0].Seg(1).Get(1) == "J\xC3\xBCrgen");
}

// ---- limits (decision 2) ------------------------------------------------------------------------------------------

TEST_CASE("x12: caps on components, elements and repetitions", "[x12][hostile]") {
	auto refusal = [](const std::string &segment, char isa11 = 'U', const std::string &version = "00401") {
		return MessageError(File("ST*810*0001~" + segment + "~SE*3*0001~", Isa("~", isa11, version)));
	};
	auto repeat = [](const std::string &unit, size_t n) {
		std::string s;
		for (size_t i = 0; i < n; i++) {
			s += unit;
		}
		return s;
	};
	// 99 components are fine, 100 are not
	CHECK(Parse(File("ST*810*0001~REF*" + repeat("A:", 98) + "A~SE*3*0001~"))[0].messages[0].Seg(1).ComponentCount(0) == 99);
	auto d = refusal("REF*" + repeat("A:", 99) + "A");
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_components");
	// 999 elements are fine, 1000 are not
	CHECK(Parse(File("ST*810*0001~REF" + repeat("*A", 999) + "~SE*3*0001~"))[0].messages[0].Seg(1).ElementCount() == 999);
	d = refusal("REF" + repeat("*A", 1000));
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_elements");
	// 999 repetitions are fine, 1000 are not
	CHECK(Parse(File("ST*810*0001~REF*" + repeat("A^", 998) + "A~SE*3*0001~", Isa("~", '^', "00501")))[0]
	          .messages[0].Seg(1).RepetitionCount(0) == 999);
	d = refusal("REF*" + repeat("A^", 999) + "A", '^', "00501");
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_repetitions");
}

TEST_CASE("x12: 60 MB without a terminator is refused fast", "[x12][hostile]") {
	auto head = Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~ST*810*0001~REF*";
	auto t0 = std::chrono::steady_clock::now();
	auto d = MessageError(head + std::string(60u << 20, 'A'));
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_segment");
	CHECK(Seconds(t0) < Budget(2.0));
	// before any transaction set it is a file error
	d = Refusal(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~REF*" + std::string(60u << 20, 'A'));
	CHECK(d.rule == "limit.edi_segment");
}

TEST_CASE("x12: 60 MB of separators is refused fast", "[x12][hostile]") {
	for (char sep : {':', '*'}) {
		INFO(sep);
		auto head = Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~ST*810*0001~REF*";
		auto t0 = std::chrono::steady_clock::now();
		// unterminated, and terminated at the very end
		auto d = MessageError(head + std::string(60u << 20, sep));
		CHECK(d.kind == DiagKind::Limit);
		d = MessageError(head + std::string(60u << 20, sep) + "~");
		CHECK(d.kind == DiagKind::Limit);
		CHECK(d.rule == "limit.edi_segment");
		CHECK(Seconds(t0) < Budget(3.0));
	}
}

TEST_CASE("x12: a segment of exactly the maximum size is read", "[x12][hostile]") {
	auto ics = Parse(File("ST*810*0001~REF*" + std::string((1u << 20) - 4, 'A') + "~SE*3*0001~"));
	CHECK(ics[0].messages[0].Seg(1).Get(0).size() == (1u << 20) - 4);
}

TEST_CASE("x12: nodes are charged per component", "[x12][hostile]") {
	Limits limits;
	limits.max_nodes = 1000;
	std::string body = "ST*810*0001~";
	for (int i = 0; i < 500; i++) {
		body += "REF*A:B:C~";
	}
	body += "SE*502*0001~";
	ParseContext ctx(limits);
	auto bytes = File(body);
	try {
		ParseX12(ByteView(bytes), ctx);
		FAIL("expected the node limit");
	} catch (EdiError &e) {
		CHECK(e.diag.kind == DiagKind::Limit);
		CHECK(e.diag.rule == "limit.nodes");
	}
}

TEST_CASE("x12: cancellation is polled while scanning", "[x12][hostile]") {
	std::string body = "ST*810*0001~";
	for (int i = 0; i < 20000; i++) {
		body += "REF*AB~";
	}
	body += "SE*20002*0001~";
	auto bytes = File(body);
	std::atomic<bool> cancel(true);
	ParseContext ctx(Limits(), &cancel);
	try {
		ParseX12(ByteView(bytes), ctx);
		FAIL("expected cancellation");
	} catch (EdiError &e) {
		CHECK(e.diag.rule == "limit.cancelled");
	}
}

TEST_CASE("x12: whitespace of 60 MB between segments is cheap", "[x12][hostile]") {
	auto t0 = std::chrono::steady_clock::now();
	auto ics = Parse(File("ST*810*0001~BIG*1*2~" + std::string(60u << 20, ' ') + "SE*3*0001~"));
	CHECK(ics[0].messages[0].SegmentCount() == 3);
	CHECK(Seconds(t0) < Budget(3.0));
}

// ---- fuzz: only EdiError or a result, accessors stay inside the buffers -------------------------------------------

// test_edi_scope.cpp
void CheckScopeInvariants(const edi::EdiMessage &message, edi::EdiSyntax syntax);

namespace {

void WalkResult(const std::vector<EdiInterchange> &ics, size_t input_size) {
	auto walk = [&](const EdiMessage &m) {
		for (size_t i = 0; i < m.SegmentCount(); i++) {
			auto seg = m.Seg(i);
			REQUIRE(seg.offset() <= input_size);
			REQUIRE_FALSE(seg.tag().empty());
			for (size_t e = 0; e < seg.ElementCount(); e++) {
				for (size_t r = 0; r < seg.RepetitionCount(e); r++) {
					for (size_t c = 0; c < seg.ComponentCount(e, r); c++) {
						volatile size_t n = seg.Get(e, c, r).size();
						(void)n;
					}
				}
			}
		}
	};
	for (auto &ic : ics) {
		walk(ic.envelope_segments);
		for (auto &m : ic.messages) {
			walk(m);
			CheckScopeInvariants(m, EdiSyntax::X12);
			REQUIRE((m.failed ? m.error.rule : std::string("x")).size() > 0);
		}
	}
}

std::string Mutate(const std::string &src, std::mt19937 &rng) {
	std::string s = src;
	auto at = [&](size_t n) { return n == 0 ? size_t(0) : static_cast<size_t>(rng() % n); };
	int ops = 1 + static_cast<int>(rng() % 4);
	for (int k = 0; k < ops; k++) {
		switch (rng() % 7) {
		case 0: // flip a byte to a random value
			if (!s.empty()) {
				s[at(s.size())] = static_cast<char>(rng());
			}
			break;
		case 1: // truncate
			s.resize(at(s.size() + 1));
			break;
		case 2: // insert a random byte
			s.insert(s.begin() + at(s.size() + 1), static_cast<char>(rng()));
			break;
		case 3: // insert a separator-like byte
			s.insert(s.begin() + at(s.size() + 1), "*~:^\r\n >|"[rng() % 10]);
			break;
		case 4: // delete a range
			if (!s.empty()) {
				auto from = at(s.size());
				s.erase(from, at(std::min<size_t>(40, s.size() - from)) + 1);
			}
			break;
		case 5: // duplicate a chunk
			if (!s.empty()) {
				auto from = at(s.size());
				auto len = at(std::min<size_t>(200, s.size() - from)) + 1;
				s.insert(at(s.size() + 1), s.substr(from, len));
			}
			break;
		default: // overwrite the first 110 bytes region (the ISA) with a random byte
			if (!s.empty()) {
				s[at(std::min<size_t>(110, s.size()))] = static_cast<char>(rng());
			}
			break;
		}
	}
	return s;
}

void FuzzSamples(size_t iterations_per_file, uint32_t seed) {
	std::vector<std::string> seeds = {Slurp(STUPIDEDI), Slurp(SIMPLE810), Slurp(DUAL), Slurp(EDINET),
	                                  File("ST*810*0001~REF*A^B:C~SE*3*0001~", Isa("~", '^', "00501")),
	                                  Isa("\r\n") + "GS*IN*S*R*20240131*1230*1*X*004010\r\nST*810*0001\r\nSE*2*0001\r\n"};
	std::mt19937 rng(seed);
	for (auto &src : seeds) {
		for (size_t i = 0; i < iterations_per_file; i++) {
			auto input = Mutate(src, rng);
			ParseContext ctx;
			try {
				auto ics = ParseX12(ByteView(input), ctx);
				WalkResult(ics, input.size());
			} catch (EdiError &) {
				// refused: fine
			} catch (std::exception &e) {
				FAIL("a non-EdiError exception: " << e.what());
			}
		}
	}
}

} // namespace

TEST_CASE("x12: mutated samples give a result or an EdiError", "[x12][fuzz_short]") {
	FuzzSamples(600, 20261215);
}

TEST_CASE("x12: mutated samples, long run", "[.fuzz]") {
	const char *env = getenv("EDI_FUZZ_ITERS");
	size_t iterations = env ? static_cast<size_t>(atoll(env)) : 20000;
	const char *seed_env = getenv("EDI_FUZZ_SEED");
	FuzzSamples(iterations, seed_env ? static_cast<uint32_t>(atoll(seed_env)) : 7);
}

// ---- review findings: limits per message, capped diagnostics, locations -------------------------------------------

namespace {
std::string Repeat(const std::string &unit, size_t n) {
	std::string s;
	for (size_t i = 0; i < n; i++) {
		s += unit;
	}
	return s;
}
std::string Set(const std::string &ref, const std::string &segment = "BIG*20240131*INV1") {
	return "ST*810*" + ref + "~" + segment + "~SE*3*" + ref + "~";
}
} // namespace

TEST_CASE("x12: a limit inside one transaction set fails that set, the others are read", "[x12][limits]") {
	struct Case {
		std::string segment, rule;
		char isa11;
		std::string version;
	};
	std::vector<Case> cases = {{"REF" + Repeat("*A", 1000), "limit.edi_elements", 'U', "00401"},
	                           {"REF*" + Repeat("A:", 99) + "A", "limit.edi_components", 'U', "00401"},
	                           {"REF*" + Repeat("A^", 999) + "A", "limit.edi_repetitions", '^', "00501"},
	                           {"REF*" + std::string((1u << 20) + 10, 'A'), "limit.edi_segment", 'U', "00401"}};
	for (auto &c : cases) {
		INFO(c.rule);
		auto ics = Parse(Isa("~", c.isa11, c.version) + "GS*IN*S*R*20240131*1230*1*X*004010~" + Set("0001") +
		                 Set("0002", c.segment) + Set("0003") + "GE*3*1~IEA*1*000000001~");
		REQUIRE(ics.size() == 1);
		REQUIRE(ics[0].messages.size() == 3);
		CHECK_FALSE(ics[0].messages[0].failed);
		CHECK_FALSE(ics[0].messages[2].failed);
		CHECK(ics[0].messages[2].reference == "0003");
		CHECK(ics[0].messages[2].SegmentCount() == 3);
		REQUIRE(ics[0].messages[1].failed);
		CHECK(ics[0].messages[1].error.kind == DiagKind::Limit);
		CHECK(ics[0].messages[1].error.rule == c.rule);
		CHECK(ics[0].warnings.empty()); // GE and IEA are read and the counts agree
	}
}

TEST_CASE("x12: a limit in the ST or the SE fails the set only", "[x12][limits]") {
	auto ics = Parse(File(Set("0001") + "ST*810*0002" + Repeat("*A", 1000) + "~BIG*1~SE*3*0002~" + Set("0003")));
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_elements");
	CHECK_FALSE(ics[0].messages[2].failed);
	ics = Parse(File(Set("0001") + "ST*810*0002~BIG*1~SE*3*0002" + Repeat("*A", 1000) + "~" + Set("0003")));
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_elements");
	CHECK_FALSE(ics[0].messages[2].failed);
}

TEST_CASE("x12: a limit outside a transaction set stays a file error", "[x12][limits]") {
	CHECK(Refusal(Isa() + "GS" + Repeat("*A", 1000) + "~" + Set("0001")).rule == "limit.edi_elements");
	CHECK(Refusal(File(Set("0001") + "REF" + Repeat("*A", 1000) + "~")).rule == "limit.edi_elements");
	// the node budget and cancellation are file errors inside a set too
	Limits limits;
	limits.max_nodes = 10;
	CHECK_THROWS_AS(Parse(File("ST*810*1~REF*A:B:C:D:E:F:G:H:I:J:K:L:M:N~SE*3*1~"), limits), EdiError);
}

TEST_CASE("x12: a 60 MB segment inside a set is skipped fast and not stored", "[x12][limits][hostile]") {
	auto t0 = std::chrono::steady_clock::now();
	auto ics = Parse(File(Set("0001") + Set("0002", "REF*" + std::string(60u << 20, 'A')) + Set("0003")));
	CHECK(Seconds(t0) < Budget(1.0));
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
	CHECK(ics[0].messages[1].text.size() < 1000);
	CHECK_FALSE(ics[0].messages[2].failed);
}

TEST_CASE("x12: diagnostics lists are capped at kMaxEdiDiagnostics, the last says so", "[x12][limits]") {
	// 150 groups, each with a GE that does not count its sets
	std::string body;
	for (int i = 0; i < 150; i++) {
		body += "GS*IN*S*R*20240131*1230*1*X*004010~GE*7*1~";
	}
	auto ics = Parse(Isa() + body + "IEA*150*000000001~");
	REQUIRE(ics[0].warnings.size() == kMaxEdiDiagnostics);
	CHECK(ics[0].warnings.back().rule == "edi.diagnostics_capped");
	CHECK(ics[0].warnings.back().severity == Severity::Info);
}

TEST_CASE("x12: locations name the tag and the element, never a qualifier", "[x12]") {
	auto ics = Parse(File("ST*810*0001~TDS*255438~SE*9*0002~"));
	auto &w = ics[0].messages[0].warnings;
	REQUIRE(w.size() == 2);
	CHECK(w[0].location == "SE01");
	CHECK(w[1].location == "SE02");
	auto bad = Parse(File("ST*810*0001~a*1~SE*3*0001~"));
	CHECK(bad[0].messages[0].error.location == "ST");
	auto wrapped = Parse(File("ST*810*0001~TDS*25\n5438~SE*3*0001~"));
	REQUIRE(wrapped[0].messages[0].warnings.size() == 1);
	CHECK(wrapped[0].messages[0].warnings[0].location == "TDS");
}

// ---- files that mix the two syntaxes ------------------------------------------------------------------------------

namespace {
const std::string kEdifactFile =
    "UNB+UNOA:3+SENDER+RECEIVER+060515:1434+7'UNH+1+INVOIC:D:96A:UN'BGM+380+X'UNT+3+1'UNZ+1+7'";
std::vector<EdiInterchange> ParseMixed(const std::string &bytes) {
	ParseContext ctx;
	return ParseEdiInterchanges(ByteView(bytes), ctx);
}
} // namespace

TEST_CASE("mixed: an EDIFACT interchange followed by an X12 interchange gives both", "[x12][mixed]") {
	std::string x12 = File(Ok("0001"));
	for (std::string sep : {"", "\n", "\r\n  "}) {
		auto bytes = kEdifactFile + sep + x12;
		auto ics = ParseMixed(bytes);
		REQUIRE(ics.size() == 2);
		CHECK(ics[0].syntax == EdiSyntax::Edifact);
		CHECK(ics[1].syntax == EdiSyntax::X12);
		CHECK(ics[0].messages.size() == 1);
		CHECK(ics[1].messages.size() == 1);
		CHECK(ics[0].warnings.empty());
		CHECK(ics[1].warnings.empty());
		CHECK(ics[0].messages[0].warnings.empty());
		CHECK(ics[1].messages[0].warnings.empty());
		// offsets are absolute in the file
		CHECK(ics[1].messages[0].offset == bytes.find("ST*810"));
		CHECK(ics[1].envelope_segments.Seg(0).offset() == bytes.find("ISA*"));
		CHECK(ics[0].messages[0].offset == bytes.find("UNH+"));
	}
}

TEST_CASE("mixed: an X12 interchange followed by an EDIFACT interchange gives both", "[x12][mixed]") {
	std::string x12 = File(Ok("0001"));
	for (std::string una : {"", "UNA:+.? '"}) {
		auto bytes = x12 + "\n" + una + kEdifactFile;
		auto ics = ParseMixed(bytes);
		REQUIRE(ics.size() == 2);
		CHECK(ics[0].syntax == EdiSyntax::X12);
		CHECK(ics[1].syntax == EdiSyntax::Edifact);
		CHECK(ics[0].warnings.empty());
		CHECK(ics[1].warnings.empty());
		CHECK(ics[1].messages.size() == 1);
		CHECK(ics[1].messages[0].offset == bytes.find("UNH+"));
	}
	// three interchanges, alternating
	auto ics = ParseMixed(x12 + kEdifactFile + Isa("~", 'U', "00401", ':', "000000002") +
	                       "GS*IN*S*R*20240131*1230*1*X*004010~" + Ok("0002") + "GE*1*1~IEA*1*000000002~");
	REQUIRE(ics.size() == 3);
	CHECK(ics[2].syntax == EdiSyntax::X12);
	CHECK(ics[2].warnings.empty());
}

TEST_CASE("mixed: a single-syntax file reads as before, junk after it keeps the old diagnostics", "[x12][mixed]") {
	auto only = ParseMixed(File(Ok("0001")));
	REQUIRE(only.size() == 1);
	CHECK(only[0].warnings.empty());
	CHECK(ParseMixed(kEdifactFile).size() == 1);
	// junk after X12: the same warning as ParseX12 alone
	std::string junk = File(Ok("0001")) + "hello, this is not EDI";
	auto a = ParseMixed(junk);
	auto b = Parse(junk);
	REQUIRE(a.size() == 1);
	REQUIRE(a[0].warnings.size() == b[0].warnings.size());
	CHECK(a[0].warnings[0].rule == b[0].warnings[0].rule);
	// junk after EDIFACT: the same as ParseEdifact alone
	ParseContext ctx;
	std::string junk2 = kEdifactFile + "hello, this is not EDI";
	auto c = ParseMixed(junk2);
	auto d = ParseEdifact(ByteView(junk2), ctx);
	REQUIRE(c.size() == d.size());
	CHECK(c[0].warnings.size() == d[0].warnings.size());
	// no EDI at all stays a file error
	CHECK_THROWS_AS(ParseMixed("hello"), EdiError);
	CHECK_THROWS_AS(ParseMixed(""), EdiError);
	// a UNH-only file is EDIFACT
	CHECK(ParseMixed("UNH+1+INVOIC:D:96A:UN'BGM+380+X'UNT+3+1'").size() == 1);
}

TEST_CASE("mixed: an EDIFACT message cut off by an ISA fails, the X12 interchange is read", "[x12][mixed]") {
	auto ics = ParseMixed("UNB+UNOA:3+S+R+060515:1434+7'UNH+1+INVOIC:D:96A:UN'BGM+380+X'" + File(Ok("0001")));
	REQUIRE(ics.size() == 2);
	CHECK(ics[0].messages[0].failed);
	CHECK(ics[1].syntax == EdiSyntax::X12);
	CHECK_FALSE(ics[1].messages[0].failed);
}

// ---- review round 2: the resync boundary is capped, an oversized ST is one failed set, mixed-file tails ---------------

namespace {
std::string Sets3(const std::string &middle) {
	return Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~" + Set("0001") + middle + Set("0003") + "GE*3*1~IEA*1*000000001~";
}
} // namespace

TEST_CASE("x12: an ST after a failed set is capped like any other segment", "[x12][limits][hostile]") {
	std::string bad = "ST*810*0002~REF" + Repeat("*A", 1000) + "~";
	std::string big = "ST*810*0003*" + std::string(2u << 20, 'A') + "~BIG*1~SE*3*0003~";
	auto ics = Parse(Isa() + "GS*IN*S*R*20240131*1230*1*X*004010~" + Set("0001") + bad + big + Set("0004") +
	                 "GE*4*1~IEA*1*000000001~");
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 4);
	CHECK_FALSE(ics[0].messages[0].failed);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_elements");
	REQUIRE(ics[0].messages[2].failed);
	CHECK(ics[0].messages[2].error.kind == DiagKind::Limit);
	CHECK(ics[0].messages[2].error.rule == "limit.edi_segment");
	CHECK(ics[0].messages[2].text.size() < 1000);
	CHECK_FALSE(ics[0].messages[3].failed);
	CHECK(ics[0].messages[3].reference == "0004");
}

TEST_CASE("x12: an oversized ST after a closed set fails that set only", "[x12][limits]") {
	auto ics = Parse(Sets3("ST*810*0002*" + std::string((1u << 20) + 10, 'A') + "~BIG*1~SE*3*0002~"));
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 3);
	CHECK_FALSE(ics[0].messages[0].failed);
	REQUIRE(ics[0].messages[1].failed);
	CHECK(ics[0].messages[1].error.kind == DiagKind::Limit);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
	CHECK(ics[0].messages[1].text.size() < 1000);
	CHECK_FALSE(ics[0].messages[2].failed);
	CHECK(ics[0].messages[2].reference == "0003");
	CHECK(ics[0].warnings.empty()); // GE and IEA are read and the counts agree
}

TEST_CASE("mixed: a broken ISA after an EDIFACT interchange keeps the interchange and warns", "[x12][mixed]") {
	// ISA16 is a letter: no separators can be told from this ISA (the strict check of the X12 reader)
	std::string broken = Isa("~", 'U', "00401", 'A') + "GS*IN*S*R*20240131*1230*1*X*004010~" + Ok("0001") + "GE*1*1~IEA*1*000000001~";
	auto ics = ParseMixed(kEdifactFile + "\n" + broken);
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].syntax == EdiSyntax::Edifact);
	REQUIRE(ics[0].messages.size() == 1);
	CHECK_FALSE(ics[0].messages[0].failed);
	CHECK_FALSE(ics[0].warnings.empty());
}

TEST_CASE("mixed: a broken UNB after an X12 interchange keeps the interchange and warns", "[x12][mixed]") {
	std::string broken = "UNB+UNOX:3+S+R+060515:1434+1'UNH+1+INVOIC:D:96A:UN'BGM+1'UNT+3+1'UNZ+1+1'";
	std::string bytes = File(Ok("0001")) + "\n" + broken;
	auto ics = ParseMixed(bytes);
	REQUIRE(ics.size() == 1);
	CHECK(ics[0].syntax == EdiSyntax::X12);
	REQUIRE(ics[0].messages.size() == 1);
	CHECK_FALSE(ics[0].messages[0].failed);
	REQUIRE_FALSE(ics[0].warnings.empty());
	auto &w = ics[0].warnings.back();
	CHECK(w.rule == "edi.syntax.charset");
	CHECK(w.severity == Severity::Warning);
	CHECK(w.kind == DiagKind::EdiSyntax);
	CHECK(w.location.find("byte " + std::to_string(bytes.find("UNB"))) != std::string::npos);
	// a first part that is broken stays a file error
	CHECK_THROWS_AS(ParseMixed(broken), EdiError);
}

TEST_CASE("mixed: the node budget in a later part stays a file error", "[x12][mixed][limits]") {
	std::string x12 = File(Ok("0001"));
	Limits limits;
	for (uint64_t n = 1; n < 2000; n++) {
		limits.max_nodes = n;
		try {
			Parse(x12, limits);
		} catch (EdiError &) {
			continue;
		}
		break; // the smallest budget the X12 interchange fits in
	}
	ParseContext ctx(limits);
	CHECK_THROWS_AS(ParseEdiInterchanges(ByteView(x12 + "\n" + kEdifactFile), ctx), EdiError);
}
