# /// script
# requires-python = ">=3.10"
# dependencies = ["lxml", "pypdf"]
# ///
"""Independent oracle for the whole EN 16931 model: every business term of every file, by lxml XPath.

TERMS below says, for each path of the edi_invoice model, which EN 16931 term it holds and where that term
sits in CII and in UBL (the syntax bindings CEN/TS 16931-3-2 and -3-3 and the Factur-X specification).
Written from those bindings, not from the C++ mappers. One output row per value:

    path (file), field (model path), idx (1-based position in each list of the path, "3.1" = second level), value (text)

Dates are YYYY-MM-DD. A list path is written with [] (lines[].item.name).

    uv run --script codegen/golden_terms.py --out OUT.csv FILE_OR_GLOB...
    uv run --script codegen/golden_terms.py --check-coverage     # every BT is in TERMS or LEFT_OUT
"""
import argparse
import base64
import csv
import hashlib
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import golden_xpath as G  # parsing, PDF attachments, namespaces  # noqa: E402

TX = "/rsm:CrossIndustryInvoice/rsm:SupplyChainTradeTransaction"
DOC = "/rsm:CrossIndustryInvoice/rsm:ExchangedDocument"
CTX = "/rsm:CrossIndustryInvoice/rsm:ExchangedDocumentContext"
AGR = TX + "/ram:ApplicableHeaderTradeAgreement"
DLV = TX + "/ram:ApplicableHeaderTradeDelivery"
SET = TX + "/ram:ApplicableHeaderTradeSettlement"
SUM = SET + "/ram:SpecifiedTradeSettlementHeaderMonetarySummation"
LIN = TX + "/ram:IncludedSupplyChainTradeLineItem"
LSET = LIN + "/ram:SpecifiedLineTradeSettlement"
LAGR = LIN + "/ram:SpecifiedLineTradeAgreement"
PROD = LIN + "/ram:SpecifiedTradeProduct"
D102 = "/*[local-name()='DateTimeString' or local-name()='DateString']"
# UBL: R is the root, UL a line or sub-line at any depth (document order = depth first)
R = "/*"
UL = "//*[self::cac:InvoiceLine or self::cac:CreditNoteLine or self::cac:SubInvoiceLine or self::cac:SubCreditNoteLine]"

TERMS = []  # (model path, BT, cii xpath, ubl xpath, how)


def T(path, bt, cii, ubl, how=""):
    TERMS.append((path, bt, cii, ubl, how))


# --- header ---------------------------------------------------------------------------------------------------
T("number", "BT-1", DOC + "/ram:ID", R + "/cbc:ID")
T("issue_date", "BT-2", DOC + "/ram:IssueDateTime" + D102, R + "/cbc:IssueDate", "date")
T("type_code", "BT-3", DOC + "/ram:TypeCode", R + "/cbc:InvoiceTypeCode|" + R + "/cbc:CreditNoteTypeCode")
T("currency", "BT-5", SET + "/ram:InvoiceCurrencyCode", R + "/cbc:DocumentCurrencyCode")
T("tax_currency", "BT-6", SET + "/ram:TaxCurrencyCode", R + "/cbc:TaxCurrencyCode")
T("tax_point_date", "BT-7", SET + "/ram:ApplicableTradeTax/ram:TaxPointDate" + D102, R + "/cbc:TaxPointDate", "date first")
T("tax_point_code", "BT-8", SET + "/ram:ApplicableTradeTax/ram:DueDateTypeCode", R + "/cac:InvoicePeriod/cbc:DescriptionCode", "vatcode first")
T("due_date", "BT-9", None, None, "due_date")
T("buyer_reference", "BT-10", AGR + "/ram:BuyerReference", R + "/cbc:BuyerReference")
T("project_reference", "BT-11", AGR + "/ram:SpecifiedProcuringProject/ram:ID",
  R + "/cac:ProjectReference/cbc:ID|/cn:CreditNote/cac:AdditionalDocumentReference[cbc:DocumentTypeCode='50']/cbc:ID")
T("contract_reference", "BT-12", AGR + "/ram:ContractReferencedDocument/ram:IssuerAssignedID", R + "/cac:ContractDocumentReference/cbc:ID")
T("purchase_order_reference", "BT-13", AGR + "/ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID", R + "/cac:OrderReference/cbc:ID")
T("sales_order_reference", "BT-14", AGR + "/ram:SellerOrderReferencedDocument/ram:IssuerAssignedID", R + "/cac:OrderReference/cbc:SalesOrderID")
T("receiving_advice_reference", "BT-15", DLV + "/ram:ReceivingAdviceReferencedDocument/ram:IssuerAssignedID", R + "/cac:ReceiptDocumentReference/cbc:ID")
T("despatch_advice_reference", "BT-16", DLV + "/ram:DespatchAdviceReferencedDocument/ram:IssuerAssignedID", R + "/cac:DespatchDocumentReference/cbc:ID")
T("tender_reference", "BT-17", AGR + "/ram:AdditionalReferencedDocument[ram:TypeCode='50']/ram:IssuerAssignedID", R + "/cac:OriginatorDocumentReference/cbc:ID")
T("invoiced_object.id", "BT-18", AGR + "/ram:AdditionalReferencedDocument[ram:TypeCode='130']/ram:IssuerAssignedID",
  R + "/cac:AdditionalDocumentReference[cbc:DocumentTypeCode='130']/cbc:ID")
