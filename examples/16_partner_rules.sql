-- 16: partner rules: correct what a trading partner means differently, in plain SQL.
--
-- You are an EDI analyst. Your partners send invoices as EDIFACT and X12, and some use a segment their own way: one
-- writes its contract number where the order number goes, one repeats invoice numbers, one puts the real invoice date
-- in DTM*003. The reader reads a segment the same way for everyone, so you write a rule per partner: a SELECT that says
-- who (WHERE) and what they mean (* REPLACE). The rules here are invented for illustration.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/16_partner_rules.sql
-- checks: 11
-- Expected values are read by hand from the files (staedi, smooks, edinet, KoSIT 01.01a); the segment is quoted.

-- Step 1. The messages, with their segments, in a table: a view would read the files again for every rule.
CREATE TABLE msg AS
FROM read_invoice(['test/data/committed/staedi/invoic_d93a_una.edi',
                   'test/data/committed/staedi/invoic_d97b.edi',
                   'test/data/committed/staedi/simple810.edi',
                   'test/data/committed/smooks/invoic.txt',
                   'test/data/committed/edinet/x12.810a.edi',
                   'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                   'test/data/edi_edge/broken_middle.edi',
                   'test/data/hostile/pdf/plain.pdf',
                   'LICENSE'], include_segments := true, ignore_errors := true);

-- The problem: BIG says 2003-03-10, DTM*003 says 2003-09-10. The reader notes that DTM+003 was not used, but nothing
-- says that issue_date is wrong.
SELECT number, issue_date, edi_date(segments, 'DTM', '003') AS dtm_003
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

-- Step 2. This is how you find a rule. First, what did the reader not use, per sender?
SELECT envelope.sender.id AS sender, w.message, count(*) AS n
FROM msg, unnest(warnings) AS u(w)
WHERE w.rule = 'map.not_carried'
GROUP BY ALL ORDER BY ALL;

-- A value that is used but means something else gets no warning. So: what does a sender use, and where?
SELECT envelope.sender.id AS sender, s.tag || '+' || s.elements[1][1][1] AS pair, s.within,
       s.line IS NOT NULL AS on_lines, count(*) AS n,
       list(coalesce(s.elements[1][1][2], s.elements[2][1][1])
            ORDER BY filename, document_index, s.segment_index)[:3] AS examples
FROM msg, unnest(segments) AS u(s)
WHERE s.tag IN ('RFF', 'REF', 'DTM')
GROUP BY ALL ORDER BY ALL;

-- Step 3. The rules. coalesce keeps the value as read when a partner leaves the segment out once.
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

-- Step 4. Apply them: every message once, corrected where a rule matches, with the name of the rule. It stops when two rules
-- match one message, or when a rule changes the type of a column.
CREATE TABLE invoices AS FROM apply_partner_rules('msg', 'partner_rules');

SELECT filename.split('/')[-1] AS file, document_index, status, number, issue_date, purchase_order_reference,
       contract_reference, buyer_reference, rule
FROM invoices ORDER BY file, document_index;

-- Step 5. Check what is no error: a rule that matched nothing (here a mistyped sender), and a value a rule turned into
-- NULL. The first query names the rule, the second returns no row.
SELECT name AS unused_rule
FROM (VALUES ('pedal: RFF+ON is the contract'), ('foodseller: number repeats'), ('ibm: RFF+ADE is our account'),
             ('abc: DTM*003 is the invoice date'), ('acme: sender ACNE')) r(name)
WHERE name NOT IN (SELECT rule FROM partner_rules);

CREATE VIEW lost_values AS
SELECT r.filename, r.document_index, r.rule
FROM partner_rules r JOIN msg m
  ON m.filename = r.filename AND m.document_index IS NOT DISTINCT FROM r.document_index
WHERE (r.number IS NULL AND m.number IS NOT NULL)
   OR (r.issue_date IS NULL AND m.issue_date IS NOT NULL)
   OR (r.buyer_reference IS NULL AND m.buyer_reference IS NOT NULL)
   OR (r.contract_reference IS NULL AND m.contract_reference IS NOT NULL);

FROM lost_values;

-- Step 6. Rules on the lines (line := i is lines[i]) and from a lookup table (PCE is no UN/ECE unit; a piece is H87).
SELECT number, [l.purchase_order_line_reference FOR l IN list_transform(lines, lambda l, i:
           struct_update(l, purchase_order_line_reference :=
               coalesce(edi_value(segments, 'REF', 'FJ', line := i), l.purchase_order_line_reference)))] AS po_lines
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

CREATE TABLE unit_codes(sender VARCHAR, theirs VARCHAR, ours VARCHAR);
INSERT INTO unit_codes VALUES ('FHPEDAL', 'PCE', 'H87'), ('5790000274017', 'PCE', 'H87');

CREATE VIEW with_our_units AS
SELECT m.* REPLACE (list_transform(m.lines, lambda l: struct_update(l, unit := coalesce(u.codes[l.unit], l.unit))) AS lines)
FROM msg m JOIN (SELECT sender, map(list(theirs), list(ours)) AS codes FROM unit_codes GROUP BY sender) u
     ON u.sender = m.envelope.sender.id;

SELECT number, [l.unit FOR l IN lines] AS units FROM with_our_units ORDER BY number;

-- Step 7. A rule that changes amounts. In x12.810a the SAC after the lines is the sum of the charges the lines have
-- already, so the reader finds that the totals do not add up. Without it they do; the finding is gone after the rule.
CREATE VIEW sac_rule AS
SELECT * REPLACE (NULL AS allowances_charges), 'abc: the SAC after the lines repeats theirs' AS rule
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

