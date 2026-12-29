# 03 Errors and warnings

Every problem `erpl_edi` reports has a **rule**: a stable, dotted id such as `xml.doctype` or
`map.value`. Match on the rule in your SQL, not on the message: messages may get clearer between
releases, rules stay.

## Where a problem shows up

| What happened | Without `ignore_errors` | With `ignore_errors := true` |
|---|---|---|
| A usage mistake: wrong argument, unknown option, no matching files, a folder | the query fails at bind time: `read_invoice: … [read.option]` | the same: a usage mistake is never a row |
| A file cannot be read, or is not XML, PDF or EDI at all (a text file, an HTML page) | the query fails: `read_invoice: <file>: <message> [rule] (use ignore_errors := true …)` | a row with `status = 'error'` and `error` filled |
| A file reads, but is no business document we know (other XML, a PDF without an e-invoice) | a row with `status = 'unrecognised'` | the same |
| A file is a business document of another class (an order in `read_invoice`) | a row with `status = 'not_an_invoice'` (`not_a_<class>` in the other readers) | the same |
| A file reads, but something in it is off | a row with `status = 'warning'` and the details in `warnings` | the same |
| A PDF without an e-invoice was read by an LLM (`llm := 'fallback'`) | a row with `status = 'extracted'`, always, also without warnings: the values come from a model, not from XML | the same |
| The LLM call failed (`llm.*` below) | the query fails: `read_invoice: <file>: <message> [llm.…]` | a row with `status = 'error'`, `error.kind = 'llm'` |
| A structural (XSD) finding | `validate_document` returns a row per finding; it never fails on content | – |

`error` and every element of `warnings` have the same shape:

