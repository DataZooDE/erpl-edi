// The EDIFACT tokeniser (ADR 0006, decisions 1-6, 9). Expected values are read by hand from the committed
// real files (each test quotes the segment it comes from) or follow from how a synthetic input is built;
// they never come from the tokeniser's own output.
#include "catch.hpp"
#include "test_timing.hpp"
#include "edi_core.hpp"
#include "edi_segments.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/resource.h>

using namespace edi;

namespace {
using edi_test::Budget;
using edi_test::Seconds;

const char *const kD97B = "test/data/committed/staedi/invoic_d97b.edi";
const char *const kD97BWrapped = "test/data/committed/staedi/wrapped_invoic_d97b.edi";
const char *const kD97BBad = "test/data/committed/staedi/invoic_d97b_bad.edi";
const char *const kD97BUna = "test/data/committed/staedi/invoic_d97b_una.edi";
const char *const kD93A = "test/data/committed/staedi/invoic_d93a_una.edi";
const char *const kGroup = "test/data/committed/staedi/orders-with-group.edi";
const char *const kSmooks = "test/data/committed/smooks/invoic.txt";
const char *const kSmooksUna = "test/data/committed/smooks/INVOIC_D.03B_Interchange_with_UNA.txt";
const char *const kOrdrsp = "test/data/committed/edinet/edifact.ORDRSP.edi";
const char *const kIssue288 = "test/data/committed/edinet/edifact.Issue288.D01B.INVOIC.edi";

std::string Slurp(const std::string &path) {
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::vector<EdiInterchange> Parse(const std::string &bytes, Limits limits = Limits()) {
	ParseContext ctx(limits);
	return ParseEdifact(ByteView(bytes), ctx);
}

EdiInterchange ParseOne(const std::string &bytes) {
	auto all = Parse(bytes);
	REQUIRE(all.size() == 1);
	return std::move(all[0]);
}

// The diagnostic of the EdiError ParseEdifact throws, or a failure.
Diagnostic Refusal(const std::string &bytes, Limits limits = Limits(), const std::atomic<bool> *cancel = nullptr) {
	ParseContext ctx(limits, cancel);
	try {
		ParseEdifact(ByteView(bytes), ctx);
	} catch (EdiError &e) {
		return e.diag;
	}
	FAIL("expected EdiError");
	return Diagnostic();
}

int CountRule(const std::vector<Diagnostic> &diags, const char *rule) {
	int n = 0;
	for (auto &d : diags) {
		n += d.rule == rule;
	}
	return n;
}

const Diagnostic &Rule(const std::vector<Diagnostic> &diags, const char *rule) {
	for (auto &d : diags) {
		if (d.rule == rule) {
			return d;
		}
	}
	FAIL("no diagnostic " << rule);
	return diags[0];
}

//! The n-th (0-based) segment with this tag.
EdiSegmentRef Nth(const EdiMessage &m, const std::string &tag, int n = 0) {
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		if (m.Seg(i).tag() == tag && n-- == 0) {
			return m.Seg(i);
		}
	}
	FAIL("no segment " << tag);
	return m.Seg(0);
}

std::vector<std::string> Tags(const EdiMessage &m) {
	std::vector<std::string> tags;
	for (size_t i = 0; i < m.SegmentCount(); i++) {
		tags.push_back(std::string(m.Seg(i).tag()));
	}
	return tags;
}

std::string Replace(std::string s, const std::string &from, const std::string &to) {
	for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) {
		s.replace(at, from.size(), to);
	}
	return s;
}

//! The error of the only failed message of a file that is read without a file error (ADR 0006, decision 6): a limit
//! inside UNH..UNT fails that message, not the file.
Diagnostic MessageError(const std::string &bytes, size_t failed_index = 0, Limits limits = Limits()) {
	auto ics = Parse(bytes, limits);
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() > failed_index);
	REQUIRE(ics[0].messages[failed_index].failed);
	return ics[0].messages[failed_index].error;
}


// A small valid interchange to build hostile and broken variants from.
const std::string kUnb = "UNB+UNOA:3+SENDER+RECEIVER+060515:1434+1'";
const std::string kUnz = "UNZ+1+1'";
std::string Msg(const std::string &ref, const std::string &body = "BGM+380+X'", int extra_segments = 0) {
	// UNH + body segments (one in the default body) + UNT
	return "UNH+" + ref + "+INVOIC:D:96A:UN'" + body + "UNT+" + std::to_string(3 + extra_segments) + "+" + ref + "'";
}

} // namespace

// ---- real files ----------------------------------------------------------------------------------------------------

TEST_CASE("staedi INVOIC D97B: envelope, message, values, UTF-8 name with a charset warning", "[edifact]") {
	auto raw = Slurp(kD97B);
	auto ic = ParseOne(raw);
	CHECK(ic.syntax == EdiSyntax::Edifact);
	// UNB+UNOA:3+005435656:1+006415160:1+060515:1434+00000000000778'
	CHECK(ic.envelope.present);
	CHECK(ic.envelope.charset == "UNOA");
	CHECK(ic.envelope.syntax_version == "3");
	CHECK(ic.envelope.sender == "005435656");
	CHECK(ic.envelope.sender_qualifier == "1");
	CHECK(ic.envelope.receiver == "006415160");
	CHECK(ic.envelope.receiver_qualifier == "1");
	CHECK(ic.envelope.prepared_date == "2006-05-15");
	CHECK(ic.envelope.prepared_time == "14:34");
	CHECK(ic.envelope.control_reference == "00000000000778");
	CHECK_FALSE(ic.envelope.test);
	// no UNA: defaults, no repetition separator for syntax 3
	CHECK(ic.separators.component == ':');
	CHECK(ic.separators.element == '+');
	CHECK(ic.separators.decimal_mark == '.');
	CHECK(ic.separators.release == '?');
	CHECK(ic.separators.segment == '\'');
	CHECK(ic.separators.repetition == 0);
	CHECK(Tags(ic.envelope_segments) == std::vector<std::string> {"UNB", "UNZ"});

	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+00000000000117+INVOIC:D:97B:UN'
	CHECK(m.reference == "00000000000117");
	CHECK(m.type == "INVOIC");
	CHECK(m.version == "D97B");
	CHECK(m.association == "");
	CHECK_FALSE(m.failed);
	CHECK(m.offset == raw.find("UNH+"));
	CHECK(m.warnings.empty());
	CHECK(m.SegmentCount() == 24); // UNH..UNT inclusive, as UNT+24 says
	CHECK(m.Seg(0).tag() == "UNH");
	CHECK(m.Seg(23).tag() == "UNT");

	// BGM+380+342459+9'
	auto bgm = Nth(m, "BGM");
	CHECK(bgm.Get(0) == "380");
	CHECK(bgm.Get(1) == "342459");
	CHECK(bgm.Get(2) == "9");
	CHECK(bgm.ElementCount() == 3);
	CHECK(bgm.offset() == raw.find("BGM+"));
	// DTM+3:20060515:102'
	auto dtm = Nth(m, "DTM");
	CHECK(dtm.Get(0, 0) == "3");
	CHECK(dtm.Get(0, 1) == "20060515");
	CHECK(dtm.Get(0, 2) == "102");
	CHECK(dtm.ComponentCount(0) == 3);
	// MOA+203:1202.58'
	auto moa = Nth(m, "MOA");
	CHECK(moa.Qualifier() == "203");
	CHECK(moa.Get(0, 1) == "1202.58");
	// NAD+SE+005435656::16++BÜTTNER WIDGET COMPANY'  (the file is UTF-8 although UNB says UNOA)
	auto nad = Nth(m, "NAD", 1);
	CHECK(nad.Get(0) == "SE");
	CHECK(nad.Get(1, 0) == "005435656");
	CHECK(nad.Get(1, 1) == "");
	CHECK(nad.Get(1, 2) == "16");
	CHECK(nad.Get(2) == "");
	CHECK(nad.Get(3) == "B\xC3\x9CTTNER WIDGET COMPANY");
	CHECK(nad.Get(9) == ""); // absent reads as ""
	// UNZ+1+00000000000778' agrees with UNB and the message count: the only warning is the charset
	REQUIRE(ic.warnings.size() == 1);
	auto &w = ic.warnings[0];
	CHECK(w.rule == "edi.syntax.charset_mismatch");
	CHECK(w.kind == DiagKind::EdiSyntax);
	CHECK(w.severity == Severity::Info); // real files nearly always have it and the reader can do nothing about it
	CHECK(w.message.find("UNOA") != std::string::npos);
	CHECK(w.message.find(std::to_string(raw.find("\xC3\x9C"))) != std::string::npos); // the first offset
}

