#include "catch.hpp"
#include "edi_core.hpp"
#include "edi_xml.hpp"
#include "edi_xsd.hpp"

#include <chrono>
#include <sstream>

using namespace edi;
using namespace edi::xsd;

// ---------------------------------------------------------------------------
// A tiny hand-built schema (no generated tables). Test namespace "urn:t" gets the prefix ns1.
// ---------------------------------------------------------------------------
namespace {

enum S : uint32_t {
	S_EMPTY, S_NS, S_Invoice, S_ID, S_IssueDate, S_Note, S_A, S_B, S_Line, S_Amount, S_currencyID, S_EUR, S_USD,
	S_Code, S_Mixed, S_Child, S_Nest, S_Next, S_Types, S_Tok, S_Dec, S_Bool, S_DT, S_Tm, S_B64, S_NStr, S_Id, S_Lang,
	S_Int, S_Uri, S_Len2, S_Enum, S_AnyAttr, S_Attrs, S_req, S_opt, S_q, S_Empty, S_Date, S_Ext, S_Other, S_NS2,
	S_Ordered, S_X, S_Y, S_Z, S_Rep, S_R, S_Opt2,
	S_COUNT
};

const char *const kStrings[S_COUNT] = {"", "urn:t", "Invoice", "ID", "IssueDate", "Note", "A", "B", "Line", "Amount",
                                       "currencyID", "EUR", "USD", "Code", "Mixed", "Child", "Nest", "Next", "Types",
                                       "Tok", "Dec", "Bool", "DT", "Tm", "B64", "NStr", "Id", "Lang", "Int", "Uri",
                                       "Len2", "Enum", "AnyAttr", "Attrs", "req", "opt", "q", "Empty", "Date", "Ext",
                                       "Other", "urn:other", "Ordered", "X", "Y", "Z", "Rep", "R", "Opt2"};
const uint32_t kEnum[] = {S_EUR, S_USD};

// simple types
enum ST : uint32_t { T_Str, T_Date, T_Token, T_Dec, T_Code3, T_Cur, T_Bool, T_DT, T_Time, T_B64len3, T_NStr, T_Id,
	                 T_Lang, T_Int, T_Uri, T_Len2min, T_COUNT };
const SimpleType kSimple[T_COUNT] = {
    {Builtin::String, -1, -1, kNone, 0},      {Builtin::Date, -1, -1, kNone, 0},
    {Builtin::Token, -1, -1, kNone, 0},       {Builtin::Decimal, -1, -1, kNone, 0},
    {Builtin::String, -1, 3, kNone, 0},       {Builtin::String, -1, -1, 0, 2},
    {Builtin::Boolean, -1, -1, kNone, 0},     {Builtin::DateTime, -1, -1, kNone, 0},
    {Builtin::Time, -1, -1, kNone, 0},        {Builtin::Base64Binary, 3, 3, kNone, 0},
    {Builtin::NormalizedString, -1, -1, kNone, 0}, {Builtin::ID, -1, -1, kNone, 0},
    {Builtin::Language, -1, -1, kNone, 0},    {Builtin::Integer, -1, -1, kNone, 0},
    {Builtin::AnyURI, -1, -1, kNone, 0},      {Builtin::String, 2, -1, kNone, 0},
};

// complex types
enum CT : uint32_t { C_Invoice, C_Line, C_Amount, C_Mixed, C_Nest, C_Types, C_AnyAttr, C_Attrs, C_Empty, C_Ordered,
	                 C_Rep, C_COUNT };

const AttrDecl kAttrs[] = {
    {S_EMPTY, S_currencyID, T_Cur, true},  // 0: Amount@currencyID required
    {S_EMPTY, S_req, T_Token, true},       // 1: Attrs@req
    {S_EMPTY, S_opt, T_Date, false},       // 2: Attrs@opt
    {S_NS, S_q, T_Code3, false},           // 3: Attrs@ns1:q
    {S_EMPTY, S_opt, T_Str, false},        // 4: AnyAttr@opt
};

// particles
enum P : uint32_t {
	P_Inv_seq, P_ID, P_Date, P_Note, P_Choice, P_A, P_B, P_Line, P_Code, P_Ext,
	P_Line_seq, P_Amount,
	P_Mixed_seq, P_Child,
	P_Nest_seq, P_Next,
	P_Types_seq, P_Tok, P_Dec, P_Bool, P_DT, P_Tm, P_B64, P_NStr, P_Id, P_Lang, P_Int, P_Uri, P_Len2, P_Enum,
	P_Ord_seq, P_X, P_Y, P_Z,
	P_Rep_seq, P_Inner_seq, P_R, P_Opt2,
	P_COUNT
};
constexpr uint32_t U = kUnbounded;
Particle El(uint32_t min, uint32_t max, uint32_t name, TypeRef t) {
	Particle p {};
	p.kind = ParticleKind::Element;
	p.min_occurs = min;
	p.max_occurs = max;
	p.ns = S_NS;
	p.name = name;
	p.type = t;
	return p;
}
Particle Grp(ParticleKind k, uint32_t min, uint32_t max, uint32_t first, uint32_t count) {
	Particle p {};
	p.kind = k;
	p.min_occurs = min;
	p.max_occurs = max;
	p.first_child = first;
	p.child_count = count;
	return p;
}
const TypeRef SIMPLE_STR {true, T_Str};
Particle Elem(uint32_t min, uint32_t max, uint32_t name, uint32_t st) { return El(min, max, name, TypeRef {true, st}); }

const Particle kParticles[P_COUNT] = {
    /*P_Inv_seq*/ Grp(ParticleKind::Sequence, 1, 1, 0, 7),
    /*P_ID*/ Elem(1, 1, S_ID, T_Str),
    /*P_Date*/ Elem(1, 1, S_IssueDate, T_Date),
    /*P_Note*/ Elem(0, U, S_Note, T_Str),
    /*P_Choice*/ Grp(ParticleKind::Choice, 1, 1, 7, 2),
    /*P_A*/ Elem(1, 1, S_A, T_Str),
    /*P_B*/ Elem(1, 1, S_B, T_Str),
    /*P_Line*/ El(1, U, S_Line, TypeRef {false, C_Line}),
    /*P_Code*/ Elem(0, 1, S_Code, T_Code3),
    /*P_Ext*/ [] {
	    Particle p {};
	    p.kind = ParticleKind::Any;
	    p.min_occurs = 0;
	    p.max_occurs = U;
	    p.any_ns = AnyNs::Other;
	    p.target_ns = S_NS;
	    return p;
    }(),
    /*P_Line_seq*/ Grp(ParticleKind::Sequence, 1, 1, 9, 1),
    /*P_Amount*/ El(1, 1, S_Amount, TypeRef {false, C_Amount}),
    /*P_Mixed_seq*/ Grp(ParticleKind::Sequence, 1, 1, 10, 1),
    /*P_Child*/ Elem(0, U, S_Child, T_Str),
    /*P_Nest_seq*/ Grp(ParticleKind::Sequence, 1, 1, 11, 1),
    /*P_Next*/ El(0, 1, S_Next, TypeRef {false, C_Nest}),
    /*P_Types_seq*/ Grp(ParticleKind::Sequence, 1, 1, 12, 13),
    /*P_Tok*/ Elem(0, 1, S_Tok, T_Token),
    /*P_Dec*/ Elem(0, 1, S_Dec, T_Dec),
    /*P_Bool*/ Elem(0, 1, S_Bool, T_Bool),
    /*P_DT*/ Elem(0, 1, S_DT, T_DT),
    /*P_Tm*/ Elem(0, 1, S_Tm, T_Time),
    /*P_B64*/ Elem(0, 1, S_B64, T_B64len3),
    /*P_NStr*/ Elem(0, 1, S_NStr, T_NStr),
    /*P_Id*/ Elem(0, 1, S_Id, T_Id),
    /*P_Lang*/ Elem(0, 1, S_Lang, T_Lang),
    /*P_Int*/ Elem(0, 1, S_Int, T_Int),
    /*P_Uri*/ Elem(0, 1, S_Uri, T_Uri),
    /*P_Len2*/ Elem(0, 1, S_Len2, T_Len2min),
    /*P_Enum*/ Elem(0, 1, S_Enum, T_Cur),
    /*P_Ord_seq*/ Grp(ParticleKind::Sequence, 1, 1, 25, 3),
    /*P_X*/ Elem(1, 1, S_X, T_Str),
    /*P_Y*/ Elem(0, 1, S_Y, T_Str),
    /*P_Z*/ Elem(1, 1, S_Z, T_Str),
    /*P_Rep_seq*/ Grp(ParticleKind::Sequence, 1, 1, 28, 1),
    /*P_Inner_seq*/ Grp(ParticleKind::Sequence, 0, U, 29, 2),  // (R, Opt2?)*  -- nullable-iteration guard
    /*P_R*/ Elem(0, U, S_R, T_Str),
    /*P_Opt2*/ Elem(0, 1, S_Opt2, T_Str),
};
// children of groups, indexed by first_child
const uint32_t kChildren[] = {
    // Invoice seq [0..7): ID, IssueDate, Note, Choice, Line, Code, Ext
    P_ID, P_Date, P_Note, P_Choice, P_Line, P_Code, P_Ext,
    // Choice [7..9)
    P_A, P_B,
    // Line seq [9]
    P_Amount,
    // Mixed seq [10]
    P_Child,
    // Nest seq [11]
    P_Next,
    // Types seq [12..25)
    P_Tok, P_Dec, P_Bool, P_DT, P_Tm, P_B64, P_NStr, P_Id, P_Lang, P_Int, P_Uri, P_Len2, P_Enum,
    // Ordered seq [25..28)
    P_X, P_Y, P_Z,
    // Rep seq [28]
    P_Inner_seq,
    // Inner seq [29..31)
    P_R, P_Opt2,
};

const ComplexType kComplex[C_COUNT] = {
    /*Invoice*/ {S_Invoice, P_Inv_seq, false, 0, false, 0, 0, false},
    /*Line*/ {S_Line, P_Line_seq, false, 0, false, 0, 0, false},
    /*Amount*/ {S_Amount, kNone, true, T_Dec, false, 0, 1, false},
    /*Mixed*/ {S_Mixed, P_Mixed_seq, false, 0, true, 0, 0, false},
    /*Nest*/ {S_Nest, P_Nest_seq, false, 0, false, 0, 0, false},
    /*Types*/ {S_Types, P_Types_seq, false, 0, false, 0, 0, false},
    /*AnyAttr*/ {S_AnyAttr, kNone, false, 0, false, 4, 1, true},
    /*Attrs*/ {S_Attrs, kNone, false, 0, false, 1, 3, false},
    /*Empty*/ {S_Empty, kNone, false, 0, false, 0, 0, false},
    /*Ordered*/ {S_Ordered, P_Ord_seq, false, 0, false, 0, 0, false},
    /*Rep*/ {S_Rep, P_Rep_seq, false, 0, false, 0, 0, false},
};

const RootDecl kRoots[] = {
    {S_NS, S_Invoice, C_Invoice}, {S_NS, S_Mixed, C_Mixed},     {S_NS, S_Nest, C_Nest},
    {S_NS, S_Types, C_Types},     {S_NS, S_AnyAttr, C_AnyAttr}, {S_NS, S_Attrs, C_Attrs},
    {S_NS, S_Empty, C_Empty},     {S_NS, S_Ordered, C_Ordered}, {S_NS, S_Rep, C_Rep},
};

const Schema kSchema = {"test",
                        "hand-built",
                        kStrings,
                        S_COUNT,
                        kEnum,
                        2,
                        kSimple,
                        T_COUNT,
                        kAttrs,
                        5,
                        kParticles,
                        P_COUNT,
                        kChildren,
                        sizeof(kChildren) / sizeof(kChildren[0]),
                        kComplex,
                        C_COUNT,
                        kRoots,
                        sizeof(kRoots) / sizeof(kRoots[0]),
                        nullptr,
                        0};

std::vector<Violation> Run(const std::string &xml, size_t cap = 1000) {
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	ValidateOptions o;
	o.max_violations = cap;
	return Validate(doc, kSchema, ctx, o);
}

std::string Inv(const std::string &body, const std::string &attrs = "") {
	return "<Invoice xmlns=\"urn:t\" " + attrs + ">" + body + "</Invoice>";
}
const char *kLine = "<Line><Amount currencyID=\"EUR\">1.50</Amount></Line>";
std::string Valid() {
	return Inv(std::string("<ID>1</ID><IssueDate>2024-02-29</IssueDate><Note>n</Note><A>x</A>") + kLine);
}

std::string Types(const std::string &inner) { return "<Types xmlns=\"urn:t\">" + inner + "</Types>"; }

void ExpectOne(const std::vector<Violation> &v, const char *rule, const char *loc) {
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == rule);
	CHECK(v[0].location == loc);
}

} // namespace

