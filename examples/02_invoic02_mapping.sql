-- 02: map e-invoices to SAP INVOIC02 segment fields and check the mapping (no erpl_idoc needed).
-- Run: scripts/run_examples.sh examples/02_invoic02_mapping.sql   (from the repository root)
-- Expected values come from the files themselves (akretion Factur-X sample, KoSIT 01.01a).
-- Encoding, validation and the IDoc file need erpl_idoc: see docs/guides/02-invoices-to-sap-idocs.md.

CREATE TABLE inv AS
SELECT * FROM read_invoice(['test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml']);

CREATE TABLE f AS SELECT * FROM invoice_to_invoic02_fields('inv');

SELECT CASE WHEN count(rejection) = 0 AND count(DISTINCT document_key) = 2
            THEN 'PASS two invoices map without a rejection' ELSE error('FAIL rejections: ' || count(rejection)) END
FROM f;

-- the seller is the invoicing party (RS) with name and city from the PDF's embedded XML
SELECT CASE WHEN list_sort(list(field_name || '=' || value)) = ['LAND1=FR', 'NAME1=LE FOURNISSEUR', 'ORT01=PARIS', 'PARVW=RS', 'PSTLZ=75018', 'STRAS=35 rue d''ici']
            THEN 'PASS seller partner segment E1EDKA1/RS' ELSE error('FAIL seller: ' || list(field_name || '=' || value)::VARCHAR) END
FROM f WHERE number = 'F20260023' AND segnam = 'E1EDKA1' AND qualifier = 'RS' AND value <> '';

-- the gross total goes to E1EDS01 SUMID 011, the tax to 005
SELECT CASE WHEN bool_and(CASE qualifier WHEN '011' THEN value::DECIMAL(19,4) = 104.90
                                         WHEN '005' THEN value::DECIMAL(19,4) = 4.90 ELSE true END)
                 AND count(*) FILTER (WHERE qualifier IN ('005', '011')) = 2
            THEN 'PASS totals 104.90 gross, 4.90 tax' ELSE error('FAIL totals') END
FROM f WHERE number = 'F20260023' AND segnam = 'E1EDS01' AND field_name = 'SUMME';

-- one E1EDP01 per line: three lines on the PDF, two on 01.01a
SELECT CASE WHEN list_sort(list(n)) = [2, 3]
            THEN 'PASS one E1EDP01 per invoice line' ELSE error('FAIL line counts') END
FROM (SELECT number, count(DISTINCT seg_index) AS n FROM f WHERE segnam = 'E1EDP01' GROUP BY number);

-- a customer mapping: the buyer as sold-to party; a unit without a row rejects the invoice
CREATE TABLE my_map AS FROM invoic02_default_mapping();
UPDATE my_map SET target = 'AG' WHERE kind = 'partner_role' AND source = 'buyer';
DELETE FROM my_map WHERE kind = 'unit' AND source = '*';

SELECT CASE WHEN count(*) FILTER (WHERE field_name = 'PARVW' AND value = 'AG') = 2
                 AND list_sort(list(DISTINCT rejection) FILTER (WHERE rejection IS NOT NULL))
                     = ['mapping my_map has no unit for ''C62''', 'mapping my_map has no unit for ''XPP''']
            THEN 'PASS custom roles apply; unmapped units are rejections' ELSE error('FAIL custom mapping') END
FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');
