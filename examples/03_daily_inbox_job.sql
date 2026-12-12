-- 03: the scheduled inbox job. Every file ends up as a row with a status, a broken file does not
-- stop the others, an empty inbox is not a failure, and only readable, valid, plausible invoices
-- are booked.
-- Run: scripts/run_examples.sh examples/03_daily_inbox_job.sql   (from the repository root)
-- The "inbox" mixes real invoices (KoSIT, akretion) with what real inboxes also hold: a licence text,
-- a PDF without an e-invoice, an order, and invoices with values that do not fit their columns.

CREATE TABLE run AS
SELECT * FROM read_invoice(['test/data/committed/kosit/standard/01.01a-INVOICE_{ubl,uncefact}.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/akretion/xml/order-x-basic.xml',
                            'test/data/committed/kosit/LICENSE',
                            'test/data/hostile/pdf/plain.pdf',
                            'test/data/edge/*.xml'],
                           ignore_errors := true, allow_empty := true);

-- every file is a row: 3 invoices + order + licence + plain PDF + 4 edge cases
SELECT CASE WHEN count(*) = 10 THEN 'PASS every file is a row' ELSE error('FAIL expected 10 rows, got ' || count(*)) END
FROM run;

SELECT CASE WHEN string_agg(status || '=' || n, ' ' ORDER BY status)
                 = 'error=1 not_an_invoice=1 ok=3 unrecognised=1 warning=4'
            THEN 'PASS one status per file: 3 ok, 4 warning, 1 not_an_invoice, 1 unrecognised, 1 error'
            ELSE error('FAIL statuses: ' || string_agg(status || '=' || n, ' ' ORDER BY status)) END
FROM (SELECT status, count(*) AS n FROM run GROUP BY status);

-- the error is a struct with a rule: the licence text is no business document
SELECT CASE WHEN error.rule = 'detect.unknown' AND error.kind = 'parse' AND document_index IS NULL
            THEN 'PASS the licence is an error row with rule detect.unknown' ELSE error('FAIL error row') END
FROM run WHERE status = 'error';

-- a value that does not fit is NULL and says so, with the column it belongs to
SELECT CASE WHEN totals.payable IS NULL AND warnings[1].rule = 'map.value' AND warnings[1].location = 'totals.payable'
            THEN 'PASS 1.234,56 is NULL with a map.value warning on totals.payable' ELSE error('FAIL map.value') END
FROM run WHERE filename LIKE '%cii_amount_comma.xml';

-- an empty inbox is zero rows, not a failed job
SELECT CASE WHEN count(*) = 0 THEN 'PASS an empty inbox gives zero rows' ELSE error('FAIL empty inbox') END
FROM read_invoice('test/data/committed/no_such_folder/**', allow_empty := true);

-- ready to book: status ok, structurally valid, line totals add up
CREATE TABLE ready AS
WITH findings AS (
    -- the same inbox; validate_document never fails on content, so no ignore_errors is needed
    SELECT filename, count(*) AS violations
    FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_{ubl,uncefact}.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/akretion/xml/order-x-basic.xml',
                            'test/data/committed/kosit/LICENSE',
                            'test/data/hostile/pdf/plain.pdf',
                            'test/data/edge/*.xml'])
    WHERE severity = 'error'
    GROUP BY filename
)
SELECT run.filename, number, totals.payable
FROM run LEFT JOIN findings USING (filename)
WHERE status = 'ok'
  AND coalesce(violations, 0) = 0
  AND abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) <= 0.01;

SELECT CASE WHEN count(*) = 3 AND sum(payable) = 336.90 * 2 + 104.90
            THEN 'PASS three invoices are ready to book (2 x 336.90 + 104.90)'
            ELSE error('FAIL ready to book: ' || count(*) || ' rows, ' || sum(payable)) END
FROM ready;