T("invoiced_object.scheme", "BT-18-1", AGR + "/ram:AdditionalReferencedDocument[ram:TypeCode='130']/ram:ReferenceTypeCode",
  R + "/cac:AdditionalDocumentReference[cbc:DocumentTypeCode='130']/cbc:ID/@schemeID")
T("buyer_accounting_reference", "BT-19", SET + "/ram:ReceivableSpecifiedTradeAccountingAccount/ram:ID", R + "/cbc:AccountingCost", "first")
T("notes[].subject_code", "BT-21", DOC + "/ram:IncludedNote/ram:SubjectCode", R + "/cbc:Note", "note_subject")
T("notes[].text", "BT-22", DOC + "/ram:IncludedNote/ram:Content", R + "/cbc:Note", "note_text")
T("business_process", "BT-23", CTX + "/ram:BusinessProcessSpecifiedDocumentContextParameter/ram:ID", R + "/cbc:ProfileID")
T("specification_id", "BT-24", CTX + "/ram:GuidelineSpecifiedDocumentContextParameter/ram:ID", R + "/cbc:CustomizationID")
T("preceding_invoices[].number", "BT-25", SET + "/ram:InvoiceReferencedDocument/ram:IssuerAssignedID",
  R + "/cac:BillingReference/cac:InvoiceDocumentReference/cbc:ID")
T("preceding_invoices[].issue_date", "BT-26", SET + "/ram:InvoiceReferencedDocument/ram:FormattedIssueDateTime" + D102,
  R + "/cac:BillingReference/cac:InvoiceDocumentReference/cbc:IssueDate", "date")

# --- parties ----------------------------------------------------------------------------------------------------


def party(prefix, cii, ubl, bt):
    """bt: model field -> BT number (a party has only the terms EN 16931 gives it)."""
    c, u = cii, ubl
    legal = u + "/cac:PartyLegalEntity"
    T(prefix + ".name", bt.get("name"), c + "/ram:Name", u, "ubl_name")
    T(prefix + ".trading_name", bt.get("trading_name"), c + "/ram:SpecifiedLegalOrganization/ram:TradingBusinessName", u, "ubl_trading")
    T(prefix + ".ids[].id", bt.get("ids"), c + "/*[self::ram:ID or self::ram:GlobalID]", u + "/cac:PartyIdentification/cbc:ID[not(@schemeID='SEPA')]")
    T(prefix + ".ids[].scheme", bt.get("ids", "") and bt["ids"] + "-1", c + "/*[self::ram:ID or self::ram:GlobalID]/@schemeID",
      u + "/cac:PartyIdentification/cbc:ID[not(@schemeID='SEPA')]/@schemeID")
    T(prefix + ".legal_id.id", bt.get("legal_id"), c + "/ram:SpecifiedLegalOrganization/ram:ID", legal + "/cbc:CompanyID")
    T(prefix + ".legal_id.scheme", bt.get("legal_id", "") and bt["legal_id"] + "-1",
      c + "/ram:SpecifiedLegalOrganization/ram:ID/@schemeID", legal + "/cbc:CompanyID/@schemeID")
    T(prefix + ".legal_info", bt.get("legal_info"), c + "/ram:Description", legal + "/cbc:CompanyLegalForm")
    T(prefix + ".vat_id", bt.get("vat_id"), c + "/ram:SpecifiedTaxRegistration/ram:ID[@schemeID='VA']",
      u + "/cac:PartyTaxScheme[cac:TaxScheme/cbc:ID='VAT']/cbc:CompanyID", "first")
    T(prefix + ".tax_number", bt.get("tax_number"), c + "/ram:SpecifiedTaxRegistration/ram:ID[@schemeID='FC']",
      u + "/cac:PartyTaxScheme[cac:TaxScheme/cbc:ID!='VAT']/cbc:CompanyID", "first")
    T(prefix + ".electronic_address.id", bt.get("electronic_address"), c + "/ram:URIUniversalCommunication/ram:URIID", u + "/cbc:EndpointID")
    T(prefix + ".electronic_address.scheme", bt.get("electronic_address", "") and bt["electronic_address"] + "-1",
      c + "/ram:URIUniversalCommunication/ram:URIID/@schemeID", u + "/cbc:EndpointID/@schemeID")
    address(prefix, bt, c + "/ram:PostalTradeAddress", u + "/cac:PostalAddress")
    T(prefix + ".contact.name", bt.get("contact_name"), c + "/ram:DefinedTradeContact", u + "/cac:Contact/cbc:Name", "cii_contact")
    T(prefix + ".contact.phone", bt.get("contact_phone"), c + "/ram:DefinedTradeContact/ram:TelephoneUniversalCommunication/ram:CompleteNumber", u + "/cac:Contact/cbc:Telephone")
    T(prefix + ".contact.email", bt.get("contact_email"), c + "/ram:DefinedTradeContact/ram:EmailURIUniversalCommunication/ram:URIID", u + "/cac:Contact/cbc:ElectronicMail")


