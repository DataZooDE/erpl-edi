-- 09: the billing view of example 05, for a Polish seller, written as KSeF FA(3) files for upload.
-- Run: scripts/run_examples.sh examples/09_billing_to_ksef.sql   (from the repository root)
-- Expected values are worked out by hand in the comments. make oracle checks the files with xmllint against the
-- official FA(3) schema. The annotations FA(3) asks for are tax statements: check them with your tax adviser.

-- the ERP export, as in example 05
CREATE TABLE customers AS SELECT * FROM (VALUES
  ('K-1001', 'Hotel Pod Lipami', 'ul. Lipowa 7',   '31-001', 'Kraków',        '2222222222', 'faktury@podlipami.example'),
  ('K-1002', 'Pensjonat Zdrój',  'ul. Zdrojowa 3', '33-380', 'Krynica-Zdrój', '5260250274', 'biuro@zdroj.example')
) t(customer_no, name, street, postcode, city, nip, email);

CREATE TABLE invoice_header AS SELECT * FROM (VALUES
  ('FV/2026/12/001', DATE '2026-12-15', DATE '2027-01-14', 'K-1001'),
  ('FV/2026/12/002', DATE '2026-12-15', DATE '2027-01-14', 'K-1002')
) t(number, issue_date, due_date, customer_no);

CREATE TABLE invoice_line AS SELECT * FROM (VALUES
  ('FV/2026/12/001', 1, 'Zasłony',  10, 'szt.', 120.00, 23),
  ('FV/2026/12/001', 2, 'Pościel',   4, 'kpl.',  50.00,  8),
  ('FV/2026/12/002', 1, 'Ręczniki', 20, 'szt.',  15.00, 23)
) t(number, pos, article, quantity, unit, price, vat_rate);

-- the view of example 05: a buyer reference and electronic addresses for e-invoicing networks, which FA(3) has no
-- place for. Units are written as the customer reads them (P_8A is text: szt., kpl.).
CREATE VIEW billing AS
SELECT h.number, h.issue_date, h.due_date, 'PLN' AS currency, c.customer_no AS buyer_reference,
       {'date': DATE '2026-12-10'} AS delivery,
       {'name': 'Tekstylia Domowe Sp. z o.o.', 'vat_id': 'PL1111111111',
        'address': {'lines': ['ul. Marszałkowska 10/12'], 'postcode': '00-590', 'city': 'Warszawa', 'country': 'PL'},
        'contact': {'phone': '+48 22 1234567', 'email': 'faktury@tekstylia.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'faktury@tekstylia.example'}} AS seller,
       {'name': c.name, 'vat_id': 'PL' || c.nip,
        'address': {'lines': [c.street], 'postcode': c.postcode, 'city': c.city, 'country': 'PL'},
        'electronic_address': {'scheme': 'EM', 'id': c.email}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'PL61109010140000071219812874'}],
        'terms': '30 dni od daty wystawienia'} AS payment,
       list({'id': l.pos::VARCHAR, 'quantity': l.quantity, 'unit': l.unit, 'price': {'net': l.price},
             'vat': {'category': 'S', 'rate': l.vat_rate}, 'item': {'name': l.article}} ORDER BY l.pos) AS lines
FROM invoice_header h JOIN customers c USING (customer_no) JOIN invoice_line l USING (number)
GROUP BY ALL;

-- 1. check first. The routing fields are named, each message with the drop that leaves it out.
SELECT CASE WHEN list(DISTINCT p.location ORDER BY p.location) = ['buyer.electronic_address', 'buyer_reference', 'seller.electronic_address']
             AND bool_and(p.rule = 'write.not_carried' AND p.message LIKE '%drop [%')
            THEN 'PASS the routing fields are named with their drop' ELSE error('FAIL check_invoice ksef') END
FROM billing b, unnest(check_invoice(b, 'ksef')) AS u(p)
WHERE p.severity = 'error';

-- 2. with drop and the issuer's own annotations (no cash accounting, no self-billing): nothing is an error. What no
--    fact, column or option decides is written as "no" and listed as write.defaulted (info), per invoice: P_18,
--    P_18A, Zwolnienie, NoweSrodkiTransportu, P_23, PMarzy, JST, GV.
CREATE MACRO ksef_check(b) AS check_invoice(b, 'ksef',
    drop := ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'],
    cash_accounting := false, self_billing := false);