TEST_CASE("xsd: a valid document has no violations", "[xsd][validate]") {
	CHECK(Run(Valid()).empty());
	CHECK(Run(Inv(std::string("<ID>1</ID><IssueDate>2024-02-29Z</IssueDate><B>x</B>") + kLine + kLine +
	             "<Code>abc</Code><o:Foo xmlns:o=\"urn:other\"/><o:Foo xmlns:o=\"urn:other\"/>"))
	          .empty());
}

TEST_CASE("xsd: root", "[xsd][validate]") {
	auto v = Run("<Foo xmlns=\"urn:t\"/>");
	ExpectOne(v, "xsd.root", "/ns1:Foo[1]");
	v = Run("<Invoice xmlns=\"urn:wrong\"/>");
	ExpectOne(v, "xsd.root", "/ns1:Invoice[1]");
	v = Run("<Invoice/>");
	ExpectOne(v, "xsd.root", "/Invoice[1]");
}

TEST_CASE("xsd: content model unexpected, too_many, missing", "[xsd][validate]") {
	// unexpected element names what was expected
	auto v = Run(Inv("<ID>1</ID><Bogus/><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine)));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:Bogus[1]");
	CHECK(v[0].message.find("ns1:Bogus") != std::string::npos);
	CHECK(v[0].message.find("ns1:IssueDate") != std::string::npos);

	// too many: ID is 1..1
	v = Run(Inv("<ID>1</ID><ID>2</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine)));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.too_many");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:ID[2]");

	// too many: Code is 0..1
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) + "<Code>a</Code><Code>b</Code>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.too_many");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:Code[2]");

	// order violation is unexpected, not too_many
	v = Run(Inv("<IssueDate>2024-01-01</IssueDate><ID>1</ID><A/>" + std::string(kLine)));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:IssueDate[1]");

	// missing at end: Line (1..unbounded) required after the choice
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.missing_element");
	CHECK(v[0].location == "/ns1:Invoice[1]");
	CHECK(v[0].message.find("ns1:Line") != std::string::npos);

	// missing in the middle: choice absent -> unexpected Line, expected A or B
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate>" + std::string(kLine)));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:Line[1]");
	CHECK(v[0].message.find("ns1:A") != std::string::npos);
	CHECK(v[0].message.find("ns1:B") != std::string::npos);

	// empty root: missing ID
	v = Run(Inv(""));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.missing_element");
	CHECK(v[0].message.find("ns1:ID") != std::string::npos);
}

