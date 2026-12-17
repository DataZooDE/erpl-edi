-- 13: write an INVOIC02 IDoc file from e-invoices, and read it back.
--
-- You are an SAP consultant. Vendors send e-invoices, and you want one IDoc file that your SAP system takes in
-- through a file port and posts as vendor invoices. This example goes all the way: read the invoices, map them,
-- check that none is rejected, build the records with a control record, validate them, write the file, and
-- read the file back to see its segments. It follows docs/guides/04-invoices-to-sap-idocs.md, section 4.
--
-- Run it from a checkout of the repository. It writes build/example-out/idoc/invoices.idoc, and DuckDB does not
-- create the folder, so make it first (the error 'Cannot open file ...invoices.idoc.erpl_idoc.tmp' means the folder is missing):
--   mkdir -p build/example-out/idoc
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/13_invoices_to_idoc_file.sql
-- Prerequisites: erpl_edi loaded, and the erpl_idoc extension, which the first statement installs from the
-- community repository (scripts/run_examples.sh makes the folder and loads the local build instead: make idoc_extension).
-- checks: 7
-- Expected values come from the invoice files and are worked out by hand in the comments (akretion Factur-X sample, KoSIT 01.01a).

INSTALL erpl_idoc FROM community; LOAD erpl_idoc;

-- Step 1. Two invoices: a ZUGFeRD PDF with three lines and a KoSIT XML invoice with two lines.
CREATE TABLE inv AS
SELECT * FROM read_invoice(['test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml']);
SELECT number, seller.name AS seller, len(lines) AS line_count, totals.payable FROM inv ORDER BY number;

-- Step 2. Your mapping: what SAP needs and the invoices do not say. Vendor numbers by seller id, the company-code
-- partner, the unit XPP, how KoSIT's seller writes its PO lines, and which content the clerk handles outside the IDoc.
CREATE TABLE my_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR);
INSERT INTO my_map (kind, source, target, note) VALUES
  ('vendor', '0088:587451236587', '0000100042', 'akretion seller, by GLN'),
  ('vendor', 'VAT:DE 123456789', '0000100001', 'KoSIT seller'),
  ('buyer_partner', '*', '1000', 'one company code'),
  ('unit', 'XPP', 'PCE', 'piece'),
  ('po_item_rule', '0000100001', 'as_is,po_dot_item', 'writes <PO>.<item>'),
  ('po_number', '0000100042|*', '*', 'quotes our PO numbers'),
  ('po_number', '0000100001|*', '*', 'quotes our PO numbers'),
  ('tax_code', 'E/0', 'V0', 'exempt'), ('tax_code', 'K/0', 'VE', 'intra-community supply'),
  ('not_carried', 'allowance_charge', 'accept', 'the clerk books the charges'),
  ('not_carried', 'payee', 'accept', 'the clerk sets the payee'),
  ('not_carried', 'payment_terms', 'accept', 'we pay by the vendor''s terms in SAP');

-- Step 3. Which invoices cannot become an IDoc? No rows means every invoice encodes.
SELECT * FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'my_map');

-- Step 4. The records, with a control record per IDoc: sender = the partner profile SAP knows (WE20),
-- receiver = your SAP system, ports as in WE21.
CREATE TABLE recs AS FROM invoice_to_invoic02('inv', 'test/data/committed/idoc/invoic02.dict.csv',
    'test/data/committed/idoc/invoic02.structure.csv', mapping := 'my_map',
    control := {mandt: '001', sndpor: 'EINVOICE', sndprt: 'LS', sndprn: 'EINVOICE',
                rcvpor: 'SAPS4H', rcvprt: 'LS', rcvprn: 'S4HCLNT100', credat: DATE '2026-12-11'});
-- One control record (C) and a number of data records (D) per invoice.
SELECT document_key, number, count(*) FILTER (WHERE record_type = 'C') AS control_records,
       count(*) FILTER (WHERE record_type = 'D') AS data_records
FROM recs GROUP BY document_key, number ORDER BY document_key;

-- Step 5. Validate against the type's syntax and the dictionary. No rows means the records are sound.
SELECT * FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv',
                                'test/data/committed/idoc/invoic02.dict.csv');

-- Step 6. Write the file a Unicode file port reads.
COPY (SELECT raw_record FROM recs ORDER BY document_key, record_index)
  TO 'build/example-out/idoc/invoices.idoc' (FORMAT sap_idoc, framing 'lf', dict 'test/data/committed/idoc/invoic02.dict.csv');

