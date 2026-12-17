-- 11: follow one purchase order through its confirmation and its despatch advice.
--
-- You work in purchasing. You sent purchase order PO-4711 as an X12 850. The supplier confirmed it (855) and
-- shipped part of it (856). For every order line you want to see what you ordered, what the supplier
-- confirmed, what is on the pallet, and what is still open.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/11_order_to_asn.sql
-- Prerequisite: erpl_edi loaded. The three files are written by hand for this example (test/data/examples).
-- checks: 7
-- Expected values are read by hand from the three files; the segment is quoted in the comments.

-- Step 1. The order: one row per line.
CREATE TABLE ordered AS
SELECT number AS po, l.id AS line, l.quantity AS ordered
FROM read_order('test/data/examples/po-4711-850.edi'), unnest(lines) AS u(l);
SELECT po, line, ordered::INTEGER AS ordered FROM ordered ORDER BY try_cast(line AS INTEGER), line;

-- Step 2. The confirmation. Line 2 was changed and line 3 was rejected. A line the supplier accepted
-- without a number keeps the ordered quantity (step 4).
CREATE TABLE confirmed AS
SELECT order_reference AS po, l.order_line_id AS line, l.line_status AS status, l.quantity AS confirmed_quantity
FROM read_order_response('test/data/examples/po-4711-855.edi'), unnest(lines) AS u(l);
SELECT po, line, status, confirmed_quantity::INTEGER AS confirmed_quantity FROM confirmed ORDER BY try_cast(line AS INTEGER), line;

-- Step 3. The despatch advice: what is on the pallet, with its SSCC, per order and order line.
CREATE TABLE shipped AS
SELECT l.order_reference AS po, l.order_line_id AS line, l.quantity AS shipped, l.ssccs[1] AS pallet
FROM read_despatch_advice('test/data/examples/po-4711-856.edi'), unnest(lines) AS u(l);
SELECT po, line, shipped::INTEGER AS shipped, pallet FROM shipped ORDER BY try_cast(line AS INTEGER), line;

-- Step 4. All three side by side. Open = what the supplier will still deliver: confirmed minus shipped.
-- Rules: a rejected line is confirmed 0. An accepted line is confirmed with the quantity of the first ACK that gives
-- one, else as ordered. A line with no answer, or with a status this example does not know, stays NULL: silence is
-- not acceptance. This assumes one shipment row per order line; with several despatch advices per line, sum
-- shipped per po and line first.
CREATE TABLE chain AS
SELECT o.po, o.line, o.ordered, c.status,
       CASE WHEN c.status = 'rejected' THEN 0
            WHEN c.status = 'accepted' THEN coalesce(c.confirmed_quantity, o.ordered)
            ELSE c.confirmed_quantity END AS confirmed,
       coalesce(s.shipped, 0) AS shipped
FROM ordered o
LEFT JOIN confirmed c ON c.po = o.po AND c.line = o.line
LEFT JOIN shipped s ON s.po = o.po AND s.line = o.line;
SELECT po, line, ordered::INTEGER AS ordered, status, confirmed::INTEGER AS confirmed, shipped::INTEGER AS shipped,
       (confirmed - shipped)::INTEGER AS open
FROM chain ORDER BY try_cast(line AS INTEGER), line;

-- Step 5. Where the supplier and you disagree: lines where the supplier confirmed less than you ordered.
SELECT line, ordered::INTEGER AS ordered, confirmed::INTEGER AS confirmed, (ordered - confirmed)::INTEGER AS short
FROM chain WHERE confirmed < ordered ORDER BY try_cast(line AS INTEGER), line;

-- Step 6. Check each file's envelopes and control counts: no rows means no problem found.
SELECT * FROM validate_document(['test/data/examples/po-4711-850.edi', 'test/data/examples/po-4711-855.edi',
                                 'test/data/examples/po-4711-856.edi']);

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- 850: BEG*00*NE*PO-4711; PO1*1*100*EA, PO1*2*40*EA, PO1*3*10*EA
SELECT CASE WHEN list(po || '/' || line || '=' || ordered::INTEGER ORDER BY line) = ['PO-4711/1=100', 'PO-4711/2=40', 'PO-4711/3=10']
            THEN 'PASS step 1: order lines 100, 40 and 10' ELSE error('FAIL step 1') END
FROM ordered;

-- 855: BAK*00*AC*PO-4711; ACK*IA on line 1 (accepted), ACK*IQ*30*EA on line 2 (quantity changed to 30), ACK*IR on line 3 (rejected)
SELECT CASE WHEN list(line || ' ' || status || ' ' || coalesce(confirmed_quantity::INTEGER::VARCHAR, '-') ORDER BY line)
                 = ['1 accepted -', '2 changed 30', '3 rejected -']
            THEN 'PASS step 2: line 2 changed to 30, line 3 rejected' ELSE error('FAIL step 2') END
FROM confirmed;

-- 856: PRF*PO-4711; item 1 is LIN*1*VP*DICHT-01 then SN1*1*100*EA; item 2 is LIN*2*VP*PUMPE-40 then SN1*2*20*EA;
-- both under the pallet MAN*GM*340123450000000017. Line 3 is not on the despatch advice.
SELECT CASE WHEN list(po || '/' || line || '=' || shipped::INTEGER ORDER BY line) = ['PO-4711/1=100', 'PO-4711/2=20']
                 AND count(DISTINCT pallet) = 1 AND min(pallet) = '340123450000000017'
            THEN 'PASS step 3: 100 and 20 shipped on one pallet' ELSE error('FAIL step 3') END
FROM shipped;

-- by hand: line 1 confirmed 100 (accepted, ordered 100), shipped 100, open 0; line 2 confirmed 30, shipped 20, open 10;
-- line 3 rejected, confirmed 0, shipped 0, open 0
SELECT CASE WHEN list(line || ':' || (confirmed - shipped)::INTEGER ORDER BY line) = ['1:0', '2:10', '3:0']
            THEN 'PASS step 4: open quantities 0, 10 and 0' ELSE error('FAIL step 4') END
FROM chain;

-- by hand: line 2 ordered 40, confirmed 30, short 10; line 3 ordered 10, confirmed 0, short 10; line 1 is not short
SELECT CASE WHEN list(line || ':' || (ordered - confirmed)::INTEGER ORDER BY line) = ['2:10', '3:10']
            THEN 'PASS step 5: lines 2 and 3 are short by 10' ELSE error('FAIL step 5') END
FROM chain WHERE confirmed < ordered;

-- each file's envelope counts are right (SE01, GE01, IEA01, control numbers); validation checks those, not segment order
SELECT CASE WHEN count(*) = 0 THEN 'PASS step 6: envelopes and control counts of the three files show no finding'
            ELSE error('FAIL step 6: ' || count(*) || ' findings') END
FROM validate_document(['test/data/examples/po-4711-850.edi', 'test/data/examples/po-4711-855.edi',
                        'test/data/examples/po-4711-856.edi']);

-- all three files read with status ok
SELECT CASE WHEN count(*) = 3 AND bool_and(status = 'ok') THEN 'PASS the three files read with status ok'
            ELSE error('FAIL read status') END
FROM read_document(['test/data/examples/po-4711-850.edi', 'test/data/examples/po-4711-855.edi',
                    'test/data/examples/po-4711-856.edi']);
