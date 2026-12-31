# 06 EDIFACT and X12

`read_invoice` reads EDIFACT INVOIC and X12 810 next to ZUGFeRD, XRechnung and Peppol. Each message becomes a row
in the same invoice model, so one query covers an inbox that holds all of them. `COPY … (FORMAT edifact)` and
`(FORMAT x12)` write them. This guide shows what comes out, how the values are found, what to do when a partner's
file is not quite right, and [how to write EDI](#write-edifact-and-x12).

What works today:

| Message | Directories and versions | Read | Write |
|---|---|---|---|
| EDIFACT INVOIC | D93A to D20B, EANCOM; tested on D93A, D96A, D97B, D01B, D03B | ✅ | ✅ D96A, D01B (plain UN, UNOC) |
| X12 810 | 003010 to 008010; tested on 004010 | ✅ | ✅ 004010, 005010 |
| EDIFACT ORDERS, X12 850 | any | `read_order` (preview, [guide 08](08-orders-and-despatch.md)) | planned |
| X12 855 | any | `read_order_response` (preview) | planned |
| EDIFACT DESADV, X12 856 | any | `read_despatch_advice` (preview) | planned |
| X12 830 | any | `read_delivery_schedule` (preview) | planned |
| EDIFACT ORDRSP, ORDCHG, DELFOR, DELJIT, RECADV, X12 860 to 862, others | any | recognised; `raw` and `edi_segments()` only (`map.not_yet`) | – |

The test files are real files from public projects (staedi, smooks, stupidedi, EDI.Net; see
[fixture sources](../dev/FIXTURE-SOURCES.md)), not files we wrote ourselves.

## Read an EDI inbox

```sql
SELECT filename, document_index, format, version, number, issue_date, seller.name, totals.payable, status
FROM read_invoice(['test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/stupidedi/004010__IN810__pass__1.edi'])
ORDER BY filename, document_index;
```

- One row per **message**: an EDIFACT interchange (UNB..UNZ) or an X12 interchange (ISA..IEA) can hold several
  invoices. `document_index` counts them from 0, across all interchanges of the file. One file may hold EDIFACT and
  X12 interchanges one after the other; both are read.
- `format` and `syntax` are `edifact` or `x12`, `container` is `edi`.
- `version` is the directory (`D97B`) or the X12 version (`004010`).
- `profile` is the association code (`EAN008`) or the X12 implementation reference (`X348`), when the file has one.
- `format := 'edifact'` or `format := 'x12'` insists on that syntax, as for XML formats: every file must hold such a
  message, or the query fails with `detect.format_mismatch`. In a file that holds both syntaxes, only that syntax's
  messages are returned; `document_index` stays the position in the file. To keep one syntax from a mixed folder, use
  `WHERE format = 'x12'` instead.
- Messages other than invoices are rows of `read_invoice` with status `not_an_invoice`. Orders, order responses,
  despatch advices and X12 830 forecasts have their own readers ([guide 08](08-orders-and-despatch.md));
  `read_document` gives every message with its `class`, and messages without a reader yet as `unmapped`.

XML, PDF and EDI files can share one call:

```sql
SELECT format, count(*) AS invoices, sum(totals.payable) AS payable
FROM read_invoice(['test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml'])
GROUP BY format ORDER BY format;
```

## How the values are found

Values are found by segment group and qualifier, never by directory version: `DTM+137` is the document date in every
directory, and `NAD+SU` the supplier. So D93A and D20B files map the same way. The main rules:

| Field | EDIFACT INVOIC | X12 810 |
|---|---|---|
| `number`, `type_code` | `BGM` 1004, 1001 | `BIG02`; `381` when `BIG07` is `CR` |
| `issue_date` | `DTM+137`, else `DTM+3` | `BIG01` |
| `seller` | `NAD+SU`, else `NAD+SE` | `N1*SE`, else `N1*SU`, else `N1*RI`/`RE` (remit-to). `N1*SF` (ship from) is not the seller |
| `payee` | `NAD+PE` | `N1*RI`/`RE` when a seller is named too |
| `buyer` | `NAD+BY`, else `NAD+IV` | `N1*BY`, else `N1*SO` (sold to), else `N1*BT` (bill to) |
| `delivery.party` | `NAD+DP`, else `NAD+ST` | `N1*ST` |
| `payment.accounts` | `FII+RB`/`FII+BF` under `PAT` or under `NAD+SU`/`SE`/`PE`; never another party's bank | — |
| `currency` | `CUX` | `CUR02`; without `CUR`, `USD` with the info `map.assumed` |
| party ids | `NAD` C082 with agency `9` → GLN (`0088`), `16` → D-U-N-S (`0060`) | `N103` `UL` → GLN, `1`/`9` → D-U-N-S |
| `delivery.date` | `DTM+35`, else the `DTM+35` of a place of the invoice's transport (`TDT`, `LOC`) | — |
| `purchase_order_reference` | `RFF+ON` or `RFF+CO` of the invoice; on a line, that of the line | `BIG04`, `REF*PO` |
| lines | `LIN`, `IMD`, `QTY+47`, `PRI+AAA` (net) or else `PRI+INV`, with the base quantity of the same `PRI` (a `PRI+AAB` gross price on another base quantity or unit is left out with `map.value`; no quantity means 1); `MOA+203`, else `MOA+66` | `IT1`, `PID`, `SAC` (`A`, `C`; `N` is information only), `TXI`; the line amount is quantity × price (per `IT105`: each, or `HP`/`TP`, which also set the base quantity 100/1000) ± the line's `SAC`, to the cent |
| `totals.line_net` | `MOA+79`, else `MOA+66` | — |
| `totals.payable` | `MOA+9`; without it and without prepaid or rounding, the total with tax (`MOA+77`, `128`, `39`, `86`) | `TDS01`, two implied decimals (`28566` → 285.66) |
| `totals.tax`, `vat_breakdown` | `MOA+124`; `TAX` with its `MOA+124` after `UNS` | the sum of `TXI*VA`, one row each; other taxes (`TXI*ST`, …) give `map.other_tax` and count only in the totals check |

In an INVOIC a value belongs to the group it stands in. The `RFF+ON` of a package (`PAC`, `PCI`) is not the order of the
invoice, and the `NAD+DP` or `ALC` of a line is not the invoice's. The groups are those of the published directories, the
same as in the [`segments` column](#partner-rules). To read the order of a package, use
`edi_value(segments, 'RFF', 'ON', within := 'PAC+1/PCI+33E')`.

In an X12 810 too, a line keeps its own values when a segment of the header (such as `FOB`, `INC` or `NTE`) stands in it,
and the `NTE` of a line is a note of the line. The delivery date is the header's `DTM*011`, else that of the vessel
(`V1`).

What the model has no column for is reported once per tag and qualifier as `map.not_carried` (for example `ALI` or
`MOA+64`; X12 segments whose first value is not a code, such as `N3`, by tag only). It is still in `raw` and in
`edi_segments()`. A value the model holds once (the number, a date, the seller) that occurs again with a different
value keeps the first and gives `map.repeated`. Warning locations read `segment 4 DTM+4`, counted from 0 like
`edi_segments().segment_index`.

### Numbers and dates

- **Decimal mark.** A file with `UNA:+,? '` writes `19,9`; the reader returns 19.9. EDIFACT allows either mark in
  data, so a mark other than the declared one is read too, with `map.value` (`1,234` could be a thousands separator).
  X12 has no decimal comma: `1,5` is not a number there. An X12 N2 amount that is not digits (`12.34` in `TDS`) is
  NULL with `map.value`.
- **Stated totals are kept and checked.** Each relationship is checked on its own: the lines against the line total,
  the line total − allowances + charges + tax against the total with tax (the tax is the stated total, else the sum
  of the VAT breakdown; it is used for the check, not filled in), and that − prepaid + rounding against the amount
  due. Each of the three is checked on its own. A mismatch keeps the stated values and gives `map.totals` with both
  sides. When a check cannot be made (a line without an amount, a stated total that is not a number, which is never
  read as 0), the info `map.totals_unchecked` says why. A summary `ALC` that repeats a header `ALC` (same kind,
  reason and amount) is counted once, with the info `map.repeated`.
- **Impossible dates.** `DTM+4:19999715:102` (month 97) gives `map.value`, even for a date the model has no column
  for, because nobody would look for it in `raw`.

```sql
SELECT document_index, totals.payable, [w.message FOR w IN warnings IF w.rule = 'map.totals'] AS totals_check
FROM read_invoice('test/data/committed/staedi/simple810.edi')
ORDER BY document_index;
```

## Look at the segments

`edi_segments()` shows a file as the reader sees it: one row per segment, in file order. Envelope segments (UNB,
UNZ, ISA, GS, …) have a NULL `document_index`. `elements` is element → repetition → component, with empty
positions kept as `''`, release characters removed and numbers as written.

```sql
SELECT segment_index, tag, elements
FROM edi_segments('test/data/committed/staedi/invoic_d97b.edi')
WHERE document_index = 0 AND tag IN ('BGM', 'DTM', 'MOA')
ORDER BY segment_index;
```

Reach a value the invoice columns leave out, here the country of origin of each line (`ALI`):

```sql
SELECT segment_index, elements[1][1][1] AS origin
FROM edi_segments('test/data/committed/staedi/invoic_d97b.edi')
WHERE tag = 'ALI';
```

`raw` holds the same, per message, as `{"envelope": [...], "segments": [{"tag": ..., "elements": ...}]}`.

## The segments of a message next to the invoice

`include_segments := true` on any reader adds the column `segments` to each row: every segment of that message with
`segment_index`, `tag` and `elements` as `edi_segments()` gives them, and where it stands:

- `section`: `header`, `detail` or `summary`;
- `line`: the `LIN`, `IT1` or `PO1` loop it is in, counted 1, 2, 3 in file order (lines numbered 10 and 20 in the file
  are 1 and 2); NULL outside. It is the index into `lines` (`items` for an 830). A `DESADV` whose `LIN` stands before
  the first `CPS` can differ. An 856 has no `line`: use `within := 'HL+<id>'`;
- `within`: the other groups around it, such as `NAD+SU` or `NAD+SU/CTA+IC`; NULL if none, `?` for a segment that the
  group tables do not know.

The position matters. In this file the first `RFF+VA` of the message is the VAT id of the buyer, and the seller's is
the second one; `within` tells them apart:

```sql
SELECT number, s.segment_index, s.within, s.elements[1][1][2] AS vat_id
FROM (SELECT number, unnest(segments) AS s
      FROM read_invoice('test/data/committed/smooks/invoic.txt', include_segments := true))
WHERE s.tag = 'RFF' AND s.elements[1][1][1] = 'VA'
ORDER BY s.segment_index;
```

The column is there only when asked for, is NULL for XML and PDF rows, and `check_invoice` and `COPY` ignore it.
To read one value from it, use `edi_value` ([partner rules](#partner-rules)).
[Reference](../reference.md#the-segments-column).

## Partner rules

EDIFACT and X12 are frameworks: two partners can use the same segment for different things, and the reader reads it the
same way for everyone. In the real file `edinet/x12.810a.edi`, `BIG` says the invoice date is 2003-03-10. This sender
means `DTM*003` (invoice date), which says 2003-09-10. The column has the first one. The reader notes that `DTM+003`
was not used (`map.not_carried`), but nothing says that `issue_date` is wrong:

```sql
SELECT number, issue_date, edi_date(segments, 'DTM', '003') AS dtm_003
FROM read_invoice('test/data/committed/edinet/x12.810a.edi', include_segments := true);
```

What a partner means is your knowledge. You write it down as a **rule**: a `SELECT` over the messages, where `WHERE`
says who and `* REPLACE` says what they mean. There is no rule language. The rules below are invented for illustration.

### 1. Read the messages into a table

```sql
CREATE TABLE msg AS
FROM read_invoice(['test/data/committed/staedi/invoic_d93a_una.edi',
                   'test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/smooks/invoic.txt',
                   'test/data/committed/edinet/x12.810a.edi',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                   'test/data/edi_edge/broken_middle.edi',
                   'test/data/hostile/pdf/plain.pdf'], include_segments := true, ignore_errors := true);
```

Use a table, not a view. A view reads the files again for every rule, and with `llm := 'fallback'` each read is billed.

### 2. The rules

```sql
CREATE VIEW partner_rules AS
SELECT * REPLACE (coalesce(edi_value(segments, 'RFF', 'ON'), contract_reference) AS contract_reference,
                  NULL AS purchase_order_reference),
       'pedal: RFF+ON is the contract' AS rule
FROM msg WHERE envelope.sender.id = 'FHPEDAL'
UNION ALL BY NAME
SELECT * REPLACE (number || '/' || strftime(issue_date, '%Y%m%d') AS number), 'foodseller: number repeats' AS rule
FROM msg WHERE envelope.sender.id = 'SENDERISA'
UNION ALL BY NAME
SELECT * REPLACE (coalesce(edi_value(segments, 'RFF', 'ADE', within := 'NAD+SU'), buyer_reference) AS buyer_reference),
       'ibm: RFF+ADE is our account' AS rule
FROM msg WHERE envelope.sender.id = '5790000274017'
UNION ALL BY NAME
SELECT * REPLACE (coalesce(edi_date(segments, 'DTM', '003'), issue_date) AS issue_date),
       'abc: DTM*003 is the invoice date' AS rule
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';
```

Keep the `coalesce`: when the partner leaves the segment out once, the rule must not write NULL over a good value.

### 3. Apply the rules

```sql
CREATE TABLE invoices AS FROM apply_partner_rules('msg', 'partner_rules');

SELECT filename, document_index, status, number, issue_date, purchase_order_reference, contract_reference,
       buyer_reference, rule
FROM invoices ORDER BY filename, document_index;
```

`apply_partner_rules(messages, rules)` takes the names of two tables, views or CTEs. It returns every message once, the
XML invoice, the PDF and the broken message included: the row of the rule where one matches, else the row as read, with
`rule` NULL. The columns and their types are those of `msg`, plus `rule`. The query fails, and names the message or the
column, when

- two rules match one message (it would be in the result twice), or a rule has no name;
- a rule changes the type of a column, leaves one out or adds one. This error comes before any row is read. NULL, `[]`
  and a number that fits into the column are fine; cast anything else, for example `'2026-01-10'::DATE`;
- a rule changes `filename` or `document_index` to a message that is not in `msg`, or `msg` has a message twice, whether a
  rule matches it or not.

One mistake it cannot see: a rule that changes `document_index` from 0 to 1, when `msg` has a document 1 too. Message 0 is
then as read, and message 1 has the values of message 0. Leave these two columns alone.

When a rule changes amounts, the [totals are checked again](#a-rule-that-changes-amounts).

### Find a rule: what does a sender use, and where

First list what the reader did not use, per sender. `ABCMUSICSUPPLY` shows `DTM+003`:

```sql
SELECT envelope.sender.id AS sender, w.message, count(*) AS n
FROM msg, unnest(warnings) AS u(w)
WHERE w.rule = 'map.not_carried'
GROUP BY ALL ORDER BY ALL;
```

A value that is used but means something else, such as the `RFF+ON` of the pedal sender, gets no warning. So also list
the qualifiers each sender writes, with the group they stand in:

```sql
SELECT envelope.sender.id AS sender, s.tag || '+' || s.elements[1][1][1] AS pair, s.within,
       s.line IS NOT NULL AS on_lines, count(DISTINCT (filename, document_index)) AS messages, count(*) AS n,
       list(coalesce(s.elements[1][1][2], s.elements[2][1][1])
            ORDER BY filename, document_index, s.segment_index)[:3] AS examples
FROM msg, unnest(segments) AS u(s)
WHERE s.tag IN ('RFF', 'REF', 'DTM')
GROUP BY ALL ORDER BY ALL;
```

`IBM UK` (sender `5790000274017`) writes two `RFF+VA`: the one `within` `NAD+BY` is the buyer's VAT id, the one within
`NAD+SU` the seller's. Ask for the group you mean.

### Check the rules

`apply_partner_rules` stops at the first message that two rules match. This lists all of them, here with a second rule for
the pedal sender:

```sql
CREATE VIEW two_rules AS
FROM partner_rules
UNION ALL BY NAME
SELECT *, 'pedal: by seller name' AS rule FROM msg WHERE seller.name = 'Fahrradhandel Pedal';

SELECT filename, document_index, list(rule) AS rules
FROM two_rules GROUP BY filename, document_index HAVING count(*) > 1;
```

Two things are not errors, so look for them yourself. Is there a rule that matched nothing, for example because of a
mistyped sender? Compare with your list of rules; here the last one looks for a sender `ACNE` that does not exist:

```sql
SELECT name FROM (VALUES ('pedal: RFF+ON is the contract'), ('foodseller: number repeats'),
                         ('ibm: RFF+ADE is our account'), ('abc: DTM*003 is the invoice date'),
                         ('acme: sender ACNE')) r(name)
WHERE name NOT IN (SELECT rule FROM partner_rules);
```

Did a rule turn a value into NULL? This must be 0:

```sql
SELECT count(*) AS lost_values
FROM partner_rules r JOIN msg m
  ON m.filename = r.filename AND m.document_index IS NOT DISTINCT FROM r.document_index
WHERE (r.number IS NULL AND m.number IS NOT NULL)
   OR (r.issue_date IS NULL AND m.issue_date IS NOT NULL)
   OR (r.buyer_reference IS NULL AND m.buyer_reference IS NOT NULL)
   OR (r.contract_reference IS NULL AND m.contract_reference IS NOT NULL);
```

### A rule that changes amounts

`warnings` of a message says whether its totals add up (`map.totals`). For a row whose amounts a rule changed,
`apply_partner_rules` checks them again. The old finding goes, a new one can come, and `status` follows. In
`x12.810a.edi` the `SAC` after the lines is the sum of the charges the lines have already, so the reader counts it twice:
365.96 + 6.00 = 371.96, and the invoice says 365.96. A rule that leaves it out:

```sql
CREATE VIEW sac_rule AS
SELECT * REPLACE (NULL AS allowances_charges), 'abc: the SAC after the lines repeats theirs' AS rule
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

SELECT 'as read' AS what, [w.message FOR w IN warnings IF w.rule = 'map.totals'] AS findings
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY'
UNION ALL
SELECT rule, [w.message FOR w IN warnings IF w.rule = 'map.totals']
FROM apply_partner_rules('msg', 'sac_rule') WHERE rule IS NOT NULL;
```

This holds for EDIFACT and X12 invoices, whose totals the reader checks. For any invoice row, also one you built in SQL,
`check_totals(invoice)` gives the same findings as a list, `[]` if all is right:

```sql
SELECT number, check_totals(i) AS findings
FROM (SELECT * EXCLUDE (rule) FROM invoices) i WHERE status IN ('ok', 'warning') ORDER BY number;
```

### Lines and lookup tables

`line := i` reads from line `i`, which is `lines[i]`. This sender writes the order line number in `REF*FJ`:

```sql
SELECT number, [l.purchase_order_line_reference FOR l IN list_transform(lines, lambda l, i:
           struct_update(l, purchase_order_line_reference :=
               coalesce(edi_value(segments, 'REF', 'FJ', line := i), l.purchase_order_line_reference)))] AS po_lines
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';
```

A rule can also join a table. These senders write `PCE` for a piece, which is `H87` in the UN/ECE list:

```sql
CREATE TABLE unit_codes(sender VARCHAR, theirs VARCHAR, ours VARCHAR);
INSERT INTO unit_codes VALUES ('FHPEDAL', 'PCE', 'H87'), ('5790000274017', 'PCE', 'H87');

SELECT m.number,
       [l.unit FOR l IN list_transform(m.lines, lambda l: struct_update(l, unit := coalesce(u.codes[l.unit], l.unit)))] AS units
FROM msg m
JOIN (SELECT sender, map(list(theirs), list(ours)) AS codes FROM unit_codes GROUP BY sender) u
  ON u.sender = m.envelope.sender.id;
```

### Who sent it

`envelope.sender.id` is who sent the interchange. That can be a service provider that sends for many suppliers. A GLN
names the party itself, so match by it too (`seller.ids` or `buyer.ids`, scheme `0088`):

```sql
SELECT number, envelope.sender.id AS sender FROM msg
WHERE list_contains([i.id FOR i IN buyer.ids IF i.scheme = '0088'], '5708601000836');
```

### `edi_value`, `edi_values`, `edi_date`

`edi_value(segments, tag, qualifier)` gives the first value, `edi_values` all of them as a list, `edi_date` the first as
a `DATE`. The qualifier is the first component of the segment's first element (`RFF+ON`, `REF*VN`, `DTM+137`).

| Segment | Call | Gives |
|---|---|---|
| EDIFACT `RFF+ON:O0010001` | `edi_value(segments, 'RFF', 'ON')` | the second component of element 1 |
| X12 `REF*VN*DO091003` | `edi_value(segments, 'REF', 'VN')` | element 2 (element 1 is the qualifier alone) |
| `FTX+PUR+1++free text` | `edi_value(segments, 'FTX', 'PUR', element := 4)` | element 4; `component :=` picks within an element |
| `REF*FJ*1` on a line | `edi_value(segments, 'REF', 'FJ', line := 1)` | from line 1 |
| `RFF+VA` under `NAD+SU` | `edi_value(segments, 'RFF', 'VA', within := 'NAD+SU')` | from that group |
| `DTM+4:19999715:102` after `RFF+ON` | `edi_value(segments, 'DTM', '4', within := 'RFF+ON')` | the date of that reference, as text |

- Without `line` and `within` only segments in no line and no group are searched: the header, the summary, and the `HL`
  and `CPS` segments themselves. A value in a group is not returned; you get NULL.
- `within` is a label, not one group: two `NAD+DP` or two `RFF+ON` groups are searched together, in file order.
- A segment that repeats: `edi_value` gives the first one that is not empty, `edi_values` all of them in file order, `[]`
  if there is none.
- `edi_date` reads the EDIFACT formats 101, 102, 203, 204, 303 and 304 (the date part) and X12 dates of 8 or 6 digits
  (years 00 to 69 are 20xx). A range, another code, text or an impossible date is NULL.
- NULL also comes out when `segments` is NULL (XML, PDF) and when any argument is NULL, for example a `line` from a
  column or a parameter. Leave an argument out to not give it; `within := ''` is the same as leaving it out.
- The tag is compared without regard to case; the qualifier and `within` exactly.

### Limits of rules

- `warnings` describe the values **as read**, except the findings about the totals after `apply_partner_rules`. An XML
  invoice gets no such finding from the reader; use `check_totals` on its row.
- The totals are not checked when they include a tax other than VAT (X12 `TXI*ST`): there is no column for it. The reader
  knows it, `check_totals` and a rule do not. They say `map.totals_unchecked` instead of a wrong finding.
- An amount that could not be read (`19.O0`) is NULL in the row, and only `warnings` says why (`map.value`). `check_totals`
  reads that column too, so pass the whole row: without `warnings` the amount looks like one the invoice does not state.
- The names in `apply_partner_rules('msg', 'partner_rules')` are names, not queries. Give a query a name first with `WITH`
  or `CREATE VIEW`. `msg` must be a table: a view is read again several times.
- `edi_value` gives text. Turn a number into one yourself; the amounts of the model are `DECIMAL(19,4)`. With a
  decimal comma: `replace(x, ',', '.')::DECIMAL(19,4)`. Some X12 amounts have two implied decimals: in `SAC*C*G830***600`
  the 600 means 6.00, so write
  `(edi_value(segments, 'SAC', 'C', element := 5)::DECIMAL(18,2) * 0.01)::DECIMAL(19,4)` (`/ 100` gives a `DOUBLE`).
- `edi_value` needs the first value of the segment. In segments without a qualifier (`TDS`, `BIG`, `CTT`, `IT1`, `N3` …)
  that is data you do not know beforehand. Filter the list instead:
  `[s.elements[1][1][1] FOR s IN segments IF s.tag = 'TDS'][1]`. An empty first element is the qualifier `''`.
- Positions are known only for the message types the readers map. In ORDRSP, DELFOR, X12 860 and others the functions
  give NULL.
- A segment the group tables do not know has the `within` `?` (`within := '?'` finds it). The segments after it are
  placed as if it were not there.
- A segment belongs to the group before it that may hold it. In an X12 830 every `FST` after an `SDP` is therefore
  `within` `SDP+…`. In an 850 a `REF` directly after an `SLN` counts as the line's own, because the 004010 `SLN` loop has
  no `REF`.
- `check_invoice` and `COPY` ignore `segments`, but not your column `rule`: pass `SELECT * EXCLUDE (rule)`.

## When a partner's file is not quite right

The reader takes what partners send in practice and says what it did:

| What the file does | What you get |
|---|---|
| UTF-8 bytes under `UNOA`/`UNOB`/`UNOC` (an `Ü` in a UNOA file) | read as UTF-8, info `edi.syntax.charset_mismatch` (real files nearly always do it) |
| X12 bytes that are not UTF-8 | decoded as Windows-1252, warning `edi.syntax.charset` |
| bytes that are not UTF-8 | decoded as the declared set (ISO 8859-1 for UNOA..UNOC; Windows-1252 for X12) |
| line breaks after each segment | ignored |
| line breaks inside segments (a file wrapped at 80 characters) | dropped, warning `edi.syntax.line_breaks` |
| UNT/SE, UNZ/IEA or GE counts or references that do not match | the message is read, warning `edi.syntax.count` / `edi.syntax.reference` (an envelope's on every message of the interchange) |
| `CTT01` that is not the number of `IT1` lines | warning `edi.structure.line_count` |
| a file that starts at UNH, without UNB | read with default separators, warning `edi.syntax.no_envelope` |
| a message cut off before UNT/SE | an error row for that message; the other messages are read |
| `UNOX` (ISO 2022) | a file error, `edi.syntax.charset` |

A message that cannot be read is an error row that keeps its `document_index`, so you can see which one it was:

```sql
SELECT document_index, status, number, error.rule
FROM read_invoice('test/data/edi_edge/broken_middle.edi', ignore_errors := true)
ORDER BY document_index;
```

Without `ignore_errors` the query fails and names the file and the message.

## Check the envelope

`validate_document` reports what the reader read through. Counts, references, cut-off messages, unknown tags,
segments outside a message and a wrong `CTT` line count are errors, since a partner's translator rejects them; quirks
such as line breaks or a charset mismatch are warnings. `kind` is `edi-syntax` (`edi-structure` for `CTT`), `schema`
is `edifact-<message>` or `x12-<transaction set>`. A finding about the interchange itself (a wrong UNZ count) is one
row with a NULL `document_index`, not one per message. `schema :=` does not apply to EDI and is an error row.

```sql
SELECT document_index, schema, severity, rule, message
FROM validate_document('test/data/committed/edinet/edifact.ORDRSP.edi');
```

The order of segments and the mandatory segments of each message are not checked yet (`edi-structure`, planned).

## Limits

The reader refuses input no partner sends: more than 99 elements in an EDIFACT segment (999 in X12), 99 components
in an element, 999 repetitions, or a segment over 1 MiB (`limit.edi_elements`, `limit.edi_components`,
`limit.edi_repetitions`, `limit.edi_segment`), with the same rule names in both syntaxes. Inside a message they fail
that message only (an error row that keeps its `document_index`); the other messages are read. In the envelope, or
for the file-wide limits in [03 Errors and warnings](03-errors.md#limits-error-rows), they are file errors.

In a file with several interchanges, a later one that cannot be read leaves the ones before it as they are, with a
warning on the last of them. Known limit: an X12 `ISA` whose separators cannot be told apart, after an EDIFACT
interchange and followed by more than 1 MiB, is read as part of the EDIFACT segment before it and fails the file
with `limit.edi_segment`.

## Write EDIFACT and X12

The billing rows of [05 Writing e-invoices](05-writing-invoices.md) go to a partner on EDI with `COPY`. Each invoice
becomes its own interchange with one message, in a file named after its number. A runnable version with both formats
is [`examples/08_billing_to_edi.sql`](../../examples/08_billing_to_edi.sql).

```sql
CREATE TABLE partner_billing AS SELECT
  'RE-2026-0101' AS number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'EUR' AS currency,
  {'name': 'Muster Pumpen GmbH', 'vat_id': 'DE123456789',
   'address': {'lines': ['Industriestraße 5'], 'postcode': '10115', 'city': 'Berlin', 'country': 'DE'}} AS seller,
  {'name': 'Stadtwerke Musterstadt', 'address': {'postcode': '20095', 'city': 'Hamburg', 'country': 'DE'}} AS buyer,
  {'terms': 'Zahlbar innerhalb von 30 Tagen ohne Abzug.'} AS payment,
  [{'id': '1', 'quantity': 4, 'unit': 'H87', 'price': {'net': 249.00}, 'vat': {'category': 'S', 'rate': 19},
    'item': {'name': 'Kreiselpumpe KP-40'}}] AS lines;

COPY (SELECT * FROM partner_billing) TO 'out/edifact' (FORMAT edifact,
      sender '4012345000009', sender_scheme '14', receiver '4098765000002', receiver_scheme '14');

SELECT number, format, version, totals.payable, envelope.control_reference FROM read_invoice('out/edifact/*.edi');
```

The file is plain UN/EDIFACT INVOIC D96A in syntax UNOC version 3 (ISO 8859-1), `RE-2026-0101.edi`. Totals and the
VAT breakdown are computed from the lines, as for XML. Every interchange is read back before it is written: if it would
not read back as the invoice you gave, the row fails with `write.internal`, which is a bug to report.

| Option | Meaning |
|---|---|
| `sender`, `receiver` | the partners' ids in UNB or ISA; required. Printable ASCII: EDIFACT up to 35 characters, X12 2 to 15 |
| `sender_scheme`, `receiver_scheme` | the code list of each id, in upper case: EDIFACT `14` (GLN), `ZZZ`, …, optional; X12 `ZZ`, `01`, `08`, …, required |
| `group_sender`, `group_receiver` | X12 only: the application ids of the functional group (GS02, GS03), when the partner gives them. Default: `sender`, `receiver` |
| `version` | EDIFACT `D96A` (default) or `D01B`; X12 `004010` (default) or `005010` |
| `control_column` | the column with each interchange's control number |
| `test_indicator` | `true` marks a test interchange (UNB 0035 `1`, ISA15 `T`) |
| `acknowledgement` | `true` asks the partner for a technical acknowledgement: a CONTRL (UNB 0031 `1`) or a TA1 (ISA14 `1`). Reading what comes back is not part of erpl_edi yet |
| `prepared_at` | the interchange's date and time, in local time as UNB and ISA/GS carry it (they have no zone). A `TIMESTAMP` is written as given; a `TIMESTAMPTZ`, or a text with or without an offset, in the session's `TimeZone`. Default: the start of the transaction in that zone, so one COPY has one time |
| `allow_lossy`, `file_column`, `OVERWRITE` | as for XML |

An option of another format is an error that says which format it belongs to (`option syntax is for FORMAT xrechnung,
…`).

### Control numbers

EDIFACT uses the invoice number as the interchange reference when it fits UNB 0020 (1 to 14 characters, no spaces and
none of `+ : ' ?`). Otherwise, and always for X12, a column gives them. X12 control numbers are whole numbers from 1 to
999999999, unique per partner, so a sequence is the natural source. Two rules keep it clean:

- **Never repeat a number.** A sequence in an in-memory database starts again in the next session; keep it in a
  database file. erpl_edi checks for repeats within one COPY only.
- **Number only what will be written.** `nextval` runs for every row, also for rows that fail, so check first. List
  what will not be sent and why, then number and write the rest; the listed invoices wait until they are fixed:

```sql
CREATE TABLE us_billing AS SELECT
  'INV-2026-0042' AS number, DATE '2026-12-15' AS issue_date, 'USD' AS currency,
  {'name': 'Acme Pumps Inc'} AS seller, {'name': 'Riverside Water Co'} AS buyer,
  [{'id': '1', 'quantity': 10, 'unit': 'C62', 'price': {'net': 249.00}, 'item': {'name': 'Centrifugal pump CP-40'}}] AS lines;

ATTACH 'partner_state.duckdb' AS partner_state;
CREATE SEQUENCE IF NOT EXISTS partner_state.isa_control;
```

What will not be sent, and why (nothing here):

```sql
SELECT number, p.rule, p.location, p.message
FROM (SELECT number, unnest(check_invoice(b, 'x12')) AS p FROM us_billing b)
WHERE p.severity = 'error';
```

Number and write the rest:

```sql
CREATE TEMP TABLE ready AS
SELECT * FROM us_billing b WHERE len(list_filter(check_invoice(b, 'x12'), lambda p: p.severity = 'error')) = 0;

COPY (SELECT *, nextval('partner_state.isa_control') AS ctl FROM ready) TO 'out/x12' (FORMAT x12,
      sender 'ACMEPUMPS', sender_scheme 'ZZ', receiver '123456789', receiver_scheme '01', control_column 'ctl');
```

A control number used twice in one COPY fails the second invoice and names the first. A COPY that fails for another
reason (a file that exists, a full disk) can still leave a gap; partners accept gaps, not repeats.

**Sending an invoice again** (the partner lost it, or rejected the interchange) needs a new interchange reference:
translators reject a reference they have seen as a duplicate. For EDIFACT, where the invoice number is the default
reference, name `control_column` for the re-send and take the reference from a second sequence in the same file,
for example `'R' || nextval('partner_state.resend')`: a suffix on the invoice number can exceed the 14 characters of
UNB 0020, and comes out the same on the second re-send. For X12 the sequence gives a new number anyway.

### What EDI has no place for

EDI carries less than EN 16931. `check_invoice(invoice, 'edifact')` (or `'x12'`) lists, per invoice, every value the
message cannot hold, before anything is written. The envelope is not part of this check.

```sql
SELECT p.severity, p.rule, p.location
FROM (SELECT *, '04011000-12345-34' AS buyer_reference FROM partner_billing) b, unnest(check_invoice(b, 'edifact')) AS u(p);
```

- **Routing of e-invoice networks** (`specification_id`, `business_process`, the parties' `electronic_address`) is an
  `info` and is not written: the interchange is addressed by the COPY options. A read row's `envelope` is provenance,
  like `profile`: it is not written and not reported.
- **Content without a place** (here the Leitweg-ID `buyer_reference`; for X12 also VAT categories and bank accounts;
  for both an attached file) is `write.not_carried`, an error. Leave the column out (`SELECT * EXCLUDE (buyer_reference)`),
  or pass `allow_lossy true` to write without it; then it is a warning.
- **An amount already paid, or a rounding amount, in X12** is `write.value` even with `allow_lossy`: the 810 has no
  place for them, and its total (TDS01) is read as the amount due, so dropping them would ask for too much. Invoice
  the remaining amount, or send EDIFACT (`MOA+113`, `MOA+165`).
- **Text that is too long** for its element (a name over 5 × 35 characters, a note over 5 × 70) is split at spaces
  where EDIFACT allows repeats, otherwise it is `write.not_carried`; `allow_lossy` cuts it. Runs of spaces come back
  as written when erpl_edi reads the file; a partner's translator may trim the spaces at the end of a piece.
- **Too many entries** for the message's repeats fail the row with `write.value` on the list: D96A has 10 header
  `FTX` (the payment terms among them; D01B 99), 5 notes per line (D01B 99), 15 allowances per line (D01B 30), 10 VAT
  rates; the X12 810 has 100 `NTE`, 25 allowances (`SAC`) per line and per invoice, 10 tax rates.
- **Parties** go where the reader finds them again: seller, buyer, delivery and payee as `NAD+SE`, `BY`, `DP`, `PE`
  (X12 `N1*SE`, `BY`, `ST`, `RI`), the others from `other_parties` under their own role. Read files with pairs come
  back as they were: an EDIFACT `NAD+SU` beside `NAD+SE` keeps `SE` in `other_parties`, and so on for `BY`/`IV` and
  `DP`/`ST`; an X12 `N1*BT` beside `N1*BY` likewise.
- **A sub-line** (`parent_line_id`) is `write.value` even with `allow_lossy`: EDI readers add every line to the line
  total, so leaving out only the link would change the amounts. Fold its amount into the parent line, or leave it out.
- **An X12 line** needs its unit when it has a quantity or price (IT102 to IT104 come together), and its VAT rate goes
  in a `TXI` after the `IT1`.
- **Characters** are never replaced. A character outside ISO 8859-1 (`€`) fails the row for EDIFACT, anything outside
  printable ASCII for X12, and so do X12's separators `* ~ > ^`. Line breaks and tabs fail both; the message shows the
  repair, `regexp_replace(text, '\s+', ' ', 'g')`. For X12, `strip_accents()` turns `Müller` into `Muller`.
- **Identifiers and codes are never shortened**: an EDIFACT line id has at most 6 characters, a postcode 9; a longer
  one is `write.value`.
- **X12 units** go through one closed map in both directions: `C62` ↔ `EA`, `H87` ↔ `PC`, `HUR` ↔ `HR`, `KGM` ↔ `KG`,
  `MTR` ↔ `MR`, `LTR` ↔ `LT`, `DAY` ↔ `DA` and 18 more (weeks, months, dozens, pounds, feet, …). A unit outside it is `write.code`. The `unit`
  column stays a UN/ECE Rec 20 code for X12 invoices too; the reader maps back.

The EN 16931 business rules (a VAT id with its country prefix, a reason for every allowance, ISO 6523 id schemes) do
not apply to EDI. The code lists do: currency, country and unit.

### Code lists

Codes are written as given, in today's UNTDID: EDIFACT D96A predates many EN 16931 codes (document types, payment
means, note subjects, allowance and charge reasons). A partner whose translator checks the D96A lists may reject such
a code; map it in the query, for example `CASE means_code WHEN '58' THEN '31' ELSE means_code END` for a SEPA
transfer sent as a plain debit transfer, after agreeing it with the partner. Payment terms are written as `FTX+AAB`,
a note without a subject as `FTX+AAI`.

