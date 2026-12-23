// ADR 0011 (I1): INVOIC02 IDocs back into the invoice model, as SQL macros over erpl_idoc.
//
// - invoic02_to_invoice(idocs, dict, ...) gives read_invoice's shape, so check_invoice, the writers and stored
//   tables work unchanged. invoic02_to_invoice_fields(...) is the seam under it: one row per non-blank field of
//   every record, with the model path it fills (target) or why it does not (code, severity, message).
// - invoic02_field_contract() is the field contract of both directions (decision 4). At run time it only fills
//   target; the precedence chains below are hand-written SQL, as the forward is.
// - Qualifiers come from the reverse side of the mapping (__erpl_edi_invoic02_reverse_mapping): the bodies name
//   concepts (buyer, buyer_alt, due_date), never codes. E1EDK18 is the exception: it is read by PRZNT (decision 6).
// - The records are decoded with erpl_idoc's public sap_idoc_decode_fields over a query of the read records. The
//   guard asks for the erpl_idoc release with R1 (other columns kept, so two files do not mix), R2 and the fix that
//   reads a '(query)' argument as a query even with a '/' in it.

#include "erpl_edi_functions.hpp"
#include "edi_idoc_macros.hpp"

#include "duckdb/catalog/default/default_functions.hpp"

namespace duckdb {

namespace {

const DefaultMacro REVERSE_HELPER_MACROS[] = {
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_qfield",
     "(seg) AS CASE "
     "  WHEN seg IN ('E1EDKA1', 'E1EDPA1') THEN 'PARVW' "
     "  WHEN seg IN ('E1EDK03', 'E1EDP03') THEN 'IDDAT' "
     "  WHEN seg = 'E1EDS01' THEN 'SUMID' "
     "  WHEN seg IN ('E1EDKT1', 'E1EDPT1') THEN 'TDID' "
     "  WHEN seg IN ('E1EDK05', 'E1EDP05') THEN 'KSCHL' "
     "  WHEN seg IN ('E1EDK02', 'E1EDK14', 'E1EDK17', 'E1EDK18', 'E1EDK23', 'E1EDP02', 'E1EDP19', 'E1EDP26') THEN 'QUALF' END "},
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_qkind",
     "(seg) AS CASE seg "
     "  WHEN 'E1EDKA1' THEN 'partner_role' WHEN 'E1EDK02' THEN 'reference_qualifier' WHEN 'E1EDK03' THEN 'date_qualifier' "
     "  WHEN 'E1EDK18' THEN 'payment_term_qualifier' WHEN 'E1EDP02' THEN 'item_reference_qualifier' "
     "  WHEN 'E1EDP19' THEN 'item_id_qualifier' WHEN 'E1EDP26' THEN 'line_amount_qualifier' WHEN 'E1EDS01' THEN 'summary_qualifier' "
     "  WHEN 'E1EDK05' THEN 'condition' WHEN 'E1EDKT1' THEN 'text_id' WHEN 'E1EDKT2' THEN 'text_id' END "},
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_dec",
     "(v) AS CASE "
     "  WHEN regexp_full_match(trim(v), '-?([0-9]+\\.?[0-9]*|\\.[0-9]+)') THEN TRY_CAST(trim(v) AS DECIMAL(38, 10)) "
     "  WHEN regexp_full_match(trim(v), '([0-9]+\\.?[0-9]*|\\.[0-9]+)-') THEN -TRY_CAST(rtrim(trim(v), '-') AS DECIMAL(38, 10)) END "},
    // the invoice column type of a decimal target (read_invoice's): a value that does not fit is map.value, not an
    // error that stops the batch
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_dtype",
     "(target) AS CASE WHEN target LIKE '%rate' THEN 'DECIMAL(7,4)' WHEN target LIKE '%quantity' THEN 'DECIMAL(19,6)' "
     "  WHEN target LIKE '%percent' THEN 'DECIMAL(18,6)' WHEN target = 'lines[].price.net' THEN 'DECIMAL(28,10)' "
     "  ELSE 'DECIMAL(19,4)' END "},
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_fits",
     "(n, target) AS CASE __erpl_edi_idoc_dtype(target) "
     "  WHEN 'DECIMAL(7,4)' THEN TRY_CAST(n AS DECIMAL(7, 4)) IS NOT NULL "
     "  WHEN 'DECIMAL(19,6)' THEN TRY_CAST(n AS DECIMAL(19, 6)) IS NOT NULL "
     "  WHEN 'DECIMAL(18,6)' THEN TRY_CAST(n AS DECIMAL(18, 6)) IS NOT NULL "
     "  WHEN 'DECIMAL(28,10)' THEN TRY_CAST(n AS DECIMAL(28, 10)) IS NOT NULL "
     "  ELSE TRY_CAST(n AS DECIMAL(19, 4)) IS NOT NULL END "},
    {DEFAULT_SCHEMA, "__erpl_edi_idoc_date",
     "(v) AS CASE WHEN v <> '00000000' THEN TRY_CAST(TRY_STRPTIME(v, '%Y%m%d') AS DATE) END "},

    {nullptr, nullptr, nullptr}};

