-- 03: a daily job over an inbox folder.
--
-- You run the nightly job that books supplier invoices. The inbox holds more than invoices: a licence text,
-- a PDF with no e-invoice, an order, and invoices whose values do not fit their columns. The job must give
-- every file a status, must not stop at the first broken file, must not fail on an empty inbox, and must
-- book only invoices that read cleanly, are valid, add up, and are not duplicates.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/03_daily_inbox_job.sql
-- checks: 7
-- The files are real invoices (KoSIT, akretion) plus the odd files described above.

-- Read everything. ignore_errors keeps the job going; allow_empty makes an empty inbox zero rows.
CREATE TABLE run AS
SELECT * FROM read_invoice(['test/data/committed/kosit/standard/01.01a-INVOICE_{ubl,uncefact}.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/akretion/xml/order-x-basic.xml',
                            'test/data/committed/kosit/LICENSE',
                            'test/data/hostile/pdf/plain.pdf',
                            'test/data/edge/*.xml'],
                           ignore_errors := true, allow_empty := true);

-- Every file is a row, with a status. This is the summary your job would log.
SELECT status, count(*) AS files FROM run GROUP BY status ORDER BY status;

-- The files that need a person: what is wrong, and for warnings, which column is affected.
SELECT filename.split('/')[-1] AS file, status, error.rule AS error_rule, warnings[1].rule AS warning_rule,
       warnings[1].location AS warning_location
FROM run WHERE status <> 'ok' ORDER BY status, file;

-- An empty inbox is not a failure: it is zero rows.
SELECT count(*) AS files_in_empty_inbox FROM read_invoice('test/data/committed/no_such_folder/**', allow_empty := true);

-- Pre-booking checks: read cleanly, structurally valid, the sums add up, not a duplicate.
-- validate_document never fails on content, so it needs no ignore_errors.
CREATE TABLE checks AS
WITH findings AS (
    -- the same inbox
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
SELECT run.filename, number, totals.payable,
       status = 'ok' AND coalesce(violations, 0) = 0
       AND abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) <= 0.01
       AND abs(totals.tax_exclusive + totals.tax - totals.tax_inclusive) <= 0.01
       AND abs(totals.tax_inclusive - coalesce(totals.prepaid, 0) + coalesce(totals.rounding, 0) - totals.payable) <= 0.01
           AS checks_pass,
       count(*) OVER (PARTITION BY coalesce(seller.vat_id, seller.name), number, currency) > 1 AS duplicate
FROM run LEFT JOIN findings USING (filename)
WHERE status IN ('ok', 'warning');

-- The decision per invoice. Invoice 123456XX arrived six times (UBL, CII and four edited copies):
-- every copy is held as a duplicate. Only the Factur-X PDF can be booked.
SELECT filename.split('/')[-1] AS file, number, payable, checks_pass, duplicate,
       checks_pass AND NOT duplicate AS can_book
FROM checks ORDER BY can_book DESC, file;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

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

-- invoice 123456XX arrived six times (UBL, CII and the four edited edge copies): every copy is held
SELECT CASE WHEN count(*) = 6 AND bool_and(number = '123456XX')
            THEN 'PASS the six copies of invoice 123456XX are held as duplicates'
            ELSE error('FAIL duplicates: ' || count(*)) END
FROM checks WHERE duplicate;

SELECT CASE WHEN count(*) = 1 AND sum(payable) = 104.90
            THEN 'PASS one invoice can be booked: the Factur-X PDF, 104.90'
            ELSE error('FAIL bookable: ' || count(*) || ' rows, ' || sum(payable)) END
FROM checks WHERE checks_pass IS TRUE AND NOT duplicate;
