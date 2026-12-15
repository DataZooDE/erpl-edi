-- 05: billing data from an ERP becomes XRechnung files, checked before anything is written.
-- Run: scripts/run_examples.sh examples/05_billing_to_xrechnung.sql   (from the repository root)
-- Expected values are worked out by hand in the comments. make oracle runs the official KoSIT validator on the files.

-- what an ERP export looks like: customers, invoice headers and lines, in three tables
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

-- one row per invoice, its columns named as in erpl_edi_model(); totals and the VAT breakdown are left out and computed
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

-- 1. check first: every problem of every invoice, as rows; [] means it can be written
SELECT CASE WHEN count(*) = 2 AND bool_and(len(check_invoice(b, 'xrechnung')) = 0)
            THEN 'PASS both invoices are complete for XRechnung' ELSE error('FAIL check_invoice') END
FROM billing b;

-- a typical mistake: the ERP's own unit 'Stk' instead of the UN/ECE code. Each line is named, with the remedy
SELECT CASE WHEN list(p.location ORDER BY p.location) = ['lines[1].unit', 'lines[2].unit']
             AND bool_and(p.rule = 'write.code' AND p.message LIKE '%pieces are H87 or C62%')
            THEN 'PASS Stk is reported on both lines with its remedy' ELSE error('FAIL unit check') END
FROM (SELECT * REPLACE (list_transform(lines, lambda l: struct_update(l, unit := 'Stk')) AS lines) FROM billing
      WHERE number = 'RE-2026-0102') b, unnest(check_invoice(b, 'xrechnung')) AS u(p)
WHERE p.severity = 'error';

-- 2. write: one file per invoice, named after its number; OVERWRITE replaces the files of an earlier run
COPY (SELECT * FROM billing) TO 'build/example-out/xrechnung' (FORMAT xrechnung, OVERWRITE);

-- 3. read them back. RE-2026-0101: 4 × 249.00 + 3.5 × 85.00 = 1293.50 at 19 %, 39.90 at 7 %; lines 1333.40.
--    VAT 1293.50 × 19 % = 245.765 → 245.77, 39.90 × 7 % = 2.793 → 2.79; 248.56 in all; payable 1581.96.
--    RE-2026-0102: 10 × 12.50 + 180.00 = 305.00, VAT 57.95, payable 362.95.
SELECT CASE WHEN list(number ORDER BY number) = ['RE-2026-0101', 'RE-2026-0102']
             AND list(totals.line_net::VARCHAR ORDER BY number) = ['1333.4000', '305.0000']
             AND list(totals.tax::VARCHAR ORDER BY number) = ['248.5600', '57.9500']
             AND list(totals.payable::VARCHAR ORDER BY number) = ['1581.9600', '362.9500']
             AND bool_and(status = 'ok') AND bool_and(syntax = 'ubl')
            THEN 'PASS the files read back with the computed totals' ELSE error('FAIL read back') END
FROM read_invoice('build/example-out/xrechnung/*.xml');

-- the VAT breakdown has one row per rate, computed from the lines
SELECT CASE WHEN list([r.rate, r.taxable, r.tax] ORDER BY r.rate) = [[7, 39.90, 2.79], [19, 1293.50, 245.77]]
            THEN 'PASS the VAT breakdown per rate' ELSE error('FAIL vat breakdown') END
FROM read_invoice('build/example-out/xrechnung/RE-2026-0101.xml'), unnest(vat_breakdown) AS u(r);

-- 4. one document as text, e.g. to hand it to an API: the same check, in CII this time
SELECT CASE WHEN to_xrechnung(b, syntax := 'cii') LIKE '<?xml%CrossIndustryInvoice%RE-2026-0102%'
            THEN 'PASS to_xrechnung returns the document' ELSE error('FAIL to_xrechnung') END
FROM billing b WHERE number = 'RE-2026-0102';