TEST_CASE("staedi INVOIC D93A with UNA: decimal comma stays text", "[edifact]") {
	auto ic = ParseOne(Slurp(kD93A));
	// UNA:+,? '
	CHECK(ic.separators.decimal_mark == ',');
	CHECK(ic.separators.component == ':');
	CHECK(ic.separators.element == '+');
	CHECK(ic.separators.release == '?');
	CHECK(ic.separators.repetition == 0); // reserved position is a space
	CHECK(Tags(ic.envelope_segments) == std::vector<std::string> {"UNA", "UNB", "UNZ"});
	// UNB+UNOA:2+FHPEDAL+HUBERGMBH+990802:1557+9908021557'  (pivot: 99 -> 1999)
	CHECK(ic.envelope.charset == "UNOA");
	CHECK(ic.envelope.syntax_version == "2");
	CHECK(ic.envelope.sender == "FHPEDAL");
	CHECK(ic.envelope.receiver == "HUBERGMBH");
	CHECK(ic.envelope.prepared_date == "1999-08-02");
	CHECK(ic.envelope.prepared_time == "15:57");
	CHECK(ic.envelope.control_reference == "9908021557");
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+INVOIC0001+INVOIC:D:93A:UN'   ... UNT+28+INVOIC0001'
	CHECK(m.reference == "INVOIC0001");
	CHECK(m.version == "D93A");
	CHECK(m.SegmentCount() == 28);
	CHECK(m.warnings.empty());
	// MOA+66:750' then MOA+66:19,9'
	auto moa = Nth(m, "MOA", 1);
	CHECK(moa.Get(0, 0) == "66");
	CHECK(moa.Get(0, 1) == "19,9");
	std::string number;
	REQUIRE(EdiNumber(moa.Get(0, 1), ic.separators.decimal_mark, number));
	CHECK(number == "19.9");
	// NAD+SE++Fahrradhandel Pedal++Wagingerstr. 5+München++81549'
	CHECK(Nth(m, "NAD").Get(5) == "M\xC3\xBCnchen");
	// TAX+7+VAT+++:::16+S'  : elements 7, VAT, "", "", ":::16", S
	CHECK(Nth(m, "TAX").Get(4, 3) == "16");
	CHECK(Nth(m, "TAX").Get(5) == "S");
	// the file is UTF-8 under UNOA: that and nothing else is reported
	REQUIRE(ic.warnings.size() == 1);
	CHECK(ic.warnings[0].rule == "edi.syntax.charset_mismatch");
}

TEST_CASE("smooks INVOIC: released apostrophe, repetition separator from UNA, test flag", "[edifact]") {
	auto ic = ParseOne(Slurp(kSmooks));
	// UNA:+.?*'  : the fifth character is the repetition separator
	CHECK(ic.separators.repetition == '*');
	CHECK(ic.separators.decimal_mark == '.');
	// UNB+UNOC:4+5790000274017:14+5708601000836:14+990420:1137+17++INVOIC++++1'
	CHECK(ic.envelope.charset == "UNOC");
	CHECK(ic.envelope.syntax_version == "4");
	CHECK(ic.envelope.sender == "5790000274017");
	CHECK(ic.envelope.sender_qualifier == "14");
	CHECK(ic.envelope.receiver == "5708601000836");
	CHECK(ic.envelope.prepared_date == "1999-04-20");
	CHECK(ic.envelope.prepared_time == "11:37");
	CHECK(ic.envelope.control_reference == "17");
	CHECK(ic.envelope.test);
	CHECK(Tags(ic.envelope_segments).front() == "UNA");
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+30+INVOIC:D:03B:UN'  ... UNT+36+30'
	CHECK(m.reference == "30");
	CHECK(m.type == "INVOIC");
	CHECK(m.version == "D03B");
	CHECK(m.SegmentCount() == 36);
	// IMD+F++::::Collectors edition of The Hobbit with Tolkien?'s original colours on sleeve'
	auto imd = Nth(m, "IMD");
	CHECK(imd.Get(2, 4) == "Collectors edition of The Hobbit with Tolkien's original colours on sleeve");
	CHECK(imd.ElementCount() == 3);
	// CUX+3*1'  : one element, two repetitions
	auto cux = Nth(m, "CUX");
	CHECK(cux.RepetitionCount(0) == 2);
	CHECK(cux.Get(0, 0, 0) == "3");
	CHECK(cux.Get(0, 0, 1) == "1");
	// MOA+66:49.15:GBP'
	CHECK(Nth(m, "MOA").Get(0, 1) == "49.15");
	CHECK(m.warnings.empty());
	CHECK(ic.warnings.empty()); // UNZ+1+17'
}

TEST_CASE("wrapped INVOIC D97B reads like the unwrapped file, with one line_breaks warning", "[edifact]") {
	// The wrapped file is the plain one cut every N bytes: UNB..000 / 00000000778'UNH+... / BGM / +380 ...
	auto plain = ParseOne(Slurp(kD97B));
	auto wrapped = ParseOne(Slurp(kD97BWrapped));
	CHECK(wrapped.envelope.control_reference == "00000000000778");
	CHECK(wrapped.envelope.prepared_date == "2006-05-15");
	REQUIRE(wrapped.messages.size() == 1);
	auto &a = plain.messages[0];
	auto &b = wrapped.messages[0];
	REQUIRE(a.SegmentCount() == b.SegmentCount());
	for (size_t i = 0; i < a.SegmentCount(); i++) {
		INFO("segment " << i);
		REQUIRE(a.Seg(i).tag() == b.Seg(i).tag());
		REQUIRE(a.Seg(i).ElementCount() == b.Seg(i).ElementCount());
		for (size_t e = 0; e < a.Seg(i).ElementCount(); e++) {
			for (size_t c = 0; c < a.Seg(i).ComponentCount(e); c++) {
				CHECK(a.Seg(i).Get(e, c) == b.Seg(i).Get(e, c));
			}
		}
	}
	CHECK(Nth(b, "BGM").Get(1) == "342459");
	CHECK(Nth(b, "NAD", 1).Get(3) == "B\xC3\x9CTTNER WIDGET COMPANY");
	CHECK(CountRule(b.warnings, "edi.syntax.line_breaks") == 1);
	CHECK(b.warnings.size() == 1); // UNT+24 still agrees
	CHECK(CountRule(a.warnings, "edi.syntax.line_breaks") == 0);
	// UNB and UNZ are wrapped too: one warning for the interchange
	CHECK(CountRule(wrapped.warnings, "edi.syntax.line_breaks") == 1);
}