def address(prefix, bt, ca, ua):
    T(prefix + ".address.lines", bt.get("lines"), ca + "/*[self::ram:LineOne or self::ram:LineTwo or self::ram:LineThree]",
      ua + "/cbc:StreetName|" + ua + "/cbc:AdditionalStreetName|" + ua + "/cac:AddressLine/cbc:Line", "address_lines")
    T(prefix + ".address.city", bt.get("city"), ca + "/ram:CityName", ua + "/cbc:CityName")
    T(prefix + ".address.postcode", bt.get("postcode"), ca + "/ram:PostcodeCode", ua + "/cbc:PostalZone")
    T(prefix + ".address.subdivision", bt.get("subdivision"), ca + "/ram:CountrySubDivisionName", ua + "/cbc:CountrySubentity")
    T(prefix + ".address.country", bt.get("country"), ca + "/ram:CountryID", ua + "/cac:Country/cbc:IdentificationCode")


party("seller", AGR + "/ram:SellerTradeParty", R + "/cac:AccountingSupplierParty/cac:Party", dict(
    name="BT-27", trading_name="BT-28", ids="BT-29", legal_id="BT-30", vat_id="BT-31", tax_number="BT-32", legal_info="BT-33",
    electronic_address="BT-34", lines="BT-35/BT-36/BT-162", city="BT-37", postcode="BT-38", subdivision="BT-39", country="BT-40",
    contact_name="BT-41", contact_phone="BT-42", contact_email="BT-43"))
party("buyer", AGR + "/ram:BuyerTradeParty", R + "/cac:AccountingCustomerParty/cac:Party", dict(
    name="BT-44", trading_name="BT-45", ids="BT-46", legal_id="BT-47", vat_id="BT-48", electronic_address="BT-49",
    lines="BT-50/BT-51/BT-163", city="BT-52", postcode="BT-53", subdivision="BT-54", country="BT-55",
    contact_name="BT-56", contact_phone="BT-57", contact_email="BT-58"))
party("payee", SET + "/ram:PayeeTradeParty", R + "/cac:PayeeParty", dict(name="BT-59", ids="BT-60", legal_id="BT-61"))
party("tax_representative", AGR + "/ram:SellerTaxRepresentativeTradeParty", R + "/cac:TaxRepresentativeParty", dict(
    name="BT-62", vat_id="BT-63", lines="BT-64/BT-65/BT-164", city="BT-66", postcode="BT-67", subdivision="BT-68", country="BT-69"))

# not in EN 16931 (EXTENDED): invoice issuer, invoice recipient, payer. The role is the UNTDID 3035 code.
OTHER = SET + "/*[self::ram:InvoicerTradeParty or self::ram:InvoiceeTradeParty or self::ram:PayerTradeParty]"
T("other_parties[].role", None, OTHER, None, "role")
T("other_parties[].party.name", None, OTHER + "/ram:Name", None)
T("other_parties[].party.address.city", None, OTHER + "/ram:PostalTradeAddress/ram:CityName", None)

# --- delivery ---------------------------------------------------------------------------------------------------
SHIP, UDEL = DLV + "/ram:ShipToTradeParty", R + "/cac:Delivery"
T("delivery.party.name", "BT-70", SHIP + "/ram:Name", UDEL + "/cac:DeliveryParty/cac:PartyName/cbc:Name")
T("delivery.party.ids[].id", "BT-71", SHIP + "/*[self::ram:ID or self::ram:GlobalID]", UDEL + "/cac:DeliveryLocation/cbc:ID")
T("delivery.party.ids[].scheme", "BT-71-1", SHIP + "/*[self::ram:ID or self::ram:GlobalID]/@schemeID", UDEL + "/cac:DeliveryLocation/cbc:ID/@schemeID")
T("delivery.date", "BT-72", DLV + "/ram:ActualDeliverySupplyChainEvent/ram:OccurrenceDateTime" + D102, UDEL + "/cbc:ActualDeliveryDate", "date")
T("period_start", "BT-73", SET + "/ram:BillingSpecifiedPeriod/ram:StartDateTime" + D102, R + "/cac:InvoicePeriod/cbc:StartDate", "date")
T("period_end", "BT-74", SET + "/ram:BillingSpecifiedPeriod/ram:EndDateTime" + D102, R + "/cac:InvoicePeriod/cbc:EndDate", "date")
address("delivery.party", dict(lines="BT-75/BT-76/BT-165", city="BT-77", postcode="BT-78", subdivision="BT-79", country="BT-80"),
        SHIP + "/ram:PostalTradeAddress", UDEL + "/cac:DeliveryLocation/cac:Address")

