# ADR 0012: Partner rules as plain SQL (EDIFACT, X12)

Status: decisions 1–12 accepted, 2026-12-29. The owner approved the plan, and afterwards the two points that changed in
review: the column's own group tables (3; the plan used the mappers') and NULL for any NULL argument (7; in the plan
NULL meant "not given"). `apply_partner_rules` and `check_totals` (decisions 13–17) were a proposal here and are built since
2026-12-29, on the owner's request.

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
   (ADR 0006 decision 7). The mappers once had small tables of their own (`edi_groups.cpp`), with only the groups a mapper
   reads; with them a segment
   of any other group looked like the header's or the line's own, and `edi_value` returned it: a silent wrong value. The
   new tables are written from the published directories, one per message type for all versions: EDIFACT D.96A INVOIC,
   ORDERS and DESADV and D.01B INVOIC (<https://www.stylusstudio.com/edifact/>, <https://www.edifactory.de/edifact/>),
   X12 004010 810, 850, 855, 856 and 830 (<https://www.stedi.com/edi/x12-004010>), plus a few segments that real files of
   other versions have. The mappers of INVOIC, ORDERS, DESADV, 810, 850, 855, 856 and 830 read the same tables
   (corrected afterwards, see below); no mapper keeps its own.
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
     that stands in a line or after `UNS`, in an ORDERS for `CUX`, `APR` and `RFF`, and in a DESADV for `EQD` in a line
     or a `CPS` and `MOA` in a `CPS`.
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

What stays true after a rule: `warnings` describe the values **as read**, not as replaced. The one exception is decision 16.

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

The mappers of ORDERS, DESADV, 810, 850, 855, 856 and 830 followed (see the next sections). No mapper has a table of
its own any more.

### ORDERS, 850 and 855 (2026-12-29)
Their mappers read the tables of the column too. In the small tables, a segment such as `PER`, `CUR`, `FOB` or `AMT` on a
`PO1` line closed the line: an 855 lost the answer of the line, and a line's date or total became the order's. Rules for
what the complete tables place in a loop:
- **The header's own segment wins.** Only where the header has none does the value of a loop count: a date, contract or
  currency of a transport, schedule, requirement, reference or amount loop (a `DTM` directly in an `SCC` is the schedule's); never of a package, of equipment or of
  dangerous goods. A `CUX` or `CUR` on a line says the currency only where the header has none.
- **A reference in an `SCC` or `RCS` loop** has the date of the `DTM+171` that follows it. Neither loop has a group for its
  `RFF`, so any other `DTM` there may be the loop's own: it is never the reference's date.
- **A line keeps its own.** An ORDERS line without a `DTM+2` runs from the first to the last date of its `SCC` loops. Only
  the `ACK` of the `PO1` itself answers an 855 line, not the one of an `SLN`; where neither `ACK` nor `SCH` promises a
  date, the `DTM` 067 or 068 of the line does. The `NTE` of a `PO1` is a note of the line. An `ADV` of the header inside
  a `PO1` does not end it.
- **An ORDERS line's quantity** is its own `QTY` 21, else its own `QTY` 1. Without one it is the sum of the `QTY` 21
  (else 1) of its `SCC` loops when all are numbers in one unit, else the first. Never a `QTY` of a stage (`STG`).
- **An 850 without `CTT`** (it is optional): when the only `AMT*TT` of all `PO1` loops is in the last one, it is the
  order's total, not the line's. With a `CTT`, what stands before it is the line's.

### DESADV and 856 (2026-12-29)
Their mappers read the tables of the column too. In the small tables, the `QTY` of a `DGS` or `SGP` group counted as the
line's, a container's `MEA` as the shipment's weight, a `HAN` closed its package before the `SSCC`, and of several lots
only the last was kept. The rules:
- **The header's own segment wins**, also in an 856 over the `DTM` of a vessel (`V1`) and the `REF` of a load detail
  (`CLD`). Equipment (`EQD`) gives nothing, not even a note.
- **A DESADV line's quantity** is its own `QTY`. Without one it is that of its `SGP` groups, else of its `PCI` groups,
  the first of each: added up when all are numbers in one unit, else the first. Never that of `DGS`. A sender who puts
  the line's total after the last `SGP` group without anything between them does not get that total: by the directory
  that `QTY` is the last group's, so only the first of each group is added up and the total is reported as not carried.
- **Lots, serials and their dates** follow one rule: no lot and no serial that is read is dropped,
  a pair is made only where the message makes it clear, and a date that is not in a row is in `map.not_carried`. No lot
  wins over another because of where it stands.
  - **Places.** In a DESADV the line itself and each `PCI` group. In an 856 the item itself (the `LT` of its `LIN`, its
    `REF*LT`, its `DTM*036`, without one that of its `V1`) and its `CLD` loops are one place, in file order: by the
    directory the item's `DTM` stands after the `CLD` loops, so one date after them is that of all lots.
    From an 856 only lots are read, no serials (`LIN` `SN`, `REF*SE`). A `GIN` names up to five numbers; of a range
    (`from:to`) only the start is read, with a `map.value` warning when the two differ.
  - **Units of a place.** The same value again in the unit at hand is a repeat. If a lot comes first, each new lot starts
    a unit, and a serial joins the unit at hand if that has none, else it starts one with the same lot. If a serial comes
    first, each new serial starts a unit, and a lot goes to all units since the lot before it that have none. Two or
    more lots directly one after the other next to a serial give no pairs: each number is a unit, also a lot named again after a date. A place that names
    one lot gives it to all its units.
  - **Dates of a place with units,** expiry and best before apart. One value is the date of every unit if it does not
    stand between two numbers, or if the place names one lot, or if all places with numbers together name one lot and
    one date. Otherwise, and with several values, each date belongs to
    the units started since the date before it, or, if the first date stands before the first number, to the units
    started until the next date. If then a date has no unit, none of them is assigned, unless all are the same
    date. In a place with two or more lots that give no pairs, a date that a serial would share with a lot is the
    lot's only; a date that belongs to serials alone is theirs.
  - **One line.** If all places name exactly one lot, every unit has it (not one of more than 100 characters: copying it
    would multiply). A unit whose numbers are all in another one (`L1` next to `L1`+`S1`, or equal ones) is no row of
    its own, and its date goes to those that lack it. Of two equal units with different dates the later one in the file
    stands.
  - **Dates without units.** The line's own, when the line itself has no numbers, fill every unit that lacks one, if
    they are one value. Then the labels with only dates, taken together: if they name one value and there is one row or
    all rows have the same lot. A line without any number has one instance with its dates.
  - **A serial without a pair, next to several lots,** may be of any lot of its place. If it has no date of its own, the
    final dates of those lots decide, also when the line or another label gives them, and a date of a lot itself
    counts next to those of its pairs: it has the date that all of them
    have, else none. A `map.value` warning says so when one of them has a date. The line's own date does not fill it.
  - A segment with a value in the row is carried. Rows are in the order of their first segment.
- **An 856 message repeats a limited number of instances** over the lines of packs, for all items together: 100,000,
  where each copy counts 1 plus one for every 100 characters of it, because items, lots and packs multiply. Past that the
  line of a pack has no `instances`, and one warning says so.

### 810 and 830 (2026-12-29)
Their mappers read the tables of the column too. In the small tables, a `FOB`, `NTE`, `INC`, `LM` or `V1` segment on an
810 line closed the line: it lost its name, tax and allowances, and they could become the invoice's. An 830 item could
take the name of its sub-item (`SLN`), and lost its forecasts after an `NTE`. The rules:
- **The header's own `DTM*011` wins** over that of a vessel (`V1`). A `CUR` on a line says the currency only where the
  header has none.
- **A line keeps what follows a segment of the header** (`FOB`, `BAL`, `INC`, `N9`; in an 830 `XPO`, `CSH`, `NTE`). The
  `NTE` of an 810 line is a note of the line. A `TXI` under a `SAC` of the summary is still the invoice's tax.
- **An `FST` after an `SDP`** stands in the `SDP` loop by the directory. It is still a forecast of the item, with the
  `SDQ` that follow it.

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
   `issue_date VARCHAR`. Decision 15 has the way to an error at bind time.

## `apply_partner_rules(messages, rules)` and `check_totals(invoice)`
The query with `UNION ALL BY NAME` and an anti join is right only if the user writes the anti join correctly, looks for
double matches and keeps the types. The function does that:

```text
FROM apply_partner_rules('msg', 'partner_rules')     -- the columns of msg, plus rule
```

13. **A table macro, registered from C++**, as the IDoc macros are (ADR 0011). Both arguments are names of a table, a view
    or a CTE (probe 4). The names of its CTEs and aliases carry the `__erpl_edi_` prefix: a relation argument with the name
    of a CTE would be captured (`test/sql/macro_name_capture.test`). A C++ table function would add only a subquery as
    argument, and would have to take two relations by name and plan them itself.
14. **Every message once**, or an error that names the message and the rules: two rules for one message, a rule without a
    name, a rule that gives a `filename` and `document_index` that are not in `messages`, a message that is twice in
    `messages`, with a rule or without. A rule that gives the key of *another* message there cannot be told from a rule for
    that message; the guide says so. The error is raised
    in both halves of the `UNION ALL`, so a query of one column, `count(*)` or `LIMIT 1` has it too. A query whose result is
    empty anyway (`LIMIT 0`, a rule name that no rule has) may not. It is raised by `system.main.error`: with the short name
    a user's macro `error` would turn it off.
15. **The columns are compared when the query is bound**, before a row is read. The proposal said that only a C++ table
    function could do that. A scalar can: its bind function sees the types of its arguments, so
    `__erpl_edi_rule_columns(row of messages, row of rules)` over no rows compares them, STRUCT fields and list elements
    included. Accepted is what leaves the column's type as it is in the `UNION ALL`: the same type, NULL, an empty list, and
    a number that fits (`0.05` in a `DECIMAL(19,4)`; a DOUBLE does not).
16. **After a rule that changes amounts, the totals are checked again.** `CheckTotals` runs on the corrected row, its
    findings replace the `map.totals` and `map.totals_unchecked` of the row, and `status` is `warning` or `ok` by the
    warnings that are left.
    - Only where a rule changed one of the amounts the check reads (`SameTotals`). The columns know less than the reader, so
      a rule on the date must not change the findings.
    - Only for EDIFACT and X12. The readers do not check the totals of an XML invoice; a rule must not add a finding that
      the row would not have had. `check_totals` does it on request.
    - Only where `status` and `warnings` have the types the readers give. Other types are kept, and nothing is checked.
    - All other warnings stay, `map.not_carried` of a segment that the rule now reads included: they describe the file.
17. **`check_totals(invoice)`** is `CheckTotals` for any invoice row, with the findings in the shape of `warnings`.
    `check_invoice` reports `write.total`, but as part of everything that stops a *write*.
    - Taxes other than VAT (X12 `TXI*ST`) have no column. The row's `warnings` say that there was one (`map.other_tax`), or
      that an X12 tax amount could not be read. Then the total with tax is `map.totals_unchecked`, never `map.totals`. An
      invoice row without `warnings` cannot say so.
    - A total the reader could not read is NULL in the row, like one the invoice does not state. `map.value` in `warnings` has
      its text, which goes back into the check, so it says `map.totals_unchecked` as the reader did. A value that a rule has
      set since is taken as it is.
    - Amounts are compared at the model's 4 decimals: `0.1 + 0.2` as DOUBLE is no difference to `0.3`.
    - On every EDIFACT and X12 sample without another tax it says what `read_invoice` says (`test/sql/check_totals.test`).

`messages` must be a table: the macro reads it several times, and it cannot tell a table from a view cheaply (probe 3).
For 20,000 messages with segments it took 1.4 to 2.6 seconds, the hand-written query 1.4.
