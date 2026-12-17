-- 01: read a mixed accounts-payable inbox.
--
-- You work in accounts payable. Suppliers send invoices as a ZUGFeRD/Factur-X PDF or as plain XML (UBL or
-- CII). You want one table with the same columns for all of them, then check that the numbers are sound.
-- This example reads one PDF and two XML files and compares them.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/01_ap_inbox.sql
-- checks: 5
-- Expected values come from the files themselves (KoSIT test suite 01.01a, akretion Factur-X samples).

-- One call reads all three files. The XML in the PDF is found for you.
CREATE TABLE inbox AS
SELECT * FROM read_invoice(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf']);

-- What arrived? One row per invoice. Look at "container": the PDF is detected as ZUGFeRD,
-- the two XML files are the same invoice written in two syntaxes.
SELECT filename.split('/')[-1] AS file, container, format, syntax, status
FROM inbox ORDER BY file;

-- The same invoice in UBL and in CII reads to the same values:
-- same number, same issue date, same amount to pay.
SELECT syntax, number, issue_date, totals.payable, len(lines) AS line_count
FROM inbox WHERE number = '123456XX' ORDER BY syntax;

-- Who sent what, and how much is due?
SELECT number, seller.name AS seller, currency, totals.payable
FROM inbox ORDER BY number;

-- Do the lines add up to the stated net total? The difference should be zero for every invoice.
SELECT number, totals.line_net,
       list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS sum_of_lines,
       totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL]) AS difference
FROM inbox ORDER BY number;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

SELECT CASE WHEN count(*) = 3 THEN 'PASS three invoices read' ELSE error('FAIL expected 3 rows, got ' || count(*)) END
FROM inbox;

-- the same invoice in UBL and CII reads to the same values
SELECT CASE WHEN count(DISTINCT (number, issue_date, totals.payable, len(lines))) = 1
            THEN 'PASS UBL and CII agree on 01.01a' ELSE error('FAIL UBL and CII differ') END
FROM inbox WHERE number = '123456XX';

SELECT CASE WHEN totals.payable = 336.90 AND issue_date = DATE '2016-04-04'
            THEN 'PASS 01.01a payable 336.90 on 2016-04-04' ELSE error('FAIL 01.01a values') END
FROM inbox WHERE syntax = 'cii' AND number = '123456XX';

SELECT CASE WHEN format = 'zugferd' AND container = 'pdf' AND profile = 'EN16931'
            THEN 'PASS the PDF is a ZUGFeRD EN16931 invoice' ELSE error('FAIL PDF detection: ' || format || '/' || profile) END
FROM inbox WHERE container = 'pdf';

-- every invoice's lines add up to its line total
SELECT CASE WHEN bool_and(abs(totals.line_net - list_sum([l.net_amount FOR l IN lines IF l.parent_line_id IS NULL])) <= 0.01)
            THEN 'PASS line totals add up' ELSE error('FAIL line totals') END
FROM inbox;