-- Step 7. Read the file back like SAP would: one control record per IDoc, which invoice it is (ARCKEY),
-- and how many item segments each IDoc has.
SELECT document_key, arckey, idoctyp, mestyp, direct FROM sap_idoc_read_control('build/example-out/idoc/invoices.idoc') ORDER BY document_key;
SELECT document_key, count(*) AS item_segments FROM sap_idoc_read('build/example-out/idoc/invoices.idoc')
WHERE segnam = 'E1EDP01' GROUP BY document_key ORDER BY document_key;

-- The totals segment: SUMID 011 is the gross total, 005 the tax.
SELECT document_key, sumid, summe FROM sap_idoc_read_segment('build/example-out/idoc/invoices.idoc', 'E1EDS01',
                                                              'test/data/committed/idoc/invoic02.dict.csv')
WHERE sumid IN ('005', '011') ORDER BY document_key, sumid;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- the PDF has three lines and the KoSIT invoice two (see example 04)
SELECT CASE WHEN list(number || ':' || len(lines) ORDER BY number) = ['123456XX:2', 'F20260023:3']
            THEN 'PASS step 1: two invoices, with two and three lines' ELSE error('FAIL step 1') END
FROM inv;

SELECT CASE WHEN count(*) = 0 THEN 'PASS step 3: no invoice is rejected' ELSE error('FAIL step 3: ' || count(*) || ' rejections') END
FROM invoice_to_invoic02_rejections('inv', 'test/data/committed/idoc/invoic02.dict.csv', mapping := 'my_map');

-- two invoices give two IDocs, each with exactly one control record and some data records
SELECT CASE WHEN count(DISTINCT document_key) = 2 AND count(*) FILTER (WHERE record_type = 'C') = 2
                 AND count(*) FILTER (WHERE record_type = 'D') > 0
            THEN 'PASS step 4: two IDocs, one control record each' ELSE error('FAIL step 4') END
FROM recs;

SELECT CASE WHEN count(*) = 0 THEN 'PASS step 5: the records validate without a finding'
            ELSE error('FAIL step 5: ' || count(*) || ' findings') END
FROM sap_idoc_validate('recs', 'test/data/committed/idoc/invoic02.structure.csv', 'test/data/committed/idoc/invoic02.dict.csv');

-- the control record carries what we set: MESTYP INVOIC (default), IDOCTYP INVOIC02, inbound direct 2, our sender, and the invoice number as ARCKEY
SELECT CASE WHEN list(arckey || ' ' || idoctyp || ' ' || mestyp || ' ' || direct || ' ' || sndprn || ' ' || rcvprn ORDER BY arckey)
                 = ['123456XX INVOIC02 INVOIC 2 EINVOICE S4HCLNT100', 'F20260023 INVOIC02 INVOIC 2 EINVOICE S4HCLNT100']
            THEN 'PASS step 7: the file holds two INVOIC02 IDocs for the two invoices' ELSE error('FAIL step 7: control records') END
FROM sap_idoc_read_control('build/example-out/idoc/invoices.idoc');

-- one E1EDP01 per invoice line: three for F20260023 and two for 123456XX
SELECT CASE WHEN list(c.arckey || ':' || s.n ORDER BY c.arckey) = ['123456XX:2', 'F20260023:3']
            THEN 'PASS step 7: one item segment per invoice line' ELSE error('FAIL step 7: item segments') END
FROM (SELECT document_key, count(*) AS n FROM sap_idoc_read('build/example-out/idoc/invoices.idoc') WHERE segnam = 'E1EDP01' GROUP BY document_key) s
JOIN sap_idoc_read_control('build/example-out/idoc/invoices.idoc') c USING (document_key);

-- by hand: the PDF's gross total is 104.90 with 4.90 tax (see example 04); KoSIT 01.01a is payable 336.90 (see example 01)
SELECT CASE WHEN list(c.arckey || ' ' || s.sumid || '=' || s.summe::DECIMAL(19,2) ORDER BY c.arckey, s.sumid)
                 = ['123456XX 011=336.90', 'F20260023 005=4.90', 'F20260023 011=104.90']
            THEN 'PASS step 7: gross totals 104.90 and 336.90, tax 4.90 on the PDF' ELSE error('FAIL step 7: totals') END
FROM sap_idoc_read_segment('build/example-out/idoc/invoices.idoc', 'E1EDS01', 'test/data/committed/idoc/invoic02.dict.csv') s
JOIN sap_idoc_read_control('build/example-out/idoc/invoices.idoc') c USING (document_key)
WHERE (c.arckey = 'F20260023' AND s.sumid IN ('005', '011')) OR (c.arckey = '123456XX' AND s.sumid = '011');
