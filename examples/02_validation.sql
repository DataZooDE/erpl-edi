-- 02: check e-invoice files against the XML schema before they enter the books.
--
-- You receive invoice files and must know which ones are structurally broken, where, and why. You want
-- findings as rows you can filter, not a wall of validator text. This example validates a mixed batch of
-- good and broken files, and shows what a stricter profile or an out-of-scope document looks like.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/02_validation.sql
-- checks: 7
-- Expected values: the KoSIT and akretion samples are valid (libxml2 agrees); the files under
-- test/data/xsd_mutants each break one XSD rule (scripts/gen_xsd_mutants.py, checked with xmllint).

-- A mixed batch. Valid files give no rows. A broken file gives one row per violation,
-- with the XPath of the place and a message.
CREATE TABLE findings AS
SELECT filename.split('/')[-1] AS file, schema, rule, location, message
FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                        'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                        'test/data/xsd_mutants/ubl_bad_date.xml',
                        'test/data/xsd_mutants/cii_missing_settlement.xml']);

-- Look at the two findings: a date that is not a date, and a required element that is missing.
SELECT file, schema, rule, location, message FROM findings ORDER BY file;

-- The same check as a yes/no per document, for a table of XML you already hold.
-- The five Factur-X profile samples are all valid under the schema of their own profile.
SELECT filename.split('/')[-1] AS file, document_valid(content) AS valid
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml') ORDER BY file;

-- A BASIC WL invoice has no lines. It is valid as BASIC WL but not as EN16931,
-- which requires invoice lines. Name the schema to check against a stricter profile.
SELECT document_valid(content, 'cii-basic-wl') AS valid_as_basic_wl,
       document_valid(content, 'cii-en16931') AS valid_as_en16931
FROM read_blob('test/data/committed/akretion/xml/factur-x-basicwl.xml');

-- The reason, as a finding.
SELECT rule, location, message
FROM validate_document('test/data/committed/akretion/xml/factur-x-basicwl.xml', schema := 'cii-en16931');

-- An Order-X file is not an invoice: it is out of scope, so the answer is NULL, not false.
SELECT document_valid(content) AS valid FROM read_blob('test/data/committed/akretion/xml/order-x-basic.xml');

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- every committed Factur-X profile sample passes under the schema of its own profile
SELECT CASE WHEN bool_and(document_valid(content)) AND count(*) = 5
            THEN 'PASS five Factur-X profiles are structurally valid' ELSE error('FAIL profile samples') END
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml');

SELECT CASE WHEN count(*) = 2 AND count(DISTINCT file) = 2
            THEN 'PASS two broken files, one finding each' ELSE error('FAIL findings: ' || count(*)) END
FROM findings;

SELECT CASE WHEN rule = 'xsd.datatype' AND location = '/ubl:Invoice[1]/cbc:IssueDate[1]'
            AND message = '''2016-13-04'' is not a valid xs:date'
            THEN 'PASS the bad UBL date is located' ELSE error('FAIL ' || rule || ' ' || location) END
FROM findings WHERE file = 'ubl_bad_date.xml';

SELECT CASE WHEN rule = 'xsd.missing_element' AND schema = 'cii-en16931'
            AND message = 'ram:ApplicableHeaderTradeSettlement is required here'
            THEN 'PASS the missing CII settlement is named' ELSE error('FAIL ' || rule || ' ' || message) END
FROM findings WHERE file = 'cii_missing_settlement.xml';

-- a BASIC WL invoice is valid as BASIC WL, not as EN16931 (which requires invoice lines)
SELECT CASE WHEN count(*) = 1 AND first(rule) = 'xsd.unexpected_element'
            THEN 'PASS BASIC WL is not EN16931' ELSE error('FAIL basicwl under en16931') END
FROM validate_document('test/data/committed/akretion/xml/factur-x-basicwl.xml', schema := 'cii-en16931');

-- a column checked against a stricter profile; out-of-scope documents are NULL, not false
SELECT CASE WHEN document_valid(content, 'cii-basic-wl') AND NOT document_valid(content, 'cii-en16931')
            THEN 'PASS document_valid with a named schema' ELSE error('FAIL document_valid(content, schema)') END
FROM read_blob('test/data/committed/akretion/xml/factur-x-basicwl.xml');

SELECT CASE WHEN document_valid(content) IS NULL
            THEN 'PASS Order-X is out of scope (NULL)' ELSE error('FAIL order-x validity') END
FROM read_blob('test/data/committed/akretion/xml/order-x-basic.xml');