TEST_CASE("wrapped file: offsets still point into the original bytes", "[edifact]") {
	auto raw = Slurp(kD97BWrapped);
	auto ic = ParseOne(raw);
	auto &m = ic.messages[0];
	// "...778'UNH+00000000000117..." : UNH starts right after the wrapped UNB
	CHECK(m.offset == raw.find("UNH+"));
	// "BGM\n+380+342459+9'" : the tag starts at BGM although a line break splits tag and elements
	CHECK(Nth(m, "BGM").offset() == raw.find("BGM"));
}

TEST_CASE("staedi bad INVOIC: wrong values are tokenised as written, the counts agree", "[edifact]") {
	auto ic = ParseOne(Slurp(kD97BBad));
	auto &m = ic.messages[0];
	// UNS+S' occurs twice, so UNH..UNT is 25 segments and UNT+25 is right
	CHECK(m.SegmentCount() == 25);
	CHECK(m.warnings.empty());
	CHECK(Nth(m, "NAD").Get(0) == "BYZZ");             // NAD+BYZZ+792820524::16++CUMMINS...'
	CHECK(Nth(m, "QTY").Get(0, 1) == "1020A");         // QTY+47:1020A:EA'
	CHECK(Nth(m, "PRI").Get(0, 1) == "$1.179");        // PRI+INV:$1.179'
	CHECK(Nth(m, "UNS", 1).Get(0) == "S");
}

TEST_CASE("staedi INVOIC with a custom UNA: component = and element * and terminator ~", "[edifact]") {
	auto ic = ParseOne(Slurp(kD97BUna));
	// UNA=*.? ~
	CHECK(ic.separators.component == '=');
	CHECK(ic.separators.element == '*');
	CHECK(ic.separators.segment == '~');
	CHECK(ic.separators.repetition == 0);
	// UNB*UNOA=3*005435656=1*006?415160=1*060515=1434*00000000000778~  : ?4 is a released 4
	CHECK(ic.envelope.receiver == "006415160");
	CHECK(ic.envelope.charset == "UNOA");
	auto &m = ic.messages[0];
	CHECK(m.version == "D97B");
	// IMD*F**===WIDGET~
	CHECK(Nth(m, "IMD").Get(2, 3) == "WIDGET");
	CHECK(m.warnings.empty());
	CHECK(ic.warnings.empty()); // pure ASCII
}

TEST_CASE("staedi ORDERS with UNG/UNE: groups are envelope segments, UNH wins over UNG", "[edifact]") {
	auto raw = Slurp(kGroup);
	auto ic = ParseOne(raw);
	// UNB+UNOA:3+5400110000009:14+5013546107732:14+010502:1237+2722166169492+++I+0+EANCOM+1'
	CHECK(ic.envelope.prepared_date == "2001-05-02");
	CHECK(ic.envelope.prepared_time == "12:37");
	CHECK(ic.envelope.control_reference == "2722166169492");
	CHECK(ic.envelope.test);
	CHECK(Tags(ic.envelope_segments) == std::vector<std::string> {"UNB", "UNG", "UNE", "UNZ"});
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+1+ORDERS:D:96B:UN:EAN008B'  while UNG says D:96A:EAN008A
	CHECK(m.reference == "1");
	CHECK(m.type == "ORDERS");
	CHECK(m.version == "D96B");
	CHECK(m.association == "EAN008B");
	CHECK(CountRule(m.warnings, "edi.syntax.group") == 1);
	// UNH..UNT is 18 segments (UNH BGM DTM FTX NAD NAD LIN PIA IMD IMD MEA MEA QTY QTY PRI SCC UNS UNT), UNT says 21
	CHECK(m.SegmentCount() == 18);
	auto &count = Rule(m.warnings, "edi.syntax.count");
	CHECK(count.message.find("21") != std::string::npos);
	CHECK(count.message.find("18") != std::string::npos);
	CHECK(CountRule(m.warnings, "edi.syntax.reference") == 0); // UNT+21+1
	// DTM+137:200105022200:203'
	CHECK(Nth(m, "DTM").Get(0, 1) == "200105022200");
	CHECK(Nth(m, "DTM").Get(0, 2) == "203");
	// UNZ+1+2722166169492' counts the one group; UNE+1+1'
	CHECK(ic.warnings.empty());
	CHECK(m.warnings.size() == 2);
}

TEST_CASE("edinet ORDRSP: UNT count and reference and UNZ reference are wrong", "[edifact]") {
	auto raw = Slurp(kOrdrsp);
	auto ic = ParseOne(raw);
	// UNA:+.? 'UNB+UNOC:3+9900080000007:500+990000000000X:500+160321:1425+DAREFNR0000001'UNH+...  (no line breaks)
	CHECK(ic.envelope.charset == "UNOC");
	CHECK(ic.envelope.sender == "9900080000007");
	CHECK(ic.envelope.sender_qualifier == "500");
	CHECK(ic.envelope.prepared_date == "2016-03-21");
	CHECK(ic.envelope.prepared_time == "14:25");
	CHECK(ic.envelope.control_reference == "DAREFNR0000001");
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+9IMX20YSP0009+ORDRSP:D:10A:UN:1.1e'
	CHECK(m.reference == "9IMX20YSP0009");
	CHECK(m.type == "ORDRSP");
	CHECK(m.version == "D10A");
	CHECK(m.association == "1.1e");
	// UNH, BGM, DTM, IMD, DTM, DTM, IMD, IMD, IMD, RFF, DTM, RFF, AJT, NAD, CTA, COM, COM, NAD, NAD, LOC, CUX,
	// LIN, QTY, MOA, FTX, PRI, RFF, RFF, UNS, MOA, UNT = 31 segments; UNT+17+9IM20YSP9'
	CHECK(m.SegmentCount() == 31);
	auto &count = Rule(m.warnings, "edi.syntax.count");
	CHECK(count.message.find("17") != std::string::npos);
	CHECK(count.message.find("31") != std::string::npos);
	CHECK(CountRule(m.warnings, "edi.syntax.reference") == 1);
	CHECK(m.warnings.size() == 2);
	CHECK_FALSE(m.failed); // the message is still delivered
	// COM+?+49 123 45678 8652:TE'  : the released + is part of the value
	auto com = Nth(m, "COM");
	CHECK(com.Get(0, 0) == "+49 123 45678 8652");
	CHECK(com.Get(0, 1) == "TE");
	// FTX+ACB+++Text1:Text2:Text3:Text4:Text5'
	CHECK(Nth(m, "FTX").Get(3, 4) == "Text5");
	// UNZ+1+DAREFNR00001' : one message, but the reference differs from UNB's
	CHECK(CountRule(ic.warnings, "edi.syntax.reference") == 1);
	CHECK(CountRule(ic.warnings, "edi.syntax.count") == 0);
	CHECK(ic.warnings.size() == 1);
}

TEST_CASE("smooks D03B with UNA: UNT says 36, the message has 35 segments", "[edifact]") {
	auto ic = ParseOne(Slurp(kSmooksUna));
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// this file lacks the CUX segment of invoic.txt: UNH..UNT counts 35, UNT+36+30'
	CHECK(m.SegmentCount() == 35);
	CHECK(m.type == "INVOIC");
	CHECK(m.version == "D03B");
	CHECK(m.reference == "30");
	CHECK(CountRule(m.warnings, "edi.syntax.count") == 1);
	CHECK(CountRule(m.warnings, "edi.syntax.reference") == 0);
	CHECK(ic.envelope.test);
	// IMD+F++:::Collectors edition of The Hobbit with Tolkien?'s original colours on sleeve'
	CHECK(Nth(m, "IMD").Get(2, 3) == "Collectors edition of The Hobbit with Tolkien's original colours on sleeve");
	CHECK(ic.warnings.empty());
}