# --- payment ----------------------------------------------------------------------------------------------------
CPM, UPM = SET + "/ram:SpecifiedTradeSettlementPaymentMeans", R + "/cac:PaymentMeans"
T("payment.means_code", "BT-81", CPM + "/ram:TypeCode", UPM + "/cbc:PaymentMeansCode", "first")
T("payment.means_text", "BT-82", CPM + "/ram:Information", UPM + "/cbc:PaymentMeansCode/@name", "first")
T("payment.reference", "BT-83", SET + "/ram:PaymentReference", UPM + "/cbc:PaymentID", "first")
ACC = UPM + "/cac:PayeeFinancialAccount/cbc:ID"
T("payment.accounts[].iban", "BT-84", CPM + "/ram:PayeePartyCreditorFinancialAccount/ram:IBANID", ACC, "ubl_iban")
T("payment.accounts[].account_number", "BT-84", CPM + "/ram:PayeePartyCreditorFinancialAccount/ram:ProprietaryID", ACC, "ubl_not_iban")
T("payment.accounts[].name", "BT-85", CPM + "/ram:PayeePartyCreditorFinancialAccount/ram:AccountName", UPM + "/cac:PayeeFinancialAccount/cbc:Name")
T("payment.accounts[].bic", "BT-86", CPM + "/ram:PayeeSpecifiedCreditorFinancialInstitution/ram:BICID",
  UPM + "/cac:PayeeFinancialAccount/cac:FinancialInstitutionBranch/cbc:ID")
T("payment.card.masked_number", "BT-87", CPM + "/ram:ApplicableTradeSettlementFinancialCard/ram:ID", UPM + "/cac:CardAccount/cbc:PrimaryAccountNumberID", "first")
T("payment.card.holder", "BT-88", CPM + "/ram:ApplicableTradeSettlementFinancialCard/ram:CardholderName", UPM + "/cac:CardAccount/cbc:HolderName", "first")
T("payment.mandate.reference", "BT-89", SET + "/ram:SpecifiedTradePaymentTerms/ram:DirectDebitMandateID", UPM + "/cac:PaymentMandate/cbc:ID", "first")
T("payment.mandate.creditor_id", "BT-90", SET + "/ram:CreditorReferenceID",
  R + "/*[self::cac:AccountingSupplierParty/cac:Party or self::cac:PayeeParty]/descendant-or-self::*/cac:PartyIdentification/cbc:ID[@schemeID='SEPA']", "first")
T("payment.mandate.debtor_account", "BT-91", CPM + "/ram:PayerPartyDebtorFinancialAccount/ram:IBANID", UPM + "/cac:PaymentMandate/cac:PayerFinancialAccount/cbc:ID", "first")
T("payment.terms", "BT-20", SET + "/ram:SpecifiedTradePaymentTerms/ram:Description", R + "/cac:PaymentTerms/cbc:Note", "join")


# --- allowances and charges -------------------------------------------------------------------------------------
def allowances(path, cii, ubl, bts, has_vat):
    a = path + "allowances_charges[]"
    T(a + ".is_charge", None, cii + "/ram:ChargeIndicator/udt:Indicator", ubl + "/cbc:ChargeIndicator", "bool")
    T(a + ".amount", bts[0], cii + "/ram:ActualAmount", ubl + "/cbc:Amount")
    T(a + ".base_amount", bts[1], cii + "/ram:BasisAmount", ubl + "/cbc:BaseAmount")
    T(a + ".percent", bts[2], cii + "/ram:CalculationPercent", ubl + "/cbc:MultiplierFactorNumeric")
    T(a + ".reason", bts[3], cii + "/ram:Reason", ubl + "/cbc:AllowanceChargeReason")
    T(a + ".reason_code", bts[4], cii + "/ram:ReasonCode", ubl + "/cbc:AllowanceChargeReasonCode")
    if has_vat:
        T(a + ".vat_category", "BT-95/BT-102", cii + "/ram:CategoryTradeTax/ram:CategoryCode", ubl + "/cac:TaxCategory/cbc:ID")
        T(a + ".vat_rate", "BT-96/BT-103", cii + "/ram:CategoryTradeTax/ram:RateApplicablePercent", ubl + "/cac:TaxCategory/cbc:Percent")


allowances("", SET + "/ram:SpecifiedTradeAllowanceCharge", R + "/cac:AllowanceCharge",
           ("BT-92/BT-99", "BT-93/BT-100", "BT-94/BT-101", "BT-97/BT-104", "BT-98/BT-105"), True)