TEST_CASE("xsd: optional element skipped, repetition inside a nullable group terminates", "[xsd][validate]") {
	CHECK(Run("<Ordered xmlns=\"urn:t\"><X/><Z/></Ordered>").empty());
	CHECK(Run("<Ordered xmlns=\"urn:t\"><X/><Y/><Z/></Ordered>").empty());
	auto v = Run("<Ordered xmlns=\"urn:t\"><X/><Y/></Ordered>");
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.missing_element");
	CHECK(v[0].message.find("ns1:Z") != std::string::npos);
	CHECK(v[0].message.find("ns1:Y") == std::string::npos); // only required elements are named
	// (R* Opt2?)* : fully nullable iteration must not loop forever
	CHECK(Run("<Rep xmlns=\"urn:t\"/>").empty());
	CHECK(Run("<Rep xmlns=\"urn:t\"><R/><R/><Opt2/><R/><Opt2/></Rep>").empty());
	CHECK(Run("<Rep xmlns=\"urn:t\"><Opt2/><Opt2/></Rep>").empty()); // two iterations of the group
	v = Run("<Rep xmlns=\"urn:t\"><R/><Bad/></Rep>");
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Rep[1]/ns1:Bad[1]");
}

TEST_CASE("xsd: wildcard ##other", "[xsd][validate]") {
	// foreign namespace accepted, no-namespace element accepted? ('' is excluded: not allowed) , own ns rejected
	auto v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) +
	                 "<o:Foo xmlns:o=\"urn:other\"><junk/></o:Foo>"));
	CHECK(v.empty());
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) + "<Note>late</Note>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:Note[1]");
}

