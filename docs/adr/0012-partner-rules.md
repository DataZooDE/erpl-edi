# ADR 0012: Partner rules as plain SQL (EDIFACT, X12)

Status: decisions 1–12 accepted, 2026-12-29. The owner approved the plan, and afterwards the two points that changed in
review: the column's own group tables (3; the plan used the mappers') and NULL for any NULL argument (7; in the plan
NULL meant "not given"). `apply_partner_rules` (last section) is a proposal and is **not built**.

## Context
EDIFACT and X12 are frameworks: two partners use the same segment for different things. The mapper reads a segment the
same way for everyone (ADR 0006), so a partner who means something else gives a wrong value and no warning. In
`edinet/x12.810a.edi`, `BIG` says 2003-03-10 and `DTM*003` (invoice date) says 2003-09-10; the row has the first. The
only hint is `map.not_carried` for `DTM+003`; nothing says that `issue_date` is wrong.

What a partner means is the user's knowledge, and it changes without a release of erpl_edi. A user who writes SQL can
already say it: a rule is a `SELECT` over the messages, `WHERE` says who, `* REPLACE` says what they mean. There is no
rule language and no partner logic in the parser. Two things were missing:
- the segments on the same row as the invoice, **with their position in the message**;
- a short way to read one value from them.

Position matters more than the short form. In `smooks/invoic.txt` the first `RFF+VA` of the message is the *buyer's* VAT
id (`UK37499919`); the seller's (`UK19430839`) is the second. A rule that takes "the first RFF+VA" is the same silent
wrong value again.

## Decisions
1. **`include_segments := true`** on `read_invoice`, `read_document` and every class reader adds the column `segments`.
   The column exists only when asked for, like `raw`. The default output does not change.
2. **One entry per segment of the message**, in file order, with the `tag`, `elements` and `segment_index` of
   `edi_segments()`, plus `section`, `line` and `within`. Envelope segments (UNB, ISA, GS …) are not in it; what they
   say is in `envelope`.
