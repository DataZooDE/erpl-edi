-- 14: read a PDF invoice that carries no XML with an LLM, store the result, and read only new files next time.
--
-- You are an accounts-payable clerk. Most suppliers send e-invoices, but some still send a plain PDF. With
-- llm := 'fallback' and a datazoo_ai secret, read_invoice sends such a PDF to the provider and reads the answer into
-- the same columns (status 'extracted'). Nothing is sent without both. The steps that need a provider print SKIP when
-- there is no secret, so this example also runs offline and never sends anything then.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/15_llm_fallback.sql
-- To let it call a provider, create a secret first in the same session, e.g. with the key in GEMINI_API_KEY:
--   CREATE TEMPORARY SECRET gemini (TYPE datazoo_ai, PROVIDER env, SERVICE 'gemini');
-- Sending costs money and hands the PDF to the provider: see docs/guides/10-llm-extraction.md.
-- checks: 3
-- Expected values are read by hand from the files: the stripped PDF is akretion's Factur-X sample without its XML
-- (test/data/committed/llm/README.md; invoice number F20260023 printed on the page), the other one still has its XML.

-- Step 1. Without llm := 'fallback' nothing leaves the machine: the PDF without XML is a row with status
-- 'unrecognised', the one with XML is read as always.
SELECT filename, status, format, container
FROM read_invoice(['test/data/committed/llm/invoice_EN16931-stripped.pdf',
                   'test/data/committed/akretion/pdf/invoice_EN16931.pdf'])
ORDER BY filename;

-- Step 2. With a secret, the PDF without XML goes to the provider. Always ignore_errors := true: otherwise the first
-- failed file aborts the query and the extractions before it, already paid for, are lost. The result is stored,
-- because there is no cache: reading the file again would pay again.
--   CREATE TABLE llm_invoices AS
--   SELECT filename, status, number, totals.payable, extraction.confidence
--   FROM read_invoice('test/data/committed/llm/*.pdf', llm := 'fallback', ignore_errors := true);
-- Here the same query runs only when a gemini or openai secret exists; otherwise a SKIP row stands in for it.
SET VARIABLE has_llm = (SELECT count(*) > 0 FROM duckdb_secrets()
                        WHERE type = 'datazoo_ai' AND (secret_string LIKE '%service=gemini%'
                                                       OR secret_string LIKE '%service=openai%'));
SET VARIABLE q = CASE WHEN getvariable('has_llm') THEN
    'SELECT filename, status, number, totals.payable::VARCHAR AS payable, extraction.confidence AS confidence
     FROM read_invoice(''test/data/committed/llm/*.pdf'', llm := ''fallback'', ignore_errors := true)'
  ELSE
    'SELECT ''test/data/committed/llm/invoice_EN16931-stripped.pdf'' AS filename, ''SKIP'' AS status,
            NULL::VARCHAR AS number, NULL::VARCHAR AS payable, NULL::DOUBLE AS confidence'
  END;
CREATE TABLE llm_invoices AS SELECT * FROM query(getvariable('q'));
SELECT * FROM llm_invoices;

-- Step 3. The next run reads only the files that are not stored yet (an anti-join on the file name). Here: none.
SELECT f.file AS new_file
FROM glob('test/data/committed/llm/*.pdf') f
ANTI JOIN llm_invoices i ON i.filename = f.file;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- step 1: the PDF without XML is unrecognised (nothing sent), the one with XML is ok (format zugferd)
SELECT CASE WHEN list(status ORDER BY filename) = ['ok', 'unrecognised']
                 AND list(format ORDER BY filename) = ['zugferd', 'none']
            THEN 'PASS step 1: without llm the PDF without XML is unrecognised, the ZUGFeRD PDF ok'
            ELSE error('FAIL step 1: ' || list(status ORDER BY filename)::VARCHAR) END
FROM read_invoice(['test/data/committed/llm/invoice_EN16931-stripped.pdf',
                   'test/data/committed/akretion/pdf/invoice_EN16931.pdf']);

-- step 2: no secret: SKIP, nothing was sent; with a secret: extracted, the number printed on the page
SELECT CASE WHEN (status = 'SKIP' AND NOT getvariable('has_llm')) OR (status = 'extracted' AND number = 'F20260023')
            THEN 'PASS step 2: ' || CASE WHEN status = 'SKIP'
                                         THEN 'SKIP (no gemini or openai datazoo_ai secret, nothing was sent)'
                                         ELSE 'extracted, invoice number F20260023 as printed' END
            ELSE error('FAIL step 2: ' || status || ' ' || coalesce(number, 'NULL')) END
FROM llm_invoices WHERE filename LIKE '%invoice_EN16931-stripped.pdf';

-- step 3: every file is stored, so the next run has nothing to send
SELECT CASE WHEN count(*) = 0 THEN 'PASS step 3: no new file to read'
            ELSE error('FAIL step 3: ' || count(*) || ' new files') END
FROM glob('test/data/committed/llm/*.pdf') f ANTI JOIN llm_invoices i ON i.filename = f.file;