TEST_CASE("xsd: text", "[xsd][validate]") {
	// element-only type with text
	auto v = Run(Inv("hello<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine)));
	ExpectOne(v, "xsd.text", "/ns1:Invoice[1]");
	// mixed allows text
	CHECK(Run("<Mixed xmlns=\"urn:t\">hello<Child>a</Child>world</Mixed>").empty());
	// simple type element must not have children
	v = Run(Inv("<ID><x/></ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine)));
	ExpectOne(v, "xsd.unexpected_element", "/ns1:Invoice[1]/ns1:ID[1]/ns1:x[1]");
	// simpleContent: text checked against text_type, children rejected
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/><Line><Amount currencyID=\"EUR\">abc</Amount></Line>"));
	ExpectOne(v, "xsd.datatype", "/ns1:Invoice[1]/ns1:Line[1]/ns1:Amount[1]");
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/><Line><Amount currencyID=\"EUR\">1<z/></Amount></Line>"));
	ExpectOne(v, "xsd.unexpected_element", "/ns1:Invoice[1]/ns1:Line[1]/ns1:Amount[1]/ns1:z[1]");
	// empty-content type with a child
	v = Run("<Empty xmlns=\"urn:t\"><x/></Empty>");
	ExpectOne(v, "xsd.unexpected_element", "/ns1:Empty[1]/ns1:x[1]");
	CHECK(Run("<Empty xmlns=\"urn:t\">  \n </Empty>").empty());
}