# --- totals and VAT breakdown -----------------------------------------------------------------------------------
UM = R + "/cac:LegalMonetaryTotal/cbc:"
for f, bt, c, u in (("line_net", "BT-106", "LineTotalAmount", "LineExtensionAmount"),
                    ("allowances", "BT-107", "AllowanceTotalAmount", "AllowanceTotalAmount"),
                    ("charges", "BT-108", "ChargeTotalAmount", "ChargeTotalAmount"),
                    ("tax_exclusive", "BT-109", "TaxBasisTotalAmount", "TaxExclusiveAmount"),
                    ("tax_inclusive", "BT-112", "GrandTotalAmount", "TaxInclusiveAmount"),
                    ("prepaid", "BT-113", "TotalPrepaidAmount", "PrepaidAmount"),
                    ("rounding", "BT-114", "RoundingAmount", "PayableRoundingAmount"),
                    ("payable", "BT-115", "DuePayableAmount", "PayableAmount")):
    T("totals." + f, bt, SUM + "/ram:" + c, UM + u)
T("totals.tax", "BT-110", SUM + "/ram:TaxTotalAmount", R + "/cac:TaxTotal/cbc:TaxAmount", "document_currency")
T("totals.tax_in_tax_currency", "BT-111", SUM + "/ram:TaxTotalAmount", R + "/cac:TaxTotal/cbc:TaxAmount", "tax_currency")
CV, UV = SET + "/ram:ApplicableTradeTax", R + "/cac:TaxTotal/cac:TaxSubtotal"
T("vat_breakdown[].taxable", "BT-116", CV + "/ram:BasisAmount", UV + "/cbc:TaxableAmount")
T("vat_breakdown[].tax", "BT-117", CV + "/ram:CalculatedAmount", UV + "/cbc:TaxAmount")
T("vat_breakdown[].category", "BT-118", CV + "/ram:CategoryCode", UV + "/cac:TaxCategory/cbc:ID")
T("vat_breakdown[].rate", "BT-119", CV + "/ram:RateApplicablePercent", UV + "/cac:TaxCategory/cbc:Percent")
T("vat_breakdown[].exemption_reason", "BT-120", CV + "/ram:ExemptionReason", UV + "/cac:TaxCategory/cbc:TaxExemptionReason")
T("vat_breakdown[].exemption_code", "BT-121", CV + "/ram:ExemptionReasonCode", UV + "/cac:TaxCategory/cbc:TaxExemptionReasonCode")

# --- supporting documents ---------------------------------------------------------------------------------------
CA = AGR + "/ram:AdditionalReferencedDocument[ram:TypeCode='916']"
UA = R + "/cac:AdditionalDocumentReference[not(cbc:DocumentTypeCode='130')][not(parent::cn:CreditNote and cbc:DocumentTypeCode='50')]"
T("attachments[].id", "BT-122", CA + "/ram:IssuerAssignedID", UA + "/cbc:ID")
T("attachments[].description", "BT-123", CA + "/ram:Name", UA + "/cbc:DocumentDescription")
T("attachments[].uri", "BT-124", CA + "/ram:URIID", UA + "/cac:Attachment/cac:ExternalReference/cbc:URI")
T("attachments[].content", "BT-125", CA + "/ram:AttachmentBinaryObject", UA + "/cac:Attachment/cbc:EmbeddedDocumentBinaryObject", "bytes")
T("attachments[].mime", "BT-125-1", CA + "/ram:AttachmentBinaryObject/@mimeCode", UA + "/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@mimeCode")
T("attachments[].filename", "BT-125-2", CA + "/ram:AttachmentBinaryObject/@filename", UA + "/cac:Attachment/cbc:EmbeddedDocumentBinaryObject/@filename")

# --- lines ------------------------------------------------------------------------------------------------------
T("lines[].id", "BT-126", LIN + "/ram:AssociatedDocumentLineDocument/ram:LineID", UL + "/cbc:ID")
T("lines[].notes[].text", "BT-127", LIN + "/ram:AssociatedDocumentLineDocument/ram:IncludedNote/ram:Content", UL + "/cbc:Note")
T("lines[].notes[].subject_code", None, LIN + "/ram:AssociatedDocumentLineDocument/ram:IncludedNote/ram:SubjectCode", None)
T("lines[].invoiced_object.id", "BT-128", LSET + "/ram:AdditionalReferencedDocument[ram:TypeCode='130']/ram:IssuerAssignedID",
  UL + "/cac:DocumentReference[cbc:DocumentTypeCode='130']/cbc:ID")
T("lines[].invoiced_object.scheme", "BT-128-1", LSET + "/ram:AdditionalReferencedDocument[ram:TypeCode='130']/ram:ReferenceTypeCode",
  UL + "/cac:DocumentReference[cbc:DocumentTypeCode='130']/cbc:ID/@schemeID")
T("lines[].quantity", "BT-129", LIN + "/ram:SpecifiedLineTradeDelivery/ram:BilledQuantity", UL + "/*[self::cbc:InvoicedQuantity or self::cbc:CreditedQuantity]")
T("lines[].unit", "BT-130", LIN + "/ram:SpecifiedLineTradeDelivery/ram:BilledQuantity/@unitCode",
  UL + "/*[self::cbc:InvoicedQuantity or self::cbc:CreditedQuantity]/@unitCode")
