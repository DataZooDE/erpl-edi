-- 09: advance ship notices, order confirmations and a delivery forecast.
--
-- You work in supply chain IT. Your partners send X12 856 (advance ship notice), 855 (order confirmation)
-- and 830 (delivery forecast). You want to know what is on the pallets, which order lines were changed or
-- rejected, and how much each article is wanted per calendar week. These document types have their own
-- readers and are in preview: expect the columns to change.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/09_asn_and_forecast.sql
-- checks: 5
-- Expected values are read by hand from the files (lailarallc, stupidedi, pyedi830); the segment is quoted.

-- The ship notice: one row per line, with the pallet (SSCC) it is on.
-- Pallet ...314 holds two lines (48 and 72 cases), pallet ...321 holds one (36 cases).
SELECT l.id AS line, l.quantity, l.unit, l.ssccs[1] AS pallet
FROM read_despatch_advice('test/data/committed/lailarallc/856_clean.edi'), unnest(lines) AS u(l)
ORDER BY l.id;

-- The order confirmation: only the lines the supplier did not simply accept.
-- Line 1 was changed (ACK*IS), line 3 was rejected (ACK*IR).
SELECT order_reference, l.order_line_id, l.line_status
FROM read_order_response('test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi'), unnest(lines) AS u(l)
WHERE l.line_status IS DISTINCT FROM 'accepted' ORDER BY l.order_line_id;

-- An order rejected as a whole has no lines at all, so look at the header. Only the rejected one is listed.
SELECT order_reference, coalesce(response, 'NULL') AS response
FROM read_order_response(['test/data/committed/stupidedi/004010__X358__basic-po-ack-rejected.edi',
                          'test/data/committed/stupidedi/004010__X358__basic-po-ack-accepted.edi'])
WHERE response IS DISTINCT FROM 'accepted';

-- The forecast: what is wanted per calendar week. A forecast line has a period, not a date, so this takes
-- only exact quantities (not totals) for periods of at most seven days, and names the week by the middle of
-- the period. Article 10060383117488 has 144 for the week of 2023-01-29 to 02-04 and 216 for the next.
CREATE TABLE demand AS
WITH l AS (SELECT coalesce(it.item.standard_id.id, it.item.buyer_item_id) AS article, unnest(it.schedule) AS sl
           FROM (SELECT unnest(items) AS it
                 FROM read_delivery_schedule('test/data/committed/pyedi830/test_edi_830_forecast.edi')))
SELECT article, strftime(sl.period.start_date + ((sl.period.end_date - sl.period.start_date) // 2)::INTEGER, '%G-W%V') AS week,
       sl.unit, sum(sl.quantity) AS demand
FROM l
WHERE sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
  AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7
GROUP BY ALL;

SELECT article, week, unit, demand FROM demand WHERE article = '10060383117488' ORDER BY week;

-- Nothing may disappear silently. Read three forecasts, one with a line that has no quantity basis and one
-- with no end date, and list every schedule line the week recipe above did not use, with the reason.
CREATE TABLE forecast_lines AS
SELECT sl FROM (SELECT unnest(it.schedule) AS sl
                FROM (SELECT unnest(items) AS it
                      FROM read_delivery_schedule(['test/data/committed/pyedi830/test_edi_830_forecast.edi',
                                                   'test/data/committed/stupidedi/004010__PS830__pass__1.edi',
                                                   'test/data/edi_edge/830_unknown_basis.x12'])));

-- IS TRUE is the demand, IS NOT TRUE is what the recipe left out (a NULL predicate is left out, never lost).
CREATE TABLE eligible AS
SELECT sl, sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
           AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7 AS eligible,
       CASE WHEN sl.period.start_date IS NULL OR sl.period.end_date IS NULL THEN 'no period dates'
            WHEN sl.quantity_basis IS NULL THEN 'no quantity_basis'
            WHEN sl.quantity_basis <> 'discrete' THEN sl.quantity_basis
            WHEN sl.period_type IN ('month', 'flexible') THEN sl.period_type
            ELSE 'not a period of at most seven days' END AS reason
FROM forecast_lines;

SELECT coalesce(reason, 'used in the weekly demand') AS reason_left_out, count(*) AS schedule_lines
FROM (SELECT CASE WHEN eligible IS TRUE THEN NULL ELSE reason END AS reason FROM eligible)
GROUP BY reason ORDER BY reason;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- lailarallc 856: MAN*GM*000787420312340014 holds two lines, SN1 48 and 72 CS; MAN*GM*000787420312340021 holds 36 CS
SELECT CASE WHEN count(*) = 3 AND sum(l.quantity) = 156 AND count(DISTINCT l.ssccs[1]) = 2
            THEN 'PASS 856 three lines, 156 CS, two SSCCs' ELSE error('FAIL 856 lines') END
FROM read_despatch_advice('test/data/committed/lailarallc/856_clean.edi'), unnest(lines) AS u(l);

-- stupidedi X358: BAK*11*AC*XX-1234; line 1 ACK*IP, ACK*DR, ACK*IQ*20, ACK*IS (changed), line 3 ACK*IR (rejected)
SELECT CASE WHEN list(l.order_line_id || ' ' || l.line_status ORDER BY l.order_line_id) = ['1 changed', '3 rejected']
            THEN 'PASS 855 lines 1 changed and 3 rejected' ELSE error('FAIL 855 line status') END
FROM read_order_response('test/data/committed/stupidedi/004010__X358__po-ack-minor-changes.edi'), unnest(lines) AS u(l)
WHERE l.line_status IS DISTINCT FROM 'accepted';

-- pyedi830: LIN**UK*10060383117488 with FST*144*D*X*20230129*20230204 and FST*216*D*X*20230205*20230211 (SDQ*CA)
SELECT CASE WHEN list(week || ' ' || unit || ' ' || demand::INTEGER ORDER BY week) = ['2023-W05 XCS 144', '2023-W06 XCS 216']
            THEN 'PASS 830 demand 144 in W05 and 216 in W06' ELSE error('FAIL 830 demand') END
FROM demand WHERE article = '10060383117488';

-- what the week recipe left out must be its complement: included + left out = every schedule line. The edge 830
-- (BFR05 Z: quantity_basis NULL; FST*20*C*W*20260112 has no end date) makes the predicate NULL for both its lines.
SELECT CASE WHEN (SELECT count(*) FROM eligible WHERE eligible IS TRUE)
                 + (SELECT count(*) FROM eligible WHERE eligible IS NOT TRUE) = (SELECT count(*) FROM forecast_lines)
             AND (SELECT list(reason ORDER BY reason) FROM eligible WHERE eligible IS NOT TRUE AND reason LIKE 'no %')
                 = ['no period dates', 'no quantity_basis']
            THEN 'PASS 830 included + left out = every line' ELSE error('FAIL 830 left out is no complement') END;

-- stupidedi X358 rejected: BAK*11*RJ*XX-1234 has no PO1 line, so only a header-level query finds it
SELECT CASE WHEN list(order_reference || ' ' || coalesce(response, 'NULL')) = ['XX-1234 rejected']
            THEN 'PASS 855 a rejected order without lines is found' ELSE error('FAIL 855 header rejection') END
FROM read_order_response(['test/data/committed/stupidedi/004010__X358__basic-po-ack-rejected.edi',
                          'test/data/committed/stupidedi/004010__X358__basic-po-ack-accepted.edi'])
WHERE response IS DISTINCT FROM 'accepted';