TEST_CASE("xsd: attributes", "[xsd][validate]") {
	auto bad = [](const std::string &amount_attrs) {
		return Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/><Line><Amount " + amount_attrs + ">1</Amount></Line>"));
	};
	auto v = bad("");
	ExpectOne(v, "xsd.attribute_missing", "/ns1:Invoice[1]/ns1:Line[1]/ns1:Amount[1]");
	v = bad("currencyID=\"GBP\"");
	ExpectOne(v, "xsd.enumeration", "/ns1:Invoice[1]/ns1:Line[1]/ns1:Amount[1]/@currencyID");
	v = bad("currencyID=\"USD\" foo=\"1\"");
	ExpectOne(v, "xsd.attribute_unexpected", "/ns1:Invoice[1]/ns1:Line[1]/ns1:Amount[1]/@foo");
	CHECK(bad("currencyID=\"USD\"").empty());
	// xsi attributes and xmlns declarations are ignored
	CHECK(bad("currencyID=\"USD\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" "
	          "xsi:schemaLocation=\"urn:t t.xsd\" xmlns:zz=\"urn:zz\"")
	          .empty());
	// qualified attribute with prefix, and a foreign-namespace one gets ns2
	v = Run("<Attrs xmlns=\"urn:t\" xmlns:t=\"urn:t\" req=\"a\" t:q=\"abcd\"/>");
	ExpectOne(v, "xsd.length", "/ns1:Attrs[1]/@ns1:q");
	v = Run("<Attrs xmlns=\"urn:t\" xmlns:o=\"urn:other\" req=\"a\" o:q=\"x\"/>");
	ExpectOne(v, "xsd.attribute_unexpected", "/ns1:Attrs[1]/@ns2:q");
	v = Run("<Attrs xmlns=\"urn:t\" req=\"a\" opt=\"2023-02-29\"/>");
	ExpectOne(v, "xsd.datatype", "/ns1:Attrs[1]/@opt");
	CHECK(Run("<Attrs xmlns=\"urn:t\" req=\"a\" opt=\"2024-02-29\"/>").empty());
	// anyAttribute: undeclared allowed, declared still typed (String here)
	CHECK(Run("<AnyAttr xmlns=\"urn:t\" whatever=\"1\" opt=\"x\"/>").empty());
}

TEST_CASE("xsd: builtin datatypes", "[xsd][validate]") {
	auto one = [](const char *el, const std::string &val) { return Run(Types(std::string("<") + el + ">" + val + "</" + el + ">")); };
	auto ok = [&](const char *el, const std::string &val) {
		INFO(el << " = '" << val << "'");
		CHECK(one(el, val).empty());
	};
	auto bad = [&](const char *el, const std::string &val) {
		INFO(el << " = '" << val << "'");
		auto v = one(el, val);
		REQUIRE(v.size() == 1);
		CHECK(v[0].rule == "xsd.datatype");
		CHECK(v[0].location == std::string("/ns1:Types[1]/ns1:") + el + "[1]");
	};
	for (const char *s : {"1", "-1.50", ".5", "5.", "+3", "  7  ", "0.0"}) ok("Dec", s);
	for (const char *s : {"", "1e3", "1,0", ".", "+", "1.2.3", "abc", "--1"}) bad("Dec", s);
	for (const char *s : {"true", "false", "1", "0", " true "}) ok("Bool", s);
	for (const char *s : {"TRUE", "yes", "", "2"}) bad("Bool", s);
	for (const char *s : {"2024-02-29T10:00:00", "2024-02-29T10:00:00.123Z", "2024-01-01T23:59:59+01:00", "2024-01-01T24:00:00"})
		ok("DT", s);
	for (const char *s : {"2024-02-30T10:00:00", "2024-01-01 10:00:00", "2024-01-01T25:00:00", "2024-01-01T10:00", "2024-01-01"})
		bad("DT", s);
	for (const char *s : {"10:00:00", "23:59:59.5", "10:00:00Z", "10:00:00-05:00"}) ok("Tm", s);
	for (const char *s : {"10:00", "24:01:00", "10:60:00", "10:00:00.", "1:00:00"}) bad("Tm", s);
	for (const char *s : {"-5", "+5", "007"}) ok("Int", s);
	for (const char *s : {"1.0", "", "5a"}) bad("Int", s);
	for (const char *s : {"a", "_x.y-z", "x1"}) ok("Id", s);
	for (const char *s : {"1a", "a:b", "", "a b"}) bad("Id", s);
	for (const char *s : {"de", "en-US", "x-private1"}) ok("Lang", s);
	for (const char *s : {"", "toolongxxx", "de_DE", "en-"}) bad("Lang", s);
	ok("Uri", "http://example.com/a b?c");
	bad("Uri", std::string("a") + '\x01' + "b");
	ok("Tok", "  a   b  ");
	ok("NStr", "a b");
	// normalizedString is whiteSpace=replace: TAB/CR/LF become spaces before facets, never an error (libxml2 agrees)
	ok("NStr", "a\tb");
	ok("NStr", "a\r\nb\n");
	// base64: length facet 3 means 3 decoded octets
	ok("B64", "QUJD");
	ok("B64", "QU JD");
	bad("B64", "QUJ");
	bad("B64", "QUJD$");
	bad("B64", "=QUJ");
	// padding bits must be zero: before "==" only A/Q/g/w, before "=" only AEIMQUYcgkosw048 (libxml2 rejects others)
	bad("B64", "QUJDRB==");
	bad("B64", "QUJDRA=B");
	auto v = one("B64", "QUI=");
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.length");
	v = one("B64", "QUJDRA==");
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.length");
}

