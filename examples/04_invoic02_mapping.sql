-- 04: map e-invoices to SAP INVOIC02 segment fields.
--
-- You are an SAP consultant. Vendors send e-invoices and you want them posted through the standard INVOIC02
-- inbound IDoc. SAP needs vendor numbers, your PO numbers and tax codes, none of which are in the invoice.
-- You write that mapping as a small table, and the extension tells you, per invoice, which fields it
-- produced and what it had to reject. This example builds the mapping step by step and reads the result.
--
-- It stops at the segment fields; no IDoc is written, so erpl_idoc is not needed here. Encoding, validation
-- and the IDoc file are in docs/guides/04-invoices-to-sap-idocs.md.
--
-- Run it from a checkout of the repository:
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/04_invoic02_mapping.sql
-- checks: 13
-- Expected values come from the files themselves (akretion Factur-X sample, KoSIT 01.01a).

CREATE TABLE inv AS
SELECT * FROM read_invoice(['test/data/committed/akretion/pdf/invoice_EN16931.pdf',
                            'test/data/committed/kosit/standard/01.01a-INVOICE_uncefact.xml']);

-- Step 1. With the default mapping, which knows none of your partners, both invoices are rejected,
-- and the reason says why: no vendor for the seller.
CREATE TABLE r_default AS SELECT * FROM invoice_to_invoic02_fields('inv');
SELECT DISTINCT number, code, kind, source FROM r_default WHERE rejection IS NOT NULL ORDER BY number, kind, source;
-- The full text of one of them:
SELECT rejection FROM r_default WHERE rejection LIKE '%has no vendor for the seller (VAT:DE%';

-- Step 2. Your mapping. Only your own rows are needed; they lie over the shipped ones.
-- Vendor numbers by seller id, the company-code partner, the unit XPP, how KoSIT's seller writes its
-- PO lines ('6171175.1' = PO 6171175, item 1), and that both vendors quote your own PO numbers.
CREATE TABLE my_map (kind VARCHAR, source VARCHAR, target VARCHAR, note VARCHAR);
INSERT INTO my_map (kind, source, target, note) VALUES
  ('vendor', '0088:587451236587', '0000100042', 'akretion seller, by GLN'),
  ('vendor', 'VAT:DE 123456789', '0000100001', 'KoSIT seller'),
  ('buyer_partner', '*', '1000', 'one company code'),
  ('unit', 'XPP', 'PCE', 'piece'),
  ('po_item_rule', '0000100001', 'as_is,po_dot_item', 'writes <PO>.<item>'),
  ('po_number', '0000100042|*', '*', 'quotes our PO numbers'),
  ('po_number', '0000100001|*', '*', 'quotes our PO numbers'),
  ('tax_code', 'E/0', 'V0', 'exempt'), ('tax_code', 'K/0', 'VE', 'intra-community supply');

-- Step 3. What INVOIC02 cannot carry is a rejection, never silently lost. The PDF has allowances and charges
-- on the whole invoice and names another payee. KoSIT's invoice says 'Zahlbar sofort ohne Abzug.' without a
-- due date, so SAP would take the vendor's terms. SAP's inbound reads none of these.
CREATE TABLE r_notcarried AS SELECT * FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');
SELECT DISTINCT number, source, code, rejection
FROM r_notcarried WHERE rejection IS NOT NULL ORDER BY number, source;

-- Step 4. Accept them only when somebody handles them outside the IDoc. Here: the clerk.
INSERT INTO my_map (kind, source, target, note) VALUES
  ('not_carried', 'allowance_charge', 'accept', 'the clerk books the charges'),
  ('not_carried', 'payee', 'accept', 'the clerk sets the payee'),
  ('not_carried', 'payment_terms', 'accept', 'we pay by the vendor''s terms in SAP');

CREATE TABLE f AS SELECT * FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');

-- Now no rejection is left, for both invoices.
SELECT count(DISTINCT document_key) AS invoices, count(rejection) AS rejections FROM f;