T("lines[].net_amount", "BT-131", LSET + "/ram:SpecifiedTradeSettlementLineMonetarySummation/ram:LineTotalAmount", UL + "/cbc:LineExtensionAmount")
T("lines[].purchase_order_line_reference", "BT-132", LAGR + "/ram:BuyerOrderReferencedDocument/ram:LineID", UL + "/cac:OrderLineReference/cbc:LineID")
# not in EN 16931 (EXTENDED, UBL): the order and the delivery note of each line of a collective invoice
T("lines[].purchase_order_reference", None, LAGR + "/ram:BuyerOrderReferencedDocument/ram:IssuerAssignedID", UL + "/cac:OrderLineReference/cac:OrderReference/cbc:ID")
T("lines[].despatch_advice_reference", None, LIN + "/ram:SpecifiedLineTradeDelivery/ram:DespatchAdviceReferencedDocument/ram:IssuerAssignedID",
  UL + "/cac:DespatchLineReference/cac:DocumentReference/cbc:ID")
T("lines[].buyer_accounting_reference", "BT-133", LSET + "/ram:ReceivableSpecifiedTradeAccountingAccount/ram:ID", UL + "/cbc:AccountingCost")
T("lines[].period_start", "BT-134", LSET + "/ram:BillingSpecifiedPeriod/ram:StartDateTime" + D102, UL + "/cac:InvoicePeriod/cbc:StartDate", "date")
T("lines[].period_end", "BT-135", LSET + "/ram:BillingSpecifiedPeriod/ram:EndDateTime" + D102, UL + "/cac:InvoicePeriod/cbc:EndDate", "date")
allowances("lines[].", LSET + "/ram:SpecifiedTradeAllowanceCharge", UL + "/cac:AllowanceCharge",
           ("BT-136/BT-141", "BT-137/BT-142", "BT-138/BT-143", "BT-139/BT-144", "BT-140/BT-145"), False)
NP, GP, UP = LAGR + "/ram:NetPriceProductTradePrice", LAGR + "/ram:GrossPriceProductTradePrice", UL + "/cac:Price"
T("lines[].price.net", "BT-146", NP + "/ram:ChargeAmount", UP + "/cbc:PriceAmount")
T("lines[].price.discount", "BT-147", GP + "/ram:AppliedTradeAllowanceCharge/ram:ActualAmount", UP + "/cac:AllowanceCharge/cbc:Amount")
T("lines[].price.gross", "BT-148", GP + "/ram:ChargeAmount", UP + "/cac:AllowanceCharge/cbc:BaseAmount")
T("lines[].price.base_quantity", "BT-149", LAGR, UP + "/cbc:BaseQuantity", "cii_base")
T("lines[].price.base_unit", "BT-150", LAGR, UP + "/cbc:BaseQuantity/@unitCode", "cii_base_unit")
T("lines[].vat.category", "BT-151", LSET + "/ram:ApplicableTradeTax/ram:CategoryCode", UL + "/cac:Item/cac:ClassifiedTaxCategory/cbc:ID")
T("lines[].vat.rate", "BT-152", LSET + "/ram:ApplicableTradeTax/ram:RateApplicablePercent", UL + "/cac:Item/cac:ClassifiedTaxCategory/cbc:Percent")
UI = UL + "/cac:Item"
T("lines[].item.name", "BT-153", PROD + "/ram:Name", UI + "/cbc:Name")
T("lines[].item.description", "BT-154", PROD + "/ram:Description", UI + "/cbc:Description")
T("lines[].item.seller_item_id", "BT-155", PROD + "/ram:SellerAssignedID", UI + "/cac:SellersItemIdentification/cbc:ID")
T("lines[].item.buyer_item_id", "BT-156", PROD + "/ram:BuyerAssignedID", UI + "/cac:BuyersItemIdentification/cbc:ID")
T("lines[].item.standard_id.id", "BT-157", PROD + "/ram:GlobalID", UI + "/cac:StandardItemIdentification/cbc:ID")
T("lines[].item.standard_id.scheme", "BT-157-1", PROD + "/ram:GlobalID/@schemeID", UI + "/cac:StandardItemIdentification/cbc:ID/@schemeID")
CC, UC = PROD + "/ram:DesignatedProductClassification/ram:ClassCode", UI + "/cac:CommodityClassification/cbc:ItemClassificationCode"
T("lines[].item.classifications[].id", "BT-158", CC, UC)
T("lines[].item.classifications[].scheme", "BT-158-1", CC + "/@listID", UC + "/@listID")
T("lines[].item.classifications[].version", "BT-158-2", CC + "/@listVersionID", UC + "/@listVersionID")
T("lines[].item.origin_country", "BT-159", PROD + "/ram:OriginTradeCountry/ram:ID", UI + "/cac:OriginCountry/cbc:IdentificationCode")
T("lines[].item.attributes[].name", "BT-160", PROD + "/ram:ApplicableProductCharacteristic/ram:Description", UI + "/cac:AdditionalItemProperty/cbc:Name")
T("lines[].item.attributes[].value", "BT-161", PROD + "/ram:ApplicableProductCharacteristic/ram:Value", UI + "/cac:AdditionalItemProperty/cbc:Value")

