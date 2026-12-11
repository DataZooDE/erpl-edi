---
name: erpl-edi-validate
description: >
  Check e-invoices (ZUGFeRD/Factur-X PDF or XML, XRechnung CII/UBL, Peppol BIS UBL) against their XSD in
  DuckDB with the erpl_edi extension: validate_document lists every structural violation with an XPath,
  document_valid gives true/false for a BLOB column. Use when the user wants to know whether a partner's
  e-invoice is schema-valid, why a file is rejected, which profile schema applies, or to gate an import on
  validity. Structural only: EN 16931 / XRechnung / Peppol business rules (Schematron) are not executed.
---

# Validate e-invoices with erpl_edi

## Setup

```text
INSTALL erpl_edi FROM 'https://get.erpl.io';
LOAD erpl_edi;
```

## Pick the function

- One row per problem, for files: `validate_document(files)`. Valid files give no rows.
- One true/false per value, for a BLOB or XML column: `document_valid(content)`.

```sql
SELECT filename, rule, location, message
FROM validate_document(['test/data/xsd_mutants/ubl_bad_date.xml', 'test/data/xsd_mutants/ubl_no_currency.xml'])
ORDER BY filename;
```

```sql
SELECT filename, document_valid(content) AS valid
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml')
ORDER BY filename;
```

## Say what it does and does not check

- It checks the XSD of the detected standard and profile: element order and cardinality, data types,
  lengths and attributes.
- It does **not** run business rules: VAT arithmetic, code-list values or conditional fields
  (EN 16931 / XRechnung / Peppol Schematron). Every row says `scope = 'structural'`.
- When the user needs legal certainty, point to the KoSIT validator or Mustang. A reconciliation in SQL
  over `read_invoice` covers the arithmetic (see the read-inbox skill).

## The schema follows the profile

- CII: MINIMUM, BASIC WL, BASIC, EN16931 and EXTENDED each have their own schema. XRechnung CII uses
  `cii-en16931`, and `cii-extended` when it declares the XRechnung extension.
- UBL: `ubl-invoice` or `ubl-creditnote`.
- To check a file against a stricter profile, name it with `schema :=`, for example `schema := 'cii-en16931'`
  for a BASIC WL file. A BASIC WL invoice is valid as BASIC WL but not as EN16931, which requires lines.

```sql
SELECT rule, location, message
FROM validate_document('test/data/committed/akretion/xml/factur-x-basicwl.xml', schema := 'cii-en16931');
```

## Reading a finding

`location` is an XPath with a position on every step: `/ubl:Invoice[1]/cac:LegalMonetaryTotal[1]/cbc:PayableAmount[1]`.
`/@currencyID` at the end means the attribute. Common rules:

| Rule | Typical cause | What to tell the sender |
|---|---|---|
| `xsd.unexpected_element` | element misplaced or unknown, or a required one before it is missing (the message lists what was expected) | fix the element order / add the missing element |
| `xsd.missing_element` | a required element missing at the end of its parent | add it |
| `xsd.too_many` | an element repeated, e.g. two invoice numbers | send one |
| `xsd.datatype` | `2016-13-04` as a date, `1,5` as a decimal | use ISO dates and a decimal point |
| `xsd.length` | unit code longer than 3 characters | use the UN/ECE Rec 20 code |
| `xsd.attribute_missing` | amount without `currencyID` | add the currency |
| `xsd.no_schema` | ZUGFeRD 1.0, Order-X, or a PDF without an e-invoice | not in scope; read it with the read-inbox skill |

A file that cannot be opened is a row with `kind = 'io'` and `read.io`. A file that does not parse is a row
too (`kind` syntax, limit or pdf) with the reader's rule (`xml.doctype`, `pdf.encrypted`, ...). Neither
fails the query.

`xsd.attribute_unexpected` on `@xsi:nil` or `@xsi:type` means the sender used XML Schema instance
attributes that these schemas do not allow. Content inside UBL extensions is checked only where the
UBL schemas declare it; signatures (xmldsig, XAdES) are not checked.
