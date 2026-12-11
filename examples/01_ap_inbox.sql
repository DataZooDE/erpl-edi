-- 01: read a mixed AP inbox (Factur-X PDF + CII + UBL) and check it.
-- Run: scripts/run_examples.sh examples/01_ap_inbox.sql   (from the repository root)
-- Expected values come from the files themselves (KoSIT test suite 01.01a, akretion Factur-X samples).

CREATE TABLE inbox AS
SELECT * FROM read_invoice(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                            'test/data/committed/akretion/pdf/invoice_EN16931.pdf']);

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
