#include "edi_types.hpp"

#include "duckdb/common/exception.hpp"
#include "duckdb/common/string_util.hpp"

// What each path of the invoice model means: EN 16931 business terms, cardinality and a description.
// test/sql/model.test checks that every path of edi_invoice has exactly one entry here, and the terms
// against the independent list in codegen/golden_terms.py.

namespace duckdb {

namespace {

struct Entry {
	const char *path;
	const char *terms; // space separated; "" = not in EN 16931
	const char *cardinality;
	const char *description;
};

const Entry ENTRIES[] = {
    {"specification_id", "BT-24", "1..1", "Rules the invoice says it follows, e.g. XRechnung 3.0 or Factur-X EN16931"},
    {"business_process", "BT-23", "0..1", "Business process the invoice belongs to, e.g. the Peppol billing process"},
    {"type_code", "BT-3", "1..1", "UNTDID 1001 document type: 380 invoice, 381 credit note, 384 corrected invoice, 389 self-billed, 326 partial"},
    {"number", "BT-1", "1..1", "Invoice number given by the seller"},
    {"issue_date", "BT-2", "1..1", "Invoice date"},
    {"due_date", "BT-9", "0..1", "Date by which payment is due. Often missing; see payment.terms"},
    {"tax_point_date", "BT-7", "0..1", "Date on which the VAT becomes accountable, if it is not the invoice date"},
    {"tax_point_code", "BT-8", "0..1", "Event that makes the VAT accountable: 3 invoice date, 35 delivery date, 432 payment date"},
    {"period_start", "BT-73", "0..1", "First day of the billing period, e.g. of a rent or telephone invoice"},
    {"period_end", "BT-74", "0..1", "Last day of the billing period"},
    {"currency", "BT-5", "1..1", "Currency of all amounts except totals.tax_in_tax_currency"},
    {"tax_currency", "BT-6", "0..1", "Currency in which the VAT is accounted for, if different"},
    {"buyer_reference", "BT-10", "0..1", "Reference the buyer asked for; for German public buyers the Leitweg-ID"},
    {"purchase_order_reference", "BT-13", "0..1", "Purchase order number (PO, order number) of the buyer"},
    {"sales_order_reference", "BT-14", "0..1", "Number of the seller's sales order"},
    {"contract_reference", "BT-12", "0..1", "Contract number"},
    {"project_reference", "BT-11", "0..1", "Project number"},
    {"tender_reference", "BT-17", "0..1", "Call for tenders or lot the invoice relates to"},
    {"despatch_advice_reference", "BT-16", "0..1", "Delivery note number (Lieferschein)"},
    {"receiving_advice_reference", "BT-15", "0..1", "Goods receipt number"},
    {"buyer_accounting_reference", "BT-19", "0..1", "Where the buyer wants the invoice booked, e.g. cost centre (Kostenstelle) or account"},
    {"invoiced_object", "", "0..1", "What the invoice is about, e.g. a meter, a vehicle or a subscription"},
    {"invoiced_object.scheme", "BT-18-1", "0..1", "UNTDID 1153 code that says what kind of identifier it is"},
    {"invoiced_object.id", "BT-18", "0..1", "Identifier of the invoiced object"},
    {"preceding_invoices[]", "BG-3", "0..n", "Earlier invoices this one corrects or settles"},
    {"preceding_invoices[].number", "BT-25", "1..1", "Number of the earlier invoice"},
    {"preceding_invoices[].issue_date", "BT-26", "0..1", "Date of the earlier invoice"},
    {"notes[]", "BG-1", "0..n", "Free text of the invoice"},
    {"notes[].subject_code", "BT-21", "0..1", "UNTDID 4451 code for the subject of the note, e.g. REG for legal information"},
    {"notes[].text", "BT-22", "1..1", "Text of the note"},
    {"seller", "BG-4", "1..1", "The supplier"},
    {"buyer", "BG-7", "1..1", "The customer"},
    {"payee", "BG-10", "0..1", "Who receives the payment, if it is not the seller, e.g. a factoring company"},
    {"tax_representative", "BG-11", "0..1", "Tax representative of the seller"},
    {"other_parties[]", "", "0..n", "Parties in a role EN 16931 does not have (from EXTENDED invoices)"},
    {"other_parties[].role", "", "1..1", "UNTDID 3035 code: II issuer of the invoice, IV recipient of the invoice, PR payer"},
    {"other_parties[].party", "", "1..1", "The party"},
    {"delivery", "BG-13", "0..1", "Where and when the goods or services were delivered"},
    {"delivery.party", "", "0..1", "Recipient and place of delivery"},
    {"delivery.date", "BT-72", "0..1", "Date of the delivery"},
    {"payment", "BG-16", "0..1", "How to pay"},
    {"payment.means_code", "BT-81", "1..1", "UNTDID 4461 payment means: 58 SEPA transfer, 30 transfer, 59 SEPA direct debit, 48 card"},
    {"payment.means_text", "BT-82", "0..1", "Payment means as text"},
    {"payment.reference", "BT-83", "0..1", "Reference to quote in the payment (remittance information)"},
    {"payment.accounts[]", "BG-17", "0..n", "Accounts to pay to"},
    {"payment.accounts[].iban", "BT-84", "0..1", "IBAN as written, also with spaces: compare replace(iban, ' ', ''). UBL does not mark IBANs, so any value that looks like one is here"},
    {"payment.accounts[].account_number", "BT-84", "0..1", "Account number that is not an IBAN"},
    {"payment.accounts[].bic", "BT-86", "0..1", "BIC or other identifier of the bank"},
    {"payment.accounts[].name", "BT-85", "0..1", "Account holder"},
    {"payment.card", "BG-18", "0..1", "Card the invoice was paid with"},
    {"payment.card.masked_number", "BT-87", "1..1", "Last digits of the card number as written. A full card number is cut to the last four digits"},
    {"payment.card.holder", "BT-88", "0..1", "Card holder"},
    {"payment.mandate", "BG-19", "0..1", "Direct debit"},
    {"payment.mandate.reference", "BT-89", "0..1", "Mandate reference"},
    {"payment.mandate.creditor_id", "BT-90", "0..1", "SEPA creditor identifier of the seller or payee"},
    {"payment.mandate.debtor_account", "BT-91", "0..1", "Account that is debited, usually an IBAN"},
    {"payment.terms", "BT-20", "0..1", "Payment terms as text, including cash discounts (Skonto)"},
    {"allowances_charges[]", "BG-20 BG-21", "0..n", "Allowances and charges on the whole invoice"},
    {"allowances_charges[].is_charge", "", "1..1", "true for a charge, false for an allowance"},
    {"allowances_charges[].amount", "BT-92 BT-99", "1..1", "Amount without VAT, always positive"},
    {"allowances_charges[].base_amount", "BT-93 BT-100", "0..1", "Amount the percentage applies to"},
    {"allowances_charges[].percent", "BT-94 BT-101", "0..1", "Percentage"},
    {"allowances_charges[].reason", "BT-97 BT-104", "0..1", "Reason as text"},
    {"allowances_charges[].reason_code", "BT-98 BT-105", "0..1", "Reason as code: UNTDID 5189 for allowances, 7161 for charges"},
    {"allowances_charges[].vat_category", "BT-95 BT-102", "1..1", "VAT category, see vat_breakdown[].category"},
    {"allowances_charges[].vat_rate", "BT-96 BT-103", "0..1", "VAT rate in percent"},
    {"vat_breakdown[]", "BG-23", "1..n", "VAT per category and rate"},
    {"vat_breakdown[].category", "BT-118", "1..1", "S standard, Z zero rated, E exempt, AE reverse charge, K intra-community, G export, O not subject to VAT"},
    {"vat_breakdown[].rate", "BT-119", "0..1", "VAT rate in percent"},
    {"vat_breakdown[].taxable", "BT-116", "1..1", "Amount the VAT is calculated on"},
    {"vat_breakdown[].tax", "BT-117", "1..1", "VAT amount"},
    {"vat_breakdown[].exemption_reason", "BT-120", "0..1", "Why no VAT is charged"},
    {"vat_breakdown[].exemption_code", "BT-121", "0..1", "VATEX code for why no VAT is charged"},
    {"totals", "BG-22", "1..1", "Totals as stated in the invoice, not recalculated"},
    {"totals.line_net", "BT-106", "1..1", "Sum of the line net amounts"},
    {"totals.allowances", "BT-107", "0..1", "Sum of the allowances on the whole invoice"},
    {"totals.charges", "BT-108", "0..1", "Sum of the charges on the whole invoice"},
    {"totals.tax_exclusive", "BT-109", "1..1", "Invoice total without VAT"},
    {"totals.tax", "BT-110", "0..1", "Total VAT"},
    {"totals.tax_in_tax_currency", "BT-111", "0..1", "Total VAT in tax_currency"},
    {"totals.tax_inclusive", "BT-112", "1..1", "Invoice total with VAT"},
    {"totals.prepaid", "BT-113", "0..1", "Amount already paid"},
    {"totals.rounding", "BT-114", "0..1", "Rounding of the amount due"},
    {"totals.payable", "BT-115", "1..1", "Amount due for payment"},
    {"lines[]", "BG-25", "1..n", "Invoice lines"},
    {"lines[].id", "BT-126", "1..1", "Line number"},
    {"lines[].parent_line_id", "", "0..1", "Line this sub-line belongs to. Count only lines without a parent when summing net_amount"},
    {"lines[].notes[]", "", "0..n", "Free text of the line. EN 16931 allows one note, without a subject code"},
    {"lines[].notes[].subject_code", "", "0..1", "UNTDID 4451 code for the subject of the note"},
    {"lines[].notes[].text", "BT-127", "0..1", "Text of the note"},
    {"lines[].quantity", "BT-129", "1..1", "Invoiced quantity"},
    {"lines[].unit", "BT-130", "1..1", "Unit of measure, UN/ECE Rec 20: C62 or H87 piece, KGM kilogram, HUR hour"},
    {"lines[].net_amount", "BT-131", "1..1", "Line total without VAT, after allowances and charges of the line"},
    {"lines[].purchase_order_reference", "", "0..1", "Purchase order of this line, if the invoice covers several orders"},
    {"lines[].purchase_order_line_reference", "BT-132", "0..1", "Item of the purchase order"},
    {"lines[].despatch_advice_reference", "", "0..1", "Delivery note of this line, if the invoice covers several deliveries"},
    {"lines[].buyer_accounting_reference", "BT-133", "0..1", "Where the buyer wants the line booked, e.g. cost centre (Kostenstelle) or account"},
    {"lines[].invoiced_object", "", "0..1", "What the line is about, e.g. a meter or a vehicle"},
    {"lines[].invoiced_object.scheme", "BT-128-1", "0..1", "UNTDID 1153 code that says what kind of identifier it is"},
    {"lines[].invoiced_object.id", "BT-128", "0..1", "Identifier of the invoiced object"},
    {"lines[].period_start", "BT-134", "0..1", "First day of the billing period of the line"},
    {"lines[].period_end", "BT-135", "0..1", "Last day of the billing period of the line"},
    {"lines[].price", "BG-29", "1..1", "Price of the item, without VAT"},
    {"lines[].price.net", "BT-146", "1..1", "Price after the discount, for base_quantity units"},
    {"lines[].price.gross", "BT-148", "0..1", "Price before the discount, still without VAT"},
    {"lines[].price.discount", "BT-147", "0..1", "Discount on the gross price"},
    {"lines[].price.base_quantity", "BT-149", "0..1", "Number of units the price is for; NULL means 1"},
    {"lines[].price.base_unit", "BT-150", "0..1", "Unit of base_quantity"},
    {"lines[].vat", "BG-30", "1..1", "VAT of the line"},
    {"lines[].vat.category", "BT-151", "1..1", "VAT category, see vat_breakdown[].category"},
    {"lines[].vat.rate", "BT-152", "0..1", "VAT rate in percent"},
    {"lines[].item", "BG-31", "1..1", "What was sold"},
    {"lines[].item.name", "BT-153", "1..1", "Name of the item"},
    {"lines[].item.description", "BT-154", "0..1", "Description of the item"},
    {"lines[].item.seller_item_id", "BT-155", "0..1", "Article number of the seller"},
    {"lines[].item.buyer_item_id", "BT-156", "0..1", "Article number of the buyer"},
    {"lines[].item.standard_id", "", "0..1", "Standard article number, e.g. a GTIN"},
    {"lines[].item.standard_id.scheme", "BT-157-1", "1..1", "ISO/IEC 6523 scheme, 0160 for GTIN"},
    {"lines[].item.standard_id.id", "BT-157", "0..1", "The number"},
    {"lines[].item.origin_country", "BT-159", "0..1", "Country of origin, ISO 3166-1 alpha-2"},
    {"lines[].item.classifications[]", "", "0..n", "Classifications, e.g. a customs tariff number, CPV or UNSPSC"},
    {"lines[].item.classifications[].scheme", "BT-158-1", "1..1", "UNTDID 7143 code of the classification, e.g. HS or STI"},
    {"lines[].item.classifications[].version", "BT-158-2", "0..1", "Version of the classification"},
    {"lines[].item.classifications[].id", "BT-158", "1..1", "Class of the item"},
    {"lines[].item.attributes[]", "BG-32", "0..n", "Properties of the item"},
    {"lines[].item.attributes[].name", "BT-160", "1..1", "Name of the property, e.g. colour"},
    {"lines[].item.attributes[].value", "BT-161", "1..1", "Value of the property"},
    {"lines[].allowances_charges[]", "BG-27 BG-28", "0..n", "Allowances and charges on the line, already part of net_amount"},
    {"lines[].allowances_charges[].is_charge", "", "1..1", "true for a charge, false for an allowance"},
    {"lines[].allowances_charges[].amount", "BT-136 BT-141", "1..1", "Amount without VAT, always positive"},
    {"lines[].allowances_charges[].base_amount", "BT-137 BT-142", "0..1", "Amount the percentage applies to"},
    {"lines[].allowances_charges[].percent", "BT-138 BT-143", "0..1", "Percentage"},
    {"lines[].allowances_charges[].reason", "BT-139 BT-144", "0..1", "Reason as text"},
    {"lines[].allowances_charges[].reason_code", "BT-140 BT-145", "0..1", "Reason as code: UNTDID 5189 for allowances, 7161 for charges"},
    {"lines[].allowances_charges[].vat_category", "", "0..1", "Normally NULL; use lines[].vat"},
    {"lines[].allowances_charges[].vat_rate", "", "0..1", "Normally NULL; use lines[].vat"},
    {"attachments[]", "BG-24", "0..n", "Supporting documents, embedded or linked"},
    {"attachments[].id", "BT-122", "1..1", "Identifier of the document"},
    {"attachments[].description", "BT-123", "0..1", "Description of the document"},
    {"attachments[].mime", "BT-125-1", "0..1", "Media type, e.g. application/pdf"},
    {"attachments[].filename", "BT-125-2", "0..1", "File name written by the sender: untrusted, never use it as a path"},
    {"attachments[].uri", "BT-124", "0..1", "Where the document can be fetched. Written by the sender: untrusted, check it first. The extension never fetches it"},
    {"attachments[].content", "BT-125", "0..1", "The embedded file"},
    {"envelope", "", "0..1", "Sender and receiver of the transmission. NULL for XML and PDF invoices, which have no envelope"},
    {"envelope.sender", "", "0..1", "Who sent the transmission"},
    {"envelope.sender.scheme", "", "0..1", "Kind of identifier"},
    {"envelope.sender.id", "", "0..1", "Identifier of the sender"},
    {"envelope.receiver", "", "0..1", "Who the transmission is for"},
    {"envelope.receiver.scheme", "", "0..1", "Kind of identifier"},
    {"envelope.receiver.id", "", "0..1", "Identifier of the receiver"},
    {"envelope.control_reference", "", "0..1", "Number of the transmission"},
    {"envelope.prepared_at", "", "0..1", "When the transmission was prepared"},
    {"envelope.test", "", "0..1", "true for a test transmission"},
    {"preceding_invoices[].ksef_number", "", "0..1", "KSeF number of the earlier invoice (KSeF FA: NrKSeFFaKorygowanej)"},
    {"other_parties[].ksef", "", "0..1", "KSeF FA data of a Podmiot3 or PodmiotUpowazniony; NULL for other formats"},
    {"other_parties[].ksef.role_code", "", "0..1", "KSeF role code (Rola 1-11, or RolaPU for an authorised party as PU-n)"},
    {"other_parties[].ksef.role_text", "", "0..1", "KSeF role described in words (OpisRoli), when the role is RolaInna"},
    {"other_parties[].ksef.share", "", "0..1", "Share in percent, for several buyers (Udzial)"},
    {"other_parties[].ksef.customer_number", "", "0..1", "Customer number of the party at the seller (NrKlienta)"},
    {"other_parties[].ksef.buyer_id", "", "0..1", "Identifier of the party as a buyer (IDNabywcy)"},
    {"lines[].ksef", "", "0..1", "KSeF FA data of the line; NULL for other formats"},
    {"lines[].ksef.gtu", "", "0..1", "Goods and services group GTU_01 to GTU_13"},
    {"lines[].ksef.procedure", "", "0..1", "Procedure marking, e.g. WSTO_EE, IED, TT_D, B_SPV (Procedura)"},
    {"lines[].ksef.annex15", "", "0..1", "true for goods or services of annex 15 (split payment, P_12_Zal_15)"},
    {"lines[].ksef.supply", "", "0..1", "For buckets that hold goods and services: goods or services"},
    {"lines[].ksef.oss", "", "0..1", "true when the line is taxed under the OSS procedure (P_12 OSS)"},
    {"lines[].ksef.excise_amount", "", "0..1", "Excise duty in the line (KwotaAkcyzy)"},
    {"lines[].ksef.vat_amount", "", "0..1", "VAT of the line, for gross invoices (P_11Vat)"},
    {"lines[].ksef.gross_price", "", "0..1", "Unit price with VAT (P_9B)"},
    {"lines[].ksef.gross_amount", "", "0..1", "Amount of the line with VAT (P_11A)"},
    {"lines[].ksef.exchange_rate", "", "0..1", "Exchange rate of the line (KursWaluty)"},
    {"lines[].ksef.before_correction", "", "0..1", "true for a line as it was before the correction (StanPrzed); it is removed again in the line after"},
    {"ksef", "", "0..1", "KSeF FA(3) data without an EN 16931 term (ADR 0009); NULL for every other format"},
    {"ksef.kind", "", "1..1", "Kind of FA invoice (RodzajFaktury): VAT, KOR, ZAL, ROZ, UPR, KOR_ZAL, KOR_ROZ"},
    {"ksef.generated_at", "", "0..1", "When the file was generated (DataWytworzeniaFa), in UTC"},
    {"ksef.system_info", "", "0..1", "Name of the system that generated the file (SystemInfo)"},
    {"ksef.issue_place", "", "0..1", "Place of issue (P_1M)"},
    {"ksef.annotations", "", "0..1", "Annotations of the invoice (Adnotacje)"},
    {"ksef.annotations.cash_accounting", "", "0..1", "true for cash accounting, metoda kasowa (P_16)"},
    {"ksef.annotations.self_billing", "", "0..1", "true for self-billing, samofakturowanie (P_17)"},
    {"ksef.annotations.reverse_charge", "", "0..1", "true for reverse charge, odwrotne obciążenie (P_18)"},
    {"ksef.annotations.split_payment", "", "0..1", "true for the split payment mechanism, mechanizm podzielonej płatności (P_18A)"},
    {"ksef.annotations.triangular", "", "0..1", "true for a simplified triangular transaction (P_23)"},
    {"ksef.annotations.new_transport", "", "0..1", "true for an intra-EU supply of new means of transport (NoweSrodkiTransportu)"},
    {"ksef.annotations.margin_scheme", "", "0..1", "Margin scheme (PMarzy): travel, second_hand, art or antiques"},
    {"ksef.annotations.exemption_basis_act", "", "0..1", "Exemption: provision of the Polish VAT act (P_19A)"},
    {"ksef.annotations.exemption_basis_directive", "", "0..1", "Exemption: provision of Directive 2006/112/EC (P_19B)"},
    {"ksef.annotations.exemption_basis_other", "", "0..1", "Exemption: other legal basis (P_19C)"},
    {"ksef.buyer_jst", "", "0..1", "true when the buyer is a unit of local government (JST)"},
    {"ksef.buyer_vat_group", "", "0..1", "true when the buyer is a member of a VAT group (GV)"},
    {"ksef.buyer_customer_number", "", "0..1", "Customer number of the buyer at the seller (Podmiot2/NrKlienta)"},
    {"ksef.buyer_id", "", "0..1", "Identifier of the buyer (Podmiot2/IDNabywcy)"},
    {"ksef.seller_status", "", "0..1", "Status of the seller (StatusInfoPodatnika): 1 liquidation, 2 restructuring, 3 bankruptcy, 4 inheritance"},
    {"ksef.seller_eori", "", "0..1", "EORI number of the seller"},
    {"ksef.buyer_eori", "", "0..1", "EORI number of the buyer"},
    {"ksef.correction", "", "0..1", "Data of a correction invoice"},
    {"ksef.correction.reason", "", "0..1", "Reason for the correction (PrzyczynaKorekty)"},
    {"ksef.correction.type", "", "0..1", "Type of the correction (TypKorekty): 1 date of the original, 2 date of the correction, 3 other date"},
    {"ksef.correction.period", "", "0..1", "Period the discount or reduction is for (OkresFaKorygowanej)"},
    {"ksef.advance", "", "0..1", "Advance payments"},
    {"ksef.advance.invoices[]", "", "0..n", "Advance invoices a final invoice settles (FakturaZaliczkowa)"},
    {"ksef.advance.invoices[].number", "", "0..1", "Number of the advance invoice, when it was issued outside KSeF"},
    {"ksef.advance.invoices[].ksef_number", "", "0..1", "KSeF number of the advance invoice"},
    {"ksef.advance.partial[]", "", "0..n", "Partial advance payments (ZaliczkaCzesciowa)"},
    {"ksef.advance.partial[].date", "", "0..1", "Date of the advance payment"},
    {"ksef.advance.partial[].amount", "", "0..1", "Amount of the advance payment"},
    {"ksef.advance.partial[].exchange_rate", "", "0..1", "Exchange rate of the advance payment"},
    {"ksef.advance.vat[]", "", "0..n", "VAT of an advance invoice's ordered goods, per bucket"},
    {"ksef.advance.vat[].category", "", "0..1", "VAT category of the bucket"},
    {"ksef.advance.vat[].rate", "", "0..1", "VAT rate of the bucket"},
    {"ksef.advance.vat[].taxable", "", "0..1", "Taxable amount of the bucket"},
    {"ksef.advance.vat[].tax", "", "0..1", "VAT of the bucket"},
    {"ksef.remaining[]", "", "0..n", "Final invoice (ROZ): the amounts still to pay, per bucket (P_13_x and P_14_x)"},
    {"ksef.remaining[].category", "", "0..1", "VAT category of the bucket"},
    {"ksef.remaining[].rate", "", "0..1", "VAT rate of the bucket"},
    {"ksef.remaining[].taxable", "", "0..1", "Taxable amount still to pay"},
    {"ksef.remaining[].tax", "", "0..1", "VAT still to pay"},
    {"ksef.payment", "", "0..1", "KSeF payment data without an EN 16931 term"},
    {"ksef.payment.paid", "", "0..1", "true when the invoice is paid (Zaplacono)"},
    {"ksef.payment.paid_date", "", "0..1", "Date of payment (DataZaplaty)"},
    {"ksef.payment.partial[]", "", "0..n", "Partial payments made (ZaplataCzesciowa)"},
    {"ksef.payment.partial[].amount", "", "0..1", "Amount paid"},
    {"ksef.payment.partial[].date", "", "0..1", "Date of the payment"},
    {"ksef.payment.partial[].means", "", "0..1", "Means of payment, UNTDID 4461 as payment.means_code"},
    {"ksef.payment.link", "", "0..1", "Payment link (LinkDoPlatnosci)"},
    {"ksef.payment.ipksef", "", "0..1", "Payment identifier of KSeF (IPKSeF)"},
    {"ksef.payment.factor_accounts[]", "", "0..n", "Accounts of a factor (RachunekBankowyFaktora)"},
    {"ksef.payment.factor_accounts[].iban", "", "0..1", "IBAN"},
    {"ksef.payment.factor_accounts[].account_number", "", "0..1", "Account number that is not an IBAN"},
    {"ksef.payment.factor_accounts[].bic", "", "0..1", "BIC"},
    {"ksef.payment.factor_accounts[].name", "", "0..1", "Name of the bank"},
    {"ksef.payment.discount_terms", "", "0..1", "Terms of the cash discount (Skonto/WarunkiSkonta)"},
    {"ksef.payment.discount_amount", "", "0..1", "Amount of the cash discount, as written (Skonto/WysokoscSkonta)"},
    {"ksef.settlement", "", "0..1", "Charges and deductions after the invoice total (Rozliczenie)"},
    {"ksef.settlement.charges[]", "", "0..n", "Charges (Obciazenia)"},
    {"ksef.settlement.charges[].amount", "", "0..1", "Amount"},
    {"ksef.settlement.charges[].reason", "", "0..1", "Reason"},
    {"ksef.settlement.deductions[]", "", "0..n", "Deductions (Odliczenia), except the prepaid amount, which is totals.prepaid"},
    {"ksef.settlement.deductions[].amount", "", "0..1", "Amount"},
    {"ksef.settlement.deductions[].reason", "", "0..1", "Reason"},
    {"ksef.exchange_rate", "", "0..1", "Exchange rate of the invoice (KursWalutyZ, or the lines' common KursWaluty)"},
    {"ksef.vat_pln[]", "", "0..n", "VAT in PLN per bucket, for an invoice in another currency (P_14_xW)"},
    {"ksef.vat_pln[].category", "", "0..1", "VAT category of the bucket"},
    {"ksef.vat_pln[].rate", "", "0..1", "VAT rate of the bucket"},
    {"ksef.vat_pln[].tax", "", "0..1", "VAT in PLN"},
    {"ksef.fiscal_receipt", "", "0..1", "true when a fiscal receipt was issued for the sale (FP)"},
    {"ksef.related_parties", "", "0..1", "true when seller and buyer are related (TP)"},
    {"ksef.excise_refund", "", "0..1", "true for an excise refund claim (ZwrotAkcyzy)"},
};

//! The fields of a party. EN 16931 numbers them per role: "terms cardinality" for seller, buyer, payee, tax
//! representative and delivery; "" = EN 16931 does not have the field in this role.
struct PartyEntry {
	const char *path;
	const char *roles[5];
	const char *description;
};

const char *const PARTY_ROLES[] = {"seller", "buyer", "payee", "tax_representative", "delivery.party"};

const PartyEntry PARTY_ENTRIES[] = {
    {"name", {"BT-27 1..1", "BT-44 1..1", "BT-59 1..1", "BT-62 1..1", "BT-70 0..1"}, "Legal name"},
    {"trading_name", {"BT-28 0..1", "BT-45 0..1", "", "", ""}, "Name the party is known by, if different"},
    {"ids[]", {"0..n", "0..1", "0..1", "", "0..1"}, "Identifiers of the party, e.g. the supplier number or a GLN"},
    {"ids[].scheme", {"BT-29-1 0..1", "BT-46-1 0..1", "BT-60-1 0..1", "", "BT-71-1 0..1"}, "ISO/IEC 6523 scheme, 0088 for GLN; NULL for a number agreed between the partners"},
    {"ids[].id", {"BT-29 1..1", "BT-46 1..1", "BT-60 1..1", "", "BT-71 1..1"}, "The identifier"},
    {"legal_id", {"0..1", "0..1", "0..1", "", ""}, "Company registration"},
    {"legal_id.scheme", {"BT-30-1 0..1", "BT-47-1 0..1", "BT-61-1 0..1", "", ""}, "ISO/IEC 6523 scheme of the register"},
    {"legal_id.id", {"BT-30 0..1", "BT-47 0..1", "BT-61 0..1", "", ""}, "Registration number"},
    {"vat_id", {"BT-31 0..1", "BT-48 0..1", "", "BT-63 1..1", ""}, "VAT number (VAT ID, USt-IdNr.) as written, with country prefix, e.g. DE123456789"},
    {"tax_number", {"BT-32 0..1", "", "", "", ""}, "Local tax number, in Germany the Steuernummer"},
    {"legal_info", {"BT-33 0..1", "", "", "", ""}, "Further legal information, e.g. share capital or managing directors"},
    {"electronic_address", {"0..1", "0..1", "", "", ""}, "Address for electronic documents, e.g. the Peppol participant"},
    {"electronic_address.scheme", {"BT-34-1 1..1", "BT-49-1 1..1", "", "", ""}, "Electronic address scheme (EAS), EM for e-mail"},
    {"electronic_address.id", {"BT-34 0..1", "BT-49 0..1", "", "", ""}, "The address"},
    {"address", {"BG-5 1..1", "BG-8 1..1", "", "BG-12 1..1", "BG-15 0..1"}, "Postal address"},
    {"address.lines", {"BT-35 BT-36 BT-162 0..3", "BT-50 BT-51 BT-163 0..3", "", "BT-64 BT-65 BT-164 0..3", "BT-75 BT-76 BT-165 0..3"}, "Street, house number, post box and additions, in the order given"},
    {"address.city", {"BT-37 0..1", "BT-52 0..1", "", "BT-66 0..1", "BT-77 0..1"}, "City"},
    {"address.postcode", {"BT-38 0..1", "BT-53 0..1", "", "BT-67 0..1", "BT-78 0..1"}, "Postcode"},
    {"address.subdivision", {"BT-39 0..1", "BT-54 0..1", "", "BT-68 0..1", "BT-79 0..1"}, "Region, state or province"},
    {"address.country", {"BT-40 1..1", "BT-55 1..1", "", "BT-69 1..1", "BT-80 1..1"}, "Country, ISO 3166-1 alpha-2"},
    {"contact", {"BG-6 0..1", "BG-9 0..1", "", "", ""}, "Contact person or department"},
    {"contact.name", {"BT-41 0..1", "BT-56 0..1", "", "", ""}, "Person or department"},
    {"contact.phone", {"BT-42 0..1", "BT-57 0..1", "", "", ""}, "Telephone number"},
    {"contact.email", {"BT-43 0..1", "BT-58 0..1", "", "", ""}, "E-mail address"},
};

vector<string> Terms(const string &s) {
	vector<string> out;
	for (auto &t : StringUtil::Split(s, ' ')) {
		if (StringUtil::StartsWith(t, "B")) {
			out.push_back(t);
		}
	}
	return out;
}

} // namespace

vector<EdiModelEntry> EdiInvoiceModelEntries() {
	vector<EdiModelEntry> out;
	for (auto &e : ENTRIES) {
		out.push_back({e.path, Terms(e.terms), e.cardinality, e.description});
	}
	for (auto &e : PARTY_ENTRIES) {
		for (idx_t r = 0; r < 5; r++) {
			string spec = e.roles[r];
			auto space = spec.rfind(' ');
			auto cardinality = spec.empty() ? string("0..1") : spec.substr(space == string::npos ? 0 : space + 1);
			if (spec.empty() && StringUtil::EndsWith(e.path, "[]")) {
				cardinality = "0..n";
			}
			out.push_back({string(PARTY_ROLES[r]) + "." + e.path, Terms(spec), cardinality, e.description});
		}
		out.push_back({string("other_parties[].party.") + e.path,
		               {},
		               StringUtil::EndsWith(e.path, "[]") ? "0..n" : "0..1",
		               e.description});
	}
	return out;
}

} // namespace duckdb
