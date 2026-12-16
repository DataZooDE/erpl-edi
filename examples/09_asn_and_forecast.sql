-- 09: an ASN inbox, order confirmations and the weekly demand of an X12 830 forecast (ADR 0008, preview classes).
-- Run: scripts/run_examples.sh examples/09_asn_and_forecast.sql   (from the repository root)
-- Expected values are read by hand from the files (lailarallc, stupidedi, pyedi830); the segment is quoted.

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

SELECT CASE WHEN list(week || ' ' || unit || ' ' || demand::INTEGER ORDER BY week) = ['2023-W05 XCS 144', '2023-W06 XCS 216']
            THEN 'PASS 830 demand 144 in W05 and 216 in W06' ELSE error('FAIL 830 demand') END
FROM demand WHERE article = '10060383117488';

-- what the week recipe left out must be its complement: included + left out = every schedule line. The edge 830
-- (BFR05 Z: quantity_basis NULL; FST*20*C*W*20260112 has no end date) makes the predicate NULL for both its lines.
CREATE TABLE forecast_lines AS
SELECT sl FROM (SELECT unnest(it.schedule) AS sl
                FROM (SELECT unnest(items) AS it
                      FROM read_delivery_schedule(['test/data/committed/pyedi830/test_edi_830_forecast.edi',
                                                   'test/data/committed/stupidedi/004010__PS830__pass__1.edi',
                                                   'test/data/edi_edge/830_unknown_basis.x12'])));

-- the week recipe's predicate, computed once: IS TRUE is the demand, IS NOT TRUE what it left out (a NULL
-- predicate is left out, never lost), with the reason
CREATE TABLE eligible AS
SELECT sl, sl.quantity_basis = 'discrete' AND sl.period_type NOT IN ('month', 'flexible')
           AND sl.period.end_date >= sl.period.start_date AND sl.period.end_date - sl.period.start_date <= 7 AS eligible,
       CASE WHEN sl.period.start_date IS NULL OR sl.period.end_date IS NULL THEN 'no period dates'
            WHEN sl.quantity_basis IS NULL THEN 'no quantity_basis'
            WHEN sl.quantity_basis <> 'discrete' THEN sl.quantity_basis
            WHEN sl.period_type IN ('month', 'flexible') THEN sl.period_type
            ELSE 'not a period of at most seven days' END AS reason
FROM forecast_lines;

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
