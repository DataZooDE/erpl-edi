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

} // namespace edi