-- The seller is the invoicing party (partner function RS), vendor 0000100042,
-- with name and city from the XML inside the PDF.
SELECT field_name, value FROM f
WHERE number = 'F20260023' AND segnam = 'E1EDKA1' AND qualifier = 'RS' AND value <> '' ORDER BY field_name;

-- The totals go to E1EDS01, one segment per SUMID: 011 is the gross total (the invoiced value), 010 the net total,
-- 005 the tax.
SELECT qualifier AS sumid, value FROM f
WHERE number = 'F20260023' AND segnam = 'E1EDS01' AND field_name = 'SUMME' ORDER BY qualifier;

-- One E1EDP01 item segment per invoice line: three on the PDF, two on KoSIT 01.01a.
SELECT number, count(DISTINCT seg_index) AS items FROM f WHERE segnam = 'E1EDP01' GROUP BY number ORDER BY number;

-- The PO line '6171175.1' of KoSIT 01.01a became PO 6171175, item 1.
SELECT field_name, value FROM f WHERE number = '123456XX' AND segnam = 'E1EDP02' ORDER BY field_name;

-- The PDF is due 30 days after its issue date: baseline date 2026-01-31 (E1EDK03, 024) and 30 net days (E1EDK18, 003).
SELECT segnam, qualifier, field_name, value FROM f
WHERE filename LIKE '%.pdf' AND (segnam = 'E1EDK18' OR qualifier = '024') ORDER BY segnam, field_name;

-- Step 5. Without the vendor's PO rule the line needs matching against the PO in SAP.
-- That is a rejection, and it says so.
DELETE FROM my_map WHERE kind = 'po_item_rule' AND source = '0000100001';
-- my_map keeps this deletion for the steps below.
CREATE TABLE r_noporule AS SELECT * FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');
SELECT code, kind, source, rejection FROM r_noporule WHERE code = 'mapping.missing';

-- Step 6. A vendor that quotes its customer's own reference: KoSIT 01.10a's 'Dummywert' becomes your PO 4500000123.
CREATE TABLE inv10 AS SELECT * FROM read_invoice('test/data/committed/kosit/standard/01.10a-INVOICE_ubl.xml');
INSERT INTO my_map (kind, source, target, note) VALUES
  ('vendor', 'VAT:DE123456789', '0000100002', 'KoSIT 01.10a seller'),
  ('po_number', '0000100002|Dummywert', '4500000123', 'their reference for our PO 4500000123');
CREATE TABLE f10 AS SELECT * FROM invoice_to_invoic02_fields('inv10', mapping := 'my_map');
SELECT field_name, qualifier, value FROM f10 WHERE field_name = 'BELNR' AND qualifier = '001';

-- Step 7. An incomplete invoice never becomes an IDoc. This KoSIT invoice has its settlement part cut out (a test copy),
-- and the rejection says what is missing.
CREATE TABLE r_incomplete AS
SELECT * FROM invoice_to_invoic02_fields('test/data/xsd_mutants/cii_missing_settlement.xml', mapping := 'my_map');
SELECT rejection FROM r_incomplete WHERE code = 'invoice.incomplete' ORDER BY rejection;

-- Step 8. What the IDocs do not carry is listed, not lost: the clerk's payee, KoSIT's text terms,
-- and the PDF's bank account.
CREATE TABLE omitted AS SELECT * FROM invoice_to_invoic02_omitted('inv', mapping := 'my_map');
SELECT DISTINCT kind FROM omitted WHERE kind IN ('payee', 'payment_terms', 'bank_account') ORDER BY kind;

