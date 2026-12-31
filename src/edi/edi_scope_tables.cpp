// The group tables of the `segments` column (ADR 0012): where a segment stands. They are complete, written from the
// published directories, because a group that a table leaves out makes its segments look like the header's or the
// line's own, and edi_value would return them. The mappers read their tables from here too (ADR 0012).
//
// One table per message type serves every version of it. A line marked "added" is not in the named directory: files of
// other versions or older habits have it. A tag that opens a group at a level is listed as that group, not also as a
// member.

#include "edi_scope.hpp"

#include <initializer_list>

namespace edi {

namespace {

//! Tags separated by blanks.
std::vector<std::string> Tags(std::string_view text) {
	std::vector<std::string> tags;
	while (!text.empty()) {
		auto end = text.find(' ');
		tags.emplace_back(text.substr(0, end));
		text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
	}
	return tags;
}

//! A group: its trigger, the tags of its members separated by blanks, and its groups.
EdiGroupSpec G(const char *trigger, std::string_view members = "", std::initializer_list<EdiGroupSpec> children = {}) {
	return EdiGroupSpec {trigger, trigger, Tags(members), children, {}};
}

//! The root of a message type: no trigger. `before_lines`: see EdiGroupSpec.
EdiGroupSpec Root(const char *type, std::string_view members, std::initializer_list<EdiGroupSpec> children,
                  std::string_view before_lines = {}) {
	auto spec = G("", members, children);
	spec.name = type;
	spec.before_lines = Tags(before_lines);
	return spec;
}

// ---- EDIFACT --------------------------------------------------------------------------------------------------------

// UN/EDIFACT INVOIC, the union of D.96A and D.01B
// (https://www.stylusstudio.com/edifact/D96A/INVOIC.htm, https://www.stylusstudio.com/edifact/D01B/INVOIC.htm,
// https://www.edifactory.de/edifact/directory/D96A/message/INVOIC and .../D01B/message/INVOIC).
const EdiGroupSpec &InvoicTable() {
	static const EdiGroupSpec spec = [] {
		auto rff = G("RFF", "DTM");
		auto doc = G("DOC", "DTM");
		auto cta = G("CTA", "COM");
		auto tax = G("TAX", "MOA LOC");
		auto pac = G("PAC", "MEA EQD", {G("PCI", "RFF DTM GIN")});
		auto rcs = G("RCS", "RFF DTM FTX");
		auto tod = G("TOD", "LOC");
		auto qty = G("QTY", "RNG");
		auto pcd = G("PCD", "RNG");
		auto rte = G("RTE", "RNG");
		auto charge_tax = G("TAX", "MOA");
		// added: DTM
		auto alc = G("ALC", "ALI FTX DTM", {rff, qty, pcd, G("MOA", "RNG CUX DTM"), rte, charge_tax});
		auto line = G("LIN",
		              // added: DLM
		              "PIA PGI IMD MEA QTY PCD ALI DTM GIN GIR QVR EQD FTX DGS DLM",
		              {// only CUX, on purpose: an RFF or DTM after a line's MOA is the line's
		               G("MOA", "CUX"), G("PAT", "DTM PCD MOA"), G("PRI", "CUX APR RNG DTM"), rff, pac,
		               G("LOC", "QTY DTM"), tax, G("NAD", "LOC FII", {rff, doc, cta}),
		               alc, // added: RFF
		               G("TDT", "", {G("LOC", "DTM")}), tod, rcs, G("GIS", "RFF DTM GIR LOC MEA QTY FTX MOA")});
		return Root("INVOIC",
		            // added: CNT, for messages without UNS
		            "BGM DTM PAI ALI IMD FTX LOC GIS DGS GIR CNT",
		            {G("RFF", "DTM GIR LOC MEA QTY FTX MOA RTE"),
		             G("NAD", "LOC FII MOA", {rff, doc, cta}),
		             tax,
		             G("CUX", "DTM"),
		             G("PAT", "DTM PCD MOA PAI FII"),
		             G("TDT", "TSR", {G("LOC", "DTM"), rff}),
		             tod,
		             G("EQD", "SEL"),
		             pac,
		             alc,
		             rcs,
		             G("AJT", "FTX"),
		             G("INP", "FTX"),
		             G("MOA"), // added: the totals of a message without UNS
		             line,
		             // the summary: its groups are children of UNS, so they are not the header's
		             // added: CUX and DTM under MOA, LOC under TAX (as in the header)
		             G("UNS", "CNT", {G("MOA", "CUX DTM", {rff}), tax, alc})},
		            "AJT INP EQD GIR");
	}();
	return spec;
}

// UN/EDIFACT D.96A ORDERS (https://www.stylusstudio.com/edifact/D96A/ORDERS.htm,
// https://www.edifactory.de/edifact/directory/D96A/message/ORDERS).
const EdiGroupSpec &Orders() {
	static const EdiGroupSpec spec = [] {
		auto rff = G("RFF", "DTM");
		auto doc = G("DOC", "DTM");
		auto cta = G("CTA", "COM");
		auto tax = G("TAX", "MOA LOC");
		auto equipment = G("EQD", "HAN MEA FTX");
		auto schedule = G("SCC", "FTX RFF DTM", {G("QTY", "DTM")}); // added: DTM of the SCC itself
		auto rcs = G("RCS", "RFF DTM FTX");
		auto tod = G("TOD", "LOC");
		auto tdt = G("TDT", "", {G("LOC", "DTM")});
		// added: FTX, and CUX DTM under MOA
		auto alc = G("ALC", "ALI DTM FTX",
		             {G("QTY", "RNG"), G("PCD", "RNG"), G("MOA", "RNG CUX DTM"), G("RTE", "RNG"), G("TAX", "MOA")});
		auto line = G("LIN",
		              // added: DGS
		              "PIA IMD MEA QTY PCD ALI DTM MOA GIN GIR QVR DOC PAI FTX DGS",
		              {G("CCI", "CAV MEA"), G("PAT", "DTM PCD MOA"), G("PRI", "CUX APR RNG DTM"), rff,
		               G("PAC", "MEA QTY DTM", {rff, G("PCI", "RFF DTM GIN")}), G("LOC", "QTY DTM"), tax,
		               G("NAD", "LOC FII", {rff, doc, cta}), // added: FII
		               alc, tdt, tod, equipment, schedule, rcs, G("STG", "", {G("QTY", "MOA")})});
		return Root("ORDERS",
		            // added: CNT
		            "BGM DTM PAI ALI IMD FTX CNT",
		            {rff,
		             G("NAD", "LOC FII", {rff, doc, cta}),
		             tax,
		             G("CUX", "PCD DTM"),
		             G("PAT", "DTM PCD MOA"),
		             tdt,
		             tod,
		             G("PAC", "MEA", {G("PCI", "RFF DTM GIN")}),
		             equipment,
		             schedule,
		             G("APR", "DTM RNG"),
		             alc,
		             rcs,
		             line,
		             // added: CUX and DTM after a summary MOA, so that they are not the header's
		             G("UNS", "MOA CNT CUX DTM", {G("ALC", "ALI MOA FTX")})},
		            "CUX APR RFF");
	}();
	return spec;
}

// UN/EDIFACT D.96A DESADV (https://www.stylusstudio.com/edifact/D96A/DESADV.htm).
const EdiGroupSpec &Desadv() {
	static const EdiGroupSpec spec = [] {
		auto rff = G("RFF", "DTM");
		auto doc = G("DOC", "DTM");
		auto cta = G("CTA", "COM");
		// added: the NAD group of a line
		auto line_nad = G("NAD", "LOC FII", {rff, doc, cta});
		auto line = G("LIN", "PIA IMD MEA QTY ALI GIN GIR DLM DTM FTX MOA",
		              {rff, G("DGS", "QTY FTX"), G("LOC", "NAD DTM QTY"), G("SGP", "QTY"),
		               G("PCI", "DTM MEA QTY", {G("GIN", "DLM"), G("HAN", "FTX GIN")}), G("QVR", "DTM"), line_nad});
		auto pac = G("PAC",
		             // added: DTM RFF GIN
		             "MEA QTY DTM RFF GIN",
		             {G("HAN", "FTX"), G("PCI", "RFF DTM GIR", {G("GIN", "DLM")})});
		return Root("DESADV",
		            // added: FTX LOC UNS
		            "BGM DTM ALI MEA MOA CNT FTX LOC UNS",
		            {rff,
		             G("NAD", "LOC FII", {rff, cta, doc}), // added: FII and DOC
		             G("TOD", "LOC FTX"),
		             G("TDT", "PCD DTM RFF", {G("LOC", "DTM")}), // added: DTM RFF
		             G("EQD", "MEA SEL EQA", {G("HAN", "FTX")}),
		             G("CPS", "FTX", {pac, line}),
		             line}, // added: LIN without CPS
		            "EQD MOA");
	}();
	return spec;
}

// ---- X12 004010, for every version -----------------------------------------------------------------------------------
// The heading, detail and summary segments of a set hang from one root. CTT is a segment of the root: it closes the last
// loop of the detail.

// https://www.stedi.com/edi/x12-004010/810
const EdiGroupSpec &Invoice810() {
	static const EdiGroupSpec spec = [] {
		auto party = G("N1", "N2 N3 N4 REF PER DMG");
		auto codes = G("LM", "LQ");
		auto vessel = G("V1", "R4 DTM");
		auto trade = G("FA1", "FA2");
		auto charge = G("SAC", "TXI");
		auto line = G("IT1",
		              // added: IT8
		              // added: NTE
		              "CRC QTY CUR IT3 TXI CTP PAM MEA PWK PKG PO4 ITD REF YNQ PER SDQ DTM CAD L7 SR IT8 NTE",
		              {G("PID", "MEA"), charge, G("SLN", "DTM REF PID SAC TC2 TXI"), party, codes, vessel, trade});
		return Root("810", "BIG NTE CUR REF YNQ PER ITD DTM FOB PID MEA PWK PKG L7 BAL INC PAM TDS TXI CAD AMT CTT",
		            {party, codes, G("N9", "MSG"), vessel, trade, line, charge, G("ISS", "PID")}, "FOB BAL INC N9");
	}();
	return spec;
}

// https://www.stedi.com/edi/x12-004010/850
const EdiGroupSpec &Order850() {
	static const EdiGroupSpec spec = [] {
		// added: DMG in every N1 loop
		auto party = G("N1", "N2 N3 N4 NX2 REF PER SI FOB TD1 TD5 TD3 TD4 PKG DMG");
		auto codes = G("LM", "LQ");
		auto charge = G("SAC", "CUR CTP");
		auto quantity = G("QTY", "SI");
		auto subline_note = G("N9", "DTM MSG");
		auto subline = G("SLN", "MSG SI PID PO3 TC2 ADV DTM CTP PAM PO4 TAX",
		                 {subline_note, charge, quantity, G("N1", "N2 N3 N4 NX2 REF PER SI DMG")});
		auto line = G("PO1",
		              // added: NTE
		              "LIN SI CUR CN1 PO3 PAM MEA PWK PO4 REF PER IT8 CSH ITD DIS INC TAX FOB SDQ IT3 DTM TC2 TD1 TD5 "
		              "TD3 TD4 PCT MAN MSG SPI TXI CTB LS LE NTE",
		              {G("CTP", "CUR"), G("PID", "MEA"), charge, quantity, G("SCH", "TD1 TD5 TD3 TD4 REF"),
		               G("PKG", "MEA"), G("LDT", "QTY MSG REF", {codes}), G("N9", "DTM MEA MSG"),
		               G("N1", "N2 N3 N4 QTY NX2 REF PER SI DTM FOB SCH TD1 TD5 TD3 TD4 PKG DMG",
		                 {G("LDT", "MAN QTY MSG REF")}),
		               subline, G("AMT", "REF PCT"), codes});
		return Root("850",
		            // added: NTE
		            "BEG CUR REF PER TAX FOB CTP PAM CSH TC2 ITD DIS INC DTM LDT LIN SI PID MEA PWK PKG TD1 TD5 TD3 "
		            "TD4 MAN PCT CTB TXI NTE CTT",
		            {G("SAC", "CUR"), G("AMT", "REF DTM PCT", {G("FA1", "FA2")}), G("N9", "DTM MSG"), party, codes,
		             G("SPI", "REF DTM MSG",
		               {G("N1", "N2 N3 N4 REF G61 MSG DMG"), G("CB1", "REF DTM LDT MSG")}),
		             G("ADV", "DTM MTX"), line},
		            "ADV");
	}();
	return spec;
}

// https://www.stedi.com/edi/x12-004010/855
const EdiGroupSpec &OrderAck855() {
	static const EdiGroupSpec spec = [] {
		auto charge = G("SAC", "CUR");
		auto quantity = G("QTY", "SI");
		auto note = G("N9", "DTM MSG");
		auto subline = G("SLN", "MSG SI PID PO3 CTP PAM ACK DTM PO4 TAX ADV",
		                 {charge, quantity, note, G("N1", "N2 N3 N4 NX2 REF PER SI DMG")});
		auto line = G("PO1",
		              // added: NTE TC2 MSG
		              "LIN SI CUR PO3 CTP PAM MEA PWK PO4 REF PER IT8 CSH ITD DIS INC TAX FOB SDQ DTM LDT TD1 TD5 TD3 "
		              "TD4 MAN AMT CTB TXI NTE TC2 MSG",
		              {G("PID", "MEA"), charge, G("ACK", "DTM"), quantity, G("PKG", "MEA"),
		               G("SCH", "TD1 TD5 TD3 TD4 REF"), note,
		               G("N1", "N2 N3 N4 NX2 REF PER SI DTM FOB SCH TD1 TD5 TD3 TD4 QTY PKG DMG"), subline});
		return Root("855",
		            // added: NTE AMT TC2
		            "BAK CUR REF PER TAX FOB CTP PAM CSH ITD DIS INC DTM LDT LIN SI PID MEA PWK PKG TD1 TD5 TD3 TD4 "
		            "MAN TXI CTB NTE AMT TC2 CTT",
		            {charge, note, G("N1", "N2 N3 N4 NX2 REF PER SI FOB TD1 TD5 TD3 TD4 PKG MSG DMG"),
		             G("ADV", "DTM MTX"), line},
		            "ADV");
	}();
	return spec;
}

// https://www.stedi.com/edi/x12-004010/856
const EdiGroupSpec &ShipNotice856() {
	static const EdiGroupSpec spec = [] {
		auto level = G("HL",
		               // added: TMD ITA LDT
		               "LIN SN1 SLN PRF PO4 PID MEA PWK PKG TD1 TD5 TD3 TD4 TSD REF PER MAN DTM FOB PAL SDQ ETD CUR GF "
		               "YNQ TMD ITA LDT",
		               {G("LH1", "LH2 LH3 LFH LEP LH4 LHT LHR PER LHE"), G("CLD", "REF DTP"),
		                G("N1", "N2 N3 N4 REF PER FOB DMG"), // added: DMG
		                G("SAC", "CUR"), G("LM", "LQ"), G("V1", "R4 DTM")});
		return Root("856", "BSN DTM CTT", {level});
	}();
	return spec;
}

// https://www.stedi.com/edi/x12-004010/830
const EdiGroupSpec &Schedule830() {
	static const EdiGroupSpec spec = [] {
		auto party = G("N1", "N2 N3 N4 REF PER FOB DMG"); // added: DMG
		auto codes = G("LM", "LQ");
		auto line = G("LIN",
		              "UIT DTM CUR PO3 CTP PID MEA PWK PKG PO4 PRS REF PER SAC ITD TAX FOB LDT QTY ATH TD1 TD5 TD3 TD4 "
		              "MAN DD",
		              {G("SLN", "PID NM1"), party, codes,
		               G("FST", "QTY SDQ DTM JIT", {codes}), // added: DTM JIT
		               G("SDP", "FST"), G("SHP", "REF DTM")}); // added: DTM
		return Root("830",
		            // added: NTE
		            "BFR XPO CUR REF PER TAX FOB CTP SAC CSH ITD DTM PID MEA PWK PKG TD1 TD5 TD3 TD4 MAN NTE CTT",
		            {party, codes, line}, "XPO CSH NTE");
	}();
	return spec;
}

} // namespace

const EdiGroupSpec &InvoicGroups() {
	return InvoicTable();
}
const EdiGroupSpec &OrdersGroups() {
	return Orders();
}
const EdiGroupSpec &DesadvGroups() {
	return Desadv();
}
const EdiGroupSpec &X12InvoiceGroups() {
	return Invoice810();
}
const EdiGroupSpec &X12ScheduleGroups() {
	return Schedule830();
}
const EdiGroupSpec &X12ShipNoticeGroups() {
	return ShipNotice856();
}
const EdiGroupSpec &X12PurchaseOrderGroups() {
	return Order850();
}
const EdiGroupSpec &X12OrderAckGroups() {
	return OrderAck855();
}

const EdiGroupSpec *SegmentGroups(const std::string &type, EdiSyntax syntax) {
	struct Table {
		EdiSyntax syntax;
		const char *type;
		const EdiGroupSpec &(*spec)();
	};
	static const Table tables[] = {
	    {EdiSyntax::Edifact, "INVOIC", InvoicGroups}, {EdiSyntax::Edifact, "ORDERS", OrdersGroups},
	    {EdiSyntax::Edifact, "DESADV", DesadvGroups}, {EdiSyntax::X12, "810", X12InvoiceGroups},
	    {EdiSyntax::X12, "856", X12ShipNoticeGroups}, {EdiSyntax::X12, "850", X12PurchaseOrderGroups},
	    {EdiSyntax::X12, "855", X12OrderAckGroups},   {EdiSyntax::X12, "830", X12ScheduleGroups},
	};
	for (auto &t : tables) {
		if (t.syntax == syntax && type == t.type) {
			return &t.spec();
		}
	}
	return nullptr;
}

} // namespace edi