TEST_CASE("edinet Issue288 INVOIC D01B: reference of UNT and UNZ count and reference differ", "[edifact]") {
	auto ic = ParseOne(Slurp(kIssue288));
	// UNA:+.? '  UNB+UNOC:3+9999999999999:14+9999999999999:14+251008:1407+1256685'
	CHECK(ic.envelope.prepared_date == "2025-10-08");
	CHECK(ic.envelope.prepared_time == "14:07");
	CHECK(ic.envelope.control_reference == "1256685");
	REQUIRE(ic.messages.size() == 1);
	auto &m = ic.messages[0];
	// UNH+4+INVOIC:D:01B:UN:EAN010'  ... UNT+22+1256685'
	CHECK(m.reference == "4");
	CHECK(m.type == "INVOIC");
	CHECK(m.version == "D01B");
	CHECK(m.association == "EAN010");
	CHECK(m.SegmentCount() == 22);
	CHECK(CountRule(m.warnings, "edi.syntax.count") == 0);
	CHECK(CountRule(m.warnings, "edi.syntax.reference") == 1); // UNT ends in 1256685, UNH says 4
	// CUX+2:EUR:4'
	CHECK(Nth(m, "CUX").Get(0, 1) == "EUR");
	// UNZ+1256685+2' : count 1256685 for one message, reference 2 for UNB's 1256685
	CHECK(CountRule(ic.warnings, "edi.syntax.count") == 1);
	CHECK(CountRule(ic.warnings, "edi.syntax.reference") == 1);
}

// ---- envelope forms ------------------------------------------------------------------------------------------------

TEST_CASE("a file without UNB starts at UNH: default separators and no_envelope", "[edifact]") {
	auto ic = ParseOne(Msg("7"));
	CHECK_FALSE(ic.envelope.present);
	CHECK(CountRule(ic.warnings, "edi.syntax.no_envelope") == 1);
	REQUIRE(ic.messages.size() == 1);
	CHECK(ic.messages[0].reference == "7");
	CHECK(ic.messages[0].SegmentCount() == 3);
	CHECK(ic.messages[0].warnings.empty());
	// with a UNA in front its separators apply
	auto una = ParseOne("UNA:+,? '" + Msg("7", "BGM+380+1,5'"));
	CHECK_FALSE(una.envelope.present);
	CHECK(una.separators.decimal_mark == ',');
	CHECK(Tags(una.envelope_segments) == std::vector<std::string> {"UNA"});
	CHECK(Nth(una.messages[0], "BGM").Get(1) == "1,5");
}

TEST_CASE("syntax 4 without UNA reads * as repetition separator, syntax 3 does not", "[edifact]") {
	auto v4 = ParseOne("UNB+UNOA:4+S+R+060515:1434+1'" + Msg("1", "FTX+A+B*C'") + kUnz);
	CHECK(v4.separators.repetition == '*');
	auto ftx = Nth(v4.messages[0], "FTX");
	CHECK(ftx.RepetitionCount(1) == 2);
	CHECK(ftx.Get(1, 0, 1) == "C");
	auto v3 = ParseOne(kUnb + Msg("1", "FTX+A+B*C'") + kUnz);
	CHECK(v3.separators.repetition == 0);
	CHECK(Nth(v3.messages[0], "FTX").Get(1) == "B*C");
}

TEST_CASE("UTF-8 BOM is skipped, offsets count the original bytes", "[edifact]") {
	std::string raw = "\xEF\xBB\xBF" + Slurp(kD97B);
	CHECK(LooksLikeEdifact(ByteView(raw)));
	auto ic = ParseOne(raw);
	CHECK(ic.envelope.charset == "UNOA");
	CHECK(ic.messages[0].offset == raw.find("UNH+"));
	CHECK(Nth(ic.messages[0], "BGM").offset() == raw.find("BGM+"));
	CHECK(raw.find("UNH+") > 3);
}

TEST_CASE("CRLF and blanks between segments are ignored silently", "[edifact]") {
	auto raw = Replace(Slurp(kD97B), "'\n", "'\r\n  \t");
	auto ic = ParseOne(raw);
	auto &m = ic.messages[0];
	CHECK(m.SegmentCount() == 24);
	CHECK(m.warnings.empty());
	CHECK(CountRule(ic.warnings, "edi.syntax.line_breaks") == 0);
	CHECK(Nth(m, "BGM").Get(1) == "342459");
	CHECK(Nth(m, "BGM").offset() == raw.find("BGM+"));
}

TEST_CASE("release character escapes separators, itself and the terminator", "[edifact]") {
	auto ic = ParseOne(kUnb + Msg("1", "FTX+AAA+A??B?+C?:D?'E+F'") + kUnz);
	auto ftx = Nth(ic.messages[0], "FTX");
	CHECK(ftx.Get(0) == "AAA");
	CHECK(ftx.Get(1, 0) == "A?B+C:D'E");
	CHECK(ftx.ComponentCount(1) == 1);
	CHECK(ftx.Get(2) == "F");
}

TEST_CASE("several interchanges in one file", "[edifact]") {
	std::string first = "UNA:+,? '" + kUnb + Msg("1") + kUnz;
	std::string second = "UNB+UNOA:3+S2+R2+070101:0900+2'" + Msg("2") + Msg("3") + "UNZ+2+2'";
	std::string raw = first + "\r\n" + second + "\n";
	auto all = Parse(raw);
	REQUIRE(all.size() == 2);
	CHECK(all[0].separators.decimal_mark == ','); // the UNA belongs to the first interchange only
	CHECK(all[1].separators.decimal_mark == '.');
	CHECK(all[0].envelope.control_reference == "1");
	CHECK(all[1].envelope.control_reference == "2");
	CHECK(all[1].envelope.sender == "S2");
	CHECK(all[1].envelope.prepared_date == "2007-01-01");
	CHECK(all[0].messages.size() == 1);
	REQUIRE(all[1].messages.size() == 2);
	CHECK(all[1].messages[1].reference == "3");
	CHECK(all[1].messages[0].offset == raw.find("UNH+2+"));
	CHECK(all[0].warnings.empty());
	CHECK(all[1].warnings.empty());
	CHECK(Tags(all[1].envelope_segments) == std::vector<std::string> {"UNB", "UNZ"});
}

TEST_CASE("UNZ counts groups when UNG is used, messages otherwise", "[edifact]") {
	// two messages in one group: UNZ+1 (groups) is right, UNZ+2 would be wrong
	std::string grouped = kUnb + "UNG+INVOIC+S+R+060515:1434+1+UN+D:96A'" + Msg("1") + Msg("2") + "UNE+2+1'UNZ+1+1'";
	CHECK(ParseOne(grouped).warnings.empty());
	auto wrong = ParseOne(Replace(grouped, "UNZ+1+1'", "UNZ+2+1'"));
	CHECK(CountRule(wrong.warnings, "edi.syntax.count") == 1);
	auto plain = ParseOne(kUnb + Msg("1") + Msg("2") + "UNZ+2+1'");
	CHECK(plain.warnings.empty());
	// a missing UNZ
	auto open = ParseOne(kUnb + Msg("1"));
	CHECK(CountRule(open.warnings, "edi.syntax.truncated") == 1);
}

// ---- per-message errors --------------------------------------------------------------------------------------------

