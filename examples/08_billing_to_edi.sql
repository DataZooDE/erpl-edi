-- 08: write EDIFACT INVOIC and X12 810 from billing data.
--
-- You are a billing developer. One of your partners is on EDI instead of e-invoicing: a German customer
-- that takes EDIFACT INVOIC, and a US customer that takes X12 810. You want to write both straight from the
-- billing tables, check every invoice first, give each file a control number that is never repeated, and read
-- the files back.
--
-- Run it from a checkout of the repository (it writes files under build/example-out/):
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/08_billing_to_edi.sql
-- checks: 5
-- Expected values are worked out by hand in the comments. make oracle checks the files with Smooks (EDIFACT D96A)
-- and stupidedi (X12 004010).

-- the ERP export of example 05
CREATE TABLE customers AS SELECT * FROM (VALUES
  ('K-1001', 'Stadtwerke Musterstadt', 'Hafenstraße 1', '20095', 'Hamburg', 'DE', 'eingang@stadtwerke.example', '04011000-12345-34'),
  ('K-1002', 'Kunde AG',               'Ringstraße 7',  '80333', 'München', 'DE', 'rechnung@kunde.example',     'PO-2026-77')
) t(customer_no, name, street, postcode, city, country, email, reference);

CREATE TABLE invoice_header AS SELECT * FROM (VALUES
  ('RE-2026-0101', DATE '2026-12-15', DATE '2027-01-14', 'K-1001'),
  ('RE-2026-0102', DATE '2026-12-15', DATE '2027-01-14', 'K-1002')
) t(number, issue_date, due_date, customer_no);

CREATE TABLE invoice_line AS SELECT * FROM (VALUES
  ('RE-2026-0101', 1, 'Kreiselpumpe KP-40', 4,   'H87', 249.00, 19),
  ('RE-2026-0101', 2, 'Montage',            3.5, 'HUR',  85.00, 19),
  ('RE-2026-0101', 3, 'Fachbuch Pumpen',    1,   'H87',  39.90,  7),
  ('RE-2026-0102', 1, 'Dichtungssatz',      10,  'C62',  12.50, 19),
  ('RE-2026-0102', 2, 'Wartung',            1,   'H87', 180.00, 19)
) t(number, pos, article, quantity, unit, price, vat_rate);

-- the view of example 05, with the buyer reference; the EDI partner gets the same rows
CREATE VIEW billing AS
SELECT h.number, h.issue_date, h.due_date, 'EUR' AS currency, c.reference AS buyer_reference,
       {'name': 'Muster Pumpen GmbH', 'vat_id': 'DE123456789',
        'address': {'lines': ['Industriestraße 5'], 'postcode': '10115', 'city': 'Berlin', 'country': 'DE'},
        'contact': {'name': 'Erika Muster', 'phone': '+49 30 1234567', 'email': 'rechnung@muster-pumpen.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster-pumpen.example'}} AS seller,
       {'name': c.name, 'address': {'lines': [c.street], 'postcode': c.postcode, 'city': c.city, 'country': c.country},
        'electronic_address': {'scheme': 'EM', 'id': c.email}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051', 'name': 'Muster Pumpen GmbH'}],
        'terms': 'Zahlbar innerhalb von 30 Tagen ohne Abzug.'} AS payment,
       list({'id': l.pos::VARCHAR, 'quantity': l.quantity, 'unit': l.unit, 'price': {'net': l.price},
             'vat': {'category': 'S', 'rate': l.vat_rate}, 'item': {'name': l.article}} ORDER BY l.pos) AS lines
FROM invoice_header h JOIN customers c USING (customer_no) JOIN invoice_line l USING (number)
GROUP BY ALL;

-- Step 1. Check first. The buyer reference (a Leitweg-ID or order number) has no place in INVOIC D96A,
-- so it is named and nothing is written until you decide. The electronic addresses are routing for
-- e-invoice networks; they are listed as an info each (severity 'info' does not stop the write).
SELECT b.number, p.severity, p.rule, p.location
FROM billing b, unnest(check_invoice(b, 'edifact')) AS u(p) ORDER BY b.number, p.severity, p.location;

-- Step 2. EDIFACT: one interchange per invoice, its reference the invoice number. The partner's GLNs
-- (scheme 14) go in the interchange header. prepared_at is fixed here, so the files are the same on
-- every run (the default is now). The buyer reference is left out of the columns we write.
COPY (SELECT * EXCLUDE (buyer_reference) FROM billing) TO 'build/example-out/edifact' (FORMAT edifact,
      sender '4012345000009', sender_scheme '14', receiver '4098765000002', receiver_scheme '14',
      prepared_at TIMESTAMP '2026-12-16 08:30', OVERWRITE);

-- Step 3. Read the files back.
CREATE TABLE edifact_in AS SELECT * FROM read_invoice('build/example-out/edifact/*.edi');
SELECT filename.split('/')[-1] AS file, number, format, version, envelope.control_reference, totals.payable, status
FROM edifact_in ORDER BY number;

