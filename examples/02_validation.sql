-- 02: structural (XSD) validation of e-invoices before they enter the books.
-- Run: scripts/run_examples.sh examples/02_validation.sql   (from the repository root)
-- Expected values: the KoSIT and akretion samples are valid (libxml2 agrees); the files under
-- test/data/xsd_mutants each break one XSD rule (scripts/gen_xsd_mutants.py, checked with xmllint).

-- every committed Factur-X profile sample passes under the schema of its own profile
SELECT CASE WHEN bool_and(document_valid(content)) AND count(*) = 5
            THEN 'PASS five Factur-X profiles are structurally valid' ELSE error('FAIL profile samples') END
FROM read_blob('test/data/committed/akretion/xml/factur-x-*.xml');

-- a mixed batch: valid files give no rows, broken ones one row per violation, with an XPath
CREATE TABLE findings AS
SELECT filename.split('/')[-1] AS file, schema, rule, location, message
FROM validate_document(['test/data/committed/kosit/standard/01.01a-INVOICE_ubl.xml',
                        'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml',
                        'test/data/xsd_mutants/ubl_bad_date.xml',
                        'test/data/xsd_mutants/cii_missing_settlement.xml']);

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