TEST_CASE("a message truncated before UNT fails, the next message is read", "[edifact]") {
	// UNH+1 has no UNT: the next UNH ends it
	auto ic = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+X'" + Msg("2") + "UNZ+2+1'");
	REQUIRE(ic.messages.size() == 2);
	CHECK(ic.messages[0].failed);
	CHECK(ic.messages[0].error.rule == "edi.syntax.truncated");
	CHECK(ic.messages[0].error.kind == DiagKind::EdiSyntax);
	CHECK(ic.messages[0].error.severity == Severity::Error);
	CHECK(ic.messages[0].reference == "1"); // header kept for the error row
	CHECK(ic.messages[0].type == "INVOIC");
	CHECK(ic.messages[0].SegmentCount() == 2);
	CHECK_FALSE(ic.messages[1].failed);
	CHECK(ic.messages[1].reference == "2");
	CHECK(ic.messages[1].warnings.empty());
	CHECK(ic.warnings.empty());
}

TEST_CASE("a message truncated by UNZ or by the end of the file fails", "[edifact]") {
	auto by_unz = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+X'UNZ+1+1'");
	REQUIRE(by_unz.messages.size() == 1);
	CHECK(by_unz.messages[0].failed);
	CHECK(by_unz.messages[0].error.rule == "edi.syntax.truncated");
	auto by_eof = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+X'");
	CHECK(by_eof.messages[0].failed);
	CHECK(by_eof.messages[0].error.rule == "edi.syntax.truncated");
	// the last segment has no terminator at all
	auto bare = ParseOne("UNH+1+INVOIC:D:96A:UN");
	REQUIRE(bare.messages.size() == 1);
	CHECK(bare.messages[0].failed);
	CHECK(bare.messages[0].error.rule == "edi.syntax.truncated");
	CHECK(bare.messages[0].type == "INVOIC");
}

TEST_CASE("a bad segment tag fails the message and resynchronises at the next UNH", "[edifact]") {
	for (std::string tag : {"B@M", "bgm", "BGMX", "", "B M"}) {
		INFO("tag '" << tag << "'");
		auto ic = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'" + tag + "+1'BGM+380+X'UNT+4+1'" + Msg("2") + "UNZ+2+1'");
		REQUIRE(ic.messages.size() == 2);
		CHECK(ic.messages[0].failed);
		CHECK(ic.messages[0].error.rule == "edi.syntax.tag");
		CHECK(ic.messages[0].SegmentCount() == 1); // only the UNH; the rest up to the next UNH is skipped
		CHECK_FALSE(ic.messages[1].failed);
		CHECK(ic.messages[1].reference == "2");
		CHECK(ic.messages[1].SegmentCount() == 3);
		CHECK(ic.warnings.empty());
	}
}

TEST_CASE("a bad tag with a released terminator is skipped to its real end", "[edifact]") {
	auto ic = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'B@M+a?'b'BGM+380+X'" + Msg("2") + "UNZ+2+1'");
	REQUIRE(ic.messages.size() == 2);
	CHECK(ic.messages[0].failed);
	CHECK_FALSE(ic.messages[1].failed);
}

