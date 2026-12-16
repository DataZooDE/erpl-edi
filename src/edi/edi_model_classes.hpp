#pragma once

// The E2 class structures (ADR 0008, "Class structures"): order, order change, order response, despatch advice and
// delivery schedule. Like the invoice model, one C++ struct per SQL STRUCT; strings are exact decimal text and ISO
// dates, and an empty string is NULL. The helper types of the invoice model (Party, Address, Item, Price, Totals,
// Envelope, ...) are reused.

#include "edi_model.hpp"

#include <string>
#include <vector>

namespace edi {

struct Period {
	std::string start_date, end_date; // equal for one day
};

struct Location {
	SchemeId id;
	std::string name;
	Address address;
};

struct ItemInstance {
	std::string lot, serial, expiry_date, best_before_date;
};

struct Reference {
	std::string type_code, id, date;
};

//! The fields that are the same in every document (ADR 0008, decision 4).
struct Header {
	Envelope envelope;
	std::string specification_id, business_process, type_code, number, issue_date, issue_time, currency;
	std::vector<Note> notes;
	std::vector<Reference> document_references; // not "references": a reserved word in SQL
	std::vector<OtherParty> other_parties;
};

// ---- order and order change ---------------------------------------------------------------------------------------

struct OrderLine {
	std::string id, status_code, line_status /*change only*/, quantity, unit, unit_source, net_amount,
	    accounting_reference, partial_delivery /*"true"/"false"/"" -> BOOLEAN*/;
	Price price;
	Item item;
	std::vector<ItemInstance> instances;
	Period requested_delivery;
	Location delivery_location;
	std::vector<AllowanceCharge> allowances_charges;
	std::vector<Note> notes;
};

struct Order : Header { // read_order, read_order_change
	std::string sequence_number, order_reference; // OrderChange only
	std::string buyer_reference, sales_order_reference, contract_reference;
	Party buyer, seller, invoicee, delivery_party;
	Location delivery_location;
	Period requested_delivery;
	std::string delivery_terms;
	std::vector<AllowanceCharge> allowances_charges;
	Totals totals;
	std::vector<OrderLine> lines;
};

// ---- order response -----------------------------------------------------------------------------------------------

struct ResponseLine {
	std::string id, order_line_id, status_code, line_status;
	std::vector<std::string> status_detail;
	std::string quantity, unit, unit_source, backorder_quantity;
	Price price;
	Item item, substituted_item;
	Period promised_delivery;
	std::vector<Note> notes;
};

struct OrderResponse : Header {
	std::string response_code, response, response_code_source, order_reference, order_issue_date, sales_order_reference;
	Party buyer, seller;
	Period promised_delivery;
	Totals totals;
	std::vector<ResponseLine> lines;
};

// ---- despatch advice ----------------------------------------------------------------------------------------------

struct Package {
	std::string id, parent_id, depth, level, level_code, type_code, count;
	std::vector<std::string> ssccs;
	std::vector<SchemeId> other_marks;
	std::string gross_weight, gross_weight_unit;
};

struct DespatchLine {
	std::string id, package_id;
	std::vector<std::string> package_path, ssccs, package_ids;
	std::string order_reference, order_line_id, quantity, unit, unit_source, ordered_quantity, outstanding_quantity,
	    outstanding_reason;
	Item item;
	std::vector<ItemInstance> instances;
	std::vector<Note> notes;
};

struct Shipment {
	std::string id, carrier_name, carrier_id, transport_mode, transport_id, tracking_id, bill_of_lading, despatch_date,
	    handling_unit_count, gross_weight, gross_weight_unit;
	Period estimated_delivery;
};

struct DespatchAdvice : Header {
	std::string order_reference;
	Party supplier, customer, buyer, ship_from; // DespatchSupplierParty, DeliveryCustomerParty
	Shipment shipment;
	std::vector<Package> packages;
	std::vector<DespatchLine> lines;
};

// ---- delivery schedule --------------------------------------------------------------------------------------------

struct ScheduleLine {
	std::string source /*fst|sdq*/, period_total, commitment, commitment_code, quantity, unit, unit_source,
	    quantity_basis, date_kind, date_kind_code, period_type, period_code;
	Period period;
	Location location;
};

struct Receipt {
	std::string quantity, unit, unit_source, date, reference;
};

struct ScheduleItem {
	std::string id;
	Item item;
	std::string unit, order_reference;
	Party ship_to, ship_from;
	std::string cumulative_quantity, cumulative_since;
	std::vector<Receipt> last_receipts;
	std::vector<ScheduleLine> schedule;
};

struct DeliverySchedule : Header {
	std::string schedule_kind /*forecast|jit*/, purpose_code, horizon_start, horizon_end;
	Party buyer, supplier;
	std::vector<ScheduleItem> items;
};

} // namespace edi
