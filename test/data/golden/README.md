# Golden files: the independent oracle

`core_fields.csv` and `corpus_fields.csv` hold the expected core EN 16931
fields for a set of e-invoices. They are produced by `codegen/golden_xpath.py`,
which uses only `lxml` XPath (namespace-aware, real namespace URIs) and `pypdf`.
It shares no code with the C++ extension, so the SQL tests that compare
`read_invoice()` output against these CSVs are checking two independent readings
of the same XML.

- `core_fields.csv`: the named set listed in `named_set.txt` (24 files, includes
  external files under `test/data/external`, which is a symlink to downloaded data).
- `corpus_fields.csv`: all `committed/kosit/standard/*.xml`,
  `committed/corpus/{CII,UBL}/*.xml` and `committed/corpus/FX/*.pdf` (147 files).

Columns: `path` (repo-relative, `/`), `syntax` (`cii`/`ubl`, empty for a PDF
without a recognised attachment), `type_code`, `number`, `issue_date`,
`due_date` (`YYYY-MM-DD`), `currency`, `buyer_reference`, `seller_name`,
`seller_vat_id`, `seller_country`, `buyer_name`, `buyer_country`, `line_count`,
`line_net_total`, `tax_exclusive`, `tax_total`, `tax_inclusive`, `prepaid`,
`payable`, `vat_rows`, `first_line_id`, `first_line_quantity`, `first_line_unit`,
`first_line_net`. Amounts are the XML text as written (whitespace stripped), so
`336.9` and `104.90` are kept verbatim; compare them as text or parse both sides.

Resolved ambiguities:

- `tax_total` is the TaxTotalAmount (CII) / `TaxTotal/TaxAmount` (UBL) whose
  `currencyID` equals the document currency; a second total in the tax currency
  (e.g. GBP, SEK) is ignored. `vat_rows` is counted in that same UBL TaxTotal.
- `vat_rows` (CII) counts only header-level `ApplicableTradeTax` under
  `ApplicableHeaderTradeSettlement`, not line-level ones.
- UBL `due_date`: `cbc:DueDate` for Invoice; `PaymentMeans/PaymentDueDate` for
  CreditNote (no cbc:DueDate exists there).
- `line_count` counts every CII line item and, for UBL, top-level lines plus
  nested sub-lines. `first_line_*` is the first line in document order, which
  for CII may be a sub-line (mustang X02 starts with line `0101`).
- Unsupported root elements and any DOCTYPE abort the run (no row is written).

## Regenerate

From the repo root (needs `uv`):

    uv run --script codegen/golden_xpath.py --out test/data/golden/core_fields.csv \
        --list test/data/golden/named_set.txt
    uv run --script codegen/golden_xpath.py --out test/data/golden/corpus_fields.csv \
        test/data/committed/kosit/standard/*.xml test/data/committed/corpus/CII/*.xml \
        test/data/committed/corpus/UBL/*.xml test/data/committed/corpus/FX/*.pdf

`invoic02_derived_detail.csv` (ADR 0011, `invoic02_read.test`) is `--detail` over the e-invoices whose INVOIC02
records are frozen in `invoic02_records/` (`INDEX.csv`, result `frozen`), without the two KSeF files (the oracle
has no KSeF reader): 44 files. The reverse reads those records back and is compared with it, except for what
INVOIC02 does not carry (the named exceptions in the test).

`make goldens` wraps these commands and the `--detail` files. The CSVs are regenerated
only deliberately and reviewed as diffs; a changed golden value means either the
inputs or the oracle changed and must be explained in the commit. Never
regenerate to make a failing extension test pass.

Oracle self-tests: `uv run --with pytest --with lxml --with pypdf pytest codegen/`
(expected values there were typed in by reading the XML by eye).

`segments.csv` and `segments_groups.csv` (ADR 0012, `segments_golden.test`) are the position of every segment of the
committed EDIFACT and X12 files and of the hand-written messages in `../edi_edge/groups`. `codegen/golden_segments.py`
(standard library only) writes them from the published segment directories named in it. Regenerate with
`python3 -I codegen/golden_segments.py`; `make golden_segments_check` fails when they are not current.