# Terms with no field of their own, and why. BT-4 does not exist in EN 16931-1.
LEFT_OUT = {"BT-4": "not assigned in EN 16931-1"}

VATCODE = {"5": "3", "29": "35", "72": "432"}  # CII uses UNTDID 2475, EN 16931 and UBL UNTDID 2005


def text(v):
    return (v if isinstance(v, str) else (v.text or "")).strip()


def note_parts(t):
    """XRechnung writes the subject code into the UBL note text: #ADU#text."""
    if t.startswith("#") and "#" in t[2:12] and not any(c.isspace() for c in t[1:t.index("#", 1)]):
        e = t.index("#", 1)
        return t[1:e], t[e + 1:]
    return "", t


# The element that is one item of each list, per syntax. A value belongs to the nearest item above it.
OTHER_ORDER = ["InvoicerTradeParty", "InvoiceeTradeParty", "PayerTradeParty"]
ITEMS = {
    "notes[]": (DOC + "/ram:IncludedNote", R + "/cbc:Note"),
    "preceding_invoices[]": (SET + "/ram:InvoiceReferencedDocument", R + "/cac:BillingReference"),
    "other_parties[]": (OTHER, None),
    "payment.accounts[]": (CPM, UPM + "/cac:PayeeFinancialAccount"),
    "allowances_charges[]": (SET + "/ram:SpecifiedTradeAllowanceCharge", R + "/cac:AllowanceCharge"),
    "vat_breakdown[]": (CV, UV),
    "attachments[]": (CA, UA),
    "lines[]": (LIN, UL),
    "lines[].notes[]": (LIN + "/ram:AssociatedDocumentLineDocument/ram:IncludedNote", UL + "/cbc:Note"),
    "lines[].allowances_charges[]": (LSET + "/ram:SpecifiedTradeAllowanceCharge", UL + "/cac:AllowanceCharge"),
    "lines[].item.classifications[]": (PROD + "/ram:DesignatedProductClassification", UI + "/cac:CommodityClassification"),
    "lines[].item.attributes[]": (PROD + "/ram:ApplicableProductCharacteristic", UI + "/cac:AdditionalItemProperty"),
}


def levels(path):
    """The list prefixes of a model path: lines[].notes[].text -> lines[], lines[].notes[]; an address's lines count too."""
    out = [path[:m.end()] for m in re.finditer(r"\[\]", path)]
    return out + [path] if path.endswith("address.lines") else out


def item_path(level, xp, cii):
    if level in ITEMS:
        return ITEMS[level][0 if cii else 1]
    return xp.replace("/@schemeID", "")  # ids[] and address.lines: the value's own element is the item


def above(node):
    while node is not None:
        yield node
        node = node.getparent()


def local(n):
    return G.etree.QName(n).localname


ADDRESS_ORDER = {"StreetName": 0, "AdditionalStreetName": 1, "Line": 2}


def values(root, syntax, path, xp, how):
    """[(element the value comes from, text)]"""
    cii = syntax == "cii"
    flags = how.split()
    if "due_date" in flags:
        return [(root, (G.extract_cii(root) if cii else G.extract_ubl(root, local(root) == "CreditNote"))["due_date"])]
    nodes = G.X(root, xp)
    owner = lambda n: n.getparent() if isinstance(n, str) else n  # noqa: E731  an attribute belongs to its element
    if "note_subject" in flags and not cii:
        return [(n, note_parts(text(n))[0]) for n in nodes]
    if "note_text" in flags and not cii:
        return [(n, note_parts(text(n))[1]) for n in nodes]
    if "ubl_name" in flags and not cii:
        return [(p, G.txt(p, "cac:PartyLegalEntity/cbc:RegistrationName") or G.txt(p, "cac:PartyName/cbc:Name")) for p in nodes]
    if "ubl_trading" in flags and not cii:
        return [(p, G.txt(p, "cac:PartyName/cbc:Name") if G.txt(p, "cac:PartyLegalEntity/cbc:RegistrationName") else "") for p in nodes]
    if "cii_contact" in flags and cii:
        return [(p, G.txt(p, "ram:PersonName") or G.txt(p, "ram:DepartmentName")) for p in nodes]
    if ("ubl_iban" in flags or "ubl_not_iban" in flags) and not cii:
        iban = re.compile(r"[A-Za-z]{2}[0-9]{2}[A-Za-z0-9]{11,30}")
        return [(n, text(n)) for n in nodes if bool(iban.fullmatch(re.sub(r"[ \u00a0\u202f-]", "", text(n)))) == ("ubl_iban" in flags)]
    if "role" in flags:
        roles = dict(zip(OTHER_ORDER, ("II", "IV", "PR")))
        return [(n, roles[local(n)]) for n in nodes]
    if cii and flags and flags[0] in ("cii_base", "cii_base_unit"):
        out = []
        for a in nodes:
            q = G.first(a, "ram:NetPriceProductTradePrice/ram:BasisQuantity")
            q = q if q is not None else G.first(a, "ram:GrossPriceProductTradePrice/ram:BasisQuantity")
            out.append((a, "" if q is None else text(q) if flags[0] == "cii_base" else q.get("unitCode", "").strip()))
        return out
    if "document_currency" in flags or "tax_currency" in flags:
        cur = G.txt(root, (SET + "/ram:InvoiceCurrencyCode") if cii else R + "/cbc:DocumentCurrencyCode")
        own = "document_currency" in flags
        return [(n, text(n)) for n in nodes if (n.get("currencyID", cur) == cur) == own][:1]
    if "date" in flags:
        out = [(n, G.cii_date(n) if cii else text(n)[:10]) for n in nodes]
    elif "bytes" in flags:
        out = []
        for n in nodes:
            b = base64.b64decode("".join((n.text or "").split()))
            out.append((n, hashlib.sha256(b).hexdigest() if b else ""))
    else:
        out = [(owner(n), text(n)) for n in nodes]
    if "bool" in flags:
        out = [(n, "true" if v in ("true", "1") else "false") for n, v in out]
    if "vatcode" in flags and cii:
        out = [(n, VATCODE.get(v, v)) for n, v in out]
    if "join" in flags:
        return [(root, "\n".join(v for _, v in out if v))]
    if "first" in flags:
        return [(n, v) for n, v in out if v][:1]
    return out


