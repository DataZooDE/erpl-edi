# ADR 0004: the invoice model is complete and only grows

Status: accepted, 2026-12-12.

## Context
Users store the columns of `read_invoice` in tables, and the writers for XRechnung, Peppol and ZUGFeRD will build
files from them. What a later change does to a stored table (DuckDB 2.0.1, `INSERT INTO old_table SELECT …`):

| Change | Result |
|---|---|
| new top-level column | binder error, also with `BY NAME` |
| new field inside a STRUCT | inserted, the new value is dropped silently |
| renamed nested field | inserted, the old field is NULL silently |
| wider decimal scale | rounded silently to the old scale |
| STRUCT or scalar → list | error, or the list as text |

## Decision
1. Before the first release the model holds every EN 16931 term (BT-1 to BT-165). `test/sql/model.test` and
   `test/sql/en16931_terms.test` prove it against an independent lxml oracle, value by value.
2. After it, nothing in `test/data/model/invoice_v1.csv` is renamed, moved, removed or retyped. New nested fields may be
   added; a new top-level column needs a note in the release, because stored tables must be rebuilt (guide 01).
3. `payment` holds one payment means with several accounts. EN 16931 allows one code (UBL-SR-47, CII-SR-467) and one
   reference (UBL-SR-44). A second, different value gives the warning `map.repeated`.
4. Prices are DECIMAL(28,10): KoSIT 03.05a has nine decimals. Other amounts stay DECIMAL(19,4).
5. `iban` holds an IBAN, `account_number` any other account. CII says which it is; in UBL the shape decides, not the check
   digits, so that a mistyped IBAN stays visible.
6. `card.masked_number` is kept as written up to ten digits; a longer one is cut to the last four with `map.card_number`. So is one
   with characters that are not ASCII, because other digits could hide there.
   `mandate.debtor_account` is not called IBAN: BT-91 is any account identifier, and samples hold other values.
7. `type_code` 50 is the project in a UBL credit note (BT-11) and the tender in CII (BT-17).
8. The model speaks of VAT. Other taxes (US sales tax in X12 810) get a column of their own when X12 is built; a tax that
   is no VAT must not look like one: it is left out with the warning `map.other_tax`.
9. A structured cash discount, if it comes, is called `payment.cash_discounts[]`; `payment.terms` stays the text of BT-20.

## Consequences
`other_parties`, the order and delivery note of a line, and `envelope` go beyond EN 16931. `envelope` is filled by
EDIFACT and X12 only. Left out, and available in `raw`: structured cash discounts, instalments, third-party payments of the
XRechnung extension, exchange rates, batch and serial numbers.