SELECT CASE WHEN count(*) FILTER (p.severity = 'error') = 0
             AND count(*) FILTER (p.rule = 'write.defaulted') = 16
             AND count(*) FILTER (p.rule = 'write.dropped') = 6
            THEN 'PASS no errors; 8 defaulted annotations and 3 dropped fields per invoice' ELSE error('FAIL ksef check with drop') END
FROM billing b, unnest(ksef_check(b)) AS u(p);

-- 3. write the files for upload; DataWytworzeniaFa is fixed here so the files are the same on every run (default:
--    the transaction's start, in UTC)
COPY (SELECT * FROM billing) TO 'build/example-out/ksef' (FORMAT ksef,
      drop ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'],
      cash_accounting false, self_billing false, prepared_at TIMESTAMPTZ '2026-12-16 09:00:00+00',
      system_info 'ERP 4.2', OVERWRITE);

-- 4. read them back: FV/2026/12/001 is 10 x 120.00 = 1200.00 at 23 % (276.00) and 4 x 50.00 = 200.00 at 8 % (16.00),
--    1692.00; FV/2026/12/002 is 20 x 15.00 = 300.00 at 23 % (69.00), 369.00. The transfer (58) is FormaPlatnosci 6
--    and reads back as 30.
SELECT CASE WHEN list(number ORDER BY number) = ['FV/2026/12/001', 'FV/2026/12/002']
             AND list(totals.payable::VARCHAR ORDER BY number) = ['1692.0000', '369.0000']
             AND bool_and(format = 'ksef' AND version = 'FA(3)' AND status = 'ok')
             AND bool_and(payment.means_code = '30' AND ksef.annotations.cash_accounting = false)
             AND bool_and(ksef.generated_at = TIMESTAMP '2026-12-16 09:00:00')
            THEN 'PASS the FA(3) files read back' ELSE error('FAIL ksef read back') END
FROM read_invoice('build/example-out/ksef/*.xml');

-- 5. a season discount: FA(3) has no document-level allowance, so it becomes a line of its own with a marker that
--    reads back as the discount. 1200.00 - 140.00 = 1060.00 at 23 % (243.80) + 200.00 + 16.00 = 1519.80
SELECT CASE WHEN p.rule = 'write.converted' AND p.location = 'allowances_charges[1]' AND p.severity = 'info'
            THEN 'PASS the discount becomes a line' ELSE error('FAIL write.converted') END
FROM (SELECT *, [{'amount': 140.00, 'base_amount': 1400.00, 'percent': 10, 'reason': 'Rabat sezonowy',
                  'vat_category': 'S', 'vat_rate': 23}] AS allowances_charges
      FROM billing WHERE number = 'FV/2026/12/001') b, unnest(ksef_check(b)) AS u(p)
WHERE p.rule = 'write.converted';

SELECT CASE WHEN to_ksef(b, drop := ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'])
                 LIKE '%<P_13_1>1060.00</P_13_1>%<P_14_1>243.80</P_14_1>%<P_15>1519.80</P_15>%'
            THEN 'PASS the discount is in the buckets' ELSE error('FAIL discount buckets') END
FROM (SELECT *, [{'amount': 140.00, 'reason': 'Rabat sezonowy', 'vat_category': 'S', 'vat_rate': 23}] AS allowances_charges
      FROM billing WHERE number = 'FV/2026/12/001') b;

-- 6. a rate FA(3) does not have is named with the table of buckets, on the line and on the VAT breakdown it makes:
--    19 % is German, not Polish
SELECT CASE WHEN list(p.location ORDER BY p.location) = ['lines[1].vat', 'vat_breakdown[1]']
             AND bool_and(p.rule = 'write.code' AND p.message LIKE '%S 23/22 -> 23%')
            THEN 'PASS a 19 % line is refused with the bucket table' ELSE error('FAIL S 19') END
FROM (SELECT * REPLACE ([struct_update(lines[1], vat := {'category': 'S', 'rate': 19})] AS lines)
      FROM billing WHERE number = 'FV/2026/12/002') b, unnest(ksef_check(b)) AS u(p)
WHERE p.severity = 'error';
