# 02 Structural validation

Before an invoice is booked, it should at least be valid against its schema. A missing element, a UBL
date like `2016-13-04` or an amount without a currency breaks downstream processing. Two functions check
that from SQL.

- `validate_document(files)` returns **one row per violation**, with an XPath to the place. A valid
  file returns no rows.
- `document_valid(content [, schema])` returns **true, false or NULL** for a BLOB or XML text, for
  example from `read_blob` or a table column. NULL means no schema covers the document.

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

Every step of the XPath carries its position, so the path addresses exactly one element; `/@name`
addresses an attribute. One content-model violation is reported per parent element, not a cascade,
and validation continues into the children. The prefixes are fixed, whatever the file itself uses:

| Prefix | Namespace |
|---|---|
| `rsm` | `urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100` |
| `ram` | `urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100` |
| `udt` / `qdt` (CII) | `urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100` / `…:QualifiedDataType:100` |
| `ubl` | `urn:oasis:names:specification:ubl:schema:xsd:Invoice-2` (or `CreditNote-2`) |
| `cac` / `cbc` / `ext` | `urn:oasis:names:specification:ubl:schema:xsd:CommonAggregateComponents-2` / `CommonBasicComponents-2` / `CommonExtensionComponents-2` |
| `xsi` | `http://www.w3.org/2001/XMLSchema-instance` |
| `ns1`, `ns2`, … | any other namespace, numbered in order of appearance **in that file** (not stable across files) |

`severity` is `error` for every finding and `info` for `xsd.no_schema`; `scope` is always `structural`.
Business-rule checks would use other values.

A valid file gives no row, so to tell a clean file from one that was never read, join with `glob()`.
Both name files the same way:

```sql
SELECT g.file, count(v.rule) AS findings
FROM glob('test/data/xsd_mutants/*.xml') g
LEFT JOIN validate_document('test/data/xsd_mutants/*.xml') v ON v.filename = g.file
GROUP BY g.file ORDER BY g.file;
```

## A gate in one query

`document_valid` fits into a `WHERE` or a `CASE`. Name a schema as second argument to check a column
against a stricter profile, e.g. `document_valid(content, 'cii-en16931')`:

```sql
SELECT filename, document_valid(content) AS valid
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml')
ORDER BY filename;
```

- **true**: a schema applies and nothing was found.
- **false**: a violation, or input that cannot be read.
- **NULL**: no schema covers the document (ZUGFeRD 1.0, Order-X, a PDF without an e-invoice, XML that is
  not an e-invoice).

`WHERE document_valid(content)` keeps only checked, valid documents. To see why a value is false, run
`validate_document` on the file it came from.

## Rules

| Rule | Meaning |
|---|---|
| `xsd.root` | the root element is not the schema's (an Order where an Invoice was expected) |
| `xsd.unexpected_element` | an element the schema does not allow at that point: unknown or misplaced, or a required element is missing before it (the message names what was expected) |
| `xsd.missing_element` | a required element is missing at the end of its parent |
| `xsd.too_many` | an element repeats more often than allowed |
| `xsd.text` | text inside an element that may only contain elements |
| `xsd.datatype` | not a valid date, decimal, boolean, … |
| `xsd.length` | too short or too long (e.g. a unit code over 3 characters) |
| `xsd.enumeration` | not one of the allowed values |
| `xsd.pattern` | the text does not match the type's pattern (a KSeF NIP with a letter, a date with a time zone) |
| `xsd.range` | a number or date outside the type's bounds (a KSeF date before 2006-01-01, a percentage over 100) |
| `xsd.digits` | more digits, or more decimal places, than the type allows (a KSeF amount with three decimals) |
| `xsd.fixed` | a value that differs from the one the schema fixes (KSeF `kodSystemowy="FA (3)"`) |
| `xsd.union` | valid for none of the member types of a union type |
| `xsd.attribute_missing` / `xsd.attribute_unexpected` | a required attribute is missing / an undeclared one is present |
| `xsd.too_many_violations` | the document had more than `max_violations` (default 1000) findings: the first `max_violations` are listed, then this row, and the rest of that document is skipped |
| `xsd.no_schema` | `kind = 'scope'`, severity `info`: no schema covers the document (ZUGFeRD 1.0, Order-X, other classes, a PDF without an e-invoice). Not a violation. |

A file that cannot be read is a row as well, not a failed query, so `validate_document` needs no
`ignore_errors`:
- a path that does not exist or cannot be opened gives `kind = 'io'` and the rule `read.io`;
- a file that does not parse gives `kind` `syntax`, `limit` or `pdf`, with the reader's rule
  (`xml.doctype`, `xml.encoding`, `limit.nodes`, `pdf.encrypted`, …).

Such a file-level row has a NULL `document_index`: there is no document in it. Every rule, what it
means and what to do: [03 Errors and warnings](03-errors.md).

For a scheduled run over a folder, `allow_empty := true` turns "no files match" into zero rows, and
`maximum_object_size` (16 MiB by default) bounds both the file and its parse:

```sql
SELECT kind, rule, count(*) AS findings
FROM validate_document('test/data/committed/kosit/**', allow_empty := true)
GROUP BY ALL ORDER BY ALL;
```

## Details worth knowing

- **CII dates are text in the schema.** `udt:DateTimeString` with `format="102"` is a string in the
  Factur-X XSDs, so `20161304` passes structural validation (libxml2 agrees). `read_invoice` parses the
  dates: a bad one gives a NULL `issue_date` and one `map.value` warning at `issue_date`. UBL dates are `xs:date` and are
  checked here.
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