// --- invoic02_field_contract() ---------------------------------------------------------------------------------
// One row per (segment, qualifier concept, field): the model path, the BT, the direction (both, out, in) and the
// value rule (text, decimal, date, code:<kind>, derived). The tables of ADR 0011 "INVOIC02 mapping" are its source.
const std::string &ContractSql() {
	static const std::string sql =
	    std::string(R"SQL(
WITH
__erpl_edi_pf(field_name, path, bt_s, bt_b, bt_d, written) AS (VALUES
  ('PARVW', 'derived:qualifier', NULL, NULL, NULL, true),
  ('PARTN', 'ids', 'BT-29', 'BT-46', 'BT-71', true),
  ('LIFNR', 'ids', 'BT-29', 'BT-46', 'BT-71', false),
  ('ILNNR', 'ids', 'BT-29', 'BT-46', 'BT-71', false),
  ('NAME1', 'name', 'BT-27', 'BT-44', 'BT-70', true),
  ('STRAS', 'address.lines[1]', 'BT-35', 'BT-50', 'BT-75', true),
  ('STRS2', 'address.lines[2]', 'BT-36', 'BT-51', 'BT-76', false),
  ('ORT01', 'address.city', 'BT-37', 'BT-52', 'BT-77', true),
  ('PSTLZ', 'address.postcode', 'BT-38', 'BT-53', 'BT-78', true),
  ('REGIO', 'address.subdivision', 'BT-39', 'BT-54', 'BT-79', false),
  ('LAND1', 'address.country', 'BT-40', 'BT-55', 'BT-80', true),
  ('TELF1', 'contact.phone', 'BT-42', 'BT-57', NULL, false)),
__erpl_edi_pr(concept, prefix, who, written) AS (VALUES
  ('seller', 'seller.', 's', true), ('seller_alt', 'seller.', 's', false), ('buyer', 'buyer.', 'b', true),
  ('buyer_alt', 'buyer.', 'b', false), ('delivery', 'delivery.party.', 'd', false)),
__erpl_edi_parties AS (
  SELECT 'E1EDKA1' AS segnam, 'partner_role' AS qualifier_kind, pr.concept AS qualifier_source, pf.field_name,
         CASE WHEN pf.path LIKE 'derived:%' THEN pf.path ELSE pr.prefix || pf.path END AS target,
         CASE pr.who WHEN 's' THEN pf.bt_s WHEN 'b' THEN pf.bt_b ELSE pf.bt_d END AS bt,
         CASE WHEN pr.written AND pf.written THEN 'both' ELSE 'in' END AS direction,
         CASE WHEN pf.field_name = 'PARVW' THEN 'code:partner_role' WHEN pf.field_name = 'LAND1' THEN 'code:country'
              WHEN pf.field_name = 'PARTN' AND pr.who = 's' THEN 'code:vendor'
              WHEN pf.field_name = 'PARTN' AND pr.who = 'b' THEN 'code:buyer_partner' ELSE 'text' END AS rule,
         CASE WHEN pf.field_name = 'PARTN' AND pr.who <> 'd'
              THEN 'the ' || CASE pr.who WHEN 's' THEN 'vendor' ELSE 'buyer_partner' END || ' rows of the PARTN give its '
                   || 'identifiers (VAT: vat_id, TAX: tax_number, LEGAL: legal_id, others ids); without one: ids, scheme NULL'
              WHEN pf.field_name = 'PARTN' THEN 'ids, scheme NULL, first'
              WHEN pf.field_name = 'LIFNR' THEN 'ids, scheme NULL, after the PARTN'
              WHEN pf.field_name = 'ILNNR' THEN 'ids, scheme 0088 (GLN), last'
              WHEN pr.concept LIKE '%_alt' THEN 'only when the document has no ' || replace(pr.concept, '_alt', '') || ' partner'
         END AS note
  FROM __erpl_edi_pr AS pr, __erpl_edi_pf AS pf
  WHERE NOT (pr.who = 'd' AND pf.field_name = 'TELF1')),
__erpl_edi_fixed(segnam, qualifier_kind, qualifier_source, field_name, target, bt, direction, rule, note) AS (VALUES
  ('EDI_DC40', NULL, NULL, 'MESTYP', 'derived:status', NULL, 'in', 'text', 'INVOIC, else status not_an_invoice'),
  ('EDI_DC40', NULL, NULL, 'IDOCTYP', 'syntax', NULL, 'in', 'text', 'INVOIC02, else status not_an_invoice'),
  ('EDI_DC40', NULL, NULL, 'DOCREL', 'version', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'CIMTYP', 'profile', NULL, 'in', 'text', 'the extension type; NULL when blank'),
  ('EDI_DC40', NULL, NULL, 'DOCNUM', 'envelope.control_reference', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'SNDPRT', 'envelope.sender.scheme', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'SNDPRN', 'envelope.sender.id', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'RCVPRT', 'envelope.receiver.scheme', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'RCVPRN', 'envelope.receiver.id', NULL, 'in', 'text', NULL),
  ('EDI_DC40', NULL, NULL, 'CREDAT', 'envelope.prepared_at', NULL, 'in', 'date', 'with CRETIM'),
  ('EDI_DC40', NULL, NULL, 'CRETIM', 'envelope.prepared_at', NULL, 'in', 'derived', 'HHMMSS, with CREDAT'),
  ('EDI_DC40', NULL, NULL, 'TEST', 'envelope.test', NULL, 'in', 'text', 'X = true'),
  ('E1EDK01', NULL, NULL, 'CURCY', 'currency', 'BT-5', 'both', 'code:currency', NULL),
  ('E1EDK01', NULL, NULL, 'BSART', 'type_code', 'BT-3', 'both', 'code:document_type', 'INVO 380, CRME 381; another code needs an in row'),
  ('E1EDK01', NULL, NULL, 'BELNR', 'number', 'BT-1', 'both', 'text', 'after E1EDK02 009 BELNR; both present and different: map.repeated'),
  ('E1EDK01', NULL, NULL, 'EIGENUINR', 'seller.vat_id', 'BT-31', 'in', 'text', 'SD billing output (Q14)'),
  ('E1EDK01', NULL, NULL, 'KUNDEUINR', 'buyer.vat_id', 'BT-48', 'in', 'text', 'SD billing output (Q14)'),
  ('E1EDK02', 'reference_qualifier', 'invoice_number', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:reference_qualifier', NULL),
  ('E1EDK02', 'reference_qualifier', 'invoice_number', 'BELNR', 'number', 'BT-1', 'both', 'text', 'first; E1EDK01 BELNR else'),
  ('E1EDK02', 'reference_qualifier', 'invoice_number', 'DATUM', 'issue_date', 'BT-2', 'both', 'date', 'after E1EDK03 012 and 026'),
  ('E1EDK02', 'reference_qualifier', 'purchase_order_reference', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:reference_qualifier', NULL),
  ('E1EDK02', 'reference_qualifier', 'purchase_order_reference', 'BELNR', 'purchase_order_reference', 'BT-13', 'both', 'code:po_number', 'the quoted reference of the po_number row with this target; else as written'),
  ('E1EDK02', 'reference_qualifier', 'sales_order_reference', 'QUALF', 'derived:qualifier', NULL, 'in', 'code:reference_qualifier', NULL),
  ('E1EDK02', 'reference_qualifier', 'sales_order_reference', 'BELNR', 'sales_order_reference', 'BT-14', 'in', 'text', NULL),
  ('E1EDK02', 'reference_qualifier', 'despatch_advice_reference', 'QUALF', 'derived:qualifier', NULL, 'in', 'code:reference_qualifier', NULL),
  ('E1EDK02', 'reference_qualifier', 'despatch_advice_reference', 'BELNR', 'despatch_advice_reference', 'BT-16', 'in', 'text', 'the forward writes it per line (E1EDP02 016)'),
  ('E1EDK03', 'date_qualifier', 'issue_date', 'IDDAT', 'derived:qualifier', NULL, 'both', 'code:date_qualifier', NULL),
  ('E1EDK03', 'date_qualifier', 'issue_date', 'DATUM', 'issue_date', 'BT-2', 'both', 'date', 'first'),
  ('E1EDK03', 'date_qualifier', 'billing_date', 'IDDAT', 'derived:qualifier', NULL, 'in', 'code:date_qualifier', NULL),
  ('E1EDK03', 'date_qualifier', 'billing_date', 'DATUM', 'issue_date', 'BT-2', 'in', 'date', 'when there is no 012'),
  ('E1EDK03', 'date_qualifier', 'baseline_date', 'IDDAT', 'derived:qualifier', NULL, 'both', 'code:date_qualifier', NULL),
  ('E1EDK03', 'date_qualifier', 'baseline_date', 'DATUM', 'derived:baseline_date', 'BT-9', 'both', 'date', 'the due date is the baseline date plus the net days, when there is no 028'),
  ('E1EDK03', 'date_qualifier', 'due_date', 'IDDAT', 'derived:qualifier', NULL, 'in', 'code:date_qualifier', NULL),
  ('E1EDK03', 'date_qualifier', 'due_date', 'DATUM', 'due_date', 'BT-9', 'in', 'date', 'first; another baseline plus net days: map.due_date'),
  ('E1EDK03', 'date_qualifier', 'delivery_date', 'IDDAT', 'derived:qualifier', NULL, 'in', 'code:date_qualifier', NULL),
  ('E1EDK03', 'date_qualifier', 'delivery_date', 'DATUM', 'delivery.date', 'BT-72', 'in', 'date', NULL),
  ('E1EDK18', 'payment_term_qualifier', 'discount_1', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:payment_term_qualifier', 'read by PRZNT, not by QUALF (decision 6)'),
  ('E1EDK18', 'payment_term_qualifier', 'discount_1', 'TAGE', 'payment.terms', 'BT-20', 'both', 'derived', '#SKONTO#TAGE=n#PROZENT=p.pp#, the first term with PRZNT above 0'),
  ('E1EDK18', 'payment_term_qualifier', 'discount_1', 'PRZNT', 'payment.terms', 'BT-20', 'both', 'derived', NULL),
  ('E1EDK18', 'payment_term_qualifier', 'discount_2', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:payment_term_qualifier', 'read by PRZNT, not by QUALF (decision 6)'),
  ('E1EDK18', 'payment_term_qualifier', 'discount_2', 'TAGE', 'payment.terms', 'BT-20', 'both', 'derived', 'the second term with PRZNT above 0'),
  ('E1EDK18', 'payment_term_qualifier', 'discount_2', 'PRZNT', 'payment.terms', 'BT-20', 'both', 'derived', NULL),
  ('E1EDK18', 'payment_term_qualifier', 'net', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:payment_term_qualifier', 'the term with PRZNT 0 or blank: 003 in LIV, 002 in SD billing'),
  ('E1EDK18', 'payment_term_qualifier', 'net', 'TAGE', 'derived:net_days', 'BT-9', 'both', 'derived', 'the baseline date plus these days is the due date when there is no 028'),
  ('E1EDK04', NULL, NULL, 'MWSKZ', 'vat_breakdown[].category', 'BT-118', 'both', 'code:tax_code', 'category and rate of the tax_code row; without one: S when the rate is above 0 (map.assumed), else mapping.missing'),
  ('E1EDK04', NULL, NULL, 'MSATZ', 'vat_breakdown[].rate', 'BT-119', 'both', 'decimal', NULL),
  ('E1EDK04', NULL, NULL, 'MWSBT', 'vat_breakdown[].tax', 'BT-117', 'both', 'decimal', 'the taxable amount (BT-116) is derived from the lines'),
  ('E1EDK05', 'condition', '*', 'ALCKZ', 'allowances_charges[].is_charge', NULL, 'in', 'derived', 'charge or allowance comes from the condition row'),
  ('E1EDK05', 'condition', '*', 'KSCHL', 'derived:qualifier', NULL, 'in', 'code:condition', 'a KSCHL without a condition row: map.not_carried, a warning'),
  ('E1EDK05', 'condition', '*', 'KOTXT', 'allowances_charges[].reason', 'BT-97/BT-104', 'in', 'text', NULL),
  ('E1EDK05', 'condition', '*', 'BETRG', 'allowances_charges[].amount', 'BT-92/BT-99', 'in', 'decimal', 'the sign is dropped'),
  ('E1EDK05', 'condition', '*', 'KPERC', 'allowances_charges[].percent', 'BT-94/BT-101', 'in', 'decimal', NULL),
  ('E1EDK05', 'condition', '*', 'KOBTR', 'allowances_charges[].amount', 'BT-92/BT-99', 'in', 'decimal', 'when BETRG is blank; the sign is dropped'),
  ('E1EDK05', 'condition', '*', 'MWSKZ', 'allowances_charges[].vat_category', 'BT-95/BT-102', 'in', 'code:tax_code', NULL),
  ('E1EDK05', 'condition', '*', 'MSATZ', 'allowances_charges[].vat_rate', 'BT-96/BT-103', 'in', 'decimal', NULL),
  ('E1EDK28', NULL, NULL, 'ACNUM', 'payment.accounts[].iban', 'BT-84', 'in', 'text', 'an IBAN by its shape, else account_number'),
  ('E1EDK28', NULL, NULL, 'BRNUM', 'payment.accounts[].bic', 'BT-86', 'in', 'text', 'a BIC by its shape only'),
  ('E1EDK28', NULL, NULL, 'ACNAM', 'payment.accounts[].name', 'BT-85', 'in', 'text', NULL),
  ('E1EDKT1', 'text_id', '*', 'TDID', 'derived:qualifier', NULL, 'in', 'code:text_id', 'a text without a text_id row is not read'),
  ('E1EDKT2', 'text_id', '*', 'TDLINE', 'notes[].text', 'BT-22', 'in', 'text', 'the lines of one E1EDKT1, joined by line feeds'),
  ('E1EDP01', NULL, NULL, 'POSEX', 'lines[].id', 'BT-126', 'both', 'text', 'the forward numbers the lines 1..n (Q5)'),
)SQL")
	    + R"SQL(  ('E1EDP01', NULL, NULL, 'UEPOS', 'lines[].parent_line_id', NULL, 'in', 'text', NULL),
  ('E1EDP01', NULL, NULL, 'MENGE', 'lines[].quantity', 'BT-129', 'both', 'decimal', NULL),
  ('E1EDP01', NULL, NULL, 'MENEE', 'lines[].unit', 'BT-130', 'both', 'code:unit', 'the unit row with this target, else as written'),
  ('E1EDP01', NULL, NULL, 'NETWR', 'lines[].net_amount', 'BT-131', 'both', 'decimal', 'after E1EDP26 003 and 005'),
  ('E1EDP01', NULL, NULL, 'VPREI', 'lines[].price.net', 'BT-146', 'both', 'decimal', 'without VPREI: the net amount per the quantity, not divided'),
  ('E1EDP01', NULL, NULL, 'PEINH', 'lines[].price.base_quantity', 'BT-149', 'both', 'decimal', NULL),
  ('E1EDP01', NULL, NULL, 'PMENE', 'lines[].price.base_unit', 'BT-150', 'both', 'code:unit', NULL),
  ('E1EDP02', 'item_reference_qualifier', 'purchase_order_reference', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:item_reference_qualifier', NULL),
  ('E1EDP02', 'item_reference_qualifier', 'purchase_order_reference', 'BELNR', 'lines[].purchase_order_reference', NULL, 'both', 'code:po_number', NULL),
  ('E1EDP02', 'item_reference_qualifier', 'purchase_order_reference', 'ZEILE', 'lines[].purchase_order_line_reference', 'BT-132', 'both', 'code:po_item_rule', 'as_is: as written; po_dot_item: <PO>.<ZEILE>; lookup: the po_item row'),
  ('E1EDP02', 'item_reference_qualifier', 'despatch_advice_reference', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:item_reference_qualifier', NULL),
  ('E1EDP02', 'item_reference_qualifier', 'despatch_advice_reference', 'BELNR', 'lines[].despatch_advice_reference', NULL, 'both', 'text', 'first'),
  ('E1EDP02', 'item_reference_qualifier', 'despatch_advice_alt', 'QUALF', 'derived:qualifier', NULL, 'in', 'code:item_reference_qualifier', NULL),
  ('E1EDP02', 'item_reference_qualifier', 'despatch_advice_alt', 'BELNR', 'lines[].despatch_advice_reference', NULL, 'in', 'text', 'when there is no 016'),
  ('E1EDP04', NULL, NULL, 'MWSKZ', 'lines[].vat.category', 'BT-151', 'both', 'code:tax_code', 'as E1EDK04; TXJCD or a second E1EDP04: map.other_tax'),
  ('E1EDP04', NULL, NULL, 'MSATZ', 'lines[].vat.rate', 'BT-152', 'both', 'decimal', NULL),
  ('E1EDP19', 'item_id_qualifier', 'seller_item_id', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:item_id_qualifier', NULL),
  ('E1EDP19', 'item_id_qualifier', 'seller_item_id', 'IDTNR', 'lines[].item.seller_item_id', 'BT-155', 'both', 'text', NULL),
  ('E1EDP19', 'item_id_qualifier', 'seller_item_id', 'KTEXT', 'lines[].item.name', 'BT-153', 'both', 'text', 'first'),
  ('E1EDP19', 'item_id_qualifier', 'buyer_item_id', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:item_id_qualifier', NULL),
  ('E1EDP19', 'item_id_qualifier', 'buyer_item_id', 'IDTNR', 'lines[].item.buyer_item_id', 'BT-156', 'both', 'text', NULL),
  ('E1EDP19', 'item_id_qualifier', 'buyer_item_id', 'KTEXT', 'lines[].item.name', 'BT-153', 'in', 'text', 'when 002 has none'),
  ('E1EDP19', 'item_id_qualifier', 'standard_item_id', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:item_id_qualifier', NULL),
  ('E1EDP19', 'item_id_qualifier', 'standard_item_id', 'IDTNR', 'lines[].item.standard_id', 'BT-157', 'both', 'text', 'scheme 0160 (GTIN)'),
  ('E1EDP19', 'item_id_qualifier', 'standard_item_id', 'KTEXT', 'lines[].item.name', 'BT-153', 'in', 'text', 'when 002 has none'),
  ('E1EDP26', 'line_amount_qualifier', 'net_amount', 'QUALF', 'derived:qualifier', NULL, 'both', 'code:line_amount_qualifier', NULL),
  ('E1EDP26', 'line_amount_qualifier', 'net_amount', 'BETRG', 'lines[].net_amount', 'BT-131', 'both', 'decimal', 'first'),
  ('E1EDP26', 'line_amount_qualifier', 'net_amount_alt', 'QUALF', 'derived:qualifier', NULL, 'in', 'code:line_amount_qualifier', NULL),
  ('E1EDP26', 'line_amount_qualifier', 'net_amount_alt', 'BETRG', 'lines[].net_amount', 'BT-131', 'in', 'decimal', 'when there is no 003'),
  ('E1EDPT2', NULL, NULL, 'TDLINE', 'lines[].item.name', 'BT-153', 'in', 'derived', 'the first line of the item''s first text, when no E1EDP19 has a KTEXT'),
  ('E1EDS01', 'summary_qualifier', 'tax', 'SUMID', 'derived:qualifier', NULL, 'both', 'code:summary_qualifier', NULL),
  ('E1EDS01', 'summary_qualifier', 'tax', 'SUMME', 'totals.tax', 'BT-110', 'both', 'decimal', NULL),
  ('E1EDS01', 'summary_qualifier', 'tax_exclusive', 'SUMID', 'derived:qualifier', NULL, 'both', 'code:summary_qualifier', NULL),
  ('E1EDS01', 'summary_qualifier', 'tax_exclusive', 'SUMME', 'totals.tax_exclusive', 'BT-109', 'both', 'decimal', NULL),
  ('E1EDS01', 'summary_qualifier', 'tax_inclusive', 'SUMID', 'derived:qualifier', NULL, 'both', 'code:summary_qualifier', NULL),
  ('E1EDS01', 'summary_qualifier', 'tax_inclusive', 'SUMME', 'totals.tax_inclusive', 'BT-112', 'both', 'decimal', 'also the amount due (BT-115): INVOIC02 has no prepaid or rounding amount'))
SELECT segnam, qualifier_kind, qualifier_source, field_name, target, bt, direction, rule, note FROM __erpl_edi_fixed AS fixed
UNION ALL
SELECT segnam, qualifier_kind, qualifier_source, field_name, target, bt, direction, rule, note FROM __erpl_edi_parties AS parties
ORDER BY segnam, qualifier_kind NULLS FIRST, qualifier_source NULLS FIRST, field_name
)SQL";
	return sql;
}

// --- __erpl_edi_invoic02_reverse(idocs, dict, mapping, encoding, ignore_errors, allow_empty) ------------------
// The fields of every record with their target or code, plus internal columns invoic02_to_invoice reads (the
// item a record belongs to, the concept of its qualifier, the parsed number and date, the VAT category and rate).
const std::string &ReverseSql() {
	static const std::string sql =
	    std::string(R"SQL(
WITH
__erpl_edi_rm AS MATERIALIZED (SELECT kind, source, target, code, message FROM __erpl_edi_invoic02_reverse_mapping(mapping)),
__erpl_edi_mn AS (SELECT coalesce(CAST(mapping AS VARCHAR), 'invoic02_default_mapping()') AS mname,
              -- the table a fix-it inserts into: the caller's mapping table, else one to create and pass
              regexp_full_match(coalesce(CAST(mapping AS VARCHAR), ''), '[A-Za-z_][A-Za-z0-9_$]*(\.[A-Za-z_][A-Za-z0-9_$]*){0,2}') AS named),
__erpl_edi_fix AS (SELECT mname, 'INSERT INTO ' || CASE WHEN named THEN mname ELSE 'my_map' END || ' (kind, source, target, direction) VALUES ' AS ins,
               CASE WHEN named THEN '' ELSE ' and pass mapping := ''my_map''' END AS insx
        FROM __erpl_edi_mn AS mn),
-- the codes of a partner role, for the message of a partner that is not read
__erpl_edi_prc AS (SELECT source, string_agg(target, '/' ORDER BY target) AS codes FROM __erpl_edi_rm AS rm WHERE kind = 'partner_role' GROUP BY source),
__erpl_edi_ct AS MATERIALIZED (SELECT * FROM invoic02_field_contract()),
__erpl_edi_r0 AS MATERIALIZED (
  SELECT coalesce(filename, '') AS __f, filename, document_key, record_index, record_type, raw_record
  FROM (SELECT * FROM query(__erpl_edi_relation_sql(idocs, 'idocs', encoding, ignore_errors, allow_empty))
        UNION ALL BY NAME
        SELECT NULL::VARCHAR AS filename, NULL::BIGINT AS document_key, NULL::BIGINT AS record_index,
               NULL::VARCHAR AS record_type, NULL::BLOB AS raw_record WHERE false)),
-- the control records: one per IDoc
__erpl_edi_ctl AS MATERIALIZED (SELECT __f, any_value(filename) AS filename, document_key, any_value(sap_idoc_control_fields(raw_record, encoding)) AS c
                     FROM __erpl_edi_r0 AS r0 WHERE record_type = 'C' GROUP BY __f, document_key),
-- the data records' fields, decoded by erpl_idoc (text values, as written; right-trimmed)
__erpl_edi_df AS MATERIALIZED (
  SELECT coalesce(filename, '') AS __f, filename, document_key, TRY_CAST(nullif(trim(segnum), '') AS INTEGER) AS segnum,
         TRY_CAST(nullif(trim(psgnum), '') AS INTEGER) AS psgnum, TRY_CAST(nullif(trim(hlevel), '') AS INTEGER) AS hlevel, segnam, field_pos, field_name, rtrim(value, ' ') AS value
  FROM sap_idoc_decode_fields('(SELECT filename, document_key, record_index, record_type, raw_record FROM __erpl_edi_r0 WHERE record_type = ''D'')',
                              dict, encoding := encoding)),
-- one row per data record, with the value of the field that qualifies it
__erpl_edi_rec0 AS (
  SELECT __f, document_key, segnum, any_value(psgnum) AS psgnum, any_value(hlevel) AS hlevel, any_value(segnam) AS segnam,
         bool_or(field_name IS NULL) AS unknown,
         nullif(max(value) FILTER (WHERE field_name = __erpl_edi_idoc_qfield(segnam)), '') AS qcode,
         TRY_CAST(nullif(max(value) FILTER (WHERE field_name = 'TAGE'), '') AS INTEGER) AS tage,
         __erpl_edi_idoc_dec(nullif(max(value) FILTER (WHERE field_name = 'PRZNT'), '')) AS prznt,
         nullif(max(value) FILTER (WHERE field_name = 'TXJCD'), '') AS txjcd
  FROM __erpl_edi_df AS df GROUP BY __f, document_key, segnum),
__erpl_edi_rec1 AS (
  SELECT r.*,
         -- the item a record belongs to: an E1EDP01, and every record below it until the next segment of level 2
         CASE WHEN r.segnam = 'E1EDP01' THEN r.segnum
              WHEN r.hlevel > 2 THEN last_value(CASE WHEN r.segnam = 'E1EDP01' THEN r.segnum END IGNORE NULLS)
                                     OVER (PARTITION BY r.__f, r.document_key ORDER BY r.segnum ROWS UNBOUNDED PRECEDING) END AS item,
         -- a text line has the text id of its text header
         CASE WHEN r.segnam IN ('E1EDKT2', 'E1EDPT2') THEN p.qcode ELSE r.qcode END AS qref,
         __erpl_edi_idoc_qkind(r.segnam) AS qkind,
         -- E1EDK18 by PRZNT, not by its qualifier (decision 6): discounts in order, then the net term
         CASE WHEN r.segnam = 'E1EDK18' AND r.tage IS NOT NULL
              THEN row_number() OVER (PARTITION BY r.__f, r.document_key, r.segnam, r.tage IS NOT NULL AND coalesce(r.prznt, 0) > 0
                                      ORDER BY r.segnum) END AS k18n
  FROM __erpl_edi_rec0 r LEFT JOIN __erpl_edi_rec0 p ON p.__f = r.__f AND p.document_key = r.document_key AND p.segnum = r.psgnum
                                 AND r.segnam IN ('E1EDKT2', 'E1EDPT2')),
__erpl_edi_rec2 AS (
  SELECT r.*,
         CASE WHEN r.segnam = 'E1EDK18' THEN
                CASE WHEN r.tage IS NOT NULL AND coalesce(r.prznt, 0) > 0 AND r.k18n <= 2 THEN 'discount_' || r.k18n
                     WHEN r.tage IS NOT NULL AND coalesce(r.prznt, 0) = 0 AND r.k18n = 1 THEN 'net' END
              WHEN r.qkind IN ('condition', 'text_id') THEN m.target
              ELSE m.source END AS concept
  FROM __erpl_edi_rec1 r LEFT JOIN __erpl_edi_rm m ON m.kind = r.qkind AND r.segnam <> 'E1EDK18'
                             AND CASE WHEN r.qkind IN ('condition', 'text_id') THEN m.source ELSE m.target END = r.qref),
-- the partners: the role a record fills, whether it is the one that fills it (RE before AG, RS before LF; the first)
__erpl_edi_rec AS MATERIALIZED (
  SELECT *,
         CASE WHEN segnam = 'E1EDKA1' THEN CASE concept WHEN 'seller_alt' THEN 'seller' WHEN 'buyer_alt' THEN 'buyer' ELSE concept END END AS prole,
         CASE WHEN segnam = 'E1EDKA1' AND concept IS NOT NULL THEN
           CASE WHEN concept = 'seller_alt' AND bool_or(segnam = 'E1EDKA1' AND concept = 'seller') OVER (PARTITION BY __f, document_key)
                THEN 'shadowed'
                WHEN concept = 'buyer_alt' AND bool_or(segnam = 'E1EDKA1' AND concept = 'buyer') OVER (PARTITION BY __f, document_key)
                THEN 'shadowed'
                WHEN row_number() OVER (PARTITION BY __f, document_key, segnam, concept ORDER BY segnum) > 1 THEN 'repeated'
                ELSE 'used' END END AS pstate,
         -- the n-th E1EDP04 of an item: only the first can be VAT
         CASE WHEN segnam = 'E1EDP04' THEN row_number() OVER (PARTITION BY __f, document_key, segnam, item ORDER BY segnum) END AS p04n
  FROM __erpl_edi_rec2 AS rec2),
-- a tax code (E1EDK04, E1EDP04, E1EDK05): category and rate (decision 3, tax_code)
__erpl_edi_tx AS MATERIALIZED (
  -- a rate that does not fit the vat_rate column (DECIMAL(7,4)) is no rate (map.value on the field)
  SELECT r.__f, r.document_key, r.segnum, k.mwskz, TRY_CAST(__erpl_edi_idoc_dec(k.msatz) AS DECIMAL(7, 4)) AS msatz,
         m.source AS tsrc, m.code AS tcode, m.message AS tmsg
  FROM __erpl_edi_rec r
  JOIN (SELECT __f, document_key, segnum, nullif(max(value) FILTER (WHERE field_name = 'MWSKZ'), '') AS mwskz,
               nullif(max(value) FILTER (WHERE field_name = 'MSATZ'), '') AS msatz
        FROM __erpl_edi_df AS df WHERE segnam IN ('E1EDK04', 'E1EDP04', 'E1EDK05') GROUP BY ALL) k USING (__f, document_key, segnum)
  LEFT JOIN __erpl_edi_rm m ON m.kind = 'tax_code' AND m.target = k.mwskz),
__erpl_edi_txr AS (
  SELECT *, CASE WHEN tcode IS NOT NULL THEN NULL WHEN tsrc IS NOT NULL THEN split_part(tsrc, '/', 1)
                 WHEN msatz > 0 THEN 'S' END AS vcat,
            CASE WHEN tcode IS NOT NULL THEN msatz ELSE coalesce(__erpl_edi_idoc_dec(nullif(split_part(tsrc, '/', 2), '')), msatz) END AS vrate,
            CASE WHEN tcode IS NOT NULL THEN tcode WHEN tsrc IS NOT NULL THEN NULL
                 WHEN msatz > 0 THEN 'map.assumed' ELSE 'mapping.missing' END AS vcode,
            CASE WHEN tcode IS NOT NULL THEN tmsg WHEN tsrc IS NOT NULL THEN NULL
                 WHEN msatz > 0 AND mwskz IS NULL THEN 'no MWSKZ: category S assumed from the rate ' || __erpl_edi_num(msatz) || ' %'
                 WHEN msatz > 0 THEN 'mapping ' || (SELECT mname FROM __erpl_edi_mn AS mn) || ' has no tax_code for MWSKZ ''' || mwskz
                                     || ''': category S assumed from the rate ' || __erpl_edi_num(msatz) || ' %'
                 WHEN mwskz IS NULL THEN 'no MWSKZ at ' || coalesce(__erpl_edi_num(msatz), '?')
                      || ' %: the rate does not tell the VAT category; ask the sender for a tax code'
                 ELSE 'mapping ' || (SELECT mname FROM __erpl_edi_mn AS mn) || ' has no tax_code for MWSKZ ''' || mwskz || ''' at '
                      || coalesce(__erpl_edi_num(msatz), '?') || ' %; add it with its VAT category (E exempt, Z zero rated, '
                      || 'AE reverse charge, K intra-community, G export, O not subject to VAT), e.g. ' || (SELECT ins FROM __erpl_edi_fix AS fix)
                      || '(''tax_code'', ''E/' || coalesce(__erpl_edi_num(msatz), '0') || ''', ' || __erpl_edi_literal(mwskz)
                      || ', ''in'')' || (SELECT insx FROM __erpl_edi_fix AS fix) END AS vmsg,
            CASE WHEN mwskz IS NOT NULL THEN 'MWSKZ' ELSE 'MSATZ' END AS vfield
  FROM __erpl_edi_tx AS tx),
-- the fields with a value, and one row without a field for a record that has none (all blank): the record is kept
__erpl_edi_dfb AS (
  SELECT * EXCLUDE (__blank, __rn) REPLACE (CASE WHEN __blank THEN NULL ELSE field_name END AS field_name,
                                            CASE WHEN __blank THEN NULL ELSE field_pos END AS field_pos)
  FROM (SELECT *, NOT coalesce(bool_or(field_name IS NULL OR value <> '') OVER w, false) AS __blank,
               row_number() OVER (PARTITION BY __f, document_key, segnum ORDER BY field_pos) AS __rn
        FROM __erpl_edi_df AS df WINDOW w AS (PARTITION BY __f, document_key, segnum))
  WHERE field_name IS NULL OR value <> '' OR (__blank AND __rn = 1)),
-- every field with what the contract says about it, and why it is not taken over when it is not
__erpl_edi_f0 AS (
  SELECT d.__f, d.filename, d.document_key, d.segnum, d.psgnum, d.segnam, r.qcode AS qualifier, d.field_pos, d.field_name, d.value, r.unknown,
         r.item, r.concept, r.qkind, r.prole, r.pstate, r.p04n, r.txjcd, c.target AS ctarget, c.rule,
         __erpl_edi_invoic02_loc(d.segnum, d.segnam, r.qcode, d.field_name) AS loc,
         max(CASE WHEN d.field_name = 'BETRG' THEN nullif(d.value, '') END) OVER (PARTITION BY d.__f, d.document_key, d.segnum) AS rec_betrg,
         max(CASE WHEN d.field_name = 'KOTXT' THEN nullif(d.value, '') END) OVER (PARTITION BY d.__f, d.document_key, d.segnum) AS rec_kotxt
  FROM __erpl_edi_dfb d JOIN __erpl_edi_rec r USING (__f, document_key, segnum)
  LEFT JOIN __erpl_edi_ct c ON c.segnam = d.segnam AND c.field_name = d.field_name
)SQL")
	    + R"SQL(                AND c.qualifier_kind IS NOT DISTINCT FROM CASE WHEN c.segnam IN ('E1EDK05', 'E1EDKT1', 'E1EDKT2') OR r.qkind <> 'condition' THEN r.qkind END
                AND c.qualifier_source IS NOT DISTINCT FROM CASE WHEN r.qkind IN ('condition', 'text_id') THEN CASE WHEN r.concept IS NOT NULL AND r.concept <> 'skip' THEN '*' END
                                                                 ELSE r.concept END),
__erpl_edi_f1 AS (
  SELECT f.*, t.vcat, t.vrate, t.vcode, t.vmsg, t.vfield, t.mwskz,
         CASE WHEN f.rule = 'decimal' AND __erpl_edi_idoc_fits(__erpl_edi_idoc_dec(f.value), f.ctarget) THEN __erpl_edi_idoc_dec(f.value) END AS num,
         CASE WHEN f.rule = 'date' THEN __erpl_edi_idoc_date(f.value) END AS dt,
         CASE
           WHEN f.field_name IS NULL THEN 'map.not_carried'
           WHEN f.segnam IN ('E1EDK04', 'E1EDP04') AND (f.txjcd IS NOT NULL OR f.p04n > 1) THEN 'map.other_tax'
           WHEN f.pstate = 'shadowed' THEN 'map.not_carried'
           WHEN f.pstate = 'repeated' THEN 'map.repeated'
           WHEN f.ctarget IS NULL THEN 'map.not_carried'
           WHEN f.rule = 'decimal' AND NOT coalesce(__erpl_edi_idoc_fits(__erpl_edi_idoc_dec(f.value), f.ctarget), false) THEN 'map.value'
           WHEN f.rule = 'date' AND f.value <> '00000000' AND __erpl_edi_idoc_date(f.value) IS NULL THEN 'map.value'
         END AS code0
  FROM __erpl_edi_f0 f LEFT JOIN __erpl_edi_txr t ON t.__f = f.__f AND t.document_key = f.document_key AND t.segnum = f.segnum),
-- the codes a mapping lookup gives one field
__erpl_edi_f2 AS (
  SELECT f.*,
         CASE
           WHEN code0 IS NOT NULL THEN code0
           WHEN f.field_name = 'BSART' AND dt.source IS NULL THEN 'mapping.missing'
           WHEN f.segnam IN ('E1EDK04', 'E1EDP04', 'E1EDK05') AND f.field_name = f.vfield THEN f.vcode
           WHEN f.field_name IN ('MENEE', 'PMENE') AND un.code IS NOT NULL THEN un.code
           WHEN f.field_name = 'BELNR' AND f.ctarget LIKE '%purchase_order_reference' AND po.code IS NOT NULL THEN po.code
           WHEN f.field_name = 'PARTN' AND f.prole IN ('seller', 'buyer') THEN
             CASE WHEN bool_or(pt.code IS NOT NULL) OVER (PARTITION BY f.__f, f.document_key, f.segnum, f.field_name) THEN 'mapping.ambiguous'
                  WHEN count(pt.source) OVER (PARTITION BY f.__f, f.document_key, f.segnum, f.field_name) = 0 THEN 'map.assumed' END
         END AS code1,
         dt.source AS doc_type, un.source AS unit_src, CASE WHEN po.code IS NULL THEN split_part(po.source, '|', 2) END AS po_src,
         pt.source AS party_key, pt.code AS party_code, pt.message AS party_msg, un.message AS unit_msg, po.message AS po_msg
  FROM __erpl_edi_f1 f
  LEFT JOIN __erpl_edi_rm dt ON f.field_name = 'BSART' AND dt.kind = 'document_type' AND dt.target = f.value
  LEFT JOIN __erpl_edi_rm un ON f.field_name IN ('MENEE', 'PMENE') AND un.kind = 'unit' AND un.target = f.value
  LEFT JOIN __erpl_edi_rm po ON f.field_name = 'BELNR' AND f.ctarget LIKE '%purchase_order_reference' AND po.kind = 'po_number' AND po.target = f.value
                 AND po.target <> '*'
  LEFT JOIN __erpl_edi_rm pt ON f.field_name = 'PARTN' AND f.prole IN ('seller', 'buyer') AND f.pstate = 'used'
                 AND pt.kind = CASE f.prole WHEN 'seller' THEN 'vendor' ELSE 'buyer_partner' END AND pt.target = f.value),
-- one row per field again (a PARTN can have several party rows), with the precedence of its target
__erpl_edi_f3 AS (
  SELECT __f, filename, document_key, segnum, psgnum, segnam, qualifier, field_pos, field_name, value, unknown, item, concept, qkind, prole, pstate, txjcd, p04n, rec_betrg, rec_kotxt,
         ctarget, rule, loc, num, dt, vcat, vrate, vcode, vmsg, mwskz, any_value(code1) AS code1, any_value(doc_type) AS doc_type,
         any_value(unit_src) AS unit_src, any_value(po_src) AS po_src, any_value(unit_msg) AS unit_msg, any_value(po_msg) AS po_msg,
         list({'key': party_key, 'code': party_code, 'message': party_msg} ORDER BY party_key) FILTER (WHERE party_key IS NOT NULL) AS party_rows
  FROM __erpl_edi_f2 AS f2 GROUP BY ALL),
-- a value EN 16931 has once, repeated with another value: the first wins (decision 7)
__erpl_edi_f4 AS (
  SELECT *,
         CASE WHEN ctarget = 'number' THEN 'number' ELSE segnam || '+' || coalesce(concept, '') || ' ' || field_name END AS rgrp,
         CASE WHEN segnam = 'E1EDK01' AND field_name = 'BELNR' THEN 1 ELSE 0 END AS rprio
  FROM __erpl_edi_f3 AS f3),
__erpl_edi_f5 AS (
  SELECT *,
         CASE WHEN code1 IS NULL AND ctarget NOT LIKE 'derived:%' AND ctarget NOT LIKE '%[]%' AND ctarget NOT LIKE '%.ids'
                   AND ctarget NOT IN ('payment.terms') AND segnam <> 'E1EDKA1' AND segnam <> 'E1EDPT2'
              THEN first_value(value) OVER w END AS rfirst,
         CASE WHEN code1 IS NULL AND ctarget NOT LIKE 'derived:%' AND ctarget NOT LIKE '%[]%' AND ctarget NOT LIKE '%.ids'
                   AND ctarget NOT IN ('payment.terms') AND segnam <> 'E1EDKA1' AND segnam <> 'E1EDPT2'
              THEN first_value(loc) OVER w END AS rloc
  FROM __erpl_edi_f4 AS f4
  WINDOW w AS (PARTITION BY __f, document_key, item, rgrp, code1 IS NULL ORDER BY rprio, segnum)),
__erpl_edi_f6 AS (
  SELECT *,
         CASE WHEN code1 IS NULL AND rfirst IS NOT NULL AND rfirst <> value THEN 'map.repeated' ELSE code1 END AS code
  FROM __erpl_edi_f5 AS f5)
SELECT f.__f, f.filename, f.document_key, ctl.c.docnum AS docnum, f.segnum, f.psgnum, f.segnam, f.qualifier, f.field_pos, f.field_name, f.value,
       -- a value that goes nowhere has no target: not carried, not VAT, or a repeat of the first
       CASE WHEN f.code IN ('map.not_carried', 'map.other_tax', 'map.repeated') THEN NULL ELSE f.ctarget END AS target,
       f.ctarget,
       CASE WHEN f.code IN ('map.assumed') THEN 'info'
            WHEN f.code = 'map.not_carried' AND f.field_name IS NULL AND NOT f.unknown THEN 'info'
            WHEN f.code = 'map.not_carried' AND (f.unknown OR f.segnam = 'E1EDK05' AND f.concept IS NULL) THEN 'warning'
            WHEN f.code = 'map.not_carried' THEN 'info'
            WHEN f.code IS NOT NULL THEN 'warning' END AS severity,
       f.code,
       CASE WHEN f.segnam = 'E1EDKA1' AND f.field_name = 'PARTN' AND f.prole = 'seller' THEN 'vendor'
            WHEN f.segnam = 'E1EDKA1' AND f.field_name = 'PARTN' AND f.prole = 'buyer' THEN 'buyer_partner'
            WHEN f.code = 'mapping.missing' AND f.field_name = 'BSART' THEN 'document_type'
            WHEN f.segnam IN ('E1EDK04', 'E1EDP04', 'E1EDK05') AND f.field_name IN ('MWSKZ', 'MSATZ') AND f.code LIKE 'mapping.%' THEN 'tax_code'
            WHEN f.field_name IN ('MENEE', 'PMENE') THEN 'unit'
            WHEN f.qkind IS NOT NULL AND f.concept IS NOT NULL THEN f.qkind END AS kind,
       CASE WHEN f.segnam = 'E1EDKA1' AND f.field_name = 'PARTN' THEN f.party_rows[1].key
            WHEN f.field_name IN ('MENEE', 'PMENE') THEN f.unit_src
            WHEN f.qkind IS NOT NULL AND f.concept IS NOT NULL THEN f.concept END AS source,
       CASE f.code
         WHEN 'map.not_carried' THEN
           CASE WHEN f.unknown THEN f.segnam || ' is not in the dictionary: its SDATA is kept whole in value'
                WHEN f.field_name IS NULL THEN f.loc || ' has a value in no field: a blank record, kept as one'
                WHEN f.pstate = 'shadowed' THEN f.segnam || '+' || f.qualifier || ' is not read: the ' || f.prole || ' is the '
                     || coalesce(prc.codes, '?') || ' (partner_role ' || f.prole || ')'
                WHEN f.segnam = 'E1EDK05' AND f.concept = 'skip' THEN 'condition ''' || f.qualifier || ''' is a subtotal (skip)'
                WHEN f.segnam = 'E1EDK05' THEN 'condition ' || coalesce('''' || f.qualifier || '''', 'without KSCHL')
                     || coalesce(' (' || array_to_string(list_filter(['KOTXT ''' || f.rec_kotxt || '''', 'BETRG ' || f.rec_betrg], lambda x: x IS NOT NULL), ', ') || ')', '')
                     || ' is not read: mapping ' || (SELECT mname FROM __erpl_edi_mn AS mn) || ' has no condition row'
                     || coalesce(' for it; add one, e.g. ' || (SELECT ins FROM __erpl_edi_fix AS fix) || '(''condition'', ' || __erpl_edi_literal(f.qualifier)
                                 || ', ''charge:FC'', ''in'')' || (SELECT insx FROM __erpl_edi_fix AS fix)
                                 || ' (charge:<UNCL 7161 code>, allowance:<UNCL 5189 code>, or skip for a subtotal)', '')
                ELSE f.loc || ' ''' || f.value || ''' has no place in the invoice columns' END
         WHEN 'map.other_tax' THEN
           f.segnam || CASE WHEN f.segnam = 'E1EDP04' AND f.txjcd IS NULL THEN ' is the second tax of its item'
                            ELSE ' has the jurisdiction code ' || f.txjcd END || ': a tax that is not VAT, not in the VAT columns'
         WHEN 'map.value' THEN f.loc || ' ''' || f.value || ''' '
                               || CASE WHEN f.rule = 'date' THEN 'is not a date (YYYYMMDD)'
                                       WHEN __erpl_edi_idoc_dec(f.value) IS NOT NULL
                                       THEN 'does not fit ' || f.ctarget || ' (' || __erpl_edi_idoc_dtype(f.ctarget) || ')'
                                       ELSE 'is not a number' END
         WHEN 'map.repeated' THEN
           CASE WHEN f.pstate = 'repeated' THEN f.segnam || '+' || f.qualifier || ' again: the first one is read'
                ELSE f.loc || ' ''' || f.value || ''' is not read: ' || f.rloc || ' has ''' || f.rfirst || ''' first' END
         WHEN 'mapping.missing' THEN
           CASE WHEN f.field_name = 'BSART' THEN 'mapping ' || (SELECT mname FROM __erpl_edi_mn AS mn) || ' has no document_type for BSART ''' || f.value
                     || '''; add it with its UNTDID 1001 code (380 invoice, 381 credit note, 384 corrected invoice, ...), e.g. '
                     || (SELECT ins FROM __erpl_edi_fix AS fix) || '(''document_type'', ''380'', ' || __erpl_edi_literal(f.value) || ', ''in'')'
                     || (SELECT insx FROM __erpl_edi_fix AS fix)
                ELSE f.vmsg END
         WHEN 'mapping.ambiguous' THEN coalesce(CASE WHEN f.segnam IN ('E1EDK04', 'E1EDP04', 'E1EDK05') THEN f.vmsg END, f.unit_msg, f.po_msg,
                                               list_filter(f.party_rows, lambda x: x.code IS NOT NULL)[1].message)
         WHEN 'map.assumed' THEN
           CASE WHEN f.field_name = 'PARTN' THEN 'mapping ' || (SELECT mname FROM __erpl_edi_mn AS mn) || ' has no '
)SQL"
	    + R"SQL(                     || CASE f.prole WHEN 'seller' THEN 'vendor' ELSE 'buyer_partner' END || ' row for PARTN ''' || f.value
                     || ''': it is an identifier of the ' || f.prole || ' without a scheme'
                ELSE f.vmsg END
       END AS message,
       -- internal
       f.item, f.concept, f.prole, f.pstate, f.loc, f.num, f.dt, f.vcat, f.vrate, f.mwskz, f.doc_type, f.unit_src, f.po_src, f.party_rows,
       f.unknown, f.rprio, f.txjcd,
       f.code = 'map.not_carried' AND NOT f.unknown AND f.field_name IS NOT NULL AND f.pstate IS DISTINCT FROM 'shadowed'
         AND f.segnam <> 'E1EDK05' AS generic_nc
FROM __erpl_edi_f6 f LEFT JOIN __erpl_edi_ctl AS ctl ON ctl.__f = f.__f AND ctl.document_key = f.document_key
LEFT JOIN __erpl_edi_prc AS prc ON f.pstate = 'shadowed' AND prc.source = f.prole
UNION ALL BY NAME
-- the control record's fields
SELECT ctl.__f, ctl.filename, ctl.document_key, ctl.c.docnum AS docnum, NULL::INTEGER AS segnum, NULL::INTEGER AS psgnum, 'EDI_DC40' AS segnam,
       NULL AS qualifier, upper(e.key) AS field_name, rtrim(e.value) AS value, c.target, CASE WHEN c.target IS NULL THEN 'info' END AS severity,
       CASE WHEN c.target IS NULL THEN 'map.not_carried' END AS code,
       CASE WHEN c.target IS NULL THEN 'EDI_DC40 ' || upper(e.key) || ' ''' || rtrim(e.value) || ''' has no place in the invoice columns' END AS message,
       'control ' || upper(e.key) AS loc
FROM __erpl_edi_ctl AS ctl, unnest(map_entries(CAST(json_transform(to_json(ctl.c), '"MAP(VARCHAR, VARCHAR)"') AS MAP(VARCHAR, VARCHAR)))) AS t(e)
LEFT JOIN __erpl_edi_ct c ON c.segnam = 'EDI_DC40' AND c.field_name = upper(e.key)
WHERE rtrim(e.value) <> ''
)SQL";
	return sql;
}

// --- invoic02_to_invoice ---------------------------------------------------------------------------------------
const std::string &ToInvoiceSql() {
	static const std::string sql =
	    std::string(R"SQL(
WITH
__erpl_edi_f AS MATERIALIZED (SELECT * FROM __erpl_edi_invoic02_reverse(idocs, dict, mapping, encoding, ignore_errors, allow_empty)),
__erpl_edi_rm AS MATERIALIZED (SELECT kind, source, target, code FROM __erpl_edi_invoic02_reverse_mapping(mapping)),
-- a value is read when the field has no code, or only an assumption (info)
__erpl_edi_u AS MATERIALIZED (SELECT * FROM __erpl_edi_f AS f WHERE segnam <> 'EDI_DC40' AND (code IS NULL OR code = 'map.assumed')),
-- the documents and their control records
__erpl_edi_docs AS MATERIALIZED (
  SELECT __f, document_key, any_value(filename) AS filename, any_value(docnum) AS docnum,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'MESTYP') AS mestyp,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'IDOCTYP') AS idoctyp,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'DOCREL') AS docrel,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'CIMTYP') AS cimtyp,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'SNDPRT') AS sndprt,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'SNDPRN') AS sndprn,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'RCVPRT') AS rcvprt,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'RCVPRN') AS rcvprn,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'CREDAT') AS credat,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'CRETIM') AS cretim,
         max(value) FILTER (WHERE segnam = 'EDI_DC40' AND field_name = 'TEST') AS test
  FROM __erpl_edi_f AS f GROUP BY __f, document_key),
-- the header values: the first that is read, in the order of decision 4's precedence
__erpl_edi_h AS (
  SELECT __f, document_key,
         arg_min(value, rprio * 1000000 + segnum) FILTER (WHERE target = 'number') AS number,
         arg_min(dt, CASE concept WHEN 'issue_date' THEN 0 WHEN 'billing_date' THEN 1 ELSE 2 END * 1000000 + segnum)
           FILTER (WHERE target = 'issue_date' AND dt IS NOT NULL) AS issue_date,
         arg_min(doc_type, segnum) FILTER (WHERE segnam = 'E1EDK01' AND field_name = 'BSART') AS type_code,
         arg_min(value, segnum) FILTER (WHERE target = 'currency') AS currency,
         arg_min(dt, segnum) FILTER (WHERE target = 'due_date' AND dt IS NOT NULL) AS due_028,
         arg_min(loc, segnum) FILTER (WHERE target = 'due_date' AND dt IS NOT NULL) AS due_028_loc,
         arg_min(dt, segnum) FILTER (WHERE target = 'derived:baseline_date' AND dt IS NOT NULL) AS baseline,
         arg_min(loc, segnum) FILTER (WHERE target = 'derived:baseline_date' AND dt IS NOT NULL) AS baseline_loc,
         arg_min(dt, segnum) FILTER (WHERE target = 'delivery.date' AND dt IS NOT NULL) AS delivery_date,
         arg_min(coalesce(po_src, value), segnum) FILTER (WHERE target = 'purchase_order_reference') AS purchase_order_reference,
         arg_min(value, segnum) FILTER (WHERE target = 'sales_order_reference') AS sales_order_reference,
         arg_min(value, segnum) FILTER (WHERE target = 'despatch_advice_reference') AS despatch_advice_reference,
         arg_min(value, segnum) FILTER (WHERE target = 'seller.vat_id') AS seller_vat,
         arg_min(value, segnum) FILTER (WHERE target = 'buyer.vat_id') AS buyer_vat
  FROM __erpl_edi_u AS u WHERE item IS NULL GROUP BY __f, document_key),
-- E1EDK18 by PRZNT (decision 6): the discounts as #SKONTO# lines, the net days for the due date
__erpl_edi_k18 AS (
  SELECT __f, document_key, segnum, any_value(concept) AS concept,
         TRY_CAST(max(value) FILTER (WHERE field_name = 'TAGE') AS INTEGER) AS tage,
         __erpl_edi_idoc_dec(max(value) FILTER (WHERE field_name = 'PRZNT')) AS prznt
  FROM __erpl_edi_u AS u WHERE segnam = 'E1EDK18' AND concept IS NOT NULL GROUP BY __f, document_key, segnum),
__erpl_edi_terms AS (
  SELECT __f, document_key,
         string_agg('#SKONTO#TAGE=' || tage || '#PROZENT=' || printf('%.2f', prznt) || '#', chr(10) ORDER BY concept)
           FILTER (WHERE concept LIKE 'discount_%') AS terms,
         arg_min(tage, segnum) FILTER (WHERE concept = 'net') AS net_days,
         arg_min('segnum ' || segnum || ' E1EDK18', segnum) FILTER (WHERE concept = 'net') AS net_loc
  FROM __erpl_edi_k18 AS k18 GROUP BY __f, document_key),
-- the parties: the record that fills a role (decision 5)
__erpl_edi_pr AS (
  SELECT __f, document_key, prole, segnum,
         max(value) FILTER (WHERE field_name = 'NAME1') AS name,
         max(value) FILTER (WHERE field_name = 'STRAS') AS l1,
         max(value) FILTER (WHERE field_name = 'STRS2') AS l2,
         max(value) FILTER (WHERE field_name = 'ORT01') AS city,
         max(value) FILTER (WHERE field_name = 'PSTLZ') AS postcode,
         max(value) FILTER (WHERE field_name = 'REGIO') AS subdivision,
         max(value) FILTER (WHERE field_name = 'LAND1') AS country,
         max(value) FILTER (WHERE field_name = 'TELF1') AS phone,
         max(value) FILTER (WHERE field_name = 'PARTN') AS partn,
         max(value) FILTER (WHERE field_name = 'LIFNR') AS lifnr,
         max(value) FILTER (WHERE field_name = 'ILNNR') AS ilnnr,
         -- the identifiers the vendor / buyer_partner rows of the PARTN give (decision 3)
         any_value(party_rows) FILTER (WHERE field_name = 'PARTN') AS prow,
         bool_or(field_name = 'PARTN' AND code IS NULL) AS partn_mapped
  FROM __erpl_edi_u AS u WHERE segnam = 'E1EDKA1' AND pstate = 'used' AND prole IN ('seller', 'buyer', 'delivery') AND target IS NOT NULL
  GROUP BY __f, document_key, prole, segnum),
__erpl_edi_pp AS (
  SELECT __f, document_key, prole,
         {'name': name, 'trading_name': NULL::VARCHAR,
          'ids': CASE WHEN len(ids) > 0 THEN ids END,
          'legal_id': legal_id, 'vat_id': vat_id, 'tax_number': tax_number, 'legal_info': NULL::VARCHAR,
          'electronic_address': NULL::STRUCT(scheme VARCHAR, id VARCHAR),
          'address': CASE WHEN coalesce(l1, l2, city, postcode, subdivision, country) IS NOT NULL THEN
                       {'lines': CASE WHEN coalesce(l1, l2) IS NOT NULL THEN list_filter([l1, l2], lambda x: x IS NOT NULL) END,
                        'city': city, 'postcode': postcode, 'subdivision': subdivision, 'country': country} END,
          'contact': CASE WHEN phone IS NOT NULL THEN {'name': NULL::VARCHAR, 'phone': phone, 'email': NULL::VARCHAR} END} AS party
  FROM (
    SELECT *,
           -- the mapped identifiers first, then the PARTN without a row, LIFNR, the ILNNR GLN
           list_transform(list_filter(coalesce(prow, []), lambda r: r.code IS NULL AND split_part(r.key, ':', 1) NOT IN ('VAT', 'TAX', 'LEGAL')),
                          lambda r: {'scheme': nullif(split_part(r.key, ':', 1), 'ID'), 'id': substr(r.key, length(split_part(r.key, ':', 1)) + 2)})
           || CASE WHEN partn IS NOT NULL AND NOT partn_mapped OR (partn IS NOT NULL AND prole = 'delivery') OR (partn IS NOT NULL AND len(coalesce(prow, [])) = 0)
                   THEN [{'scheme': NULL::VARCHAR, 'id': partn}] ELSE [] END
           || CASE WHEN lifnr IS NOT NULL THEN [{'scheme': NULL::VARCHAR, 'id': lifnr}] ELSE [] END
           || CASE WHEN ilnnr IS NOT NULL THEN [{'scheme': '0088', 'id': ilnnr}] ELSE [] END AS ids,
           list_filter(coalesce(prow, []), lambda r: r.code IS NULL AND starts_with(r.key, 'VAT:'))[1].key[5:] AS vat_id,
           list_filter(coalesce(prow, []), lambda r: r.code IS NULL AND starts_with(r.key, 'TAX:'))[1].key[5:] AS tax_number,
           CASE WHEN len(list_filter(coalesce(prow, []), lambda r: r.code IS NULL AND starts_with(r.key, 'LEGAL:'))) > 0
                THEN {'scheme': NULL::VARCHAR, 'id': list_filter(coalesce(prow, []), lambda r: r.code IS NULL AND starts_with(r.key, 'LEGAL:'))[1].key[7:]} END AS legal_id
    FROM (SELECT *, row_number() OVER (PARTITION BY __f, document_key, prole ORDER BY segnum) AS n FROM __erpl_edi_pr AS pr) WHERE n = 1)),
-- E1EDK28: one account per record (BT-84..86), an IBAN and a BIC by their shape
__erpl_edi_acc AS (
  SELECT __f, document_key,
         list({'iban': CASE WHEN regexp_full_match(replace(acnum, ' ', ''), '[A-Z]{2}[0-9]{2}[A-Z0-9]{11,30}') THEN replace(acnum, ' ', '') END,
               'account_number': CASE WHEN NOT regexp_full_match(replace(acnum, ' ', ''), '[A-Z]{2}[0-9]{2}[A-Z0-9]{11,30}') THEN acnum END,
               'bic': CASE WHEN regexp_full_match(brnum, '[A-Z]{6}[A-Z0-9]{2}([A-Z0-9]{3})?') THEN brnum END,
               'name': acnam} ORDER BY segnum) AS accounts
  FROM (SELECT __f, document_key, segnum, max(value) FILTER (WHERE field_name = 'ACNUM') AS acnum,
               max(value) FILTER (WHERE field_name = 'BRNUM') AS brnum, max(value) FILTER (WHERE field_name = 'ACNAM') AS acnam
        FROM __erpl_edi_u AS u WHERE segnam = 'E1EDK28' GROUP BY ALL)
  WHERE coalesce(acnum, brnum) IS NOT NULL
  GROUP BY __f, document_key),
-- header texts through text_id rows (Q13): one note per E1EDKT1, its E1EDKT2 lines joined
__erpl_edi_notes AS (
  SELECT __f, document_key, list({'subject_code': nullif(concept, '*'), 'text': txt} ORDER BY psgnum) AS notes
  FROM (SELECT __f, document_key, psgnum, any_value(concept) AS concept, string_agg(value, chr(10) ORDER BY segnum) AS txt
        FROM __erpl_edi_u AS u WHERE segnam = 'E1EDKT2' AND target = 'notes[].text' GROUP BY ALL)
  GROUP BY __f, document_key),
-- document allowances and charges: E1EDK05 with a condition row (Q9)
__erpl_edi_ac AS (
  SELECT __f, document_key,
         list({'is_charge': starts_with(concept, 'charge'), 'amount': CAST(abs(coalesce(betrg, kobtr)) AS DECIMAL(19, 4)),
               'base_amount': NULL::DECIMAL(19, 4), 'percent': CAST(kperc AS DECIMAL(18, 6)), 'reason': kotxt,
               'reason_code': nullif(split_part(concept, ':', 2), ''), 'vat_category': vcat,
               'vat_rate': CAST(vrate AS DECIMAL(7, 4))} ORDER BY segnum) AS acs
  FROM (SELECT __f, document_key, segnum, any_value(concept) AS concept,
               max(num) FILTER (WHERE field_name = 'BETRG') AS betrg, max(num) FILTER (WHERE field_name = 'KOBTR') AS kobtr,
               max(num) FILTER (WHERE field_name = 'KPERC') AS kperc, max(value) FILTER (WHERE field_name = 'KOTXT') AS kotxt,
               any_value(vcat) AS vcat, any_value(vrate) AS vrate
        FROM __erpl_edi_u AS u WHERE segnam = 'E1EDK05' AND (concept LIKE 'charge:%' OR concept LIKE 'allowance:%') GROUP BY ALL)
  GROUP BY __f, document_key),
)SQL")
	    + R"SQL(-- the lines: one per E1EDP01, its children by the item link
__erpl_edi_li AS MATERIALIZED (
  SELECT __f, document_key, item,
         max(value) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'POSEX') AS id,
         nullif(ltrim(max(value) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'UEPOS'), '0'), '') AS uepos,
         max(num) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'MENGE') AS quantity,
         max(coalesce(unit_src, value)) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'MENEE') AS unit,
         arg_min(num, CASE WHEN segnam = 'E1EDP26' AND concept = 'net_amount' THEN 0 WHEN segnam = 'E1EDP26' THEN 1 ELSE 2 END * 1000000 + segnum)
           FILTER (WHERE target = 'lines[].net_amount' AND num IS NOT NULL) AS net_amount,
         max(num) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'VPREI') AS vprei,
         max(num) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'PEINH') AS peinh,
         max(coalesce(unit_src, value)) FILTER (WHERE segnam = 'E1EDP01' AND field_name = 'PMENE') AS pmene,
         arg_min(coalesce(po_src, value), segnum) FILTER (WHERE target = 'lines[].purchase_order_reference') AS po,
         arg_min(value, segnum) FILTER (WHERE target = 'lines[].purchase_order_line_reference') AS zeile,
         arg_min(value, CASE concept WHEN 'despatch_advice_reference' THEN 0 ELSE 1 END * 1000000 + segnum)
           FILTER (WHERE target = 'lines[].despatch_advice_reference') AS despatch,
         arg_min({'category': vcat, 'rate': vrate}, segnum) FILTER (WHERE segnam = 'E1EDP04') AS vat,
         arg_min(value, CASE concept WHEN 'seller_item_id' THEN 0 ELSE 1 END * 1000000 + segnum)
           FILTER (WHERE segnam = 'E1EDP19' AND field_name = 'KTEXT') AS ktext,
         arg_min(value, (psgnum, segnum)) FILTER (WHERE segnam = 'E1EDPT2' AND field_name = 'TDLINE') AS tdline,
         arg_min(value, segnum) FILTER (WHERE target = 'lines[].item.seller_item_id') AS seller_item_id,
         arg_min(value, segnum) FILTER (WHERE target = 'lines[].item.buyer_item_id') AS buyer_item_id,
         arg_min(value, segnum) FILTER (WHERE target = 'lines[].item.standard_id') AS gtin
  -- a line's VAT rate is read also when its category is not known (mapping.missing at 0 %)
  FROM (SELECT * FROM __erpl_edi_u AS u UNION ALL BY NAME
        SELECT * FROM __erpl_edi_f AS f WHERE segnam = 'E1EDP04' AND code IN ('mapping.missing', 'mapping.ambiguous') AND field_name IN ('MWSKZ', 'MSATZ'))
  WHERE item IS NOT NULL
  GROUP BY __f, document_key, item),
-- the PO item rule (decision 3): as_is, po_dot_item or lookup
__erpl_edi_pir AS (SELECT any_value(target) FILTER (WHERE source = '*') AS rule FROM __erpl_edi_rm AS rm WHERE kind = 'po_item_rule'),
__erpl_edi_lines AS (
  SELECT __f, document_key,
         list({'id': id, 'parent_line_id': uepos, 'notes': NULL::STRUCT(subject_code VARCHAR, "text" VARCHAR)[],
               'quantity': CAST(quantity AS DECIMAL(19, 6)), 'unit': unit, 'net_amount': CAST(net_amount AS DECIMAL(19, 4)),
               'purchase_order_reference': po,
               'purchase_order_line_reference': CASE coalesce((SELECT rule FROM __erpl_edi_pir AS pir), 'as_is')
                                                  WHEN 'po_dot_item' THEN po || '.' || zeile
                                                  WHEN 'lookup' THEN (SELECT any_value(source) FROM __erpl_edi_rm AS rm WHERE kind = 'po_item' AND target = zeile)
                                                  ELSE zeile END,
               'despatch_advice_reference': despatch, 'buyer_accounting_reference': NULL::VARCHAR,
               'invoiced_object': NULL::STRUCT(scheme VARCHAR, id VARCHAR), 'period_start': NULL::DATE, 'period_end': NULL::DATE,
               'price': {'net': CAST(coalesce(vprei, net_amount) AS DECIMAL(28, 10)), 'gross': NULL::DECIMAL(28, 10), 'discount': NULL::DECIMAL(28, 10),
                         'base_quantity': CAST(CASE WHEN vprei IS NOT NULL THEN peinh ELSE quantity END AS DECIMAL(19, 6)),
                         'base_unit': coalesce(pmene, unit)},
               'vat': CASE WHEN vat.category IS NOT NULL OR vat.rate IS NOT NULL THEN {'category': vat.category, 'rate': CAST(vat.rate AS DECIMAL(7, 4))} END,
               'item': {'name': coalesce(ktext, tdline), 'description': NULL::VARCHAR, 'seller_item_id': seller_item_id,
                        'buyer_item_id': buyer_item_id,
                        'standard_id': CASE WHEN gtin IS NOT NULL THEN {'scheme': '0160', 'id': gtin} END}} ORDER BY item) AS lines,
         CAST(sum(net_amount) FILTER (WHERE uepos IS NULL) AS DECIMAL(19, 4)) AS line_net
  FROM __erpl_edi_li AS li GROUP BY __f, document_key),
-- E1EDK04: one VAT row per record; the taxable amount from the lines and allowances/charges of the category and rate
__erpl_edi_vb0 AS (
  SELECT __f, document_key, segnum, any_value(vcat) AS category, any_value(vrate) AS rate,
         max(num) FILTER (WHERE field_name = 'MWSBT' AND code IS NULL) AS tax
  FROM __erpl_edi_f AS f WHERE segnam = 'E1EDK04' AND coalesce(code, '') <> 'map.other_tax' AND NOT EXISTS (
    SELECT 1 FROM __erpl_edi_f o WHERE o.__f = f.__f AND o.document_key = f.document_key AND o.segnum = f.segnum AND o.code = 'map.other_tax')
  GROUP BY __f, document_key, segnum),
__erpl_edi_vb AS (
  SELECT v.__f, v.document_key,
         list({'category': v.category, 'rate': CAST(v.rate AS DECIMAL(7, 4)),
               -- the lines and the allowances/charges of the category and rate; either may have none (a charge-only
               -- category), NULL only when both have none
               'taxable': CAST(list_sum([(SELECT sum(l.net_amount) FROM __erpl_edi_li l WHERE l.__f = v.__f AND l.document_key = v.document_key AND l.uepos IS NULL
                                            AND l.vat.category IS NOT DISTINCT FROM v.category AND l.vat.rate = v.rate),
                                         (SELECT sum(CASE WHEN a.is_charge THEN a.amount ELSE -a.amount END)
                                          FROM __erpl_edi_ac AS ac, unnest(ac.acs) AS t(a) WHERE ac.__f = v.__f AND ac.document_key = v.document_key
                                            AND a.vat_category IS NOT DISTINCT FROM v.category AND a.vat_rate = v.rate)]) AS DECIMAL(19, 4)),
               'tax': CAST(v.tax AS DECIMAL(19, 4)), 'exemption_reason': NULL::VARCHAR, 'exemption_code': NULL::VARCHAR} ORDER BY v.segnum) AS vat_breakdown
  FROM __erpl_edi_vb0 v GROUP BY v.__f, v.document_key),
-- E1EDS01 by SUMID
__erpl_edi_tot AS (
  SELECT __f, document_key,
         arg_min(num, segnum) FILTER (WHERE target = 'totals.tax_exclusive') AS tax_exclusive,
         arg_min(loc, segnum) FILTER (WHERE target = 'totals.tax_exclusive') AS tax_exclusive_loc,
         arg_min(num, segnum) FILTER (WHERE target = 'totals.tax') AS tax,
         arg_min(loc, segnum) FILTER (WHERE target = 'totals.tax') AS tax_loc,
         arg_min(num, segnum) FILTER (WHERE target = 'totals.tax_inclusive') AS tax_inclusive,
         arg_min(loc, segnum) FILTER (WHERE target = 'totals.tax_inclusive') AS tax_inclusive_loc
  FROM __erpl_edi_u AS u WHERE segnam = 'E1EDS01' GROUP BY __f, document_key),
__erpl_edi_pm AS (SELECT any_value(target) AS means FROM __erpl_edi_rm AS rm WHERE kind = 'payment_means' AND source = '*'),
-- everything per document
__erpl_edi_d AS (
  SELECT docs.*, h.* EXCLUDE (__f, document_key), terms.* EXCLUDE (__f, document_key),
         s.party AS seller, b.party AS buyer, w.party AS delivery_party,
         acc.accounts, notes.notes, ac.acs, lines.lines, lines.line_net, vb.vat_breakdown, tot.* EXCLUDE (__f, document_key),
         CAST((SELECT sum(a.amount) FROM unnest(ac.acs) AS t(a) WHERE NOT a.is_charge) AS DECIMAL(19, 4)) AS allowances,
         CAST((SELECT sum(a.amount) FROM unnest(ac.acs) AS t(a) WHERE a.is_charge) AS DECIMAL(19, 4)) AS charges,
         (SELECT sum(v.tax) FROM unnest(vb.vat_breakdown) AS t(v)) AS vat_tax,
         -- decision 6: 028, else the baseline date (024, else the issue date) plus the net days
         coalesce(h.baseline, h.issue_date) + terms.net_days AS due_calc,
         coalesce(docs.mestyp, '') = 'INVOIC' AND coalesce(docs.idoctyp, '') = 'INVOIC02' AS is_invoice
  FROM __erpl_edi_docs AS docs
  LEFT JOIN __erpl_edi_h AS h USING (__f, document_key) LEFT JOIN __erpl_edi_terms AS terms USING (__f, document_key)
  LEFT JOIN __erpl_edi_pp s ON s.__f = docs.__f AND s.document_key = docs.document_key AND s.prole = 'seller'
  LEFT JOIN __erpl_edi_pp b ON b.__f = docs.__f AND b.document_key = docs.document_key AND b.prole = 'buyer'
  LEFT JOIN __erpl_edi_pp w ON w.__f = docs.__f AND w.document_key = docs.document_key AND w.prole = 'delivery'
  LEFT JOIN __erpl_edi_acc AS acc USING (__f, document_key) LEFT JOIN __erpl_edi_notes AS notes USING (__f, document_key) LEFT JOIN __erpl_edi_ac AS ac USING (__f, document_key)
  LEFT JOIN __erpl_edi_lines AS lines USING (__f, document_key) LEFT JOIN __erpl_edi_vb AS vb USING (__f, document_key) LEFT JOIN __erpl_edi_tot AS tot USING (__f, document_key)),
-- the warnings of the fields: map.not_carried and map.other_tax folded per segment and qualifier with a count
-- (guide 03), the others one per field
__erpl_edi_fw AS (
  SELECT __f, document_key, severity, code AS rule,
         min_by(loc_r, segnum * 1000 + coalesce(field_pos, 0)) AS location,
         CASE WHEN fold THEN
           CASE WHEN whole AND bool_and(generic_nc) THEN min_by(loc_r, segnum * 1000 + coalesce(field_pos, 0)) || ' has no place in the invoice columns'
                WHEN whole THEN min_by(message, segnum * 1000 + coalesce(field_pos, 0))
                ELSE min_by(loc_r, segnum * 1000 + coalesce(field_pos, 0)) || ': ' || string_agg(DISTINCT field_name, ', ' ORDER BY field_name)
                     || CASE WHEN code = 'map.other_tax' THEN ' of a tax that is not VAT, not in the VAT columns'
                             WHEN count(DISTINCT field_name) = 1 THEN ' has no place in the invoice columns'
                             ELSE ' have no place in the invoice columns' END END
           || CASE WHEN count(DISTINCT segnum) > 1 THEN ' (' || count(DISTINCT segnum) || ' records)' ELSE '' END
         ELSE min_by(message, segnum * 1000 + coalesce(field_pos, 0)) END AS message,
         min(segnum) AS ord
  FROM (SELECT *,
               CASE WHEN NOT fold THEN loc
                    WHEN code = 'map.other_tax' AND txjcd IS NOT NULL
)SQL"
	    + R"SQL(                    THEN 'segnum ' || segnum || ' ' || segnam || coalesce('+' || nullif(qualifier, ''), '') || ' TXJCD'
                    WHEN whole THEN 'segnum ' || segnum || ' ' || segnam || coalesce('+' || nullif(qualifier, ''), '')
                    ELSE loc END AS loc_r,
               CASE WHEN fold THEN segnam || '|' || coalesce(qualifier, '') || '|' || whole ELSE loc END AS grp
        FROM (SELECT *, code IN ('map.not_carried', 'map.other_tax') AS fold,
                     -- every field of the record has one code: the record is not read at all
                     min(coalesce(code, '')) OVER (PARTITION BY __f, document_key, segnum)
                       = max(coalesce(code, '')) OVER (PARTITION BY __f, document_key, segnum) AS whole
              -- a blank record (one row without a field) is kept in the fields, nothing to warn about
              FROM __erpl_edi_f AS f WHERE segnam <> 'EDI_DC40' AND (field_name IS NOT NULL OR unknown)
                AND (__f, document_key) IN (SELECT (__f, document_key) FROM __erpl_edi_docs AS docs WHERE mestyp = 'INVOIC' AND idoctyp = 'INVOIC02')) f
        WHERE code IS NOT NULL)
  GROUP BY __f, document_key, severity, code, grp, fold, whole),
-- the checks of the whole document (decision 10)
__erpl_edi_dw AS (
  SELECT __f, document_key, 'warning' AS severity, 'map.totals' AS rule, tax_exclusive_loc AS location,
         'the lines add up to ' || __erpl_edi_num(line_net) || coalesce(' less allowances ' || __erpl_edi_num(allowances), '')
         || coalesce(' plus charges ' || __erpl_edi_num(charges), '') || ', E1EDS01 010 states ' || __erpl_edi_num(tax_exclusive) AS message, 1000000 AS ord
  FROM __erpl_edi_d AS d WHERE is_invoice AND tax_exclusive IS NOT NULL AND line_net IS NOT NULL
    AND line_net - coalesce(allowances, 0) + coalesce(charges, 0) <> tax_exclusive
  UNION ALL
  SELECT __f, document_key, 'warning', 'map.totals', tax_loc,
         'the VAT of E1EDK04 adds up to ' || __erpl_edi_num(vat_tax) || ', E1EDS01 005 states ' || __erpl_edi_num(tax), 1000001
  FROM __erpl_edi_d AS d WHERE is_invoice AND tax IS NOT NULL AND vat_tax IS NOT NULL AND vat_tax <> tax
  UNION ALL
  SELECT __f, document_key, 'warning', 'map.totals', tax_inclusive_loc,
         'E1EDS01 010 ' || __erpl_edi_num(tax_exclusive) || ' plus 005 ' || __erpl_edi_num(coalesce(tax, 0)) || ' is not 011 '
         || __erpl_edi_num(tax_inclusive), 1000002
  FROM __erpl_edi_d AS d WHERE is_invoice AND tax_inclusive IS NOT NULL AND tax_exclusive IS NOT NULL AND tax_exclusive + coalesce(tax, 0) <> tax_inclusive
  UNION ALL
  SELECT __f, document_key, 'warning', 'map.due_date', due_028_loc,
         'E1EDK03 028 is ' || due_028 || ', the baseline date plus ' || net_days || ' net days (' || net_loc || ') is ' || due_calc
         || '; 028 is kept', 1000003
  FROM __erpl_edi_d AS d WHERE is_invoice AND due_028 IS NOT NULL AND due_calc IS NOT NULL AND due_028 <> due_calc
  UNION ALL
  SELECT __f, document_key, 'info', 'map.assumed', baseline_loc,
         'the cash discount days of payment.terms count from the baseline date ' || baseline || ', not from the issue date '
         || issue_date, 1000004
  FROM __erpl_edi_d AS d WHERE is_invoice AND terms IS NOT NULL AND baseline IS NOT NULL AND issue_date IS NOT NULL AND baseline <> issue_date
  UNION ALL
  SELECT __f, document_key, 'warning', 'map.missing', m.col, 'the IDoc has no ' || m.what, 1000010 + m.n
  FROM __erpl_edi_d AS d, unnest([{'n': 1, 'col': 'number', 'what': 'invoice number (E1EDK02 009 or E1EDK01 BELNR)', 'miss': number IS NULL},
                  {'n': 2, 'col': 'issue_date', 'what': 'issue date (E1EDK03 012 or 026, or E1EDK02 009 DATUM)', 'miss': issue_date IS NULL},
                  {'n': 3, 'col': 'currency', 'what': 'currency (E1EDK01 CURCY)', 'miss': currency IS NULL},
                  {'n': 4, 'col': 'seller', 'what': 'seller (E1EDKA1 of the seller role)', 'miss': seller IS NULL},
                  {'n': 5, 'col': 'buyer', 'what': 'buyer (E1EDKA1 of the buyer role)', 'miss': buyer IS NULL},
                  {'n': 6, 'col': 'lines', 'what': 'line (E1EDP01)', 'miss': lines IS NULL},
                  {'n': 7, 'col': 'totals.tax_inclusive', 'what': 'gross total (E1EDS01 011)', 'miss': tax_inclusive IS NULL}]) AS t(m)
  WHERE is_invoice AND m.miss
  UNION ALL
  SELECT __f, document_key, 'warning', 'read.not_an_invoice', 'control IDOCTYP',
         'the IDoc has message type ' || coalesce(mestyp, '?') || ' and IDoc type ' || coalesce(idoctyp, '?')
         || ', not INVOIC and INVOIC02: read it with the reader of its type', 0
  FROM __erpl_edi_d AS d WHERE NOT is_invoice),
__erpl_edi_w AS (
  SELECT __f, document_key,
         list({'kind': CASE WHEN rule = 'read.not_an_invoice' THEN 'parse' ELSE 'mapping' END, 'severity': severity, 'rule': rule,
               'location': location, 'message': message} ORDER BY ord, rule, location) AS warnings
  FROM (SELECT * FROM __erpl_edi_fw AS fw UNION ALL BY NAME SELECT * FROM __erpl_edi_dw AS dw)
  GROUP BY __f, document_key)
-- read_invoice's empty relation first: its column order and struct field order win
SELECT * FROM read_invoice([]::VARCHAR[], allow_empty := true)
UNION ALL BY NAME
SELECT * FROM (
  SELECT d.filename,
         CAST(dense_rank() OVER (PARTITION BY d.__f ORDER BY d.document_key) - 1 AS BIGINT) AS document_index,
         CASE WHEN NOT d.is_invoice THEN 'not_an_invoice'
              WHEN len(list_filter(w.warnings, lambda x: x.severity <> 'info')) > 0 THEN 'warning' ELSE 'ok' END AS status,
         'idoc' AS format, d.idoctyp AS syntax, d.docrel AS version, nullif(d.cimtyp, '') AS profile,
         CASE WHEN d.is_invoice THEN d.type_code END AS type_code,
         CASE WHEN d.is_invoice THEN d.number END AS number,
         CASE WHEN d.is_invoice THEN d.issue_date END AS issue_date,
         CASE WHEN d.is_invoice THEN coalesce(d.due_028, d.due_calc) END AS due_date,
         CASE WHEN d.is_invoice THEN d.currency END AS currency,
         CASE WHEN d.is_invoice THEN d.purchase_order_reference END AS purchase_order_reference,
         CASE WHEN d.is_invoice THEN d.sales_order_reference END AS sales_order_reference,
         CASE WHEN d.is_invoice THEN d.despatch_advice_reference END AS despatch_advice_reference,
         CASE WHEN d.is_invoice THEN d.notes END AS notes,
         CASE WHEN d.is_invoice AND d.seller IS NOT NULL THEN struct_update(d.seller, vat_id := coalesce(d.seller.vat_id, d.seller_vat)) END AS seller,
         CASE WHEN d.is_invoice AND d.buyer IS NOT NULL THEN struct_update(d.buyer, vat_id := coalesce(d.buyer.vat_id, d.buyer_vat)) END AS buyer,
         CASE WHEN d.is_invoice AND (d.delivery_party IS NOT NULL OR d.delivery_date IS NOT NULL)
              THEN {'party': d.delivery_party, 'date': d.delivery_date} END AS delivery,
         CASE WHEN d.is_invoice AND (d.accounts IS NOT NULL OR d.terms IS NOT NULL)
              THEN {'means_code': CASE WHEN d.accounts IS NOT NULL THEN (SELECT means FROM __erpl_edi_pm AS pm) END, 'accounts': d.accounts, 'terms': d.terms} END AS payment,
         CASE WHEN d.is_invoice THEN d.acs END AS allowances_charges,
         CASE WHEN d.is_invoice THEN d.vat_breakdown END AS vat_breakdown,
         CASE WHEN d.is_invoice THEN {'line_net': d.line_net, 'allowances': d.allowances, 'charges': d.charges,
                                      'tax_exclusive': CAST(d.tax_exclusive AS DECIMAL(19, 4)), 'tax': CAST(d.tax AS DECIMAL(19, 4)),
                                      'tax_inclusive': CAST(d.tax_inclusive AS DECIMAL(19, 4)),
                                      'payable': CAST(d.tax_inclusive AS DECIMAL(19, 4))} END AS totals,
         CASE WHEN d.is_invoice THEN d.lines END AS lines,
         {'sender': {'scheme': d.sndprt, 'id': d.sndprn}, 'receiver': {'scheme': d.rcvprt, 'id': d.rcvprn},
          'control_reference': d.docnum,
          'prepared_at': TRY_CAST(TRY_STRPTIME(d.credat || coalesce(d.cretim, '000000'), '%Y%m%d%H%M%S') AS TIMESTAMP),
          'test': coalesce(d.test, '') = 'X'} AS envelope,
         coalesce(w.warnings, []) AS warnings
  FROM __erpl_edi_d AS d LEFT JOIN __erpl_edi_w AS w USING (__f, document_key))
)SQL";
	return sql;
}

const char *PUBLIC_TO_INVOICE_SQL = R"SQL(
SELECT t.* FROM __erpl_edi_require_extension('erpl_idoc', 'invoic02_to_invoice', min_version := ')SQL" ERPL_EDI_IDOC_MIN_VERSION R"SQL('),
     __erpl_edi_invoic02_to_invoice(idocs, dict, mapping, encoding, ignore_errors, allow_empty) AS t
)SQL";

const char *PUBLIC_FIELDS_SQL = R"SQL(
SELECT t.filename, t.document_key,
       -- invoic02_to_invoice's document_index: join the two on (filename, document_index)
       CAST(dense_rank() OVER (PARTITION BY t.__f ORDER BY t.document_key) - 1 AS BIGINT) AS document_index,
       t.docnum, t.segnum, t.psgnum, t.segnam, t.qualifier, t.field_name, t.value, t.target,
       t.severity, t.code, t.kind, t.source, t.message
FROM __erpl_edi_require_extension('erpl_idoc', 'invoic02_to_invoice_fields', min_version := ')SQL" ERPL_EDI_IDOC_MIN_VERSION R"SQL('),
     __erpl_edi_invoic02_reverse(idocs, dict, mapping, encoding, ignore_errors, allow_empty) AS t
ORDER BY t.filename, t.document_key, t.segnum NULLS FIRST, t.field_pos, t.field_name
)SQL";

} // namespace

void RegisterIdocReverseFunctions(ExtensionLoader &loader) {
	for (idx_t i = 0; REVERSE_HELPER_MACROS[i].name != nullptr; i++) {
		auto info = DefaultFunctionGenerator::CreateInternalMacroInfo(REVERSE_HELPER_MACROS[i]);
		loader.RegisterFunction(*info);
	}
	RegisterIdocTableMacro(loader, "invoic02_field_contract", {}, {}, ContractSql().c_str(),
	                       "The INVOIC02 field contract of both directions: one row per segment, qualifier concept and "
	                       "field with the invoice column it fills (target), the EN 16931 term (bt), the direction "
	                       "(both, out: written by invoice_to_invoic02; in: read by invoic02_to_invoice) and the value "
	                       "rule (text, decimal, date, code:<mapping kind>, derived). Needs no erpl_idoc.",
	                       "SELECT segnam, qualifier_source, field_name, target, direction FROM invoic02_field_contract()");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_reverse",
	                       {"idocs", "dict", "mapping", "encoding", "ignore_errors", "allow_empty"}, {}, ReverseSql().c_str(),
	                       "Internal to invoic02_to_invoice; may change without notice. The fields of INVOIC02 records "
	                       "with their target or code.",
	                       "SELECT * FROM __erpl_edi_invoic02_reverse('in.idoc', 'invoic02.dict.csv', NULL, 'utf-8', false, false)");
	RegisterIdocTableMacro(loader, "__erpl_edi_invoic02_to_invoice",
	                       {"idocs", "dict", "mapping", "encoding", "ignore_errors", "allow_empty"}, {}, ToInvoiceSql().c_str(),
	                       "Internal to invoic02_to_invoice; may change without notice.",
	                       "SELECT * FROM __erpl_edi_invoic02_to_invoice('in.idoc', 'invoic02.dict.csv', NULL, 'utf-8', false, false)");
	RegisterIdocTableMacro(loader, "invoic02_to_invoice", {"idocs", "dict"},
	                       {{"mapping", "NULL"}, {"encoding", "'utf-8'"}, {"ignore_errors", "false"}, {"allow_empty", "false"}},
	                       PUBLIC_TO_INVOICE_SQL,
	                       "INVOIC02 IDocs as invoices, in read_invoice's columns: one row per IDoc of the files (a path, "
	                       "glob or list), a table or view of records (sap_idoc_read_raw's columns), or a query in "
	                       "parentheses. Qualifiers and codes are read back through the mapping's in and both rows; what "
	                       "the columns cannot hold is a map.not_carried note naming the record (segnum N SEG+QUAL FIELD). "
	                       "ignore_errors := true is lenient reading (erpl_idoc's lenient: the complete records of a "
	                       "damaged file), not a per-file error row: a file it cannot frame, such as one under 524 bytes, "
	                       "still stops the batch. Needs the erpl_idoc extension.",
	                       "SELECT number, issue_date, seller.name, totals.payable, status FROM "
	                       "invoic02_to_invoice('inbox/*.idoc', 'invoic02.dict.csv')");
	RegisterIdocTableMacro(loader, "invoic02_to_invoice_fields", {"idocs", "dict"},
	                       {{"mapping", "NULL"}, {"encoding", "'utf-8'"}, {"ignore_errors", "false"}, {"allow_empty", "false"}},
	                       PUBLIC_FIELDS_SQL,
	                       "What invoic02_to_invoice reads from INVOIC02 IDocs, field by field: one row per non-blank "
	                       "field of every record (and one per record of a segment the dictionary does not know, or with "
	                       "every field blank), with invoic02_to_invoice's document_index, the invoice column it fills "
	                       "(target) or why it does not (code, severity, message), and the mapping row it was read "
	                       "through (kind, source). ignore_errors as in invoic02_to_invoice. Needs the erpl_idoc "
	                       "extension.",
	                       "SELECT segnum, segnam, qualifier, field_name, value, target, code FROM "
	                       "invoic02_to_invoice_fields('in.idoc', 'invoic02.dict.csv')");
}

} // namespace duckdb