CREATE TABLE after_sac_rule AS FROM apply_partner_rules('msg', 'sac_rule');

SELECT rule, [w.message FOR w IN warnings IF w.rule = 'map.totals'] AS findings
FROM after_sac_rule WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- x12.810a: BIG*20030310*DO091003TESTINV01 and DTM*003*20030910
SELECT CASE WHEN m.issue_date = DATE '2003-03-10' AND i.issue_date = DATE '2003-09-10'
            THEN 'PASS the invoice date of DTM*003 replaces the one of BIG' ELSE error('FAIL 810a date') END
FROM msg m JOIN invoices i USING (filename, document_index) WHERE m.number = 'DO091003TESTINV01';

-- x12.810a: one DTM*003 segment, which has no invoice column
SELECT CASE WHEN len([w FOR w IN warnings IF w.rule = 'map.not_carried' AND w.message LIKE 'DTM+003 %']) = 1
            THEN 'PASS DTM+003 is reported as not used' ELSE error('FAIL map.not_carried') END
FROM msg WHERE number = 'DO091003TESTINV01';

-- 12 rows in (10 messages or files, two of them with more than one message), each once out
SELECT CASE WHEN count(*) = 12 AND count(DISTINCT (filename, document_index)) = 12
                 AND (SELECT count(*) FROM msg) = 12
            THEN 'PASS every message once' ELSE error('FAIL ' || count(*) || ' rows') END
FROM invoices;

-- invoic_d93a_una: RFF+ON:O0010001; invoic.txt: RFF+ADE:00000767 under NAD+SU
SELECT CASE WHEN (SELECT contract_reference FROM invoices WHERE number = '9908001') = 'O0010001'
                 AND (SELECT purchase_order_reference FROM invoices WHERE number = '9908001') IS NULL
                 AND (SELECT buyer_reference FROM invoices WHERE number = '539602') = '00000767'
            THEN 'PASS contract O0010001 and account 00000767' ELSE error('FAIL RFF rules') END;

-- simple810: both invoices are BIG*...*00001, dated 1997-12-11 and 1997-12-15
SELECT CASE WHEN list(number ORDER BY number) = ['00001/19971211', '00001/19971215']
            THEN 'PASS repeated numbers told apart by date' ELSE error('FAIL numbers') END
FROM invoices WHERE rule = 'foodseller: number repeats';

-- the same column names and types as read, plus rule
SELECT CASE WHEN count(*) = 0 AND (SELECT count(*) FROM (DESCRIBE invoices)) = (SELECT count(*) FROM (DESCRIBE msg)) + 1
            THEN 'PASS no rule changed a column type' ELSE error('FAIL changed columns: ' || count(*)) END
FROM (SELECT column_name, column_type FROM (DESCRIBE msg)
      EXCEPT SELECT column_name, column_type FROM (DESCRIBE invoices));

-- no message is matched twice; the mistyped sender ACNE matched nothing
SELECT CASE WHEN (SELECT count(*) FROM partner_rules) = (SELECT count(DISTINCT (filename, document_index)) FROM partner_rules)
                 AND (SELECT count(*) FROM partner_rules WHERE rule LIKE 'acme%') = 0
                 AND (SELECT count(*) FROM partner_rules) = 5
            THEN 'PASS five messages ruled, none twice' ELSE error('FAIL rule matches') END;

-- x12.810a: IT1*1 has REF*FJ*1, IT1*2 has REF*FJ*2
SELECT CASE WHEN [edi_value(segments, 'REF', 'FJ', line := i) FOR i IN [1, 2]] = ['1', '2']
            THEN 'PASS order line numbers from REF*FJ on the lines' ELSE error('FAIL REF*FJ') END
FROM msg WHERE envelope.sender.id = 'ABCMUSICSUPPLY';

-- invoic_d93a_una: three lines QTY+47:...:PCE, three write.code problems before the lookup and none after
SELECT CASE WHEN (SELECT len([p FOR p IN check_invoice(m, 'edifact') IF p.rule = 'write.code']) FROM msg m
                  WHERE number = '9908001') = 3
                 AND (SELECT len([p FOR p IN check_invoice(r, 'edifact') IF p.rule = 'write.code']) FROM with_our_units r
                      WHERE number = '9908001') = 0
            THEN 'PASS units PCE mapped to H87' ELSE error('FAIL units') END;

-- x12.810a: 2 * 99.99 + 3.00 and 2 * 79.99 + 3.00 are 365.96 = TDS*36596; SAC*C*G830***600 would make it 371.96
SELECT CASE WHEN (SELECT len([w FOR w IN warnings IF w.rule = 'map.totals']) FROM msg WHERE number = 'DO091003TESTINV01') = 1
                 AND (SELECT len([w FOR w IN warnings IF w.rule = 'map.totals']) FROM after_sac_rule
                      WHERE number = 'DO091003TESTINV01') = 0
            THEN 'PASS the totals are checked again after a rule' ELSE error('FAIL map.totals') END;

SELECT CASE WHEN len(check_totals(m)) = 1 AND len(check_totals(i)) = 0
            THEN 'PASS check_totals before and after the rule' ELSE error('FAIL check_totals') END
FROM msg m, (SELECT * EXCLUDE (rule) FROM after_sac_rule) i
WHERE m.number = 'DO091003TESTINV01' AND i.number = 'DO091003TESTINV01';