-- Step 9. The same table can say how INVOIC02 IDocs that SAP writes (SD billing) read back into invoices. A row
-- with direction 'in' is only read, never written; a row without a direction, like all of yours, is written only.
CREATE TABLE in_map AS SELECT *, NULL::VARCHAR AS direction FROM my_map;
INSERT INTO in_map (kind, source, target, direction, note) VALUES ('unit', 'H87', 'ST', 'in', 'our SD bills pieces as ST');
CREATE TABLE f_out AS SELECT * FROM invoice_to_invoic02_fields('inv', mapping := 'my_map');
-- (a rejection names its mapping, so the name is set aside to compare)
CREATE TABLE f_in AS SELECT * REPLACE (replace(rejection, 'mapping in_map', 'mapping my_map') AS rejection)
FROM invoice_to_invoic02_fields('inv', mapping := 'in_map');
SELECT kind, source, target, direction FROM invoic02_default_mapping() WHERE kind = 'unit' ORDER BY source;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- the default mapping knows none of your partners: both invoices are rejected, with the reasons
SELECT CASE WHEN count(DISTINCT document_key) FILTER (WHERE rejection LIKE '%has no vendor for the seller%') = 2
            THEN 'PASS unknown vendors are rejections' ELSE error('FAIL vendor rejections') END
FROM r_default;

-- the PDF has allowances and charges on the whole invoice and names another payee. SAP's INVOIC02 inbound reads
-- neither, so they are rejections, never silently lost
-- KoSIT's invoice says 'Zahlbar sofort ohne Abzug.' without a due date: SAP would take the vendor's terms
SELECT CASE WHEN list_sort(list(DISTINCT source)) = ['allowance_charge', 'payee', 'payment_terms'] AND bool_and(code = 'invoice.not_carried')
            THEN 'PASS content INVOIC02 cannot carry is a rejection' ELSE error('FAIL not_carried') END
FROM r_notcarried WHERE rejection IS NOT NULL;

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
SELECT CASE WHEN count(*) = 1 THEN 'PASS an unresolvable PO line is a rejection' ELSE error('FAIL PO line rejection') END
FROM r_noporule
WHERE code = 'mapping.missing' AND kind = 'po_item' AND source = '6171175.1';

SELECT CASE WHEN list_sort(list(DISTINCT value)) = ['4500000123'] AND count(*) = 2
            THEN 'PASS quoted reference Dummywert -> PO 4500000123' ELSE error('FAIL po_number') END
FROM f10 WHERE field_name = 'BELNR' AND qualifier = '001';

-- an incomplete invoice never becomes an IDoc: KoSIT 01.01a with its currency and totals cut out
SELECT CASE WHEN list_sort(list(rejection)) = ['the invoice has no amount due (BT-115)', 'the invoice has no currency (BT-5)',
                                               'the invoice has no gross total (BT-112)', 'the invoice has no net total (BT-109)']
            THEN 'PASS an incomplete invoice is a rejection that says what is missing' ELSE error('FAIL incomplete') END
FROM r_incomplete
WHERE code = 'invoice.incomplete';

-- the PDF is due 30 days after its issue date: baseline date 2026-01-31 (E1EDK03 024) and 30 net days (E1EDK18 003)
SELECT CASE WHEN list_sort(list(field_name || '=' || value)) = ['DATUM=2026-01-31', 'IDDAT=024', 'QUALF=003', 'TAGE=30']
            THEN 'PASS due date as baseline date and net days' ELSE error('FAIL terms: ' || list(field_name || '=' || value)::VARCHAR) END
FROM f WHERE filename LIKE '%.pdf' AND (segnam = 'E1EDK18' OR qualifier = '024');

-- what the IDocs do not carry is listed, never lost: the clerk's payee, KoSIT's text terms, the PDF's bank account
SELECT CASE WHEN list_contains(list(kind), 'payee') AND list_contains(list(kind), 'payment_terms') AND list_contains(list(kind), 'bank_account')
            THEN 'PASS the omitted content is listed' ELSE error('FAIL omitted: ' || list(DISTINCT kind)::VARCHAR) END
FROM omitted;

-- an 'in' row is never written: the fields are the same with it as without it
SELECT CASE WHEN (SELECT count(*) FROM (FROM f_in EXCEPT FROM f_out)) = 0 AND (SELECT count(*) FROM (FROM f_out EXCEPT FROM f_in)) = 0
                 AND (SELECT count(*) FROM f_out) > 0
            THEN 'PASS a row with direction in leaves the written fields alone' ELSE error('FAIL direction in') END;
