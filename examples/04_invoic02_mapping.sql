-- 04: map e-invoices to SAP INVOIC02 segment fields and check the mapping (no erpl_idoc needed).
-- Run: scripts/run_examples.sh examples/04_invoic02_mapping.sql   (from the repository root)
-- Expected values come from the files themselves (akretion Factur-X sample, KoSIT 01.01a).
-- Encoding, validation and the IDoc file need erpl_idoc: see docs/guides/04-invoices-to-sap-idocs.md.

CREATE TABLE inv AS
SELECT * FROM read_invoice(['test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml']);

-- the default mapping knows none of your partners: both invoices are rejected, with the reasons
SELECT CASE WHEN count(DISTINCT document_key) FILTER (WHERE rejection LIKE '%has no vendor for the seller%') = 2
            THEN 'PASS unknown vendors are rejections' ELSE error('FAIL vendor rejections') END
FROM invoice_to_invoic02_fields('inv');

-- your mapping: vendor numbers by seller id, the company-code partner, XPP, how KoSIT's seller writes its PO
-- lines ('6171175.1' = PO 6171175, item 1), and that both vendors quote your own PO numbers
CREATE TABLE my_map AS FROM invoic02_default_mapping();
INSERT INTO my_map VALUES
  ('vendor', '0088:587451236587', '0000100042', 'akretion seller, by GLN'),
  ('vendor', 'VAT:DE 123456789', '0000100001', 'KoSIT seller'),
  ('buyer_partner', '*', '1000', 'one company code'),
  ('unit', 'XPP', 'PCE', 'piece'),
  ('po_item_rule', '0000100001', 'as_is,po_dot_item', 'writes <PO>.<item>'),
  ('po_number', '0000100042|*', '*', 'quotes our PO numbers'),
  ('po_number', '0000100001|*', '*', 'quotes our PO numbers');

-- the PDF has allowances and charges on the whole invoice and names another payee. SAP's INVOIC02 inbound reads
-- neither, so they are rejections, never silently lost
SELECT CASE WHEN list_sort(list(DISTINCT regexp_extract(rejection, 'not_carried ''([a-z_]+)''', 1))) = ['allowance_charge', 'payee']
            THEN 'PASS content INVOIC02 cannot carry is a rejection' ELSE error('FAIL not_carried') END
FROM invoice_to_invoic02_fields('inv', mapping := 'my_map') WHERE rejection IS NOT NULL;

-- accept it only when somebody handles it outside the IDoc; here: the clerk
UPDATE my_map SET target = 'accept', note = 'the clerk books charges and sets the payee'
WHERE kind = 'not_carried' AND source IN ('allowance_charge', 'payee');

CREATE TABLE f AS SELECT * FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');

SELECT CASE WHEN count(rejection) = 0 AND count(DISTINCT document_key) = 2
            THEN 'PASS two invoices map without a rejection' ELSE error('FAIL rejections: ' || count(rejection)) END
FROM f;

-- the seller is the invoicing party (RS), vendor 0000100042, with name and city from the PDF's embedded XML
SELECT CASE WHEN list_sort(list(field_name || '=' || value)) = ['LAND1=FR', 'NAME1=LE FOURNISSEUR', 'ORT01=PARIS', 'PARTN=0000100042', 'PARVW=RS', 'PSTLZ=75018', 'STRAS=35 rue d''ici']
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

-- the PO line '6171175.1' of KoSIT 01.01a becomes PO 6171175, item 1
SELECT CASE WHEN list_sort(list(field_name || '=' || value)) = ['BELNR=6171175', 'QUALF=001', 'ZEILE=1']
            THEN 'PASS PO 6171175 item 1 from order line 6171175.1' ELSE error('FAIL PO item') END
FROM f WHERE number = '123456XX' AND segnam = 'E1EDP02';

-- without the vendor's rule the line needs matching against the PO in SAP: a rejection that says so
DELETE FROM my_map WHERE kind = 'po_item_rule' AND source = '0000100001';
SELECT CASE WHEN count(*) = 1 THEN 'PASS an unresolvable PO line is a rejection' ELSE error('FAIL PO line rejection') END
FROM invoice_to_invoic02_fields('inv', mapping := 'my_map')
WHERE rejection LIKE 'order line reference ''6171175.1'' gives no PO item%';

-- a vendor that quotes its customer's own reference: KoSIT 01.10a's 'Dummywert' becomes your PO 4500000123
CREATE TABLE inv10 AS SELECT * FROM read_invoice('test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml');
INSERT INTO my_map VALUES
  ('vendor', 'VAT:DE123456789', '0000100002', 'KoSIT 01.10a seller'),
  ('po_number', '0000100002|Dummywert', '4500000123', 'their reference for our PO 4500000123');
SELECT CASE WHEN list_sort(list(DISTINCT value)) = ['4500000123'] AND count(*) = 2
            THEN 'PASS quoted reference Dummywert -> PO 4500000123' ELSE error('FAIL po_number') END
FROM invoice_to_invoic02_fields('inv10', mapping := 'my_map') WHERE field_name = 'BELNR' AND qualifier = '001';