TEST_CASE("xsd: dates incl. leap years", "[xsd][validate]") {
	auto date = [](const std::string &s) {
		return Run(Inv("<ID>1</ID><IssueDate>" + s + "</IssueDate><A/>" + std::string(kLine)));
	};
	for (const char *s : {"2024-02-29", "2024-02-29Z", "2024-02-29+01:00", "2000-02-29", "2023-12-31", "2024-02-29-05:30", " 2024-01-01 "})
		CHECK(date(s).empty());
	for (const char *s : {"20240229", "2024-13-01", "2023-02-29", "1900-02-29", "2024-00-10", "2024-04-31", "2024-1-1",
	                      "2024-02-29+15:00", "2024-02-29+01:60", "2024-02-29X", ""}) {
		INFO(s);
		auto v = date(s);
		REQUIRE(v.size() == 1);
		CHECK(v[0].rule == "xsd.datatype");
		CHECK(v[0].location == "/ns1:Invoice[1]/ns1:IssueDate[1]");
	}
	auto v = date("2024-13-01");
	CHECK(v[0].message == "'2024-13-01' is not a valid xs:date");
}

TEST_CASE("xsd: facets", "[xsd][validate]") {
	auto code = [](const std::string &s) {
		return Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) + "<Code>" + s + "</Code>"));
	};
	CHECK(code("abc").empty());
	// length in code points, not bytes: three 2-byte characters
	CHECK(code("\xC3\xA4\xC3\xB6\xC3\xBC").empty());
	auto v = code("abcd");
	ExpectOne(v, "xsd.length", "/ns1:Invoice[1]/ns1:Code[1]");
	v = Run(Types("<Len2>a</Len2>"));
	ExpectOne(v, "xsd.length", "/ns1:Types[1]/ns1:Len2[1]");
	CHECK(Run(Types("<Len2>ab</Len2>")).empty());
	v = Run(Types("<Enum>XYZ</Enum>"));
	ExpectOne(v, "xsd.enumeration", "/ns1:Types[1]/ns1:Enum[1]");
	CHECK(Run(Types("<Enum>EUR</Enum>")).empty());
	// enumeration is exact (String: no collapse)
	ExpectOne(Run(Types("<Enum> EUR</Enum>")), "xsd.enumeration", "/ns1:Types[1]/ns1:Enum[1]");
}

TEST_CASE("xsd: messages bound document text", "[xsd][validate]") {
	std::string long_val(500, 'x');
	auto v = Run(Types("<Dec>" + long_val + "</Dec>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.size() < 120);
	v = Run(Types("<Dec>a" + std::string(1, '\x7f') + "</Dec>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.find('\x7f') == std::string::npos);
}

TEST_CASE("xsd: locations count same-name siblings", "[xsd][validate]") {
	auto v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) +
	                 "<Line><Amount currencyID=\"EUR\">1</Amount></Line>"
	                 "<Line><Amount currencyID=\"EUR\">1</Amount><Amount currencyID=\"EUR\">2</Amount></Line>"));
	ExpectOne(v, "xsd.too_many", "/ns1:Invoice[1]/ns1:Line[3]/ns1:Amount[2]");
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) + kLine +
	            "<Line><Amount currencyID=\"XXX\">1</Amount></Line>"));
	ExpectOne(v, "xsd.enumeration", "/ns1:Invoice[1]/ns1:Line[3]/ns1:Amount[1]/@currencyID");
}

TEST_CASE("xsd: recursion continues after a content-model error", "[xsd][validate]") {
	// ID twice (too_many) and an error deep in the later Line is still reported
	auto v = Run(Inv("<ID>1</ID><ID>2</ID><IssueDate>2024-99-01</IssueDate><A/>" + std::string(kLine) +
	                 "<Line><Amount currencyID=\"USD\">oops</Amount></Line>"));
	REQUIRE(v.size() == 3);
	CHECK(v[0].rule == "xsd.too_many");
	// children of the failed model are still descended into
	bool saw_date = false, saw_amount = false;
	for (auto &x : v) {
		if (x.rule == "xsd.datatype" && x.location == "/ns1:Invoice[1]/ns1:IssueDate[1]") saw_date = true;
		if (x.rule == "xsd.datatype" && x.location == "/ns1:Invoice[1]/ns1:Line[2]/ns1:Amount[1]") saw_amount = true;
	}
	CHECK(saw_date);
	CHECK(saw_amount);
	// undeclared children are not descended into
	v = Run(Inv("<ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" + std::string(kLine) +
	            "<Bogus><Amount currencyID=\"ZZZ\">x</Amount></Bogus>"));
	ExpectOne(v, "xsd.unexpected_element", "/ns1:Invoice[1]/ns1:Bogus[1]");
}

TEST_CASE("xsd: whitespace collapse", "[xsd][validate]") {
	CHECK(Run(Types("<Dec>\n  12.5\t</Dec><Bool> 1 </Bool>")).empty());
	CHECK(Run(Types("<Tok>\n a \t b </Tok>")).empty());
	ExpectOne(Run(Types("<Dec>1 2</Dec>")), "xsd.datatype", "/ns1:Types[1]/ns1:Dec[1]");
}

