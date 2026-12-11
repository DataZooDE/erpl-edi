# 02 Structural validation

Before an invoice is booked, it should at least be well-formed against its schema. A missing element,
a date like `2016-13-04` or an amount without a currency breaks downstream processing. Two functions
check that from SQL.

- `validate_document(files)` returns **one row per violation**, with an XPath to the place. A valid
  file returns no rows.
- `document_valid(content)` returns **true or false** for a BLOB or XML text, for example from
  `read_blob` or a table column.

The checks are **structural only**: the XSD of the document's standard and profile. EN 16931, XRechnung
and Peppol **business rules** (Schematron: VAT arithmetic, code lists, conditional fields) are not
executed. Every row carries `scope = 'structural'` to make that explicit. For legal validation, use the
KoSIT validator or Mustang.

## Which schema is used

The schema follows the detected document, so a Factur-X BASIC WL invoice is checked against the BASIC WL
schema, not against EN16931:

| Detected | Schema |
|---|---|
| CII, profile MINIMUM / BASIC WL / BASIC / EN16931 / EXTENDED | `cii-minimum` … `cii-extended` (Factur-X/ZUGFeRD 2.x schemas) |
| XRechnung CII | `cii-en16931`; with the XRechnung extension `cii-extended` |
| UBL Invoice / CreditNote (XRechnung UBL, Peppol BIS) | `ubl-invoice` / `ubl-creditnote` (UBL 2.1) |
| an e-invoice embedded in a PDF | the schema of the embedded XML |

`schema :=` overrides the choice:

```sql
SELECT rule, location, message
FROM validate_document('test/data/committed/akretion/xml/factur-x-basicwl.xml', schema := 'cii-en16931');
```

The BASIC WL invoice has no lines, which EN16931 requires before the header agreement, so this returns one
`xsd.unexpected_element` row. Under its own profile the same file is valid.

## Checking a batch

```sql
SELECT filename, rule, location, message
FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                        'test/data/xsd_mutants/ubl_bad_date.xml',
                        'test/data/xsd_mutants/cii_missing_settlement.xml'])
ORDER BY filename;
```

| filename | rule | location | message |
|---|---|---|---|
| …/cii_missing_settlement.xml | `xsd.missing_element` | `/rsm:CrossIndustryInvoice[1]/rsm:SupplyChainTradeTransaction[1]` | ram:ApplicableHeaderTradeSettlement is required here |
| …/ubl_bad_date.xml | `xsd.datatype` | `/ubl:Invoice[1]/cbc:IssueDate[1]` | '2016-13-04' is not a valid xs:date |

The valid KoSIT invoice produces no row.

The XPath uses the usual prefixes (`rsm`, `ram`, `udt`, `qdt` for CII; `ubl`, `cac`, `cbc`, `ext` for
UBL; `ns1`, `ns2`, … for any other namespace). Every step carries its position, so the path addresses
exactly one element, and `/@name` addresses an attribute. One content-model violation is reported per
parent element, not a cascade, and validation continues into the children.

## A gate in one query

`document_valid` fits into a `WHERE` or a `CASE`:

```sql
SELECT filename, document_valid(content) AS valid
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml')
ORDER BY filename;
```

It is true only when a schema applies and no violation was found. It is false for any violation,
for input that cannot be read, and for a document outside the schema set.

## Rules

| Rule | Meaning |
|---|---|
| `xsd.root` | the root element is not the schema's (an Order where an Invoice was expected) |
| `xsd.unexpected_element` | an element the schema does not allow at that point: unknown, misplaced, or a required element before it is missing |
| `xsd.missing_element` | a required element is missing at the end of its parent |
| `xsd.too_many` | an element repeats more often than allowed |
| `xsd.text` | text inside an element that may only contain elements |
| `xsd.datatype` | not a valid date, decimal, boolean, … |
| `xsd.length` | too short or too long (e.g. a unit code over 3 characters) |
| `xsd.enumeration` | not one of the allowed values |
| `xsd.attribute_missing` / `xsd.attribute_unexpected` | a required attribute is missing / an undeclared one is present |
| `xsd.too_many_violations` | more than `max_violations` (1000) findings; the rest are not listed |
| `xsd.no_schema` | no schema in scope: ZUGFeRD 1.0, Order-X, other classes, a PDF without an e-invoice |

A file that cannot be read is a row as well, not a failed query:
- a path that does not exist or cannot be opened gives `kind = 'io'` and the rule `read.io`;
- a file that does not parse gives `kind` `syntax`, `limit` or `pdf`, with the reader's rule
  (`xml.doctype`, `limit.nodes`, `pdf.encrypted`, …; see guide 01).

## Details worth knowing

- **UBL extensions** (`ext:UBLExtensions`) accept content from other namespaces. As in libxml2, an
  element there that the UBL schemas declare (a `cbc:` date, for example) is still checked; unknown
  elements are not, but known elements inside them are. XML signature and XAdES elements are not
  checked.
- **`xsi:` attributes.** `xsi:schemaLocation` is ignored. `xsi:nil` and `xsi:type` are findings: no
  element of these schemas may be nil, and type substitution is not supported.
- **Whitespace** follows the XSD types: amounts and codes may carry surrounding spaces, and line
  breaks inside a normalizedString (such as `currencyID`) count as spaces.

## How it works

The schemas are compiled into compact rule tables when the extension is built: the Factur-X/ZUGFeRD 2.x
profile XSDs and UBL 2.1, as published with the Mustang project. There is no XSD engine at runtime and
nothing is downloaded. Every corpus file and every test mutant is checked against every schema with
libxml2 (`make xsd_diff`), and the two agree on all of them.
