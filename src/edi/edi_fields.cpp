// Field descriptors (ADR 0008, decision 3): the generic walkers and the tables of the despatch advice and of the
// types it shares with the invoice. FieldsToJson is in edi_model_json.cpp, next to the invoice's JSON.
#include "edi_fields.hpp"
#include "edi_model_classes.hpp"

namespace edi {

std::string FieldSqlType(const Field &f) {
	switch (f.type) {
	case FieldType::Struct:
		return f.table ? SqlType(*f.table) : std::string();
	case FieldType::StructList:
		return f.table ? SqlType(*f.table) + "[]" : std::string();
	default:
		return f.sql;
	}
}

std::string SqlType(const FieldTable &table) {
	std::string out = "STRUCT(";
	for (size_t i = 0; i < table.fields.size(); i++) {
		out += (i ? ", " : "") + table.fields[i].name + " " + FieldSqlType(table.fields[i]);
	}
	return out + ")";
}

namespace {

void Rows(const FieldTable &table, const std::string &prefix, std::vector<FieldRow> &out) {
	for (auto &f : table.fields) {
		bool struct_list = f.type == FieldType::StructList;
		auto path = prefix + f.name + (struct_list ? "[]" : "");
		auto cardinality = !f.cardinality.empty() ? f.cardinality : f.IsList() ? "0..n" : "0..1";
		out.push_back({path, cardinality, f.description});
		if (f.table) {
			Rows(*f.table, path + ".", out);
		}
	}
}

} // namespace

std::vector<FieldRow> FieldRows(const FieldTable &table) {
	std::vector<FieldRow> out;
	Rows(table, "", out);
	return out;
}

// ---- shared types: the invoice's SQL type, field for field (decision 5) -------------------------------------------

const FieldTable &SchemeIdFields() {
	static const FieldTable t = FieldsOf<SchemeId>()
	                                .Str("scheme", &SchemeId::scheme, "Kind of identifier, e.g. ISO/IEC 6523 0088 for a GLN or 0160 for a GTIN, or the qualifier as written")
	                                .Str("id", &SchemeId::id, "The identifier")
	                                .Build();
	return t;
}

namespace {

const FieldTable &AddressFields() {
	static const FieldTable t = FieldsOf<Address>()
	                                .Strs("lines", &Address::lines, "Street, house number, post box and additions, in the order given")
	                                .Str("city", &Address::city, "City")
	                                .Str("postcode", &Address::postcode, "Postcode")
	                                .Str("subdivision", &Address::subdivision, "Region, state or province")
	                                .Str("country", &Address::country, "Country, ISO 3166-1 alpha-2")
	                                .Build();
	return t;
}

const FieldTable &ContactFields() {
	static const FieldTable t = FieldsOf<Contact>()
	                                .Str("name", &Contact::name, "Person or department")
	                                .Str("phone", &Contact::phone, "Telephone number")
	                                .Str("email", &Contact::email, "E-mail address")
	                                .Build();
	return t;
}

const FieldTable &ClassificationFields() {
	static const FieldTable t = FieldsOf<Classification>()
	                                .Str("scheme", &Classification::scheme, "UNTDID 7143 code of the classification, e.g. HS or STI")
	                                .Str("version", &Classification::version, "Version of the classification")
	                                .Str("id", &Classification::id, "Class of the item")
	                                .Build();
	return t;
}

const FieldTable &ItemAttributeFields() {
	static const FieldTable t = FieldsOf<ItemAttribute>()
	                                .Str("name", &ItemAttribute::name, "Name of the property, e.g. colour")
	                                .Str("value", &ItemAttribute::value, "Value of the property")
	                                .Build();
	return t;
}

const FieldTable &ReferenceFields() {
	static const FieldTable t = FieldsOf<Reference>()
	                                .Str("type_code", &Reference::type_code, "Kind of document referred to, as written: an EDIFACT RFF or X12 REF qualifier, or the UBL element name")
	                                .Str("id", &Reference::id, "Number of the document referred to")
	                                .Date("date", &Reference::date, "Date of the document referred to")
	                                .Build();
	return t;
}

const FieldTable &PeriodFields() {
	static const FieldTable t = FieldsOf<Period>()
	                                .Date("start_date", &Period::start_date, "First day")
	                                .Date("end_date", &Period::end_date, "Last day; equal to start_date for one day")
	                                .Build();
	return t;
}

const FieldTable &ItemInstanceFields() {
	static const FieldTable t = FieldsOf<ItemInstance>()
	                                .Str("lot", &ItemInstance::lot, "Lot or batch number")
	                                .Str("serial", &ItemInstance::serial, "Serial number")
	                                .Date("expiry_date", &ItemInstance::expiry_date, "Expiry date")
	                                .Date("best_before_date", &ItemInstance::best_before_date, "Best-before date")
	                                .Build();
	return t;
}

//! The fields every class begins with (decision 4), without the envelope, which every class has last (as
//! read_invoice): HeaderEnvelopeFields.
const FieldTable &HeaderFields() {
	static const FieldTable t =
	    FieldsOf<Header>()
	        .Str("specification_id", &Header::specification_id, "Rules the document says it follows, e.g. the Peppol customization id")
	        .Str("business_process", &Header::business_process, "Business process the document belongs to, e.g. the Peppol profile")
	        .Str("type_code", &Header::type_code, "Document type or purpose as written: UBL type code, EDIFACT BGM 1001, X12 purpose code")
	        .Str("number", &Header::number, "Document number given by the sender", "1..1")
	        .Date("issue_date", &Header::issue_date, "Date of the document")
	        .Str("issue_time", &Header::issue_time, "Time of the document as HH:MM or HH:MM:SS, as written")
	        .Str("currency", &Header::currency, "Currency of the amounts, ISO 4217")
	        .List("notes", &Header::notes, NoteFields(), "Free text of the document")
	        .List("document_references", &Header::document_references, ReferenceFields(), "Other documents the document refers to")
	        .List("other_parties", &Header::other_parties, OtherPartyFields(), "Parties in a role the class has no column for")
	        .Build();
	return t;
}

const FieldTable &HeaderEnvelopeFields() {
	static const FieldTable t =
	    FieldsOf<Header>()
	        .Obj("envelope", &Header::envelope, EnvelopeFields(), "Sender and receiver of the transmission (EDIFACT UNB, X12 ISA). NULL for XML documents, which have no envelope")
	        .Build();
	return t;
}

const FieldTable &ShipmentFields() {
	static const FieldTable t =
	    FieldsOf<Shipment>()
	        .Str("id", &Shipment::id, "Shipment identifier")
	        .Str("carrier_name", &Shipment::carrier_name, "Name of the carrier")
	        .Str("carrier_id", &Shipment::carrier_id, "Identifier of the carrier, e.g. the X12 SCAC")
	        .Str("transport_mode", &Shipment::transport_mode, "Mode of transport as written: UN/ECE Rec 19 (3 road) or X12 TD5 code (M motor)")
	        .Str("transport_id", &Shipment::transport_id, "Identifier of the means of transport, e.g. a trailer number")
	        .Str("tracking_id", &Shipment::tracking_id, "Tracking number of the shipment")
	        .Str("bill_of_lading", &Shipment::bill_of_lading, "Bill of lading number")
	        .Date("despatch_date", &Shipment::despatch_date, "Date the goods were despatched")
	        .Int("handling_unit_count", &Shipment::handling_unit_count, "Number of handling units (pallets, cartons) in the shipment, as stated")
	        .Dec("gross_weight", &Shipment::gross_weight, "DECIMAL(19,6)", "Gross weight of the shipment")
	        .Str("gross_weight_unit", &Shipment::gross_weight_unit, "Unit of gross_weight, as written, e.g. KGM")
	        .Obj("estimated_delivery", &Shipment::estimated_delivery, PeriodFields(), "When the goods are expected to arrive")
	        .Build();
	return t;
}

const FieldTable &PackageFields() {
	static const FieldTable t =
	    FieldsOf<Package>()
	        .Str("id", &Package::id, "Identifier of the package within the document: EDIFACT CPS number, X12 HL number, UBL THU id or THU<n>", "1..1")
	        .Str("parent_id", &Package::parent_id, "id of the package this one is in; NULL for an outermost package")
	        .Int("depth", &Package::depth, "Position from the outside: 1 is outermost, 2 is inside a depth-1 package, and so on")
	        .Str("level", &Package::level, "The package's position in the tree, not its type: outer (no package above), inner (no package below) or intermediate (both). A package alone is outer, so outer does not mean pallet; see type_code")
	        .Str("level_code", &Package::level_code, "Level as written: EDIFACT CPS 7075, X12 HL03 (T, P), or UBL THU / Package")
	        .Str("type_code", &Package::type_code, "Kind of package as written: EDIFACT PAC 7065, X12 PO4/TD1 packaging code, UBL TransportHandlingUnitTypeCode or PackagingTypeCode")
	        .Int("count", &Package::count, "Number of packages of this kind as written (EDIFACT PAC 7224); lines[].quantity is not multiplied by it")
	        .Strs("ssccs", &Package::ssccs, "SSCCs (18 digits) of the package; a 20-digit value with the GS1 application identifier 00 loses the 00")
	        .List("other_marks", &Package::other_marks, SchemeIdFields(), "Other marks of the package that are not SSCCs, with their qualifier as scheme")
	        .Dec("gross_weight", &Package::gross_weight, "DECIMAL(19,6)", "Gross weight of the package")
	        .Str("gross_weight_unit", &Package::gross_weight_unit, "Unit of gross_weight, as written, e.g. KGM")
	        .Build();
	return t;
}

const FieldTable &DespatchLineFields() {
	static const FieldTable t =
	    FieldsOf<DespatchLine>()
	        .Str("id", &DespatchLine::id, "Line number", "1..1")
	        .Str("package_id", &DespatchLine::package_id, "The innermost package that holds the line; NULL when there is none, or when the line's quantity is spread over several packages in an unknown split (see package_ids)")
	        .Strs("package_path", &DespatchLine::package_path, "ids of the packages that hold the line, from the innermost to the outermost")
	        .Strs("ssccs", &DespatchLine::ssccs, "SSCCs of the nearest package on package_path that has any, so a carton without an SSCC shows its pallet's. Do not sum quantities after unnest(ssccs)")
	        .Strs("package_ids", &DespatchLine::package_ids, "The candidate packages when the split of the quantity over them is unknown; package_id is then NULL and a map.value warning names them")
	        .Str("order_reference", &DespatchLine::order_reference, "Number of the purchase order the line delivers")
	        .Str("order_line_id", &DespatchLine::order_line_id, "Line of the purchase order")
	        .Dec("quantity", &DespatchLine::quantity, "DECIMAL(19,6)", "Quantity despatched, as written for the line in its packaging group; not multiplied by packages[].count", "1..1")
	        .Str("unit", &DespatchLine::unit, "Unit of quantity, UN/ECE Rec 20. X12 units are mapped (EA to C62, PC to H87, CA to XCS); other codes are kept as written with a map.value warning")
	        .Str("unit_source", &DespatchLine::unit_source, "The unit as written in the file")
	        .Dec("ordered_quantity", &DespatchLine::ordered_quantity, "DECIMAL(19,6)", "Quantity ordered, if stated")
	        .Dec("outstanding_quantity", &DespatchLine::outstanding_quantity, "DECIMAL(19,6)", "Quantity still to be delivered, if stated")
	        .Str("outstanding_reason", &DespatchLine::outstanding_reason, "Why a quantity is outstanding")
	        .Obj("item", &DespatchLine::item, ItemFields(), "What was despatched")
	        .List("instances", &DespatchLine::instances, ItemInstanceFields(), "Lots, serial numbers and dates of the despatched goods")
	        .List("notes", &DespatchLine::notes, NoteFields(), "Free text of the line")
	        .Build();
	return t;
}


const FieldTable &LocationFields() {
	static const FieldTable t = FieldsOf<Location>()
	                                .Obj("id", &Location::id, SchemeIdFields(), "Identifier of the location, e.g. a GLN, with its scheme or qualifier")
	                                .Str("name", &Location::name, "Name of the location")
	                                .Obj("address", &Location::address, AddressFields(), "Postal address of the location")
	                                .Build();
	return t;
}

// The shared types of the invoice (decision 5): the same SQL type as in read_invoice (edi_types.cpp).
const FieldTable &PriceFields() {
	static const FieldTable t =
	    FieldsOf<Price>()
	        .Dec("net", &Price::net, "DECIMAL(28,10)", "Net price per base_quantity")
	        .Dec("gross", &Price::gross, "DECIMAL(28,10)", "Gross price before the discount")
	        .Dec("discount", &Price::discount, "DECIMAL(28,10)", "Price discount: gross minus net")
	        .Dec("base_quantity", &Price::base_quantity, "DECIMAL(19,6)", "Quantity the price is for")
	        .Str("base_unit", &Price::base_unit, "Unit of base_quantity")
	        .Build();
	return t;
}

const FieldTable &AllowanceChargeFields() {
	static const FieldTable t =
	    FieldsOf<AllowanceCharge>()
	        .Bool("is_charge", [](const AllowanceCharge &a) { return std::string(a.is_charge_unknown ? "" : a.is_charge ? "true" : "false"); }, "true for a charge, false for an allowance")
	        .Dec("amount", &AllowanceCharge::amount, "DECIMAL(19,4)", "Amount")
	        .Dec("base_amount", &AllowanceCharge::base_amount, "DECIMAL(19,4)", "Amount the percent applies to")
	        .Dec("percent", &AllowanceCharge::percent, "DECIMAL(18,6)", "Percent of base_amount")
	        .Str("reason", &AllowanceCharge::reason, "Reason as text")
	        .Str("reason_code", &AllowanceCharge::reason_code, "Reason code: UNTDID 5189 (allowance) or 7161 (charge)")
	        .Str("vat_category", &AllowanceCharge::vat_category, "VAT category code, UNTDID 5305")
	        .Dec("vat_rate", &AllowanceCharge::vat_rate, "DECIMAL(7,4)", "VAT rate in percent")
	        .Build();
	return t;
}

const FieldTable &TotalsFields() {
	static const FieldTable t =
	    FieldsOf<Totals>()
	        .Dec("line_net", &Totals::line_net, "DECIMAL(19,4)", "Sum of the line net amounts")
	        .Dec("allowances", &Totals::allowances, "DECIMAL(19,4)", "Sum of the document allowances")
	        .Dec("charges", &Totals::charges, "DECIMAL(19,4)", "Sum of the document charges")
	        .Dec("tax_exclusive", &Totals::tax_exclusive, "DECIMAL(19,4)", "Total without tax")
	        .Dec("tax", &Totals::tax, "DECIMAL(19,4)", "Total tax")
	        .Dec("tax_in_tax_currency", &Totals::tax_in_tax_currency, "DECIMAL(19,4)", "Total tax in the tax currency")
	        .Dec("tax_inclusive", &Totals::tax_inclusive, "DECIMAL(19,4)", "Total with tax")
	        .Dec("prepaid", &Totals::prepaid, "DECIMAL(19,4)", "Amount paid in advance")
	        .Dec("rounding", &Totals::rounding, "DECIMAL(19,4)", "Rounding amount")
	        .Dec("payable", &Totals::payable, "DECIMAL(19,4)", "Amount the order is for as stated: UBL PayableAmount, X12 AMT TT")
	        .Build();
	return t;
}

// ---- order and order change -----------------------------------------------------------------------------------------

FieldTable MakeOrderLineFields(bool change) {
	FieldsOf<OrderLine> b;
	b.Str("id", &OrderLine::id, "Line number", "1..1");
	if (change) {
		b.Str("status_code", &OrderLine::status_code, "What the change does to the line, UNCL1229 as written: 1 added, 2 deleted, 3 changed, 4 unchanged", "1..1");
		b.Str("line_status", &OrderLine::line_status, "The word for status_code: added, deleted, changed, unchanged");
	}
	b.Dec("quantity", &OrderLine::quantity, "DECIMAL(19,6)", "Quantity ordered", "1..1")
	    .Str("unit", &OrderLine::unit, "Unit of quantity, UN/ECE Rec 20. X12 units are mapped (EA to C62, PC to H87, CA to XCS); other codes are kept as written with a map.value warning")
	    .Str("unit_source", &OrderLine::unit_source, "The unit as written in the file")
	    .Dec("net_amount", &OrderLine::net_amount, "DECIMAL(19,4)", "Net amount of the line")
	    .Str("accounting_reference", &OrderLine::accounting_reference, "Buyer's accounting reference for the line")
	    .Bool("partial_delivery", [](const OrderLine &l) { return l.partial_delivery; }, "Whether the line may be delivered in parts")
	    .Obj("price", &OrderLine::price, PriceFields(), "Price of the item")
	    .Obj("item", &OrderLine::item, ItemFields(), "What is ordered")
	    .List("instances", &OrderLine::instances, ItemInstanceFields(), "Lots or serial numbers asked for")
	    .Obj("requested_delivery", &OrderLine::requested_delivery, PeriodFields(), "When the line should be delivered")
	    .Obj("delivery_location", &OrderLine::delivery_location, LocationFields(), "Where the line should be delivered")
	    .List("allowances_charges", &OrderLine::allowances_charges, AllowanceChargeFields(), "Allowances and charges of the line")
	    .List("notes", &OrderLine::notes, NoteFields(), "Free text of the line");
	return b.Build();
}

FieldTable MakeOrderFields(bool change) {
	static const FieldTable order_lines = MakeOrderLineFields(false);
	static const FieldTable change_lines = MakeOrderLineFields(true);
	FieldsOf<Order> b;
	b.Base<Header>(HeaderFields());
	if (change) {
		b.Str("sequence_number", &Order::sequence_number, "Number of the change within the order: 1 for the first change", "1..1");
		b.Str("order_reference", &Order::order_reference, "Number of the order the change is for");
	}
	b.Str("buyer_reference", &Order::buyer_reference, "Reference of the buyer, e.g. a cost centre")
	    .Str("sales_order_reference", &Order::sales_order_reference, "Seller's order number")
	    .Str("contract_reference", &Order::contract_reference, "Number of the contract the order is under")
	    .Obj("buyer", &Order::buyer, PartyFields(), "Who orders: UBL BuyerCustomerParty, EDIFACT NAD BY, X12 N1 BY")
	    .Obj("seller", &Order::seller, PartyFields(), "Who sells: UBL SellerSupplierParty, EDIFACT NAD SU (else SE), X12 N1 SU (else SE or VN)")
	    .Obj("invoicee", &Order::invoicee, PartyFields(), "Who is invoiced: UBL AccountingCustomerParty, EDIFACT NAD IV, X12 N1 BT")
	    .Obj("delivery_party", &Order::delivery_party, PartyFields(), "Who receives the goods: UBL Delivery/DeliveryParty, EDIFACT NAD DP or ST, X12 N1 ST")
	    .Obj("delivery_location", &Order::delivery_location, LocationFields(), "Where the goods should be delivered")
	    .Obj("requested_delivery", &Order::requested_delivery, PeriodFields(), "When the goods should be delivered")
	    .Str("delivery_terms", &Order::delivery_terms, "Delivery terms as written, e.g. an Incoterm or the X12 FOB code")
	    .List("allowances_charges", &Order::allowances_charges, AllowanceChargeFields(), "Allowances and charges of the document")
	    .Obj("totals", &Order::totals, TotalsFields(), "Totals as stated; not checked")
	    .List("lines", &Order::lines, change ? change_lines : order_lines, change ? "Changed order lines, each with its status" : "Ordered articles", "1..n")
	    .Base<Header>(HeaderEnvelopeFields());
	return b.Build();
}

// ---- order response ---------------------------------------------------------------------------------------------------

const FieldTable &ResponseLineFields() {
	static const FieldTable t =
	    FieldsOf<ResponseLine>()
	        .Str("id", &ResponseLine::id, "Line number of the response")
	        .Str("order_line_id", &ResponseLine::order_line_id, "Line of the order the response line answers")
	        .Str("status_code", &ResponseLine::status_code, "UNCL1229 as written (UBL) or reduced from the X12 ACK01 codes: 2 deleted, 3 changed, 5 accepted, 7 rejected. NULL when the line has no status (silence is not acceptance) or an unknown ACK01 (map.value)")
	        .Str("line_status", &ResponseLine::line_status, "The word for status_code: added, deleted, changed, unchanged, accepted, rejected")
	        .Strs("status_detail", &ResponseLine::status_detail, "Every X12 ACK01 code of the line as written, e.g. [IP, DR, IQ, IS]")
	        .Dec("quantity", &ResponseLine::quantity, "DECIMAL(19,6)", "Quantity confirmed: UBL Quantity, the first X12 ACK with a quantity")
	        .Str("unit", &ResponseLine::unit, "Unit of quantity, UN/ECE Rec 20. X12 units are mapped (EA to C62, PC to H87, CA to XCS); other codes are kept as written with a map.value warning")
	        .Str("unit_source", &ResponseLine::unit_source, "The unit as written in the file")
	        .Dec("backorder_quantity", &ResponseLine::backorder_quantity, "DECIMAL(19,6)", "Quantity to be delivered later")
	        .Obj("price", &ResponseLine::price, PriceFields(), "Price confirmed")
	        .Obj("item", &ResponseLine::item, ItemFields(), "The item ordered")
	        .Obj("substituted_item", &ResponseLine::substituted_item, ItemFields(), "The item the seller offers instead: UBL SellerSubstitutedLineItem, X12 ACK IS")
	        .Obj("promised_delivery", &ResponseLine::promised_delivery, PeriodFields(), "When the seller promises to deliver the line")
	        .List("notes", &ResponseLine::notes, NoteFields(), "Free text of the line")
	        .Build();
	return t;
}

// ---- delivery schedule ------------------------------------------------------------------------------------------------

const FieldTable &ScheduleLineFields() {
	static const FieldTable t =
	    FieldsOf<ScheduleLine>()
	        .Str("source", &ScheduleLine::source, "fst: the line is an FST quantity; sdq: one SDQ location of an FST, which then gives no fst line. The sum of quantity is the demand", "1..1")
	        .Dec("period_total", &ScheduleLine::period_total, "DECIMAL(19,6)", "For sdq lines: FST01, the stated total of the period, on every line of it; map.totals when the SDQ quantities do not add up to it. Do not sum it")
	        .Str("commitment", &ScheduleLine::commitment, "firm, planning, immediate or other, from FST02 C, D, A, Z")
	        .Str("commitment_code", &ScheduleLine::commitment_code, "FST02 as written")
	        .Dec("quantity", &ScheduleLine::quantity, "DECIMAL(19,6)", "Quantity as written: FST01, or the SDQ quantity of the location. Never spread over weeks or differenced", "1..1")
	        .Str("unit", &ScheduleLine::unit, "Unit of quantity, UN/ECE Rec 20, from SDQ01, else UIT or PO4. X12 units are mapped (EA to C62, PC to H87, CA to XCS); other codes are kept as written with a map.value warning")
	        .Str("unit_source", &ScheduleLine::unit_source, "The unit as written in the file")
	        .Str("quantity_basis", &ScheduleLine::quantity_basis, "discrete or cumulative, from BFR05 A or C")
	        .Str("date_kind", &ScheduleLine::date_kind, "delivery or ship, from BFR04 DL or SH; other for the other X12 codes (BB, KB, PD); NULL with map.value for a code that is not X12")
	        .Str("date_kind_code", &ScheduleLine::date_kind_code, "BFR04 as written")
	        .Str("period_type", &ScheduleLine::period_type, "day, week, month, flexible or other, from FST03; an unknown FST03 gives other, which period_type = 'week' would miss")
	        .Str("period_code", &ScheduleLine::period_code, "FST03 as written")
	        .Obj("period", &ScheduleLine::period, PeriodFields(), "The period: FST04 to FST05; equal dates for one day")
	        .Obj("location", &ScheduleLine::location, LocationFields(), "For sdq lines: the location of the quantity, SDQ02 qualifier as scheme")
	        .Build();
	return t;
}

const FieldTable &ReceiptFields() {
	static const FieldTable t = FieldsOf<Receipt>()
	                                .Dec("quantity", &Receipt::quantity, "DECIMAL(19,6)", "Quantity received")
	                                .Str("unit", &Receipt::unit, "Unit of quantity")
	                                .Str("unit_source", &Receipt::unit_source, "The unit as written in the file")
	                                .Date("date", &Receipt::date, "Date of the receipt")
	                                .Str("reference", &Receipt::reference, "Reference of the receipt, e.g. a shipment id")
	                                .Build();
	return t;
}

const FieldTable &ScheduleItemFields() {
	static const FieldTable t =
	    FieldsOf<ScheduleItem>()
	        .Str("id", &ScheduleItem::id, "Line number of the item (LIN01), if given")
	        .Obj("item", &ScheduleItem::item, ItemFields(), "The article the schedule is for", "1..1")
	        .Str("unit", &ScheduleItem::unit, "Unit of the item (UIT or PO4), UN/ECE Rec 20 as mapped")
	        .Str("order_reference", &ScheduleItem::order_reference, "Purchase order the schedule calls off")
	        .Obj("ship_to", &ScheduleItem::ship_to, PartyFields(), "Who receives the goods of this item: X12 N1 ST in the LIN loop")
	        .Obj("ship_from", &ScheduleItem::ship_from, PartyFields(), "Where the goods of this item are shipped from: X12 N1 SF in the LIN loop")
	        .Dec("cumulative_quantity", &ScheduleItem::cumulative_quantity, "DECIMAL(19,6)", "Cumulative quantity as stated (SHP); never differenced")
	        .Date("cumulative_since", &ScheduleItem::cumulative_since, "Date of the cumulative quantity")
	        .List("last_receipts", &ScheduleItem::last_receipts, ReceiptFields(), "Last receipts the buyer reports")
	        .List("schedule", &ScheduleItem::schedule, ScheduleLineFields(), "The schedule lines: one per FST, or one per SDQ location of an FST")
	        .Build();
	return t;
}

} // namespace

const FieldTable &PartyFields() {
	static const FieldTable t =
	    FieldsOf<Party>()
	        .Str("name", &Party::name, "Name")
	        .Str("trading_name", &Party::trading_name, "Name the party is known by, if different")
	        .List("ids", &Party::ids, SchemeIdFields(), "Identifiers of the party, e.g. a GLN or a supplier number")
	        .Obj("legal_id", &Party::legal_id, SchemeIdFields(), "Company registration")
	        .Str("vat_id", &Party::vat_id, "VAT number as written, with country prefix")
	        .Str("tax_number", &Party::tax_number, "Local tax number")
	        .Str("legal_info", &Party::legal_info, "Further legal information")
	        .Obj("electronic_address", &Party::electronic_address, SchemeIdFields(), "Address for electronic documents, e.g. the Peppol participant")
	        .Obj("address", &Party::address, AddressFields(), "Postal address")
	        .Obj("contact", &Party::contact, ContactFields(), "Contact person or department")
	        .Build();
	return t;
}

const FieldTable &NoteFields() {
	static const FieldTable t = FieldsOf<Note>()
	                                .Str("subject_code", &Note::subject_code, "UNTDID 4451 code for the subject of the note")
	                                .Str("text", &Note::text, "Text of the note")
	                                .Build();
	return t;
}

const FieldTable &OtherPartyFields() {
	static const FieldTable t = FieldsOf<OtherParty>()
	                                .Str("role", &OtherParty::role, "Role as written: an EDIFACT NAD or X12 N1 qualifier, or the UBL element name")
	                                .Obj("party", &OtherParty::party, PartyFields(), "The party")
	                                .Build();
	return t;
}

const FieldTable &ItemFields() {
	static const FieldTable t =
	    FieldsOf<Item>()
	        .Str("name", &Item::name, "Name of the item")
	        .Str("description", &Item::description, "Description of the item")
	        .Str("seller_item_id", &Item::seller_item_id, "Article number of the seller or supplier")
	        .Str("buyer_item_id", &Item::buyer_item_id, "Article number of the buyer")
	        .Obj("standard_id", &Item::standard_id, SchemeIdFields(), "Standard article number, e.g. a GTIN (scheme 0160)")
	        .Str("origin_country", &Item::origin_country, "Country of origin, ISO 3166-1 alpha-2")
	        .List("classifications", &Item::classifications, ClassificationFields(), "Classifications, e.g. a customs tariff number")
	        .List("attributes", &Item::attributes, ItemAttributeFields(), "Properties of the item")
	        .Build();
	return t;
}

const FieldTable &EnvelopeFields() {
	static const FieldTable t =
	    FieldsOf<Envelope>()
	        .Obj("sender", &Envelope::sender, SchemeIdFields(), "Who sent the transmission")
	        .Obj("receiver", &Envelope::receiver, SchemeIdFields(), "Who the transmission is for")
	        .Str("control_reference", &Envelope::control_reference, "Number of the transmission")
	        .Timestamp("prepared_at", &Envelope::prepared_at, "When the transmission was prepared")
	        .Bool("test", [](const Envelope &e) { return std::string(e.test ? "true" : ""); }, "true for a test transmission")
	        .Build();
	return t;
}

// ---- the classes ----------------------------------------------------------------------------------------------------

const FieldTable &DespatchAdviceFields() {
	static const FieldTable t =
	    FieldsOf<DespatchAdvice>()
	        .Base<Header>(HeaderFields())
	        .Str("order_reference", &DespatchAdvice::order_reference, "Number of the purchase order the whole despatch advice delivers; lines[].order_reference per line")
	        .Obj("supplier", &DespatchAdvice::supplier, PartyFields(), "Who despatches the goods: UBL DespatchSupplierParty, EDIFACT NAD SU, X12 N1 SU (else the ship-from party)")
	        .Obj("customer", &DespatchAdvice::customer, PartyFields(), "Who receives the goods: UBL DeliveryCustomerParty, EDIFACT NAD DP or ST, X12 N1 ST")
	        .Obj("buyer", &DespatchAdvice::buyer, PartyFields(), "Who ordered the goods: UBL BuyerCustomerParty, EDIFACT NAD BY, X12 N1 BY")
	        .Obj("ship_from", &DespatchAdvice::ship_from, PartyFields(), "Where the goods are shipped from: EDIFACT NAD SF, X12 N1 SF")
	        .Obj("shipment", &DespatchAdvice::shipment, ShipmentFields(), "Carrier, transport and dates of the shipment")
	        .List("packages", &DespatchAdvice::packages, PackageFields(), "Packages (pallets, cartons) as a flat list; parent_id links them into a tree")
	        .List("lines", &DespatchAdvice::lines, DespatchLineFields(), "Despatched articles, one row per article and package where the split is known", "1..n")
	        .Base<Header>(HeaderEnvelopeFields())
	        .Build();
	return t;
}

const FieldTable &OrderFields() {
	static const FieldTable t = MakeOrderFields(false);
	return t;
}

const FieldTable &OrderChangeFields() {
	static const FieldTable t = MakeOrderFields(true);
	return t;
}

const FieldTable &OrderResponseFields() {
	static const FieldTable t =
	    FieldsOf<OrderResponse>()
	        .Base<Header>(HeaderFields())
	        .Str("response_code", &OrderResponse::response_code, "UNCL1225: AP accepted, RE rejected, CA conditionally_accepted, AB acknowledged. X12 BAK02 is normalised: AD, AK, AT to AP, AC to CA, RD, RJ to RE; another code gives NULL with map.value", "1..1")
	        .Str("response", &OrderResponse::response, "The word for response_code: accepted, rejected, conditionally_accepted, acknowledged")
	        .Str("response_code_source", &OrderResponse::response_code_source, "The response code as written: UBL OrderResponseCode, X12 BAK02")
	        .Str("order_reference", &OrderResponse::order_reference, "Number of the order the response answers", "1..1")
	        .Date("order_issue_date", &OrderResponse::order_issue_date, "Date of the order")
	        .Str("sales_order_reference", &OrderResponse::sales_order_reference, "Seller's order number")
	        .Obj("buyer", &OrderResponse::buyer, PartyFields(), "Who ordered: UBL BuyerCustomerParty, X12 N1 BY")
	        .Obj("seller", &OrderResponse::seller, PartyFields(), "Who answers: UBL SellerSupplierParty, X12 N1 SU")
	        .Obj("promised_delivery", &OrderResponse::promised_delivery, PeriodFields(), "When the seller promises to deliver")
	        .Obj("totals", &OrderResponse::totals, TotalsFields(), "Totals as stated; not checked")
	        .List("lines", &OrderResponse::lines, ResponseLineFields(), "Answered order lines; none when the whole order is accepted or rejected")
	        .Base<Header>(HeaderEnvelopeFields())
	        .Build();
	return t;
}

const FieldTable &DeliveryScheduleFields() {
	static const FieldTable t =
	    FieldsOf<DeliverySchedule>()
	        .Base<Header>(HeaderFields())
	        .Str("schedule_kind", &DeliverySchedule::schedule_kind, "forecast (X12 830, EDIFACT DELFOR) or jit (X12 862, EDIFACT DELJIT)", "1..1")
	        .Str("purpose_code", &DeliverySchedule::purpose_code, "Purpose as written, X12 BFR01: 00 original, 05 replace")
	        .Date("horizon_start", &DeliverySchedule::horizon_start, "First day the schedule covers")
	        .Date("horizon_end", &DeliverySchedule::horizon_end, "Last day the schedule covers")
	        .Obj("buyer", &DeliverySchedule::buyer, PartyFields(), "Who buys: X12 N1 BY (else BT)")
	        .Obj("supplier", &DeliverySchedule::supplier, PartyFields(), "Who supplies: X12 N1 SU (else SE)")
	        .List("items", &DeliverySchedule::items, ScheduleItemFields(), "One entry per article (X12 LIN loop) with its schedule", "1..n")
	        .Base<Header>(HeaderEnvelopeFields())
	        .Build();
	return t;
}

} // namespace edi