TEST_CASE("U+2019 is not a terminator; the count warning says so", "[edifact]") {
	// BGM+380+X<U+2019>DTM+3:20060515:102' is one segment, so the message has 3 segments and UNT says 4
	auto ic = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+X\xE2\x80\x99" "DTM+3:20060515:102'UNT+4+1'" + kUnz);
	auto &m = ic.messages[0];
	CHECK(m.SegmentCount() == 3);
	CHECK(Nth(m, "BGM").Get(1) == "X\xE2\x80\x99" "DTM");
	auto &w = Rule(m.warnings, "edi.syntax.count");
	CHECK(w.message.find("U+2019") != std::string::npos);
	// a plain mismatch does not carry the hint
	auto plain = ParseOne(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+X'UNT+9+1'" + kUnz);
	CHECK(Rule(plain.messages[0].warnings, "edi.syntax.count").message.find("U+2019") == std::string::npos);
}

// ---- character sets (decision 4) -----------------------------------------------------------------------------------

TEST_CASE("UNOC bytes that are not UTF-8 are decoded as ISO 8859-1", "[edifact][charset]") {
	auto ic = ParseOne("UNB+UNOC:3+S+R+060515:1434+1'" + Msg("1", "NAD+BY+++M\xFC" "ller \xE4\xF6\xDF'") + kUnz);
	CHECK(Nth(ic.messages[0], "NAD").Get(3) == "M\xC3\xBC" "ller \xC3\xA4\xC3\xB6\xC3\x9F");
	CHECK(ic.warnings.empty());
	// offsets stay original byte offsets although the text grew
	auto raw = "UNB+UNOC:3+S+R+060515:1434+1'" + Msg("1", "NAD+BY+++M\xFC" "ller'") + kUnz;
	auto ic2 = ParseOne(raw);
	CHECK(ic2.messages[0].offset == raw.find("UNH+"));
	CHECK(Nth(ic2.messages[0], "UNT").offset() == raw.find("UNT+"));
	CHECK(Nth(ic2.messages[0], "NAD").Get(3) == "M\xC3\xBC" "ller");
}

TEST_CASE("valid UTF-8 under UNOA/UNOC warns once per interchange, under UNOW not at all", "[edifact][charset]") {
	std::string body = "NAD+BY+++\xC3\x9C" "ber'NAD+SE+++\xC3\xA4rger'";
	auto a = ParseOne("UNB+UNOA:3+S+R+060515:1434+1'" + Msg("1", body, 1) + kUnz);
	CHECK(CountRule(a.warnings, "edi.syntax.charset_mismatch") == 1);
	CHECK(Nth(a.messages[0], "NAD", 1).Get(3) == "\xC3\xA4rger");
	auto c = ParseOne("UNB+UNOC:3+S+R+060515:1434+1'" + Msg("1", body, 1) + kUnz);
	CHECK(CountRule(c.warnings, "edi.syntax.charset_mismatch") == 1);
	CHECK(Rule(c.warnings, "edi.syntax.charset_mismatch").message.find("UNOC") != std::string::npos);
	CHECK(Rule(c.warnings, "edi.syntax.charset_mismatch").severity == Severity::Info);
	for (const char *set : {"UNOW", "UNOY"}) {
		auto w = ParseOne(std::string("UNB+") + set + ":3+S+R+060515:1434+1'" + Msg("1", body, 1) + kUnz);
		CHECK(w.warnings.empty());
		CHECK(Nth(w.messages[0], "NAD").Get(3) == "\xC3\x9C" "ber");
	}
}

TEST_CASE("UNOX (ISO 2022) is a file error, other single-byte sets read as 8859-1 with a warning", "[edifact][charset]") {
	auto d = Refusal("UNB+UNOX:3+S+R+060515:1434+1'" + Msg("1") + kUnz);
	CHECK(d.kind == DiagKind::EdiSyntax);
	CHECK(d.rule == "edi.syntax.charset");
	auto unod = ParseOne("UNB+UNOD:3+S+R+060515:1434+1'" + Msg("1", "FTX+A+\xFC'") + kUnz);
	CHECK(Nth(unod.messages[0], "FTX").Get(1) == "\xC3\xBC");
	CHECK(CountRule(unod.warnings, "edi.syntax.charset") == 1);
	auto unknown = ParseOne("UNB+UNOQ:3+S+R+060515:1434+1'" + Msg("1") + kUnz);
	CHECK(CountRule(unknown.warnings, "edi.syntax.charset") == 1);
	CHECK_FALSE(unknown.messages[0].failed);
}

// ---- file errors and detection -------------------------------------------------------------------------------------

TEST_CASE("LooksLikeEdifact", "[edifact]") {
	auto looks = [](const std::string &s) { return LooksLikeEdifact(ByteView(s)); };
	CHECK(looks("UNA:+.? 'UNB+UNOA:3+A+B+060515:1434+1'"));
	CHECK(looks("UNB+UNOA:3+A+B+060515:1434+1'"));
	CHECK(looks("UNH+1+INVOIC:D:96A:UN'"));
	CHECK(looks(" \r\n\t UNB+UNOA:3"));
	CHECK(looks("\xEF\xBB\xBF" "UNB+UNOA:3"));
	CHECK(looks("\xEF\xBB\xBF \n UNA:+.? 'UNH+1"));
	CHECK_FALSE(looks(""));
	CHECK_FALSE(looks("UNA:+.?"));    // fewer than the six service characters
	CHECK_FALSE(looks("UNB"));
	CHECK_FALSE(looks("UNBX"));
	CHECK_FALSE(looks("ISA*00*          *00*"));
	CHECK_FALSE(looks("<?xml version=\"1.0\"?><a/>"));
	CHECK_FALSE(looks("%PDF-1.7"));
	CHECK_FALSE(looks("BGM+380+X'"));
}

TEST_CASE("input that is not EDIFACT or whose UNA is cut is a file error", "[edifact]") {
	for (std::string s : {std::string(""), std::string("   "), std::string("hello"), std::string("<a/>"), std::string("ISA*00")}) {
		INFO(s);
		auto d = Refusal(s);
		CHECK(d.kind == DiagKind::EdiSyntax);
		CHECK(d.rule == "edi.syntax.start");
	}
	auto cut = Refusal("UNA:+.?");
	CHECK(cut.kind == DiagKind::EdiSyntax);
	CHECK(cut.rule == "edi.syntax.separator");
	auto only = Refusal("UNA:+.? '");
	CHECK(only.kind == DiagKind::EdiSyntax); // a UNA and nothing after it
	// separators that cannot work
	CHECK(Refusal("UNA:::? 'UNB+UNOA:3+A+B+060515:1434+1'").rule == "edi.syntax.separator");
	CHECK(Refusal("UNAA+.? 'UNB+UNOA:3+A+B+060515:1434+1'").rule == "edi.syntax.separator");
}

TEST_CASE("a release character at the end of the input is a file error", "[edifact]") {
	auto d = Refusal(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+380+AB?");
	CHECK(d.kind == DiagKind::EdiSyntax);
	CHECK(d.rule == "edi.syntax.release");
	// also inside a segment whose tag is bad and is being skipped
	CHECK(Refusal(kUnb + "UNH+1+INVOIC:D:96A:UN'b@d+AB?").rule == "edi.syntax.release");
}

// ---- hostile input (ADR decision 2) --------------------------------------------------------------------------------

namespace {
long PeakRssKb() {
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_maxrss;
}
} // namespace

TEST_CASE("60 MB of ':' in one element hits the component cap fast and without a big allocation", "[edifact][hostile]") {
	std::string hostile = kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+" + std::string(60u << 20, ':');
	long before = PeakRssKb();
	auto t0 = std::chrono::steady_clock::now();
	auto d = MessageError(hostile);
	CHECK(Seconds(t0) < Budget(5.0));
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_components");
	CHECK(PeakRssKb() - before < 100 * 1024); // not gigabytes: well below the input size twice over
}

TEST_CASE("60 MB of '*' with a repetition separator hits the repetition cap", "[edifact][hostile]") {
	std::string hostile = "UNA:+.?*'" + kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+" + std::string(60u << 20, '*');
	long before = PeakRssKb();
	auto t0 = std::chrono::steady_clock::now();
	auto d = MessageError(hostile);
	CHECK(Seconds(t0) < Budget(5.0));
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.edi_repetitions");
	CHECK(PeakRssKb() - before < 100 * 1024);
}

TEST_CASE("60 MB of '+' hits the element cap, 60 MB of data without a separator the segment cap", "[edifact][hostile]") {
	auto t0 = std::chrono::steady_clock::now();
	auto plus = MessageError(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM" + std::string(60u << 20, '+'));
	CHECK(plus.kind == DiagKind::Limit);
	CHECK(plus.rule == "limit.edi_elements");
	auto bare = MessageError(kUnb + "UNH+1+INVOIC:D:96A:UN'BGM+" + std::string(60u << 20, 'A')); // no terminator at all
	CHECK(bare.kind == DiagKind::Limit);
	CHECK(bare.rule == "limit.edi_segment");
	// a bad tag fails the message; the 60 MB after it are skipped without a cap and without being stored
	auto tag = MessageError(kUnb + "UNH+1+INVOIC:D:96A:UN'b@d" + std::string(60u << 20, 'A'));
	CHECK(tag.rule == "edi.syntax.tag");
	// outside a message the same is still a file error
	CHECK(Refusal(kUnb + "b@d" + std::string(60u << 20, 'A')).rule == "limit.edi_segment");
	CHECK(Seconds(t0) < Budget(10.0));
}

TEST_CASE("the caps are exact: 99 elements, 99 components, 999 repetitions", "[edifact][hostile]") {
	// the BGM segment of a one-segment message, with `una` in front of the interchange
	auto bgm = [](const std::string &una, const std::string &segment) {
		return ParseOne(una + kUnb + "UNH+1+INVOIC:D:96A:UN'" + segment + "UNT+3+1'" + kUnz);
	};
	auto refused = [](const std::string &una, const std::string &segment) {
		return MessageError(una + kUnb + "UNH+1+INVOIC:D:96A:UN'" + segment).rule;
	};
	auto ic = bgm("", "BGM" + std::string(99, '+') + "'");
	CHECK(Nth(ic.messages[0], "BGM").ElementCount() == 99);
	CHECK(refused("", "BGM" + std::string(100, '+') + "'") == "limit.edi_elements");
	ic = bgm("", "BGM+" + std::string(98, ':') + "'");
	CHECK(Nth(ic.messages[0], "BGM").ComponentCount(0) == 99);
	CHECK(refused("", "BGM+" + std::string(99, ':') + "'") == "limit.edi_components");
	ic = bgm("UNA:+.?*'", "BGM+" + std::string(998, '*') + "'");
	CHECK(Nth(ic.messages[0], "BGM").RepetitionCount(0) == 999);
	CHECK(refused("UNA:+.?*'", "BGM+" + std::string(999, '*') + "'") == "limit.edi_repetitions");
	// 1 MiB per segment
	CHECK(refused("", "FTX+" + std::string((1u << 20) + 10, 'A') + "'") == "limit.edi_segment");
	ic = bgm("", "FTX+" + std::string((1u << 20) - 100, 'A') + "'");
	CHECK(Nth(ic.messages[0], "FTX").Get(0).size() == (1u << 20) - 100);
}

TEST_CASE("components are charged as nodes", "[edifact][hostile]") {
	Limits limits;
	limits.max_nodes = 10;
	std::string raw = kUnb + "UNH+1+INVOIC:D:96A:UN'FTX+A:B:C:D:E:F:G:H:I:J:K:L'UNT+3+1'" + kUnz;
	auto d = Refusal(raw, limits);
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.nodes");
	// the same file passes with the default limit
	CHECK(ParseOne(raw).messages.size() == 1);
	// segments without any value are charged too: 20 000 empty segments cannot slip through
	limits.max_nodes = 1000;
	std::string many = kUnb + "UNH+1+INVOIC:D:96A:UN'";
	for (int i = 0; i < 20000; i++) {
		many += "XXX'";
	}
	CHECK(Refusal(many, limits).rule == "limit.nodes");
}

TEST_CASE("cancellation is polled while scanning, also where no node is charged", "[edifact][hostile]") {
	std::atomic<bool> cancel(true);
	// a megabyte of blanks between two segments charges no node
	auto d = Refusal(kUnb + std::string(1u << 20, ' ') + Msg("1") + kUnz, Limits(), &cancel);
	CHECK(d.kind == DiagKind::Limit);
	CHECK(d.rule == "limit.cancelled");
	// and inside one long segment value
	d = Refusal(kUnb + "UNH+1+INVOIC:D:96A:UN'FTX+" + std::string(900000, 'A') + "'UNT+3+1'" + kUnz, Limits(), &cancel);
	CHECK(d.rule == "limit.cancelled");
}

TEST_CASE("input over max_input_bytes is refused before scanning", "[edifact][hostile]") {
	Limits limits;
	limits.max_input_bytes = 100;
	auto d = Refusal(kUnb + Msg("1") + std::string(200, ' ') + kUnz, limits);
	CHECK(d.rule == "limit.input_bytes");
}

// ---- fuzz ----------------------------------------------------------------------------------------------------------

// test_edi_scope.cpp
void CheckScopeInvariants(const edi::EdiMessage &message, edi::EdiSyntax syntax);

namespace {

std::vector<std::string> FuzzCorpus() {
	std::vector<std::string> corpus;
	for (auto p : {kD97B, kD97BWrapped, kD97BBad, kD97BUna, kD93A, kGroup, kSmooks, kSmooksUna, kOrdrsp, kIssue288}) {
		corpus.push_back(Slurp(p));
	}
	return corpus;
}

//! One mutation: flip a byte, truncate, insert a (mostly syntactic) byte or a token, delete a run, duplicate a run.
void Mutate(std::string &data, std::mt19937_64 &rng) {
	static const char syntactic[] = {'\'', '+', ':', '?', '*', '\n', '\r', ' ', 'U', 'N', 'H', 'T', '\xC3', '\xFC', '\0', '.', ','};
	static const char *tokens[] = {"UNH+1+INVOIC:D:96A:UN'", "UNT+3+1'", "UNZ+1+1'", "UNB+UNOA:3+A+B+060515:1434+1'",
	                               "UNA:+.? '", "\xE2\x80\x99", "\xEF\xBB\xBF", "UNG+X+A+B+060515:1434+1+UN+D:96A'", "?", "UNOX", "UNOW"};
	if (data.empty()) {
		data = "U";
	}
	size_t at = rng() % data.size();
	switch (rng() % 7) {
	case 0:
		data[at] = static_cast<char>(rng());
		break;
	case 1:
		data.resize(at);
		break;
	case 2:
		data.insert(at, 1, syntactic[rng() % sizeof(syntactic)]);
		break;
	case 3:
		data.insert(at, tokens[rng() % (sizeof(tokens) / sizeof(*tokens))]);
		break;
	case 4:
		data.erase(at, std::min<size_t>(1 + rng() % 40, data.size() - at));
		break;
	case 5:
		data.insert(at, data.substr(at, std::min<size_t>(1 + rng() % 200, data.size() - at)));
		break;
	default:
		data[at] = syntactic[rng() % sizeof(syntactic)];
		break;
	}
}

//! Everything a mapper may do with a result must be safe: all accessors over all segments, offsets inside the input.
void WalkInterchanges(const std::vector<EdiInterchange> &all, size_t input_size) {
	for (auto &ic : all) {
		std::vector<const EdiMessage *> parts {&ic.envelope_segments};
		for (auto &m : ic.messages) {
			parts.push_back(&m);
		}
		for (auto *m : parts) {
			for (size_t i = 0; i < m->SegmentCount(); i++) {
				auto seg = m->Seg(i);
				REQUIRE(seg.offset() < input_size);
				REQUIRE(seg.tag().size() <= 3);
				for (size_t e = 0; e < seg.ElementCount(); e++) {
					for (size_t r = 0; r < std::max<size_t>(seg.RepetitionCount(e), 1); r++) {
						for (size_t c = 0; c < seg.ComponentCount(e, r); c++) {
							(void)seg.Get(e, c, r);
						}
					}
				}
			}
		}
		for (auto &m : ic.messages) {
			CheckScopeInvariants(m, EdiSyntax::Edifact);
			if (m.failed) {
				REQUIRE_FALSE(m.error.rule.empty());
			}
		}
	}
}

//! Runs `iterations` mutations; every parse must end in a result or an EdiError. Returns how many threw.
int RunFuzz(int iterations, uint64_t seed) {
	auto corpus = FuzzCorpus();
	std::mt19937_64 rng(seed);
	int refused = 0;
	for (int it = 0; it < iterations; it++) {
		std::string data = corpus[rng() % corpus.size()];
		int mutations = 1 + rng() % 4;
		for (int k = 0; k < mutations; k++) {
			Mutate(data, rng);
		}
		INFO("iteration " << it << " seed " << seed);
		try {
			ParseContext ctx;
			WalkInterchanges(ParseEdifact(ByteView(data), ctx), data.size());
		} catch (const EdiError &) {
			refused++;
		}
	}
	return refused;
}

} // namespace

TEST_CASE("mutated samples end in a result or an EdiError", "[edifact][fuzz_short]") {
	int refused = RunFuzz(3000, 20261215ull);
	CHECK(refused < 3000); // most single mutations of a valid file are still readable
}

TEST_CASE("long EDIFACT mutation run", "[edifact_fuzz][.fuzz]") {
	const char *seed_env = getenv("EDI_FUZZ_SEED");
	const char *iter_env = getenv("EDI_FUZZ_ITERS");
	RunFuzz(iter_env ? atoi(iter_env) : 200000, seed_env ? strtoull(seed_env, nullptr, 10) : 20261215ull);
}

// ---- review findings: limits per message, capped diagnostics, detection --------------------------------------------

namespace {
std::string ThreeMessages(const std::string &second_body) {
	return kUnb + Msg("1") + Msg("2", second_body) + Msg("3") + "UNZ+3+1'";
}
} // namespace

TEST_CASE("a limit inside one message fails that message, the others are read", "[edifact][limits]") {
	struct Case {
		std::string una, segment, rule;
	};
	std::vector<Case> cases = {{"", "FTX" + std::string(150, '+') + "'", "limit.edi_elements"},
	                           {"", "FTX+" + std::string(120, ':') + "'", "limit.edi_components"},
	                           {"UNA:+.?*'", "FTX+" + std::string(1200, '*') + "'", "limit.edi_repetitions"},
	                           {"", "FTX+" + std::string((1u << 20) + 10, 'A') + "'", "limit.edi_segment"}};
	for (auto &c : cases) {
		INFO(c.rule);
		auto ics = Parse(c.una + ThreeMessages(c.segment));
		REQUIRE(ics.size() == 1);
		REQUIRE(ics[0].messages.size() == 3);
		CHECK_FALSE(ics[0].messages[0].failed);
		CHECK_FALSE(ics[0].messages[2].failed);
		CHECK(ics[0].messages[0].reference == "1");
		CHECK(ics[0].messages[2].reference == "3");
		CHECK(ics[0].messages[2].SegmentCount() == 3);
		REQUIRE(ics[0].messages[1].failed);
		CHECK(ics[0].messages[1].error.kind == DiagKind::Limit);
		CHECK(ics[0].messages[1].error.rule == c.rule);
		// the interchange itself is intact: UNZ is read and counts three messages
		CHECK(CountRule(ics[0].warnings, "edi.syntax.count") == 0);
		CHECK(ics[0].envelope_segments.Seg(ics[0].envelope_segments.SegmentCount() - 1).tag() == "UNZ");
	}
}

TEST_CASE("a limit in the UNH itself or the UNT fails the message only", "[edifact][limits]") {
	auto ics = Parse(kUnb + Msg("1") + "UNH+2+INVOIC:D:96A:UN" + std::string(150, '+') + "'BGM+1'UNT+3+2'" + Msg("3") + kUnz);
	REQUIRE(ics[0].messages.size() == 3);
	CHECK_FALSE(ics[0].messages[0].failed);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_elements");
	CHECK_FALSE(ics[0].messages[2].failed);
	ics = Parse(kUnb + Msg("1") + "UNH+2+INVOIC:D:96A:UN'BGM+1'UNT+3+2" + std::string(150, '+') + "'" + Msg("3") + kUnz);
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_elements");
	CHECK_FALSE(ics[0].messages[2].failed);
}

TEST_CASE("a limit outside a message stays a file error", "[edifact][limits]") {
	CHECK(Refusal("UNB+UNOA:3+S" + std::string(150, '+') + "'" + Msg("1") + kUnz).rule == "limit.edi_elements");
	CHECK(Refusal(kUnb + "XXX" + std::string(150, '+') + "'" + Msg("1") + kUnz).rule == "limit.edi_elements");
	CHECK(Refusal(kUnb + Msg("1") + "UNZ" + std::string(150, '+') + "'").rule == "limit.edi_elements");
	// the whole-file budget and cancellation are file errors even inside a message
	Limits limits;
	limits.max_nodes = 10;
	CHECK(Refusal(kUnb + Msg("1", "FTX+A:B:C:D:E:F:G:H:I:J:K:L'") + kUnz, limits).rule == "limit.nodes");
	std::atomic<bool> cancel(true);
	CHECK(Refusal(kUnb + Msg("1", "FTX+" + std::string(900000, 'A') + "'") + kUnz, Limits(), &cancel).rule == "limit.cancelled");
}

TEST_CASE("a 60 MB segment inside a message is skipped fast and not stored", "[edifact][limits][hostile]") {
	std::string raw = kUnb + Msg("1") + Msg("2", "FTX+" + std::string(60u << 20, 'A') + "'") + Msg("3") + "UNZ+3+1'";
	auto t0 = std::chrono::steady_clock::now();
	long before = PeakRssKb();
	auto ics = Parse(raw);
	CHECK(Seconds(t0) < Budget(1.0));
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
	CHECK(ics[0].messages[1].values.size() < 20);
	CHECK(ics[0].messages[1].text.size() < 1000);
	CHECK_FALSE(ics[0].messages[2].failed);
	CHECK(PeakRssKb() - before < 150 * 1024);
}

TEST_CASE("an unterminated 60 MB segment in the last message fails it and ends the file", "[edifact][limits][hostile]") {
	auto t0 = std::chrono::steady_clock::now();
	auto ics = Parse(kUnb + Msg("1") + "UNH+2+INVOIC:D:96A:UN'FTX+" + std::string(60u << 20, 'A'));
	CHECK(Seconds(t0) < Budget(1.0));
	REQUIRE(ics[0].messages.size() == 2);
	CHECK_FALSE(ics[0].messages[0].failed);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
}

TEST_CASE("diagnostics lists are capped at kMaxEdiDiagnostics, the last says so", "[edifact][limits]") {
	// 150 stray segments with different tags between UNB and the first UNH: one structure warning per tag
	std::string raw = kUnb;
	for (int i = 0; i < 150; i++) {
		raw += "X" + std::string(1, char('A' + i / 26)) + std::string(1, char('A' + i % 26)) + "+1'";
	}
	auto ic = ParseOne(raw + Msg("1") + kUnz);
	REQUIRE(ic.warnings.size() == kMaxEdiDiagnostics);
	CHECK(ic.warnings.back().rule == "edi.diagnostics_capped");
	CHECK(ic.warnings.back().severity == Severity::Info);
	CHECK(ic.warnings[0].rule == "edi.syntax.structure");
}

TEST_CASE("LooksLikeEdifact rejects prose that starts like a service segment", "[edifact]") {
	auto looks = [](const std::string &s) { return LooksLikeEdifact(ByteView(s)); };
	CHECK_FALSE(looks("UNAVAILABLE for the moment, sorry"));
	CHECK_FALSE(looks("UNA is not a segment here"));
	CHECK_FALSE(looks("UNA:+.?  UNB+1"));  // the terminator must be a separator, not a blank
	CHECK_FALSE(looks("UNA::.? ' UNB"));   // component and element separator equal
	CHECK_FALSE(looks("UNBELIEVABLE"));
	CHECK_FALSE(looks("UNH is a segment"));
	CHECK_FALSE(looks("UNHAPPY+1"));
	CHECK(looks("UNA:+.? 'UNB+UNOA:3"));
	CHECK(looks("UNA:+,? 'UNH+1"));
	CHECK(looks("UNA=*.? ~UNB*UNOA=3"));
	CHECK(looks("UNB+UNOA:3+A"));
	CHECK(looks("UNH+1+INVOIC"));
	CHECK(looks("UNB*UNOA:3"));
	CHECK(looks(std::string("UNA:+.?*'") + "UNB+UNOA:3"));
}

TEST_CASE("a UNA with bad separators is still a separator error from ParseEdifact", "[edifact]") {
	CHECK(Refusal("UNAA+.? 'UNB+UNOA:3+A+B+060515:1434+1'").rule == "edi.syntax.separator");
}

TEST_CASE("dates of UNB are checked against the calendar", "[edifact]") {
	auto date = [](const std::string &d) {
		return ParseOne("UNB+UNOA:3+A+B+" + d + ":1434+1'" + Msg("1") + kUnz).envelope.prepared_date;
	};
	CHECK(date("060515") == "2006-05-15");
	CHECK(date("20240229") == "2024-02-29");
	CHECK(date("700101") == "1970-01-01");
	CHECK(date("20230229") == "");
	CHECK(date("060431") == "");
	CHECK(date("061301") == "");
}

// ---- review round 2: the resync boundary is capped, an oversized UNH is one failed message ---------------------------

TEST_CASE("a UNH after a failed message is capped like any other segment", "[edifact][limits][hostile]") {
	long before = PeakRssKb();
	std::string raw = kUnb + "UNH+1+INVOIC:D:96A:UN'b@d'UNH+2+" + std::string(5u << 20, 'A') + "'BGM+1'UNT+3+2'" + Msg("3") +
	                  "UNZ+3+1'";
	auto ics = Parse(raw);
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 3);
	CHECK(ics[0].messages[0].error.rule == "edi.syntax.tag");
	REQUIRE(ics[0].messages[1].failed);
	CHECK(ics[0].messages[1].error.kind == DiagKind::Limit);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
	CHECK(ics[0].messages[1].text.size() < 1000);
	CHECK(ics[0].messages[1].values.size() < 20);
	CHECK_FALSE(ics[0].messages[2].failed);
	CHECK(ics[0].messages[2].reference == "3");
	CHECK(PeakRssKb() - before < 100 * 1024);
}

TEST_CASE("an oversized UNH after a closed message fails that message only", "[edifact][limits]") {
	std::string raw = kUnb + Msg("1") + "UNH+2+" + std::string((1u << 20) + 10, 'A') + "'BGM+1'UNT+3+2'" + Msg("3") + "UNZ+3+1'";
	auto ics = Parse(raw);
	REQUIRE(ics.size() == 1);
	REQUIRE(ics[0].messages.size() == 3);
	CHECK_FALSE(ics[0].messages[0].failed);
	REQUIRE(ics[0].messages[1].failed);
	CHECK(ics[0].messages[1].error.kind == DiagKind::Limit);
	CHECK(ics[0].messages[1].error.rule == "limit.edi_segment");
	CHECK_FALSE(ics[0].messages[2].failed);
	CHECK(ics[0].messages[2].reference == "3");
}
