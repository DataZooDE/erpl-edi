#include "catch.hpp"
#include "edi_xsd.hpp"

#include <string>

using namespace edi::xsd;

namespace {
std::string Str(const Schema &s, uint32_t i) {
	REQUIRE(i < s.string_count);
	return s.strings[i];
}
const Schema &Get(const char *id) {
	const Schema *s = FindSchema(id);
	REQUIRE(s != nullptr);
	return *s;
}
void CheckTypeRef(const Schema &s, const TypeRef &t) {
	if (t.simple) {
		REQUIRE(t.index < s.simple_type_count);
	} else {
		REQUIRE(t.index < s.complex_type_count);
	}
}
//! children of a Sequence/Choice particle
std::vector<const Particle *> Kids(const Schema &s, const Particle &p) {
	std::vector<const Particle *> out;
	REQUIRE(p.kind != ParticleKind::Element);
	REQUIRE(size_t(p.first_child) + p.child_count <= s.particle_child_count);
	for (uint32_t i = 0; i < p.child_count; i++) {
		out.push_back(&s.particles[s.particle_children[p.first_child + i]]);
	}
	return out;
}
const Particle *FindChild(const Schema &s, const Particle &seq, const std::string &ns, const std::string &name) {
	for (auto *c : Kids(s, seq)) {
		if (c->kind == ParticleKind::Element && Str(s, c->name) == name && Str(s, c->ns) == ns) {
			return c;
		}
	}
	return nullptr;
}
} // namespace

TEST_CASE("generated XSD tables: registry", "[xsd][tables]") {
	REQUIRE(FindSchema("nope") == nullptr);
	const char *ids[] = {"cii-minimum",  "cii-basic-wl", "cii-basic",      "cii-en16931",
	                     "cii-extended", "ubl-invoice",  "ubl-creditnote", "ksef-fa3"};
	REQUIRE(AllSchemas().size() == 8);
	for (size_t i = 0; i < 8; i++) {
		REQUIRE(std::string(AllSchemas()[i]->id) == ids[i]);
		REQUIRE(FindSchema(ids[i]) == AllSchemas()[i]);
		// Mustang for CII/UBL (fetched), CIRFMF/ksef-api for FA(3) (committed, test/data/MANIFEST.toml)
		REQUIRE(std::string(AllSchemas()[i]->source).find(i < 7 ? "Mustang 9728e23 " : "ksef-api 5e35900 ") == 0);
	}
}