def terms_of(path):
    data = Path(path).read_bytes()
    if data[:5] == b"%PDF-":
        for name, blob in G.pdf_attachments(data):
            if name.replace("\\", "/").rsplit("/", 1)[-1].lower() in G.ATTACHMENT_NAMES:
                data = blob
                break
        else:
            return []
    root = G.parse_xml(data)
    ns = G.etree.QName(root).namespace
    syntax = "cii" if ns == G.NS["rsm"] else "ubl" if ns in (G.NS["inv"], G.NS["cn"]) else None
    if syntax is None:
        raise G.ParseRefused(f"unsupported root element {root.tag}")
    cii = syntax == "cii"
    found, used = [], {}  # used: level -> the elements that carry at least one value
    for field, _, cxp, uxp, how in TERMS:
        xp = cxp if cii else uxp
        if xp is None and how != "due_date":
            continue
        vals = [(n, v) for n, v in values(root, syntax, field, xp, how) if v]
        if not levels(field) and len(vals) > 1:
            raise SystemExit(f"{path}: {field} has {len(vals)} values but the model holds one: {vals[:4]}")
        for node, v in vals:
            chain = []
            for level in levels(field):
                items = used.setdefault((level, item_path(level, xp, cii)), [G.X(root, item_path(level, xp, cii)), set()])
                if len(items) == 2:
                    items.append({id(e): n for n, e in enumerate(items[0])})
                item = next(a for a in above(node) if id(a) in items[2])
                items[1].add(id(item))
                chain.append((items, item))
            found.append((field, chain, v))
    rows = []
    for field, chain, v in found:
        idx = []
        for depth, (items, item) in enumerate(chain):
            parent = chain[depth - 1][1] if depth else None
            peers = [e for e in items[0] if id(e) in items[1] and (parent is None or owner_item(e, chain[depth - 1][0]) is parent)]
            if field.startswith("other_parties") and depth == 0:
                peers.sort(key=lambda e: OTHER_ORDER.index(local(e)))
            if field.endswith("address.lines") and not cii:
                peers.sort(key=lambda e: ADDRESS_ORDER[local(e)])
            idx.append(str(next(n for n, e in enumerate(peers, 1) if e is item)))
        rows.append({"path": G.rel(Path(path)), "field": field, "idx": ".".join(idx), "value": v})
    return rows


def owner_item(node, items):
    return next((a for a in above(node) if id(a) in items[2]), None)


def coverage():
    named = {p for _, bt, _, _, _ in TERMS if bt for p in bt.split("/")}
    missing = [f"BT-{i}" for i in range(1, 166) if f"BT-{i}" not in named and f"BT-{i}" not in LEFT_OUT]
    print(f"{len(TERMS)} model fields, {len(named)} business terms; missing: {missing or 'none'}")
    return 1 if missing else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out")
    ap.add_argument("--check-coverage", action="store_true")
    ap.add_argument("--model", action="store_true", help="write path,terms of every model field instead of values")
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    if a.check_coverage:
        raise SystemExit(coverage())
    if a.model:
        with open(a.out, "w", newline="", encoding="utf-8") as f:
            csv.writer(f, lineterminator="\n").writerows([("path", "terms")] + [(p, (bt or "").replace("/", " ")) for p, bt, *_ in TERMS])
        return
    rows = []
    for p in G.expand(a.files, None):
        rows += terms_of(p)
    with open(a.out, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["path", "field", "idx", "value"], lineterminator="\n")
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {len(rows)} rows to {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
