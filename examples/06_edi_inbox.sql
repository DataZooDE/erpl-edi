-- 06: read an EDI inbox: EDIFACT INVOIC and X12 810 next to an XRechnung.
--
-- You are an EDI engineer. Trading partners send invoices as EDIFACT or X12 files, some with several
-- messages in one file, and one of them is cut off in the middle. You want every message as a row in the
-- same table as your XML invoices, you want the broken message to be a row and not a crash, and you want to
-- see which invoices do not add up.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/06_edi_inbox.sql
-- checks: 6
-- Expected values are read by hand from the files (staedi, stupidedi, KoSIT 01.01a); the segment is quoted.

CREATE TABLE inbox AS
SELECT * FROM read_invoice(['test/data/committed/staedi/invoic_d97b.edi',
                            'test/data/committed/staedi/invoic_d93a_una.edi',
                            'test/data/committed/staedi/simple810.edi',
                            'test/data/committed/stupidedi/004010__IN810__pass__1.edi',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                            'test/data/edi_edge/broken_middle.edi'],
                           ignore_errors := true);

-- One row per message, not per file. Look at "document_index": a file with several messages gives several rows,
-- and the cut-off message in broken_middle.edi is an error row at its own position, between two good ones.
SELECT filename.split('/')[-1] AS file, document_index, format, version, number, status, totals.payable
FROM inbox ORDER BY file, document_index;

-- The error row says what went wrong.
SELECT filename.split('/')[-1] AS file, document_index, error.rule, error.message FROM inbox WHERE status = 'error';

-- Invoices whose lines do not add up to the stated total get a warning. Here one 810 says 2554.38
-- (TDS segment) while its lines come to 150 x 12.34 = 1851.00.
SELECT filename.split('/')[-1] AS file, document_index, number, w.rule, w.message
FROM inbox, unnest(warnings) AS u(w) WHERE w.rule = 'map.totals';

-- By format, what the inbox owes. The error row is left out.
SELECT format, count(*) AS invoices, sum(totals.payable) AS payable
FROM inbox WHERE status <> 'error' GROUP BY format ORDER BY format;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- one row per message: 1 + 1 + 2 + 1 EDI invoices, 1 XML, and the edge file's 2 good messages and 1 broken one
SELECT CASE WHEN count(*) = 9 THEN 'PASS nine rows' ELSE error('FAIL expected 9 rows, got ' || count(*)) END
FROM inbox;

-- staedi D97B: MOA+39:2137.58 = lines 1202.58 + 410 + charge 525 (ALC+C+ABG / MOA+8:525)
SELECT CASE WHEN totals.payable = 2137.58 AND issue_date = DATE '2006-05-15'
            THEN 'PASS D97B 342459 payable 2137.58' ELSE error('FAIL D97B values') END
FROM inbox WHERE number = '342459';

-- staedi D93A, decimal comma: MOA+128:901,78
SELECT CASE WHEN totals.payable = 901.78 THEN 'PASS D93A 9908001 payable 901.78 (decimal comma)'
            ELSE error('FAIL D93A payable') END
FROM inbox WHERE number = '9908001';

-- stupidedi IN810: TDS|28566 has two implied decimals
SELECT CASE WHEN totals.payable = 285.66 THEN 'PASS 810 00237058 payable 285.66' ELSE error('FAIL 810 payable') END
FROM inbox WHERE number = '00237058';

-- the invoices whose lines do not add up to their stated total: simple810's second (150 x 12.34 = 1851.00 vs TDS 2554.38)
SELECT CASE WHEN count(*) = 1 AND min(document_index) = 1 THEN 'PASS one invoice to check: lines disagree with TDS'
            ELSE error('FAIL map.totals rows: ' || count(*)) END
FROM inbox WHERE list_contains([w.rule FOR w IN warnings], 'map.totals');

-- the broken message is an error row at its own position; its neighbours are read
SELECT CASE WHEN count(*) = 1 AND min(document_index) = 1 AND min(error.rule) = 'edi.syntax.truncated'
            THEN 'PASS the cut-off message is one error row (document_index 1)' ELSE error('FAIL error rows') END
FROM inbox WHERE status = 'error';