TEST_CASE("generated XSD tables: every index is in range", "[xsd][tables]") {
	for (const Schema *sp : AllSchemas()) {
		const Schema &s = *sp;
		INFO(s.id);
		REQUIRE(s.string_count > 0);
		REQUIRE(Str(s, 0) == "");
		for (uint32_t i = 0; i < s.enum_value_count; i++) {
			REQUIRE(s.enum_values[i] < s.string_count);
		}
		for (uint32_t i = 0; i < s.simple_type_count; i++) {
			const SimpleType &t = s.simple_types[i];
			if (t.enum_first == kNone) {
				REQUIRE(t.enum_count == 0);
			} else {
				REQUIRE(size_t(t.enum_first) + t.enum_count <= s.enum_value_count);
			}
			REQUIRE((t.facets == kNone || t.facets < s.facet_count));
		}
		for (uint32_t i = 0; i < s.facet_count; i++) {
			const Facets &f = s.facets[i];
			REQUIRE(size_t(f.pattern_first) + f.pattern_count <= s.facet_list_count);
			for (uint32_t k = 0; k < f.pattern_count; k++) {
				REQUIRE(s.facet_lists[f.pattern_first + k] < s.regex_count);
			}
			REQUIRE(size_t(f.member_first) + f.member_count <= s.facet_list_count);
			for (uint32_t k = 0; k < f.member_count; k++) {
				REQUIRE(s.facet_lists[f.member_first + k] < s.simple_type_count);
			}
			for (uint32_t v : {f.min_inclusive, f.max_inclusive, f.min_exclusive, f.max_exclusive, f.fixed}) {
				REQUIRE((v == kNone || v < s.string_count));
			}
		}
		for (uint32_t i = 0; i < s.regex_count; i++) {
			const Regex &r = s.regexes[i];
			REQUIRE(r.source < s.string_count);
			REQUIRE(r.inst_count >= 1);
			REQUIRE(r.inst_count <= 4096); // the codegen cap
			REQUIRE(size_t(r.first_inst) + r.inst_count <= s.regex_inst_count);
			REQUIRE(s.regex_insts[r.first_inst + r.inst_count - 1].op == RegexOp::Match);
			for (uint32_t k = 0; k < r.inst_count; k++) {
				const RegexInst &in = s.regex_insts[r.first_inst + k];
				switch (in.op) {
				case RegexOp::Class:
					REQUIRE(in.y >= 1);
					REQUIRE(size_t(in.x) + in.y <= s.regex_range_count);
					for (uint32_t j = 0; j < in.y; j++) {
						const RegexRange &rr = s.regex_ranges[in.x + j];
						REQUIRE(rr.lo <= rr.hi);
						REQUIRE(rr.hi <= 0x10FFFFu);
						if (j > 0) { // sorted and disjoint: the matcher binary-searches
							REQUIRE(s.regex_ranges[in.x + j - 1].hi < rr.lo);
						}
					}
					break;
				case RegexOp::Split:
					REQUIRE(in.y < r.inst_count);
					REQUIRE(in.x < r.inst_count);
					break;
				case RegexOp::Jump:
					REQUIRE(in.x < r.inst_count);
					break;
				case RegexOp::Match:
					break;
				}
			}
		}
		for (uint32_t i = 0; i < s.attr_count; i++) {
			const AttrDecl &a = s.attrs[i];
			REQUIRE(a.ns < s.string_count);
			REQUIRE(a.name < s.string_count);
			REQUIRE(a.simple_type < s.simple_type_count);
		}
		for (uint32_t i = 0; i < s.particle_child_count; i++) {
			REQUIRE(s.particle_children[i] < s.particle_count);
		}
		for (uint32_t i = 0; i < s.particle_count; i++) {
			const Particle &p = s.particles[i];
			REQUIRE(p.min_occurs <= p.max_occurs);
			switch (p.kind) {
			case ParticleKind::Element:
				REQUIRE(p.ns < s.string_count);
				REQUIRE(p.name < s.string_count);
				REQUIRE(p.name != 0);
				CheckTypeRef(s, p.type); // kNone is only allowed on non-element particles
				break;
			case ParticleKind::Sequence:
			case ParticleKind::Choice:
				REQUIRE(size_t(p.first_child) + p.child_count <= s.particle_child_count);
				for (auto *c : Kids(s, p)) {
					REQUIRE(c >= s.particles);
					REQUIRE(c < s.particles + s.particle_count);
				}
				break;
			case ParticleKind::Any:
				REQUIRE(p.target_ns < s.string_count);
				break;
			}
		}
		for (uint32_t i = 0; i < s.complex_type_count; i++) {
			const ComplexType &c = s.complex_types[i];
			REQUIRE(c.name < s.string_count);
			REQUIRE((c.content == kNone || c.content < s.particle_count));
			if (c.simple_content) {
				REQUIRE(c.content == kNone);
				REQUIRE(c.text_type < s.simple_type_count);
			}
			REQUIRE(size_t(c.attr_first) + c.attr_count <= s.attr_count);
		}
		REQUIRE(s.root_count == 1);
		for (uint32_t i = 0; i < s.root_count; i++) {
			REQUIRE(s.roots[i].ns < s.string_count);
			REQUIRE(s.roots[i].name < s.string_count);
			REQUIRE(s.roots[i].complex_type < s.complex_type_count);
		}
	}
}

TEST_CASE("generated XSD tables: CII EN16931 root", "[xsd][tables]") {
	// ZF_260/EN16931/Factur-X_EN16931.xsd:12 global element CrossIndustryInvoice (rsm ns, line 7 targetNamespace),
	// :13-19 type = sequence ExchangedDocumentContext, ExchangedDocument, SupplyChainTradeTransaction (all required).
	const Schema &s = Get("cii-en16931");
	REQUIRE(s.root_count == 1);
	const RootDecl &r = s.roots[0];
	REQUIRE(Str(s, r.ns) == "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100");
	REQUIRE(Str(s, r.name) == "CrossIndustryInvoice");
	const ComplexType &c = s.complex_types[r.complex_type];
	REQUIRE(c.content != kNone);
	const Particle &seq = s.particles[c.content];
	REQUIRE(seq.kind == ParticleKind::Sequence);
	auto kids = Kids(s, seq);
	REQUIRE(kids.size() == 3);
	REQUIRE(kids[0]->kind == ParticleKind::Element);
	REQUIRE(Str(s, kids[0]->name) == "ExchangedDocumentContext");
	REQUIRE(kids[0]->min_occurs == 1);
	REQUIRE(kids[0]->max_occurs == 1);
	REQUIRE(Str(s, kids[1]->name) == "ExchangedDocument");
	REQUIRE(Str(s, kids[2]->name) == "SupplyChainTradeTransaction");
}