| Field | Content |
|---|---|
| `kind` | `io`, `parse`, `pdf`, `limit`, `mapping`, `edi-syntax`, `edi-structure`, `llm` |
| `severity` | `error`, `warning`, `info` (`info` is a note, not a problem; it does not make `status` a warning) |
| `rule` | the stable id, listed below |
| `location` | where: an XPath (`/rsm:CrossIndustryInvoice/…`), a column path (`totals.payable`, `lines[3].price.net`), a PDF position (`pdf:obj 12`, `pdf:attachment factur-x.xml`), an EDI segment (`segment 7 NAD+SU`) or an IDoc record (`segnum 83 E1EDP26+003 BETRG`: the record's SEGNUM, the segment type, `+` and the qualifier when the segment has one, and the field) |
| `message` | what is wrong and, where there is one, what to do |

Group the problems of an inbox by rule:

```sql
SELECT error.rule, count(*) AS files
FROM read_invoice('test/data/hostile/**', ignore_errors := true)
WHERE status = 'error'
GROUP BY ALL ORDER BY files DESC, error.rule;
```

```sql
SELECT w.rule, w.location, count(*) AS times
FROM read_invoice('test/data/edge/*.xml'), UNNEST(warnings) AS t(w)
GROUP BY ALL ORDER BY ALL;
```

What real inbox debris looks like (an empty upload, a saved login page, truncated downloads, foreign
XML; the files are in `test/data/debris`):

```sql
SELECT parse_filename(filename) AS file, status, coalesce(error.rule, warnings[1].rule) AS rule,
       coalesce(error.message, warnings[1].message) AS message
FROM read_invoice('test/data/debris/*.{xml,pdf}', ignore_errors := true)
ORDER BY file;
```

## Usage mistakes (query errors, never rows)

| Rule | Means | What to do |
|---|---|---|
| `read.no_files` | the path or glob matches no file | check the path; in a scheduled job pass `allow_empty := true` to get zero rows instead |
| `read.directory` | the path is a folder | read what is in it: `'folder/*'`, or `'folder/**'` with subfolders |
| `read.files` | `files` is NULL, contains a NULL, or is an empty name | pass a path, a glob or a list of paths |
| `read.glob` | the file system cannot list the pattern (HTTP has no directory listing) | over `https://` pass the URLs as a list |
| `read.pattern_limit` | the `{a,b}` alternatives expand to more than 4096 patterns, or the pattern is longer than 4096 characters or has more than 64 `{` groups | simplify the pattern or pass a list |
| `read.option` | an option is NULL, out of range or unknown (`format := 'xrechnungg'`) | the message lists the allowed values |
| `read.json` | the `document`/`raw` columns need DuckDB's json extension, which could not be loaded | `INSTALL json; LOAD json;`, or leave those columns out |
| `validate.schema` | `schema :=` names no known schema | the message lists the schema ids |
| `rules.overlap` | `apply_partner_rules`: two rules match one message; the text names the message and the rules | narrow a `WHERE`, or make one rule of them |
| `rules.columns` | a rule leaves a column out, adds one or gives it another type; the text lists them | cast the value to the type of its column; put your own columns into the messages first |
| `rules.name` | the rules have no column `rule`, it is not VARCHAR, or it is NULL for a message | end each rule with `'partner: what is different' AS rule` |
| `rules.message` | a rule returns a message that is not in the messages (one that is there is not noticed) | do not change `filename` or `document_index` |
| `rules.messages` | the messages are not rows of a reader, have a column `rule` already, or have a message twice | pass the rows of `read_invoice` as they were read; read each file into the table once |

The IDoc macros stop with a message, without a rule: `invoic02_to_invoice needs the erpl_idoc extension: INSTALL
erpl_idoc FROM community; LOAD erpl_idoc;` when it is not loaded; `invoic02_to_invoice needs erpl_idoc >= v2026.12.18
(loaded: v2026.12.15): FORCE INSTALL erpl_idoc FROM 'https://get.erpl.io'; then restart DuckDB` when it is too old (a local
build without a date version passes); and `'0000000010276229' is neither a file nor a table or view: for a file in
the working directory write './0000000010276229'` for a name that is neither.

A misspelt parameter name is reported by DuckDB with a suggestion:
`Invalid named parameter "ignore_error" for function read_invoice … Did you mean: "ignore_errors"`.

## A file that cannot be read (error rows)

| Rule | Means | What to do |
|---|---|---|
| `read.io` | the file cannot be opened or read (missing, no permission, connection lost) | check the path and the credentials; for remote files retry |
| `read.empty` | the file is empty (0 bytes) | usually an upload or a copy that failed: fetch it again |
| `detect.unknown` | not an e-invoice PDF or XML (the message says what it looks like: an HTML or XHTML page, a JPEG, a ZIP, plain text with its first 16 characters …) | nothing to read; filter these out with `status = 'error'` |
| `detect.format_mismatch` | `format :=` insists on a format, and the file has another | `format :=` is an assertion, not a filter: use `WHERE format = '…'` to filter |
| `xml.malformed` | not well-formed XML; "ends unexpectedly" means a truncated file | ask the sender for the file again |
| `xml.doctype` | the XML has a DOCTYPE; refused, because a DTD can carry entity bombs and external entities (XXE) | e-invoices never need one: reject the file |
| `xml.namespace` | an element uses a namespace prefix that is not declared | the file is broken: ask the sender |
| `xml.encoding` | in `validate_document`: the bytes are not valid in the declared encoding (typically Latin-1 bytes in a file that says UTF-8) | ask the sender to fix the encoding declaration (`read_invoice` still reads the file, with a warning) |
| `pdf.malformed` | the PDF structure is broken (bad cross-reference table, truncated stream, …) | ask the sender for the file again |
| `pdf.damaged` | the PDF is truncated or damaged, and no embedded e-invoice could be found in what is left | almost always an incomplete download or upload: fetch it again. A limit or encryption found in a damaged file keeps its own rule (`limit.*`, `pdf.encrypted`), with the damage noted in the message |
| `pdf.encrypted` | the PDF is encrypted | e-invoice PDFs must not be encrypted (PDF/A-3): ask for an unencrypted one |
| `pdf.cycle` | the PDF's object references loop | the file is broken or hostile: reject it |
| `pdf.unsupported_filter` | a stream uses a compression filter the reader does not decode (e.g. a TIFF predictor) | report it with the file if it is a genuine e-invoice |
| `pdf.too_large` | a stream decodes to more than its allowed size | see `limit.decoded_bytes` |
| `pdf.absurd_size` | the PDF claims an impossible number of objects | the file is broken or hostile: reject it |
| `map.root` | the root element is not one the invoice mapper handles (detection normally prevents this) | report it with the file |

## Limits (error rows)

The readers bound their work per file, so one hostile file cannot exhaust memory or time. Memory grows
with the number of files read at once (one per thread): a file may use about its own size five times
over plus `maximum_object_size` while it is parsed. These allocations are outside DuckDB's
`memory_limit`; for untrusted uploads lower `SET threads` and run the job with a memory limit of its own
(a container, a cgroup). A legitimate invoice
does not come near these limits, except the file size.

| Rule | Means | What to do |
|---|---|---|
| `limit.input_bytes` | the file is larger than `maximum_object_size` (16 MiB by default) | raise `maximum_object_size` if the file is genuine (scanned ZUGFeRD PDFs can be large) |
| `limit.decoded_bytes` | the decompressed content is larger than allowed: a few times the file size plus `maximum_object_size`, at most 256 MiB (typically a decompression bomb) | reject the file. For a file you trust, `SET erpl_edi_max_decompressed_size = <bytes>`; the value you set is then the limit, `0` brings back the automatic one |
| `limit.nodes` | more than 5 million XML nodes or PDF objects | reject the file |
| `limit.depth` | nesting deeper than 256 levels | reject the file |
| `limit.namespaces` | more than 256 namespace declarations in scope | reject the file |
| `limit.attachments` | more than 64 embedded files in a PDF | reject the file |
| `limit.work` | the PDF needs more parsing work than any invoice would | reject the file |
| `limit.memory` | out of memory while parsing | read fewer files at once (`SET threads`), or give the process more memory; DuckDB's `memory_limit` does not cover the parser |

Cancelling a query (Ctrl-C, `interrupt()`) stops it with DuckDB's interrupt error; it never becomes an
error row (`limit.cancelled` is the core's internal name for it).

## Warnings: the file reads, something is off

| Rule | Means | What to do |
|---|---|---|
| `map.missing` | the invoice has no number, issue date, currency or amount due (the core fields needed to book it); for the classes of [guide 08](08-orders-and-despatch.md): an order or order change without number, issue date or line, an order response without order reference or response code, a despatch advice without number or line, a delivery schedule without number or item. The `location` names the column. As info: an X12 855 line without `ACK` (its status is NULL: silence is not acceptance) | ask the sender; the row is `warning`, not `ok` |
| `map.value` | a value does not fit its column (not a number, too many digits, an impossible date or a year outside 1900-2999, a CII date in another format than `102`); the column is NULL. One warning per value, `location` is the column. Also: more decimal places than the column has, rounded (trailing zeros such as `10.000000` are exact and give no warning) | the `location` names the column and the message the text found; fix the source, or read it from `raw` |
| `map.code` | an X12 unit has no UN/ECE Rec 20 code in the closed unit map: `unit` is left empty | the X12 code is in `raw`; ask the partner for a unit of the map, or map it in SQL |
| `map.repeated` | a value EN 16931 allows once (payment means code, payment reference, card, mandate, creditor identifier, tender, object of the invoice or a line …) occurs again with a different value; the first is kept, `location` is the XPath (in EDI the segment, `segment 7 NAD+SU`; also a second party of one role. As info: an EDI summary `ALC` that repeats a header `ALC` and is counted once) | check the others in `raw`; the sender's file breaks the standard |
| `map.due_date` | the payment terms name several dates (cash discount, instalments), and the first is in `due_date`; or the only dated term also grants a cash discount | read `payment.terms` before you schedule the payment |
| `map.card_number` | the card number is not masked (more than ten plain digits, or characters that are not ASCII); `payment.card.masked_number` keeps the last four digits (`raw` still has the source text) | tell the sender: an invoice must not contain it |
| `map.other_tax` | a tax that is not VAT, e.g. an excise duty. It is not in `vat_breakdown` or the VAT fields, because it must not look like VAT | read it from `raw`; check the totals by hand |
| `map.base64` | an embedded attachment is not valid base64; its `content` is NULL | ask the sender |
| `map.not_yet` | a format we detect but cannot map yet (KSeF FA(2), CII Order-X, the parked EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT, RECADV and X12 860, 861, 862, and other EDIFACT and X12 messages without a mapping); in `read_document` the `status` is `unmapped`; the source tree is in `raw` | read the fields you need from `raw` |
| `read.not_an_invoice` | `read_invoice` read a document that is not an invoice (a PDF without an e-invoice, an order) | nothing: it is in the inbox, but not an invoice |
| `read.not_a_despatch_advice` | `read_despatch_advice` read a document that is not a despatch advice (an invoice, an order) | nothing: read it with the reader of its class (`read_document` shows the class) |
| `read.not_an_order` | `read_order` read a document that is not an order (an invoice, an order change, an ASN) | nothing: read it with the reader of its class (`read_document` shows the class) |
| `read.not_an_order_change` | `read_order_change` read a document that is not an order change (an order, an invoice) | nothing: read it with the reader of its class |
| `read.not_an_order_response` | `read_order_response` read a document that is not an order response (an order, an invoice) | nothing: read it with the reader of its class |
| `read.not_a_delivery_schedule` | `read_delivery_schedule` read a document that is not a delivery schedule (an order, an invoice) | nothing: read it with the reader of its class |
| `xml.encoding` | invalid bytes for the declared encoding were replaced by `�` (U+FFFD); or the file declares an encoding the reader does not decode (anything but UTF-8/16/32, ASCII, Latin-1 and Windows-1252), so it was read as UTF-8 | names may be garbled: ask the sender to fix the encoding declaration |
| `pdf.damaged` | the PDF is truncated or damaged (or complete, with wrong cross-reference offsets: the message says which), but the embedded invoice was recovered | the invoice is complete; consider fetching the PDF again |
| `pdf.attachment_skipped` | an e-invoice attachment could not be decoded; another one was used | check which was used (`pdf_attachments()`) |
| `pdf.multiple_candidates` | the PDF carries more than one e-invoice attachment; the best-ranked one was read | `pdf_attachments()` lists them all |
| `pdf.xmp_profile` | the PDF's XMP metadata names another profile than the XML | the XML wins; tell the sender their PDF metadata is inconsistent |
| `pdf.hybrid_override` | a hybrid-reference PDF whose two cross-reference sections disagree; read as PDF 1.5 readers do | other readers may see a different file: treat with care |

## KSeF

What the KSeF reader reports besides the warnings above ([09 KSeF](09-ksef.md)):

| Rule | Means | What to do |
|---|---|---|
| `map.ksef_rate` | a bucket's rate could not be found: no line, no `P_12Z` and no rate of the bucket fits `P_14`/`P_13`; `rate` is NULL | read the rate from the lines in `raw`, or ask the sender |
| `map.totals` | as above; in KSeF also when `Rozliczenie/DoZaplaty` is not `P_15` plus `Obciazenia` minus `Odliczenia` (the schema's own rule), or `SumaObciazen`/`SumaOdliczen` is not the sum of its entries | check `ksef.settlement` before you pay |
| `map.assumed` | info: a line's `P_10` (discount) only adds up per unit, so it was taken as quantity × `P_10` | check the line |
| `map.not_carried` | info: an element without a column (`Zalacznik`, `Zamowienie`, `Rejestry`, `Transport`, a GLN …), once per element path | read it from `raw` |
| `map.converted` | info: a line erpl_edi wrote for a document allowance or charge (its `DodatkowyOpis` marker `erpl-edi:v1:BG-20` or `BG-21`) was read back as that allowance or charge | nothing to do |
| `map.converted_kept` | info: a line carries such a marker, but its `P_8B`, `P_9A` or `P_11` no longer fit it (someone edited the file); it stays a line, and the marker stays a line note | check the line |

When writing, FA(3) needs more than EN 16931 and has less room ([09 KSeF](09-ksef.md#5-writing-fa3)):

| Rule | Means | What to do |
|---|---|---|
| `write.converted` | info: a document allowance or charge became a line of its own (FA(3) has no document-level ones), with a marker that reads back as the allowance or charge | nothing to do; tell the buyer if their system shows lines only |
| `write.defaulted` | info: an annotation (`P_16` … `P_PMarzyN`, `JST`, `GV`) that no fact, column or option decides was written as "no" | check it for the invoice: this is not tax advice. Set the `ksef.annotations` column or the COPY option |
| `write.dropped` | info: a field FA(3) has no place for was left out because `drop` names it | nothing to do |
| `write.not_carried` | a filled field FA(3) has no place for; the message names the `drop` entry that leaves it out | `drop := ['buyer_reference', …]`, `allow_lossy`, or leave the field NULL |
| `write.value` | a value FA(3) cannot take: a NIP that fails its check digit or pattern, a date before 2006 (2016 for payment dates) or after 2050-01-01, `ksef.generated_at` with an offset, an e-mail without `@`, too many characters or decimals; or a 381 whose amounts add up below zero (write it as 384) | fix the column the `location` names |

## EDIFACT and X12

What the reader does with each case is in [06 EDIFACT and X12](06-edi.md#when-a-partners-file-is-not-quite-right).
Warnings (`kind` `edi-syntax`; the message is read):

| Rule | Means | What to do |
|---|---|---|
| `edi.syntax.count` | a UNT/SE, GE or UNZ/IEA count does not match what the file holds; also data after the last interchange | tell the partner; their translator counts wrong, and other receivers reject the file |
| `edi.syntax.reference` | a UNT/SE, GE or UNZ/IEA control reference does not repeat its header | as for `count` |
| `edi.syntax.charset_mismatch` | the bytes are UTF-8 although UNB declares another set (often UNOA with umlauts); read as UTF-8. Severity info on read (status stays `ok`), a warning in `validate_document` | nothing to do for reading; tell the partner to declare UNOW |
| `edi.syntax.charset` | a character set that is not built in (UNOD..UNOK: read as ISO 8859-1), X12 bytes that are not UTF-8 (read as Windows-1252); a file error for UNOX | check names with accents in `raw` |
| `edi.syntax.line_breaks` | line breaks inside segments (a file wrapped at a fixed width) were dropped | nothing; the values are complete |
| `edi.syntax.no_envelope` | the file starts at UNH, without UNB: read with default separators | ask for the full interchange if you need sender and receiver |
| `edi.syntax.group` | UNG names another message version than UNH; UNH wins | nothing |
| `edi.syntax.separator` | X12 ISA11 equals another separator, so the file has no repetition separator | nothing |
| `edi.syntax.structure` | a segment outside any message (between UNZ and UNB, or before UNH), once per tag | tell the partner |
| `edi.structure.line_count` | X12 `CTT01` is not the number of line segments (810 `IT1`, 850/855 `PO1`, 856 `HL`, 830 `LIN`; kind `edi-structure`), also without mapping | tell the partner |
| `edi.structure.hl_parent` | an X12 856 `HL` names a parent (HL02) that does not exist, comes later, or is itself; or its id (HL01) was used before, or it would be deeper than 99 levels. The HL hangs from the root, its lines are still read (in `read_despatch_advice`; `validate_document` does not check it yet) | ask the sender for a corrected ASN; until then check `packages` and `package_path` by hand |
| `edi.structure.cps_parent` | the same for an EDIFACT DESADV `CPS` (7164 id, 7166 parent) | as for `edi.structure.hl_parent` |
| `edi.diagnostics_capped` | info: more than 99 findings for one message or interchange; the rest are not listed | look at the file with `edi_segments()` |
| `edi.syntax.tag` | a segment tag outside a message is not 1-3 letters or digits | as above |
| `map.not_carried` | a segment or qualifier the invoice model has no column for, once per tag and qualifier with a count | read it from `edi_segments()` or `raw` |
| `map.totals` | the stated totals do not add up (lines vs line total, line total ± allowances, charges, tax vs total with tax, minus prepaid vs amount due); in an X12 830, the SDQ quantities of an FST do not add up to its FST01 (the SDQ lines count, `period_total` keeps the stated total); in an X12 856, the SN1 of the packs below an item do not add up to the item's SN1 (the item's quantity is kept once, the split is unknown: `package_ids`); the stated values are kept; the first 20 per document are always listed, more count against the cap of 100 findings | check the invoice before you pay it; for a schedule, ask the buyer which figure is meant |
| `map.totals_unchecked` | info: a totals check could not be made (a line or document allowance without an amount, a stated total or tax amount that is not a number) | check the totals by hand |
| `map.assumed` | info: X12 810 without `CUR`; the amounts are taken as USD. X12 855 without `BAK09`: the date of `GS04` is the acknowledgement date | nothing, unless the partner bills in another currency |

An interchange's own findings (UNZ/IEA counts, charset) are on every message's row when reading, and one row with a
NULL `document_index` in `validate_document`, where counts, references, tags, structure and line counts are errors.

Error rows: `edi.syntax.truncated` (a message without UNT/SE: only that message), `edi.syntax.tag` inside a message
(only that message), `edi.syntax.start` (not EDIFACT or X12, or no segment at all), `edi.syntax.separator` (a UNA or
ISA that cannot be read), `edi.syntax.release` (a release character at the end of the file), `edi.syntax.charset`
for UNOX, `edi.syntax.no_message` (an envelope without a message), and the limits `limit.edi_elements`,
`limit.edi_components`, `limit.edi_repetitions`, `limit.edi_segment` (the same names for EDIFACT and X12; inside a
message they fail only that message, in the envelope the file).

`edi_segments()` on a file that is not EDIFACT or X12 fails with `edi.syntax.not_edi`.

## Structural validation (`validate_document` rows)

The `xsd.*` rules and `xsd.no_schema` are explained in [02 Structural validation](02-validation.md#rules).
A file that cannot be read gives one row with the read rule from the tables above (`kind` `io`,
`syntax`, `pdf` or `limit`, and a NULL `document_index`).

## Rejections: an invoice that cannot become an IDoc

`invoice_to_invoic02_fields` and `invoice_to_invoic02_rejections` ([guide 04](04-invoices-to-sap-idocs.md))
give one row per problem with a stable `code`. For a mapping gap, `kind` and `source` are the row to add. With
`structure := ...` each row also names the record the problem is in: `segnum` and `psgnum`, and in the rejections a
`location` like the reader's, `segnum 3 E1EDKA1+RS NAME1` (without the tree: `E1EDKA1+RS NAME1`). The error of
`invoice_to_invoic02` quotes it (`e.g. 123456XX at segnum 3 E1EDKA1+RS NAME1: ...`), and so does every error of
`invoic02_fields_to_records` (`in.xml IDoc 1 segnum 3 E1EDKA1+RS NAME1: ...`).

| Code | Means | What to do |
|---|---|---|
| `mapping.missing` | a value has no row in your mapping or the shipped one | yours to fix: add a row for `kind`, `source` |
| `mapping.invalid` | a row has a target the mapping does not know (a misspelt `po_item_rule`, a `not_carried` other than `reject`/`accept`) | yours to fix: correct the row |
| `mapping.ambiguous` | reading an IDoc back: one SAP code inverts to two rows of your mapping (`mapping sd_map: unit 'PCE' inverts to C62 and H87; mark one of them 'out'`). For a unit, tax code or PO number only that value is NULL, with this warning | yours to fix: give one of the rows `direction` `out` ([guide 04](04-invoices-to-sap-idocs.md#writing-and-reading-back-the-direction-column)) |
| `invoice.incomplete` | no number, issue date, document type, currency, seller, buyer, net total, gross total or amount due | ask the supplier for a correct invoice |
| `invoice.no_lines` | a header-only invoice (Factur-X MINIMUM, BASIC WL) | book it by hand, or ask for a profile with lines |
| `invoice.lines_total` | the lines do not add up to the line total | ask the supplier |
| `invoice.not_carried` | content or a reader warning the IDoc would lose; `source` says which | look at the invoice; accept the kind only if someone handles it outside the IDoc |
| `invoice.po_conflict` | a line references an item of another purchase order than the one the line itself, or else the header, names | clarify the purchase order; map both references to the same PO if they are the same one |
| `invoice.unreadable` | the file could not be read; the message ends with the reader's rule | see the error rows above |
| `invoice.unmapped` | a recognised format without a mapping yet (KSeF FA(2), an order) | book it by hand |
| `invoice.not_an_invoice` | another document, or a PDF without an e-invoice | nothing, or file it elsewhere |
| `encode.value` | a value does not fit its SAP field (too long); it is never cut | shorten it at the source, or book it by hand |

A broken mapping table is no row: it stops the query with `mapping <name>: <what is wrong>`, naming the row. Two
cases end in their code, so a job can tell them apart:
- `[mapping.invalid]`: a `direction` other than `both`, `out` or `in`; a direction a kind cannot have (`condition`,
  `text_id` and `payment_means` are only read, `not_carried` only written); a target the read-only kinds do not take
  (`condition 'ZFHF' has the target 'FC'; use charge:<UNCL 7161 code>, allowance:<UNCL 5189 code> or skip`).
- `[mapping.ambiguous]`: reading an IDoc back, two rows are read with one code of a qualifier, partner role or document
  type, or two rows with one `condition` or `text_id`:
  `mapping sd_map: partner_role 'AG' inverts to buyer and buyer_alt; mark one of them 'out' [mapping.ambiguous]`.
  A query that only writes IDocs does not check this.

Content that the IDoc leaves out without a rejection (bank accounts, notes, accepted `not_carried` kinds) is no
problem row: `invoice_to_invoic02_omitted` lists it. Internally those rows carry the code `invoice.omitted`, which
`invoice_to_invoic02_fields` and `_rejections` never return.

## IDocs read back: INVOIC02 into invoices

`invoic02_to_invoice` ([guide 04](04-invoices-to-sap-idocs.md#6-from-sap-invoic02-idocs-back-into-invoices)) puts
its findings in `warnings` like a reader, with `kind` `mapping` and a `location` that names the IDoc record:
`segnum 83 E1EDP26+003 BETRG` is the record's SEGNUM (not its position in the file), the segment type, `+` and the
qualifier when the segment has one, and the field. A whole record without a field (`segnum 5 E1EDKA1+RG`), or a
column (`totals.tax_inclusive`) when something is missing. `invoic02_to_invoice_fields` has the same rules per field
in `code`, with `kind` and `source` as columns: the mapping row the value was read through, or the one to add.

| Rule | Means | What to do |
|---|---|---|
| `map.not_carried` | a field or record the invoice columns have no place for, folded per segment and qualifier with a count (`(8 records)`). Info, except where totals may change: an extension segment the dictionary does not know (its SDATA is kept whole in `_fields.value`), and an E1EDK05 condition without a `condition` row (`condition 'ZFHF' (KOTXT 'Est. Line Haul Frt.', BETRG 1281.11) is not read: mapping sd_map has no condition row for it; add one, e.g. INSERT INTO sd_map (kind, source, target, direction) VALUES ('condition', 'ZFHF', 'charge:FC', 'in') (charge:<UNCL 7161 code>, allowance:<UNCL 5189 code>, or skip for a subtotal)`), which are warnings. RG (payer) and an AG next to an RE are info, naming the partner that is read (`E1EDKA1+AG is not read: the buyer is the RE (partner_role buyer)`). A record whose every field is blank is an info row of its own in `_fields`, not a warning | for a condition, run the statement with the code you mean; for an extension segment, read it from `invoic02_to_invoice_fields` |
| `map.other_tax` | an E1EDK04/E1EDP04 with a tax jurisdiction code (TXJCD), or a second E1EDP04 under one item: a tax that is not VAT, kept out of the VAT columns | check the totals by hand |
| `map.value` | a value that is not a number (SAP's `12-` is −12; `1.234,56` is not a number) or a date (`YYYYMMDD`; `00000000` is no date), or a number its column cannot hold (`segnum 20 E1EDP01 MENGE '10000000000000' does not fit lines[].quantity (DECIMAL(19,6))`); the column is NULL, the other IDocs are read | ask the sender |
| `map.repeated` | a value the invoice has once comes again with another value (two E1EDK02 009, E1EDK01 BELNR ≠ E1EDK02 009, a second partner of one role); the first is kept, the message names both records | check which one SAP meant |
| `map.missing` | no number, issue date, currency, seller, buyer, line or gross total (E1EDS01 011); `location` is the column. A file cut inside a record reads without an error (erpl_idoc), and this is how it shows | ask for the IDoc again |
| `map.totals` | the lines (less allowances, plus charges) are not E1EDS01 010, the VAT of E1EDK04 is not 005, or 010 + 005 is not 011; the stated totals are kept. `location` is the E1EDS01 record | check the invoice before you use it |
| `map.due_date` | E1EDK03 028 and the baseline date plus the net days of E1EDK18 disagree; 028 is kept | check the payment terms |
| `map.assumed` | info: an E1EDK04/E1EDP04 tax code without a `tax_code` row is VAT category `S` from its rate above 0 (`mapping sd_map has no tax_code for MWSKZ 'A1': category S assumed from the rate 19 %`); a PARTN without a `vendor`/`buyer_partner` row is an id without a scheme; the cash discount days count from a baseline date other than the issue date | map the tax code with an `in` row to be sure |
| `mapping.missing` | a tax code at 0 % without a `tax_code` row (the category is unknown: `mapping sd_map has no tax_code for MWSKZ 'O1' at 0 %; add it with its VAT category (E exempt, Z zero rated, AE reverse charge, K intra-community, G export, O not subject to VAT), e.g. INSERT INTO sd_map (kind, source, target, direction) VALUES ('tax_code', 'E/0', 'O1', 'in')`), or a BSART without a `document_type` row (`… e.g. INSERT INTO sd_map (kind, source, target, direction) VALUES ('document_type', '380', 'ZF2', 'in')`). Without `mapping :=` the statement inserts into `my_map` and adds `and pass mapping := 'my_map'` | run the statement with the category or code you mean |
| `mapping.ambiguous` | a unit, tax code or PO number that two rows of your mapping read back; the value is NULL | give one of the rows `direction` `out` |
| `read.not_an_invoice` | the IDoc's message type is not INVOIC or its IDoc type not INVOIC02 (an ORDERS05): status `not_an_invoice`, no columns filled | read it with the reader of its type |

A file erpl_idoc cannot read stops the query with erpl_idoc's message (file and byte), also with
`ignore_errors := true`. Here `ignore_errors` means lenient reading (erpl_idoc's `lenient`: the complete records of a
damaged file), not `read_invoice`'s error row: a file it cannot frame (a file under 524 bytes, for example) still
stops the whole batch. `allow_empty := true` gives no rows for a pattern that matches no file, also in a list of
patterns.

## Writing invoices

`check_invoice` returns these as rows (the same STRUCT as `warnings`). COPY and the `to_*` functions fail with the
first ten, each with invoice number, field (`location`), business term and remedy. See
[05 Writing e-invoices](05-writing-invoices.md#rules).

| Rule | Means | What to do |
|---|---|---|
| `write.missing` | a field the format requires is empty (BT number and rule in the message) | fill it; the message says with what |
| `write.total` | a given amount differs from the one computed from the lines | correct it, or leave it out and it is computed |
| `write.value` | a value that cannot be right: a VAT rate of 0.19, a DOUBLE amount or price, a date with a time of day, a VAT id without its country prefix, text that is not valid UTF-8, a sub-line before its parent, a full card number, a GLN with a wrong check digit | the message gives the remedy (`write 19`, `round(x, 2)`, `YYYY-MM-DD`) |
| `write.code` | a code outside its list (unit, country, currency, scheme, payment means, …) | use the listed code; the message names the usual ones |
| `write.not_carried` | the target format cannot hold a filled field, or the reader already lost it | write another format, leave the field out, or pass `allow_lossy` to make it a warning |
| `write.schema` | the written XML failed its XSD | a defect of erpl_edi: please report it |
| `write.file` | an unsafe or colliding file name, an existing file, or a failed write or rename | another `file_column`, `OVERWRITE`, or the file system's message |
| `write.limit` | ZUGFeRD PDF: more than 5 000 lines or 20 000 list entries, a text field over 64 KB, a word over 1 000 characters, over 2 MB of text, a logo over 5 MB or 4096 × 4096 px (an SVG over 50 000 elements), a PDF over 50 MB, a template over 256 KB | split the invoice, shorten the text, a smaller logo or template |
| `write.template` | ZUGFeRD PDF: an own template exceeded its time, memory or stack, crashed, or the helper process cannot run | fix the template, or leave `template` out for the built-in one |
| `write.usage` | an option that cannot work (unknown format, profile, language, an accent that is not `#RRGGBB`); KSeF: a `drop` entry for a field the invoice writes to FA(3) | the message lists what is possible; remove the field from the row instead of dropping it |
| `write.envelope` | EDIFACT / X12: a control number that is NULL, malformed (X12: not a whole number from 1 to 999999999; EDIFACT: over 14 characters, a space or `+ : ' ?`) or used twice in one COPY; a bind error for a sender, receiver, scheme, version or `prepared_at` that UNB or ISA cannot hold | the message names the option or column; `control_column` with a sequence |
| `write.internal` | the PDF renderer failed in a way it should not, or an EDI interchange or KSeF file would not read back as the invoice given | a defect of erpl_edi: please report it |

A warning (`severity = 'warning'`) does not stop the write: BR-CO-25 (no due date or terms), Peppol-only rules in
another format, `write.not_carried` with `allow_lossy`.

## XAdES

`xades_verify` never fails a query for a document: it returns `intact` false and one `reason` ([09 KSeF](09-ksef.md#6-the-ksef-login-xades)).
`detail` names the reference, URI or algorithm.

| `reason` | Means | What to do |
|---|---|---|
| `ok` | intact: the signature and both references are correct over `signed_xml` (not: trusted; no chain or revocation is checked) | read the values from `signed_xml` |
| `malformed` | not well-formed XML, not UTF-8, a DOCTYPE, or a signature element out of shape | ask the sender for the file as signed |
| `limit` | past a budget: 16 MiB input, 2 references, 10 certificates, the canonical output | not a KSeF login request |
| `no_signature`, `multiple_signatures`, `not_enveloped` | no `ds:Signature`, more than one, or not a child of the document element | sign once, enveloped |
| `duplicate_id` | an `Id`/`ID`/`id`/`xml:id` value occurs twice: the reference could point at either | a sign of tampering (wrapping) |
| `unresolved_reference`, `external_reference`, `reference_not_allowed` | a reference that points nowhere, outside the document, or not where the profile allows | not the KSeF shapes |
| `transform_not_allowed`, `c14n_not_allowed`, `algorithm_not_allowed` | a transform, canonicalisation or algorithm outside the profile (SHA-1, MD5, C14N 1.1, a curve other than P-256/384/521 …) | sign with the KSeF clients' settings |
| `key_too_small` | an RSA key below 2048 bits | a stronger key |
| `signed_properties_missing`, `cert_digest_mismatch` | the XAdES signed properties are missing, or their certificate digest fits no certificate given | not a XAdES signature KSeF accepts |
| `digest_mismatch` | the document or the signed properties changed after signing | the file was edited: do not use it |
| `signature_mismatch` | the signature value does not fit the signed info and the key | the file was edited, or the wrong certificate is attached |
| `signer_mismatch` | intact, but not by the certificate given in `certificate :=` | another signer than expected |

Errors of `CREATE SECRET (TYPE ksef)`, `xades_sign` and `ksef_auth_request` are query errors ending in `[xades.<code>]`;
none contains key material:

| Code | Means | What to do |
|---|---|---|
| `xades.key_invalid` | the key or certificate could not be read: a wrong password, a broken PEM, legacy PKCS#12 encryption | check the password; re-export the PKCS#12 with current encryption |
| `xades.key_mismatch` | the private key does not belong to the certificate | pair the key with its own certificate |
| `xades.key_too_small`, `xades.algorithm_not_allowed` | an RSA key below 2048 bits; a curve other than P-256/384/521 or another kind of key | a key KSeF accepts |
| `xades.root_not_allowed` | the secret signs KSeF login requests only (its `sign_roots`) | sign `ksef_auth_request(…)`; widen `sign_roots` only on purpose |
| `xades.multiple_signatures`, `xades.duplicate_id` | the document is already signed, or uses the Ids the signature needs | sign the unsigned request |
| `xades.bad_option` | an argument KSeF would refuse: a challenge that is not 36 characters, a NIP with a wrong check digit, an unknown `context_type`, both or no key sources in the secret, a `certificate :=` of `xades_verify` that is not an X.509 certificate | the message names the argument |

## LLM extraction

How to set it up, what is sent, what it costs and how to review and keep the results:
[guide 10](10-llm-extraction.md). The rules of kind `llm`:

| Rule | Means | What to do |
|---|---|---|
| `llm.config` | a usage mistake, a query error at bind time, nothing is sent: an `llm_*` argument without `llm := 'fallback'` (it would be ignored); `llm` other than `'off'`/`'fallback'`; no `datazoo_ai` secret for SERVICE `'gemini'` or `'openai'`, secrets of both services or two of one service that cover its origin equally without `llm_secret :=`, an unknown `llm_secret`, a secret of a service LLM extraction does not use (`anthropic`, `cloudflare`, …); a secret whose `SCOPE` is not the provider's own `https://` origin or `http://` to a literal loopback IP; `llm_model` that is not 1-64 letters, digits, `.`, `_`, `-`; `llm_input` other than `'pdf'`/`'images'`; `llm_concurrency` outside 1-32; `llm_timeout` outside (0, 86400] seconds; `llm_max_pages` outside 1-1000; `llm_min_confidence` outside 0-1; `format :=` other than `'auto'` with `llm := 'fallback'` | the message names the argument or the secret |
| `llm.inspect` | error row, **nothing was sent**: the guarded helper could not inspect the PDF before sending, `cause:` in the message: `helper` (no usable helper directory), `noexec` (the directory does not allow programs to run), `crash`, `memory`, `time` (the helper's own limits), `pdf` (it cannot parse the PDF), `internal` (a bug). A PDF is only ever sent after the helper checked its size, page count and text layer | for `helper`/`noexec`, `SET erpl_edi_helper_dir` to a private directory programs may run from; otherwise read the invoice by hand |
| `llm.limit` | error row: **before anything is sent**, a limit found while inspecting the PDF (and, with `llm_input := 'images'`, making the page images), named as `cause:` in the message: `pages` (more than `llm_max_pages`, or "the PDF has no pages"), `pdf_size` (more than 64 MiB), `pixels` (all page images together), `output`, `text`, `image` (an image in the PDF too large to decode), `operations` (too much drawing), `page_size` (a page over 200 inches, images only); or the answer is larger than 8 MiB, or the request larger than the provider accepts (HTTP 413) | read the invoice by hand, or raise `llm_max_pages` |
| `llm.render` | error row (`llm_input := 'images'`), nothing was sent: the page images could not be made, `cause:` as for `llm.inspect` (`pdf`, `time`, `memory`, `stack`, `crash`, `noexec`, `helper`) | as for `llm.inspect`; or use `llm_input := 'pdf'` |
| `llm.auth` | error row: the provider refused the API key (HTTP 401, 403, 400 with Gemini's `API_KEY_INVALID`, OpenAI's `invalid_api_key`). **Stops the scan**: the later files of the query are error rows with the same rule, "(not sent: an earlier file got llm.auth)", and are not sent | check the secret's `API_KEY` and what the key may use |
| `llm.model` | error row: the provider does not know the model (HTTP 404); stops the scan like `llm.auth` | check `llm_model` |
| `llm.quota` | error row, not retried: the account has no credit or reached a spending limit (OpenAI's `insufficient_quota`, `credit_balance_exhausted`, `project_spend_limit_exceeded`, `organization_spend_limit_exceeded`; Gemini's spending cap (a 429 `RESOURCE_EXHAUSTED` naming it), Prepay credit depleted, any HTTP 402); stops the scan like `llm.auth` | add credit or raise the limit; reading again later does not help |
| `llm.rate_limit` | error row: the provider limits the rate (HTTP 429) on every attempt (three retries, honouring `Retry-After`), or a `Retry-After` longer than `llm_timeout` leaves; "it was not sent" when an earlier request got a 429 or 503 and this file's turn would come too late | lower `llm_concurrency`, or read again later |
| `llm.http` | error row: the provider could not be reached (connection, TLS certificate, proxy), answered with a redirect (never followed), an unexpected status, or failed (HTTP 503, Gemini also 500, 502, 504: on every attempt; OpenAI's 500, 502, 504: not repeated); the connection was lost after the request left (not repeated, it may be billed); or (OpenAI) answered with status `failed` | check the network and `http_proxy`; for a TLS failure point `SSL_CERT_FILE` at a PEM bundle |
| `llm.timeout` | error row: the file was not done within `llm_timeout` (default 300 s), which covers the inspection, the page images, every attempt and wait, reading the answer and rating it; the message names the configured value and the attempts, and says so when the provider may bill the request | raise `llm_timeout`, or lower `llm_concurrency` |
| `llm.refused` | error row: the provider blocked the request or stopped without a complete answer (Gemini: safety, recitation; OpenAI: a refusal in place of the JSON, or `incomplete_details.reason` `content_filter`) | read the invoice by hand |
| `llm.truncated` | error row: the answer was cut off at the model's output limit (an invoice with very many lines; OpenAI: status `incomplete`, `max_output_tokens` or another reason named in the message) | read it by hand, or split the PDF |
| `llm.schema` | error row: the answer is not the JSON the output schema asks for (not JSON, a list where a value belongs, a value longer than its column allows: never cut), or its `document_kind` is missing or not `invoice`, `credit_note` or `other` (an empty answer). As info: a key the schema does not know was dropped | read the invoice again; if it repeats, report it |
| `llm.low_confidence` | warning at the value's path: its confidence is below `llm_min_confidence` (default 0.8). Without a location (NULL): the document's confidence is below it; the message names the lowest booking field | check that value, or the named field, against the PDF |
| `llm.derived` | info at `totals.tax`: the answer has no tax total, every VAT rate it gives (lines, breakdown) is 0 and its totals without and with tax are equal, so the tax total is set to 0 (a reverse-charge or zero-rated invoice that prints no tax line). Not when a rate or a breakdown tax is not 0, a category is S, or the totals include another tax. Its confidence is the lower of the two totals' (a warning names them), and it counts in `extraction.confidence` | nothing; check the rate if the invoice should carry VAT |
| `llm.missing` | info at the field's path: the answer has no value for a booking field an invoice needs (number, issue date, seller name, currency, amount due); the document confidence counts it as 0 | check the PDF; complete the row by hand |
| `llm.not_on_page` | info at the value's path: the PDF has a text layer, and the value is not in it (after normalising spaces, case, number and date notation; a value shorter than 6 characters must stand on its own); its confidence is at most 0.5 | check that value against the PDF; a scanned page has no text layer and gets no such info |
| `llm.no_text` | info: the inspected PDF has no text layer (a scan); it was sent, and its values are rated without text evidence (at most 0.8, 0.9 in totals that add up) | nothing; check the values of a scan against the PDF |
| `llm.not_an_invoice` | info: the model read the PDF as no invoice; the row stays `unrecognised` with `read.not_an_invoice` | nothing |

Errors of `CREATE SECRET (TYPE datazoo_ai)` name the option (`SERVICE`, `API_KEY`, `SCOPE`, `ACCOUNT_ID`) or, for
`PROVIDER env`, the environment variable it reads; never a value. No message contains the API key or the provider's
answer text.

Read with `ignore_errors := true`: with the default `false`, the first failed file aborts the whole query, and the
extractions of the files before it, already paid for, are thrown away.

Retries: a file is sent again only if that cannot be billed twice: when no connection came about, after HTTP 429 and
503, and with Gemini also after 500, 502 and 504 (Google bills no failed requests); at most three times, after 1, 2 and 4
seconds or the `Retry-After` the provider sends, all within `llm_timeout`. When the connection was lost after the
request left, when `llm_timeout` passed, or after OpenAI's 500, 502 and 504, the message says that the provider may bill
the request; read the file again if you accept that. After a 429 or 503 the other files that use the same key and model
wait, too, in every query of the process.

`SET enable_external_access = false` forbids LLM extraction: the query fails with "enable_external_access is false in
this session", and nothing is sent. An interrupt (Ctrl-C) or `max_execution_time` stops
the query, never as an error row, also while the helper renders pages or reads the text layer (the helper process is
stopped). A value the model returns that does not fit its column is NULL with `map.value`, as for XML (also an
allowance or charge that does not say which it is: it is left out of the totals check); totals that do not add up
give `map.totals`.

## `internal`

An error with the rule `internal` or `xml.internal` (or one that ends with a link to the issue tracker) is a bug in
`erpl_edi`, not a problem with your file. Please report it, with the file if you can share it:
<https://github.com/DataZooDE/erpl-edi/issues>.
