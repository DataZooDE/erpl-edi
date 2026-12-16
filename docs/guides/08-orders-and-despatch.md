# 08 Orders and despatch advices

> **Preview.** The order and despatch classes (ADR 0008) are a preview until E2 writing lands: fields may
> still be renamed. `erpl_edi_model()` marks their top-level fields so.

Buyers and suppliers who read invoices with `read_invoice` also exchange despatch advices (ASNs), in the
same three syntaxes. Each class has its own reader, with the same arguments and fixed columns as
`read_invoice`; `read_document` reads every class through one door.

| Class | Reader | Reads |
|---|---|---|
| despatch advice | `read_despatch_advice` | ASN, advance ship notice: Peppol BIS / UBL DespatchAdvice, EDIFACT DESADV, X12 856 |

Parked until real files exist: EDIFACT RECADV and UBL ReceiptAdvice (no reader), EDIFACT ORDRSP, DELFOR and
DELJIT. They keep `map.not_yet` and their raw tree in `read_document`.

A document of another class gives `status` `not_a_despatch_advice` and the warning
`read.not_a_despatch_advice`, with NULL class columns, as `read_invoice` does for `not_an_invoice`.
`status 'ok'` needs a number and one line; otherwise `map.missing`.

## Roles

| Role | DespatchAdvice |
|---|---|
| buys | `buyer` |
| supplies | `supplier` |
| receives goods | `customer` |
| ships from | `ship_from` |

## Packages and lines

`packages` is a flat list. Each package has `id`, `parent_id` and `depth` (1 is outermost). `level` is a
position in the tree, not a package type: `outer` (nothing above), `inner` (nothing below), `intermediate`
(both). A package alone is `outer`, so `level = 'outer'` does not mean pallet: use `type_code` for the kind.

Each line points at its innermost package (`package_id`), lists the path to the outermost one
(`package_path`) and carries the SSCCs of the nearest package on that path that has any (`ssccs`): a carton
without an SSCC shows its pallet's. When a quantity is spread over several packages in an unknown split, the
reader never splits it: `package_id` is NULL, `package_ids` lists the candidates and a `map.value` warning
names them.

The ASN inbox, one row per line with its SSCCs:

```sql
SELECT format, number, line.package_id, line.ssccs, line.order_reference, line.order_line_id,
       coalesce(line.item.standard_id.id, line.item.seller_item_id, line.item.buyer_item_id) AS article,
       line.quantity, line.unit, line.unit_source
FROM (SELECT format, number, unnest(lines) AS line
      FROM read_despatch_advice(['test/data/committed/apiome/03-typical-desadv-d01b.edi',
                                 'test/data/committed/lailarallc/856_clean.edi']))
ORDER BY ALL;
```

Articles per SSCC: `unnest(line.ssccs)` gives one row per SSCC. Do not sum quantities after it: a line with
two SSCCs would count twice.

**PAC count.** `packages[].count` is EDIFACT PAC 7224 as written, and `lines[].quantity` is the QTY 12 of
the line as written for its packaging group: it is never multiplied by `count`.

## Units

`unit` is UN/ECE Rec 20. X12 units go through a closed map (EA to C62, PC to H87, CA to XCS); any other code
is kept as written with a `map.value` warning. UBL and EDIFACT units are kept as written. `unit_source` is
always the code as written. Rec 20 synonyms are not merged: C62 and EA both mean one piece, so compare with
`CASE WHEN unit IN ('C62', 'EA') THEN 'piece' ELSE unit END` where both occur.