TEST_CASE("xsd: violation cap", "[xsd][validate]") {
	std::string notes;
	for (int i = 0; i < 20; i++) notes += "<Bool>x</Bool>"; // each beyond the first is too_many; plus datatype
	auto v = Run(Types(notes), 5);
	REQUIRE(v.size() == 6);
	CHECK(v.back().rule == "xsd.too_many_violations");
	// exactly at the cap: no cap marker
	auto exact = Run(Types("<Dec>x</Dec><Bool>y</Bool>"), 2);
	CHECK(exact.size() == 2);
	CHECK(exact.back().rule != "xsd.too_many_violations");
}

TEST_CASE("xsd: shared namespace prefixes", "[xsd][validate]") {
	// foreign namespaces get ns1, ns2 ... in order of first appearance in the document
	std::string xml = "<Invoice xmlns=\"urn:t\" xmlns:a=\"urn:aa\" xmlns:b=\"urn:bb\"><a:One/><b:Two/><Bogus/></Invoice>";
	auto v = Run(xml);
	// root ns urn:t appears first -> ns1; urn:aa -> ns2; urn:bb -> ns3
	REQUIRE(!v.empty());
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns2:One[1]");
}

TEST_CASE("xsd: performance and depth", "[xsd][validate]") {
	std::ostringstream os;
	os << "<Invoice xmlns=\"urn:t\"><ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>";
	for (int i = 0; i < 10000; i++) os << "<Line><Amount currencyID=\"EUR\">" << i << ".25</Amount></Line>";
	os << "</Invoice>";
	std::string xml = os.str();
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	auto t0 = std::chrono::steady_clock::now();
	auto v = Validate(doc, kSchema, ctx);
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(v.empty());
	CHECK(ms < 2000);
	WARN("validated 10000 lines in " << ms << " ms");

	// the same with an error at the very end: still linear
	std::string bad = xml;
	bad.insert(bad.rfind("</Invoice>"), "<Bogus/>");
	auto doc2 = ParseXml(ByteView(bad), ctx);
	t0 = std::chrono::steady_clock::now();
	v = Validate(doc2, kSchema, ctx);
	ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].location == "/ns1:Invoice[1]/ns1:Bogus[1]");
	CHECK(ms < 2000);

	// 200-deep recursive optional chain: no stack problems, error at the bottom is located
	std::string deep = "<Nest xmlns=\"urn:t\">";
	for (int i = 0; i < 200; i++) deep += "<Next>";
	deep += "<Oops/>";
	for (int i = 0; i < 200; i++) deep += "</Next>";
	deep += "</Nest>";
	auto d = Run(deep);
	REQUIRE(d.size() == 1);
	CHECK(d[0].rule == "xsd.unexpected_element");
	CHECK(d[0].location.size() > 200 * 10);
	const std::string tail = "/ns1:Next[1]/ns1:Oops[1]";
	CHECK(d[0].location.compare(d[0].location.size() - tail.size(), tail.size(), tail) == 0);
}

TEST_CASE("xsd: cancellation is polled", "[xsd][validate]") {
	std::ostringstream os;
	os << "<Invoice xmlns=\"urn:t\"><ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>";
	for (int i = 0; i < 5000; i++) os << "<Line><Amount currencyID=\"EUR\">1</Amount></Line>";
	os << "</Invoice>";
	std::string xml = os.str();
	ParseContext pctx;
	auto doc = ParseXml(ByteView(xml), pctx);
	std::atomic<bool> cancel(true);
	ParseContext ctx(Limits(), &cancel);
	CHECK_THROWS_AS(Validate(doc, kSchema, ctx), EdiError);
}

TEST_CASE("xsd: 100,000 repeated lines validate in linear time", "[xsd][validate][scale]") {
	// A repeated particle accumulates its reachable positions once per occurrence; merging the whole
	// set each time made n lines cost O(n^2). 100k lines (a large EDI-sized invoice) must stay fast.
	std::ostringstream os;
	os << "<Invoice xmlns=\"urn:t\"><ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>";
	for (int i = 0; i < 100000; i++) os << "<Line><Amount currencyID=\"EUR\">" << i << ".25</Amount></Line>";
	os << "</Invoice>";
	std::string xml = os.str();
	ParseContext ctx;
	auto doc = ParseXml(ByteView(xml), ctx);
	auto t0 = std::chrono::steady_clock::now();
	auto v = Validate(doc, kSchema, ctx);
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(v.empty());
	WARN("validated 100000 lines in " << ms << " ms");
	CHECK(ms < 5000); // linear: ~0.1-0.5 s; quadratic: tens of seconds
}