-- Step 4. X12 810 for a US customer. Control numbers are whole numbers, never repeated for a partner: a sequence kept in a
--    database file gives them (an in-memory one starts again next session), and only invoices that pass the check
--    take one, so a failing row leaves no gap.
CREATE TABLE us_billing AS SELECT
  'INV-2026-0042' AS number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'USD' AS currency,
  'PO-7781' AS purchase_order_reference,
  {'name': 'Acme Pumps Inc', 'ids': [{'scheme': '0060', 'id': '123456789'}],
   'address': {'lines': ['100 Main Street'], 'city': 'Springfield', 'subdivision': 'IL', 'postcode': '62701', 'country': 'US'}} AS seller,
  {'name': 'Riverside Water Co',
   'address': {'lines': ['5 River Road'], 'city': 'Riverside', 'subdivision': 'CA', 'postcode': '92501', 'country': 'US'}} AS buyer,
  {'terms': 'Net 30'} AS payment,
  [{'id': '1', 'quantity': 10, 'unit': 'C62', 'price': {'net': 249.00},
    'item': {'name': 'Centrifugal pump CP-40', 'seller_item_id': 'CP-40', 'standard_id': {'scheme': '0160', 'id': '00012345678905'}}},
   {'id': '2', 'quantity': 2.5, 'unit': 'HUR', 'price': {'net': 85.00}, 'item': {'name': 'Installation'}}] AS lines;

ATTACH 'build/example-out/partner_state.duckdb' AS partner_state;
CREATE SEQUENCE IF NOT EXISTS partner_state.isa_control START 42;

-- Does the US invoice pass the X12 check? What will not be sent, and why, shows here (no rows here).
-- These invoices would wait until they are fixed.
SELECT b.number, p.rule, p.location, p.message
FROM us_billing b, unnest(check_invoice(b, 'x12')) AS u(p) WHERE p.severity = 'error';

-- Only invoices that pass the check take a control number, so a failing row leaves no gap.
CREATE TEMP TABLE ready AS
SELECT * FROM us_billing b WHERE len(list_filter(check_invoice(b, 'x12'), lambda p: p.severity = 'error')) = 0;

COPY (SELECT *, nextval('partner_state.isa_control') AS ctl FROM ready) TO 'build/example-out/x12' (FORMAT x12,
      sender 'ACMEPUMPS', sender_scheme 'ZZ', receiver '123456789', receiver_scheme '01', control_column 'ctl',
      prepared_at TIMESTAMP '2026-12-16 08:30', OVERWRITE);

-- Read the 810 back. The X12 units EA and HR read back as the UN/ECE codes C62 and HUR.
-- The control number is 42 on the first run and counts on (ISA13 has nine digits).
CREATE TABLE x12_in AS SELECT * FROM read_invoice('build/example-out/x12/*.x12');
SELECT number, totals.payable, [l.unit FOR l IN lines] AS units, envelope.control_reference FROM x12_in;

-- Step 5. What X12 cannot carry is named per row: a euro sign in a name (X12 is ASCII),
-- and a unit outside the closed X12 map (KMT, kilometre).
CREATE TABLE us_billing_bad AS
SELECT * REPLACE ([struct_update(lines[1], unit := 'KMT'), struct_update(lines[2], item := {'name': 'Install 85 €'})] AS lines)
FROM us_billing;
SELECT p.rule, p.location
FROM us_billing_bad b, unnest(check_invoice(b, 'x12')) AS u(p)
WHERE p.severity = 'error' ORDER BY p.location;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- Step 1: the buyer reference (a Leitweg-ID or order number) has no place in INVOIC D96A: it is named as an error
SELECT CASE WHEN list(DISTINCT p.location ORDER BY p.location) = ['buyer_reference']
             AND bool_and(p.rule = 'write.not_carried')
            THEN 'PASS buyer_reference has no place in EDIFACT' ELSE error('FAIL check_invoice edifact') END
FROM billing b, unnest(check_invoice(b, 'edifact')) AS u(p)
WHERE p.severity = 'error';

-- Step 3: the interchanges read back.
--   RE-2026-0101: 4 × 249.00 + 3.5 × 85.00 + 39.90 = 1333.40, VAT 245.77 + 2.79 = 248.56, payable 1581.96.
--   RE-2026-0102: 10 × 12.50 + 180.00 = 305.00, VAT 57.95, payable 362.95.
SELECT CASE WHEN list(number ORDER BY number) = ['RE-2026-0101', 'RE-2026-0102']
             AND list(totals.payable::VARCHAR ORDER BY number) = ['1581.9600', '362.9500']
             AND list(envelope.control_reference ORDER BY number) = ['RE-2026-0101', 'RE-2026-0102']
             AND bool_and(format = 'edifact' AND version = 'D96A' AND status = 'ok')
            THEN 'PASS the interchanges read back' ELSE error('FAIL edifact read back') END
FROM edifact_in;

-- Step 4: nothing is held back: the US invoice passes the X12 check
SELECT CASE WHEN count(*) = 0 THEN 'PASS every invoice passes the X12 check' ELSE error('FAIL x12 check') END
FROM (SELECT unnest(check_invoice(b, 'x12')) AS p FROM us_billing b) WHERE p.severity = 'error';

-- Step 4: the 810 reads back. 10 × 249.00 + 2.5 × 85.00 = 2702.50; the X12 units EA and HR come back as C62 and HUR.
-- The control number is 42 on the first run and counts on (ISA13 has nine digits).
SELECT CASE WHEN number = 'INV-2026-0042' AND totals.payable = 2702.50 AND [l.unit FOR l IN lines] = ['C62', 'HUR']
             AND envelope.control_reference::BIGINT >= 42 AND length(envelope.control_reference) = 9
            THEN 'PASS the 810 reads back' ELSE error('FAIL x12 read back') END
FROM x12_in;

-- Step 5: what X12 cannot carry is named per row: a € in a name (X12 is ASCII), and a unit outside the closed X12 map (KMT)
SELECT CASE WHEN list(p.rule || ' ' || p.location ORDER BY p.location) = ['write.code lines[1].unit', 'write.value lines[2].item.name']
            THEN 'PASS X12 limits are named per line' ELSE error('FAIL x12 limits') END
FROM us_billing_bad b, unnest(check_invoice(b, 'x12')) AS u(p)
WHERE p.severity = 'error';