TEST_CASE("generated XSD tables: UBL Invoice root and content", "[xsd][tables]") {
	// UBL_21/maindoc/UBL-Invoice-2.1.xsd:25 element Invoice; :33 cbc:ID minOccurs=1 maxOccurs=1;
	// :97 cac:InvoiceLine minOccurs=1 maxOccurs=unbounded.
	const std::string cbc = "urn:oasis:names:specification:ubl:schema:xsd:CommonBasicComponents-2";
	const std::string cac = "urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2";
	for (const char *id : {"ubl-invoice", "ubl-creditnote"}) {
		INFO(id);
		const Schema &s = Get(id);
		REQUIRE(s.root_count == 1);
		REQUIRE(Str(s, s.roots[0].name) == (std::string(id) == "ubl-invoice" ? "Invoice" : "CreditNote"));
	}
	const Schema &s = Get("ubl-invoice");
	const RootDecl &r = s.roots[0];
	REQUIRE(Str(s, r.ns) == "urn:oasis:names:specification:ubl:schema:xsd:Invoice-2");
	const ComplexType &c = s.complex_types[r.complex_type];
	const Particle &seq = s.particles[c.content];
	REQUIRE(seq.kind == ParticleKind::Sequence);
	const Particle *id = FindChild(s, seq, cbc, "ID");
	REQUIRE(id != nullptr);
	REQUIRE(id->min_occurs == 1);
	REQUIRE(id->max_occurs == 1);
	const Particle *line = FindChild(s, seq, cac, "InvoiceLine");
	REQUIRE(line != nullptr);
	REQUIRE(line->min_occurs == 1);
	REQUIRE(line->max_occurs == kUnbounded);
	// UBLExtensions is optional: ubl-invoice.xsd:28 minOccurs=0
	const Particle *ext = FindChild(s, seq, "urn:oasis:names:specification:ubl:schema:xsd:CommonExtensionComponents-2",
	                                "UBLExtensions");
	REQUIRE(ext != nullptr);
	REQUIRE(ext->min_occurs == 0);
}

TEST_CASE("generated XSD tables: UBL AmountType requires currencyID", "[xsd][tables]") {
	// UBL_21/common/UBL-UnqualifiedDataTypes-2.1.xsd:59 AmountType, :71-72 restriction making
	// currencyID use="required" (the CCTS base type at CCTS_CCT_SchemaModule-2.1.xsd:46,60 is optional).
	const Schema &s = Get("ubl-invoice");
	bool found_required = false;
	for (uint32_t i = 0; i < s.complex_type_count; i++) {
		const ComplexType &c = s.complex_types[i];
		if (Str(s, c.name) != "AmountType") {
			continue;
		}
		REQUIRE(c.simple_content);
		REQUIRE(s.simple_types[c.text_type].base == Builtin::Decimal);
		for (uint32_t a = 0; a < c.attr_count; a++) {
			const AttrDecl &d = s.attrs[c.attr_first + a];
			if (Str(s, d.name) == "currencyID" && d.required) {
				REQUIRE(Str(s, d.ns) == "");
				found_required = true;
			}
		}
	}
	REQUIRE(found_required);
}

TEST_CASE("generated XSD tables: profiles grow", "[xsd][tables]") {
	REQUIRE(Get("cii-extended").complex_type_count > Get("cii-en16931").complex_type_count);
	REQUIRE(Get("cii-en16931").complex_type_count > Get("cii-minimum").complex_type_count);
	REQUIRE(Get("cii-basic").complex_type_count > Get("cii-basic-wl").complex_type_count);
	REQUIRE(Get("cii-basic-wl").complex_type_count > Get("cii-minimum").complex_type_count);
}