TEST_CASE("xsd: year 0000 and base64 padding (libxml2 parity)", "[xsd][validate]") {
	auto date = [](const std::string &s) {
		return Run(Inv("<ID>1</ID><IssueDate>" + s + "</IssueDate><A/>" + std::string(kLine)));
	};
	for (const char *s : {"0000-01-01", "-0000-01-01", "0000-02-29Z"}) {
		INFO(s);
		auto v = date(s);
		REQUIRE(v.size() == 1);
		CHECK(v[0].rule == "xsd.datatype");
	}
	CHECK(date("0001-01-01").empty());
	auto b64 = [](const std::string &s) {
		return Run("<Types xmlns=\"urn:t\"><B64>" + s + "</B64></Types>");
	};
	// 3 octets with one '=' would be 2 octets -> length; here only the padding-bit rule is under test
	CHECK(b64("QUJD").empty());
	auto v = b64("QUJDRB==");
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.datatype");
}

TEST_CASE("xsd: xsi attributes other than schemaLocation are refused", "[xsd][validate]") {
	const std::string xsi = "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"";
	// schemaLocation / noNamespaceSchemaLocation are hints and stay allowed
	CHECK(Run(Inv(std::string("<ID>1</ID><IssueDate>2024-02-29</IssueDate><A/>") + kLine,
	              xsi + " xsi:schemaLocation=\"urn:t t.xsd\" xsi:noNamespaceSchemaLocation=\"t.xsd\""))
	          .empty());
	// xsi:nil on a non-nillable element and xsi:type substitution: libxml2 rejects both
	for (const char *a : {"xsi:nil=\"true\"", "xsi:nil=\"false\"", "xsi:type=\"Bogus\"", "xsi:whatever=\"1\""}) {
		INFO(a);
		auto v = Run(Inv("<ID " + xsi + " " + a + ">1</ID><IssueDate>2024-02-29</IssueDate><A/>" + std::string(kLine)));
		REQUIRE(v.size() == 1);
		CHECK(v[0].rule == "xsd.attribute_unexpected");
		CHECK(v[0].location.rfind("/ns1:Invoice[1]/ns1:ID[1]/@xsi:", 0) == 0);
	}
}

TEST_CASE("xsd: document-controlled names in messages are bounded", "[xsd][validate]") {
	std::string big(100000, 'X');
	auto v = Run(Inv("<ID>1</ID><IssueDate>2024-02-29</IssueDate><A/>" + std::string(kLine) + "<" + big + "/>"));
	REQUIRE(v.size() == 1);
	CHECK(v[0].rule == "xsd.unexpected_element");
	CHECK(v[0].message.size() < 400);
	CHECK(v[0].location.size() < 600);
	v = Run("<Attrs xmlns=\"urn:t\" req=\"a\" " + big + "=\"1\"/>");
	REQUIRE(v.size() == 1);
	CHECK(v[0].message.size() < 400);
	CHECK(v[0].location.size() < 600);
}

TEST_CASE("xsd: diagnostics stay linear on hostile shapes", "[xsd][validate][scale]") {
	ParseContext ctx;
	{
		// 100k siblings each declaring its own default namespace, one violation: prefix assignment is linear
		std::ostringstream os;
		os << "<Invoice xmlns=\"urn:t\"><ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>" << kLine;
		for (int i = 0; i < 100000; i++) os << "<x xmlns=\"urn:n" << i << "\"/>";
		os << "<ID>2</ID></Invoice>"; // foreign elements are allowed at the end; a second ID is not
		std::string xml = os.str();
		auto doc = ParseXml(ByteView(xml), ctx);
		auto t0 = std::chrono::steady_clock::now();
		ValidateOptions o;
		o.max_violations = 1;
		auto v = Validate(doc, kSchema, ctx, o);
		auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		REQUIRE(!v.empty());
		CHECK(v[0].location == "/ns1:Invoice[1]/ns1:ID[2]");
		WARN("100k sibling namespaces: " << ms << " ms");
		CHECK(ms < 2000);
	}
	{
		// 100k lines, the last 1000 with a bad amount: locating each violation does not rescan siblings
		std::ostringstream os;
		os << "<Invoice xmlns=\"urn:t\"><ID>1</ID><IssueDate>2024-01-01</IssueDate><A/>";
		for (int i = 0; i < 100000; i++)
			os << "<Line><Amount currencyID=\"EUR\">" << (i >= 99000 ? "x" : "1.25") << "</Amount></Line>";
		os << "</Invoice>";
		std::string xml = os.str();
		auto doc = ParseXml(ByteView(xml), ctx);
		auto t0 = std::chrono::steady_clock::now();
		auto v = Validate(doc, kSchema, ctx);
		auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		REQUIRE(v.size() == 1000);
		CHECK(v.back().location == "/ns1:Invoice[1]/ns1:Line[100000]/ns1:Amount[1]");
		WARN("1000 tail violations in 100k lines: " << ms << " ms");
		CHECK(ms < 2000);
	}
}