3. **The column has its own, complete group tables** (`src/edi/edi_scope_tables.cpp`), placed by `BuildGroups`
   (ADR 0006 decision 7). The mappers' tables (`edi_groups.cpp`) hold only the groups a mapper reads; with them a segment
   of any other group looked like the header's or the line's own, and `edi_value` returned it: a silent wrong value. The
   new tables are written from the published directories, one per message type for all versions: EDIFACT D.96A INVOIC,
   ORDERS and DESADV and D.01B INVOIC (<https://www.stylusstudio.com/edifact/>, <https://www.edifactory.de/edifact/>),
   X12 004010 810, 850, 855, 856 and 830 (<https://www.stedi.com/edi/x12-004010>), plus a few segments that real files of
   other versions have. The INVOIC mapper reads the same table (corrected afterwards, see below); the other mappers keep
   their own.
   - `section`: `header`, `detail` or `summary`.
   - `line`: 1 for the first LIN / IT1 / PO1 group, and so on in file order; NULL outside. It is the index into `lines`
     (`items` for an 830); a DESADV with a LIN before the first CPS can differ. An X12 856 has no lines but HL loops: its
     segments are within `HL+<id>`.
   - `within`: the groups around the segment, outermost first, each as tag and qualifier: `NAD+SU`, `NAD+SU/CTA+IC`.
     The line group and UNS are left out. Always written with `+`, in X12 too, as `warnings.location` does. The segment
     that opens a group belongs to the group's parent: `NAD+SU` itself has `within` NULL.
     The 004010 850 and 855 also put the `AMT` after `CTT` in a `CTT` loop. It is left out too: `CTT01` is the number of
     lines, so the label would change with every order, and `AMT*TT` there is the total of the order.
   - A segment that no open group knows has `within` `?`: it is in no path. The segments after it are placed as if it
     were not there. The same holds in an INVOIC for a segment that only the header has (`AJT`, `INP`, `EQD`, `GIR`) and
     that stands in a line or after `UNS`.
4. **Message types without a group table** (ORDRSP, DELFOR, X12 860 …) have their segments with `section`, `line` and
   `within` NULL, and the functions below return NULL for them. A guess would be worse.
5. **`segments` is NULL** for XML, PDF and IDoc rows and for a message that could not be read, like `raw`.
6. **`edi_value(segments, tag, qualifier)`** compares the qualifier with element 1, component 1. The value is component
   2 of element 1 if that element is composite (`RFF+ON:123`), else element 2 (`REF*VN*123`, `NAD+BY+123::9`). `element :=`
   and `component :=` (1-based) reach every other position. This one rule covers both syntaxes; the function does not
   need to know which one it reads. A segment without a qualifier (TDS, CTT, IT1) is read with a list filter.
7. **The default search** is the segments in no line and no group: the header, the summary, and the HL and CPS segments
   themselves. `line :=` selects a line, `within :=` a group; the two combine. A value found elsewhere is **not**
   returned: a miss is NULL. So `DTM+4` after `RFF+ON` needs `within := 'RFF+ON'`, because it is the date of that
   reference.
   - **Any NULL argument gives NULL.** DuckDB fills an omitted argument with its default, and a NULL from a parameter or
     variable arrives as the same constant, so no default is NULL. Omitted `within` is `''`, "in no group".
8. **Repeats:** `edi_value` returns the first match that is not empty, `edi_values` all of them in file order. `within`
   is a label, not one group: two `NAD+DP` or two `RFF+ON` groups are searched together.
9. **`edi_date`** reads the EDIFACT formats 101, 102, 203, 204, 303 and 304 (the date part) and X12 dates of 8 or 6
   digits (years 00–69 are 20xx). A range (718), another code, text or an impossible date (also year 0000) is NULL. It
   never returns the text as written, unlike the mapper, which has `map.value` to report it.
10. **Numbers stay text** (`901,78`). The decimal mark and X12's implied decimals depend on the file and the element; the
    guide shows the cast. There is no function for numbers.
11. **`check_invoice` and `COPY` ignore `segments`**, like `raw`: it is a reader column. **`rule` stays an error** that
    says `EXCLUDE (rule)`. An unknown column is how a mistyped invoice column is caught, and a silent exception for one
    name would weaken that.
12. **The limits of `ParseContext` bound the column**, because it is built from the parsed message. The qualifier part of
    `within` is cut at 35 characters (the longest EDIFACT qualifier has 3, an HL id 12), so a long value that stands in a
    qualifier's place is not repeated on every segment of its group.

What stays true after a rule: `warnings` and the totals checks describe the values **as read**, not as replaced.

### Where the invoice columns differed (2026-12-29, corrected)
Up to v2026.12.19 the INVOIC mapper had a smaller table of its own. A segment that this table did not know closed the
line, and what followed became the invoice's: after a `DGS` on a line, the line lost its amount, its tax rate and its
order, and its `ALC` and `NAD+DP` were read as the invoice's. The `RFF+ON` of a package (`PAC`, `PCI`) was read as
`purchase_order_reference`, and a line's `RFF` after `MOA` without a `PRI` between them was lost.

The INVOIC mapper now reads the table of the column, so the two cannot disagree. No real sample file changes. Two things
stay as they were although the tables now place them in a group, because they say something about the invoice:
- an `FTX` under a header `RFF`, `AJT` or `INP` is a note;
- a date that the header itself does not have is taken from a place of the invoice's transport (`TDT`, `LOC`; the day of
  delivery `DTM+35`), or from a reference when it does not stand directly after the `RFF` (`RFF`, `FTX`, `DTM+137`): no
  directory has a date there, so it is not the reference's.

**Senders do not all keep the published order**, and a complete table is stricter than a small one. The first version of
this correction lost the totals after a `DTM`, `CUX` or `EQD` between them, and the amount of a line's `ALC` after an
`RFF`. So the table also has what the old one allowed there (marked "added"). To find such cases, the old and the new mapper
read about 117,000 variants of the seven INVOIC samples, each with one to three segments inserted or one moved. Moving a
segment never loses a value now. What an inserted one still changes follows the directory: a reference after `TDT` is the
transport's, and a header segment such as `EQD` between a `NAD` and its `RFF` ends the party.

The mappers of ORDERS, DESADV and X12 still have tables of their own with the same kind of gap.

### Not done
- **Partner profiles in the parser, a rules DSL, a rules table that erpl_edi interprets.** Each is a second language for
  what `SELECT` says already.
- **Segments always on.** They repeat the message; a folder of large messages would pay for them on every read.
- **Searching everywhere when the header has no match.** It finds more, and it finds the wrong party.

## Probed (2026-12-29)
With DuckDB 2.0.1 and the released erpl_edi v2026.12.19, over real files.
1. **`UNION ALL BY NAME` hides a changed type.** A rule that writes text into `issue_date` turns the column into VARCHAR
   for every partner, without an error.
2. **`ANTI JOIN … USING (filename, document_index)` doubles a file that could not be read** if a rule matches it, for
   example by file name: its `document_index` is NULL, and NULL never equals NULL. `IS NOT DISTINCT FROM` keeps one row
   and still plans as a hash join. The guide uses that form.
3. **Messages as a view are read again for every rule.** Two rules gave five scans in `EXPLAIN`. With `llm := 'fallback'`
   each scan may call the provider. The guide uses `CREATE TABLE`.
4. **`query_table(name)` in a table macro** takes the messages and the rules as names of a table, a view or a CTE. A
   subquery as the argument is refused (`Table function cannot contain subqueries`).
5. **`DESCRIBE FROM query_table(name)` works inside a table macro**, so a macro can compare names and types of columns.
6. **`error()` in the macro's `WHERE` is not optimised away**: it also stops `SELECT count(*)`, a query of one other
   column, and `LIMIT 1`. It comes when the query runs, not when it is bound: `DESCRIBE` of the macro still shows
   `issue_date VARCHAR`. With no messages at all there is no row to check, so there is no error.

## Proposal: `apply_partner_rules(messages, rules)` (not built)
The guide's query is right only if the user keeps the anti join, looks for double matches and keeps the types. The
function would do that:

```text
FROM apply_partner_rules('msg', 'partner_rules')     -- the columns of msg, plus rule
```

| Behaviour | A macro can do it | Evidence |
|---|---|---|
| Messages without a rule pass through, each once | yes | probes 2, 4 |
| Two rules match one message: error with the file, the document and both rule names | yes | probe 6 |
| A rule changed a column's type, or lost a column: error with the column and both types | yes, when the query runs | probes 5, 6 |
| The same error at bind time, before any file is read | no, needs C++ | probe 6 |
| A subquery as argument | no, a name only | probe 4 |
| The totals checks run again on the corrected values | no, needs C++ | below |

**The totals.** The one checker is `CheckTotals` (`src/edi/edi_map_common.cpp`). It takes an invoice and is not reachable
from SQL. `check_invoice(row, 'edifact')` reports `write.total`, but as part of everything that stops a *write*, so it is
no substitute. A scalar `check_totals(invoice)` would read the row as `check_invoice` does and return the findings as
`warnings` have them. From reading the code (not tried): the checker also needs taxes other than VAT (X12 `TXI*ST`), and
the columns do not carry them. For such an invoice the scalar must answer `map.totals_unchecked`, never `map.totals`.

**Recommended shape**, if it is built: the scalar `check_totals` in C++, and the rest as a macro registered with the
extension, as the IDoc macros are (ADR 0011).
- The names of its CTEs must carry the `__erpl_edi_` prefix: a relation argument with the name of a CTE is captured
  (`test/sql/macro_name_capture.test`).
- Its `warnings` are those of the message with the `map.totals*` entries replaced by the new ones, only on rows that have
  a `rule`. Rows without a rule are returned byte for byte.
- `rules` needs the columns of `messages` plus `rule`. `rule` must not be NULL.
- `messages` must be a table: a macro cannot tell a table from a view cheaply, so the guide says it (probe 3).

A C++ table function would add only the error at bind time and subquery arguments. It would have to take two relations
by name and re-plan them itself, which is a lot of code for that gain.

**When to build it:** when a user runs rules in production and has been caught by one of the three traps. Until then the
guide's query is the documented way, and `test/sql/partner_rules.test` keeps it right.
