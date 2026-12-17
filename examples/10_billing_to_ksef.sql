-- 10: write Polish KSeF (FA(3)) invoices from billing data.
--
-- You develop the billing run for a Polish company. Invoices go to the national KSeF system as FA(3) XML
-- files. You want to check every invoice, write one file each, and also write the other kinds an ERP
-- produces: a correction, an advance invoice, the final invoice that settles it, and a correction in euro.
-- The extension says exactly what FA(3) has no place for, and nothing is dropped without your say-so.
--
-- Run it from a checkout of the repository (it writes files under build/example-out/):
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/10_billing_to_ksef.sql
-- checks: 9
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

-- Step 1. Check first. The routing fields are named, each message with the drop that leaves it out.
SELECT DISTINCT p.severity, p.rule, p.location, regexp_extract(p.message, 'drop \[[^]]*\]') AS how_to_leave_it_out
FROM billing b, unnest(check_invoice(b, 'ksef')) AS u(p)
WHERE p.severity = 'error' ORDER BY p.location;

-- Step 2. With "drop" and the issuer's own annotations (no cash accounting, no self-billing), nothing is an
-- error any more. What no fact, column or option decides is written as "no" and listed as write.defaulted
-- (info), per invoice, so you can see what the file says on your behalf.
CREATE MACRO ksef_check(b) AS check_invoice(b, 'ksef',
    drop := ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'],
    cash_accounting := false, self_billing := false);
SELECT p.severity, p.rule, count(*) AS messages
FROM billing b, unnest(ksef_check(b)) AS u(p) GROUP BY ALL ORDER BY p.severity, p.rule;

-- Step 3. Write the files for upload. DataWytworzeniaFa is fixed here, so the files are the same on every run
-- (the default is the transaction's start, in UTC).
COPY (SELECT * FROM billing) TO 'build/example-out/ksef' (FORMAT ksef,
      drop ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'],
      cash_accounting false, self_billing false, prepared_at TIMESTAMPTZ '2026-12-16 09:00:00+00',
      system_info 'ERP 4.2', OVERWRITE);

-- Step 4. Read them back. The bank transfer (means code 58) is FormaPlatnosci 6 in FA(3) and reads back as 30.
CREATE TABLE ksef_in AS SELECT * FROM read_invoice('build/example-out/ksef/*.xml');
SELECT number, format, version, totals.payable, payment.means_code, ksef.generated_at, status
FROM ksef_in ORDER BY number;

-- Step 5. A season discount. FA(3) has no document-level allowance, so it becomes a line of its own with a marker
-- that reads back as the discount. The check tells you it will do this (an info, not an error).
CREATE TABLE billing_discount AS
SELECT *, [{'amount': 140.00, 'base_amount': 1400.00, 'percent': 10, 'reason': 'Rabat sezonowy',
            'vat_category': 'S', 'vat_rate': 23}] AS allowances_charges
FROM billing WHERE number = 'FV/2026/12/001';
SELECT p.severity, p.rule, p.location
FROM billing_discount b, unnest(ksef_check(b)) AS u(p)
WHERE p.rule = 'write.converted';

-- The amounts in the document: net, VAT and gross of the 23 % bucket, and the total.
SELECT regexp_extract(doc, '<P_13_1>[^<]*</P_13_1>') AS net_23, regexp_extract(doc, '<P_14_1>[^<]*</P_14_1>') AS vat_23,
       regexp_extract(doc, '<P_15>[^<]*</P_15>') AS total
FROM (SELECT to_ksef(b, drop := ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address']) AS doc
      FROM billing_discount b);

-- Step 6. A rate FA(3) does not have is refused, and the message shows the table of rates it knows.
-- 19 % is German, not Polish.
CREATE TABLE billing_19 AS
SELECT * REPLACE ([struct_update(lines[1], vat := {'category': 'S', 'rate': 19})] AS lines)
FROM billing WHERE number = 'FV/2026/12/002';
SELECT p.location, p.rule, regexp_extract(p.message, 'S 23/22 -> 23') AS the_table_has
FROM billing_19 b, unnest(ksef_check(b)) AS u(p)
WHERE p.severity = 'error' ORDER BY p.location;

-- Step 7. The other kinds, as an ERP writes them: a correction (KOR), an advance invoice (ZAL), the final invoice that
--    settles the advance (ROZ), and a correction of an invoice in EUR. A 381 is given with positive amounts; FA(3)
--    gets them negated. ksef_number is the number KSeF gave the corrected or the advance invoice.
CREATE TABLE parties AS SELECT
  {'name': 'Tekstylia Domowe Sp. z o.o.', 'vat_id': 'PL1111111111',
   'address': {'lines': ['ul. Marszałkowska 10/12'], 'postcode': '00-590', 'city': 'Warszawa', 'country': 'PL'}} AS seller,
  {'name': 'Hotel Pod Lipami', 'vat_id': 'PL2222222222',
   'address': {'lines': ['ul. Lipowa 7'], 'postcode': '31-001', 'city': 'Kraków', 'country': 'PL'}} AS buyer,
  {'means_code': '58', 'accounts': [{'iban': 'PL61109010140000071219812874'}]} AS transfer;

CREATE TABLE other_kinds AS
-- KOR: two curtains of FV/2026/12/001 returned: 2 x 120.00 = 240.00 at 23 % (55.20), 295.20 back to the buyer
SELECT 'KOR/2026/12/001' AS number, DATE '2026-12-20' AS issue_date, '381' AS type_code, 'PLN' AS currency,
       seller, buyer, transfer AS payment,
       [{'number': 'FV/2026/12/001', 'issue_date': DATE '2026-12-15',
         'ksef_number': '1111111111-20261215-0A1B2C-3D4E5F-6A'}] AS preceding_invoices,
       {'correction': {'reason': 'Zwrot towaru'}} AS ksef,
       [{'id': '1', 'quantity': 2, 'unit': 'szt.', 'price': {'net': 120.00}, 'vat': {'category': 'S', 'rate': 23},
         'item': {'name': 'Zasłony'}}] AS lines
FROM parties
UNION ALL BY NAME
-- ZAL: an advance of 1230.00 gross (1000.00 at 23 %) received for an order; no lines, the amounts as received
SELECT 'FZ/2026/12/004' AS number, DATE '2026-12-05' AS issue_date, '386' AS type_code, 'PLN' AS currency,
       seller, buyer, {'means_code': '30'} AS payment, {'kind': 'ZAL'} AS ksef,
       {'tax_exclusive': 1000.00, 'tax': 230.00, 'tax_inclusive': 1230.00, 'payable': 1230.00} AS totals,
       [{'category': 'S', 'rate': 23, 'taxable': 1000.00, 'tax': 230.00}] AS vat_breakdown
FROM parties
UNION ALL BY NAME
-- ROZ: the final invoice of that order, 5000.00 at 23 % (1150.00, 6150.00); the advance's 1230.00 is deducted
--      (4920.00 to pay), and what is left to tax is 4000.00 (920.00)
SELECT 'FV/2026/12/020' AS number, DATE '2026-12-28' AS issue_date, '380' AS type_code, 'PLN' AS currency,
       seller, buyer, transfer AS payment,
       {'kind': 'ROZ', 'advance': {'invoices': [{'ksef_number': '1111111111-20261205-1F2E3D-4C5B6A-7E'}]},
        'remaining': [{'category': 'S', 'rate': 23, 'taxable': 4000.00, 'tax': 920.00}]} AS ksef,
       [{'id': '1', 'quantity': 1, 'unit': 'kpl.', 'price': {'net': 5000.00}, 'vat': {'category': 'S', 'rate': 23},
         'item': {'name': 'Wyposażenie pokoi'}}] AS lines,
       {'prepaid': 1230.00} AS totals
FROM parties
UNION ALL BY NAME
-- a EUR KOR: one towel set of FV/2026/12/010 (in EUR) returned: 80.00 EUR at 23 % (18.40 EUR, 98.40 EUR); the VAT
--    in PLN at 4.2500 PLN/EUR is 78.20
SELECT 'KOR/2026/12/002' AS number, DATE '2026-12-21' AS issue_date, '381' AS type_code, 'EUR' AS currency,
       seller, buyer, transfer AS payment,
       [{'number': 'FV/2026/12/010', 'issue_date': DATE '2026-12-10',
         'ksef_number': '1111111111-20261210-0A1B2C-3D4E5F-6B'}] AS preceding_invoices,
       {'correction': {'reason': 'Zwrot towaru'}, 'exchange_rate': 4.2500} AS ksef,
       [{'id': '1', 'quantity': 1, 'unit': 'kpl.', 'price': {'net': 80.00}, 'vat': {'category': 'S', 'rate': 23},
         'item': {'name': 'Ręczniki'}}] AS lines
FROM parties;

COPY (SELECT * FROM other_kinds) TO 'build/example-out/ksef-kinds' (FORMAT ksef,
      cash_accounting false, self_billing false, split_payment false, triangular false,
      prepared_at TIMESTAMPTZ '2026-12-28 09:00:00+00', OVERWRITE);

-- Read the four files back: kind, type code and amount to pay. The correction is given with positive amounts
-- (295.20) and FA(3) gets them negated; the final invoice has the advance deducted (6150.00 - 1230.00 = 4920.00).
CREATE TABLE kinds_in AS SELECT * FROM read_invoice('build/example-out/ksef-kinds/*.xml');
SELECT number, ksef.kind, type_code, totals.payable, status FROM kinds_in ORDER BY number;

-- The euro correction keeps its VAT in zloty: 18.40 EUR at 4.2500 PLN/EUR is 78.20 PLN.
SELECT number, currency, totals.tax, totals.tax_in_tax_currency, ksef.exchange_rate, preceding_invoices[1].ksef_number AS corrects_ksef_number
FROM kinds_in WHERE number = 'KOR/2026/12/002';

-- In the file itself the correction of 295.20 has a minus sign.
CREATE TABLE kor1_text AS SELECT content FROM read_text('build/example-out/ksef-kinds/KOR_2026_12_001.xml');
SELECT regexp_extract(content, '<RodzajFaktury>[^<]*</RodzajFaktury>') AS kind,
       regexp_extract(content, '<P_15>[^<]*</P_15>') AS total
FROM kor1_text;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- Step 1: the routing fields are named, each message with the drop that leaves it out.
SELECT CASE WHEN list(DISTINCT p.location ORDER BY p.location) = ['buyer.electronic_address', 'buyer_reference', 'seller.electronic_address']
             AND bool_and(p.rule = 'write.not_carried' AND p.message LIKE '%drop [%')
            THEN 'PASS the routing fields are named with their drop' ELSE error('FAIL check_invoice ksef') END
FROM billing b, unnest(check_invoice(b, 'ksef')) AS u(p)
WHERE p.severity = 'error';

-- Step 2: with drop and the issuer's own annotations nothing is an error. Per invoice: 8 annotations are
--   defaulted to "no" (P_18, P_18A, Zwolnienie, NoweSrodkiTransportu, P_23, PMarzy, JST, GV) and 3 fields dropped.
SELECT CASE WHEN count(*) FILTER (p.severity = 'error') = 0
             AND count(*) FILTER (p.rule = 'write.defaulted') = 16
             AND count(*) FILTER (p.rule = 'write.dropped') = 6
            THEN 'PASS no errors; 8 defaulted annotations and 3 dropped fields per invoice' ELSE error('FAIL ksef check with drop') END
FROM billing b, unnest(ksef_check(b)) AS u(p);

-- Step 4: the files read back.
--   FV/2026/12/001: 10 × 120.00 = 1200.00 at 23 % (276.00) and 4 × 50.00 = 200.00 at 8 % (16.00), 1692.00.
--   FV/2026/12/002: 20 × 15.00 = 300.00 at 23 % (69.00), 369.00. The transfer (58) reads back as 30.
SELECT CASE WHEN list(number ORDER BY number) = ['FV/2026/12/001', 'FV/2026/12/002']
             AND list(totals.payable::VARCHAR ORDER BY number) = ['1692.0000', '369.0000']
             AND bool_and(format = 'ksef' AND version = 'FA(3)' AND status = 'ok')
             AND bool_and(payment.means_code = '30' AND ksef.annotations.cash_accounting = false)
             AND bool_and(ksef.generated_at = TIMESTAMP '2026-12-16 09:00:00')
            THEN 'PASS the FA(3) files read back' ELSE error('FAIL ksef read back') END
FROM ksef_in;

-- Step 5: the season discount becomes a line of its own (info).
SELECT CASE WHEN p.rule = 'write.converted' AND p.location = 'allowances_charges[1]' AND p.severity = 'info'
            THEN 'PASS the discount becomes a line' ELSE error('FAIL write.converted') END
FROM billing_discount b, unnest(ksef_check(b)) AS u(p)
WHERE p.rule = 'write.converted';

-- Step 5: the discount is in the buckets: 1200.00 − 140.00 = 1060.00 at 23 % (243.80) + 200.00 + 16.00 = 1519.80.
SELECT CASE WHEN to_ksef(b, drop := ['buyer_reference', 'seller.electronic_address', 'buyer.electronic_address'])
                 LIKE '%<P_13_1>1060.00</P_13_1>%<P_14_1>243.80</P_14_1>%<P_15>1519.80</P_15>%'
            THEN 'PASS the discount is in the buckets' ELSE error('FAIL discount buckets') END
FROM billing_discount b;

-- Step 6: a rate FA(3) does not have (19 %, German) is named with the table of buckets, on the line and on the
--   VAT breakdown it makes
SELECT CASE WHEN list(p.location ORDER BY p.location) = ['lines[1].vat', 'vat_breakdown[1]']
             AND bool_and(p.rule = 'write.code' AND p.message LIKE '%S 23/22 -> 23%')
            THEN 'PASS a 19 % line is refused with the bucket table' ELSE error('FAIL S 19') END
FROM billing_19 b, unnest(ksef_check(b)) AS u(p)
WHERE p.severity = 'error';

-- Step 7: the other kinds, written above
SELECT CASE WHEN list(number || ' ' || ksef.kind || ' ' || type_code || ' ' || totals.payable::VARCHAR ORDER BY number)
                 = ['FV/2026/12/020 ROZ 380 4920.0000', 'FZ/2026/12/004 ZAL 386 1230.0000',
                    'KOR/2026/12/001 KOR 381 295.2000', 'KOR/2026/12/002 KOR 381 98.4000']
             AND bool_and(status = 'ok')
            THEN 'PASS a KOR, a ZAL, a ROZ and a EUR KOR read back' ELSE error('FAIL other kinds read back') END
FROM kinds_in;

-- Step 7: the EUR correction's VAT in PLN
SELECT CASE WHEN totals.tax_in_tax_currency = 78.20 AND ksef.exchange_rate = 4.25
             AND preceding_invoices[1].ksef_number = '1111111111-20261210-0A1B2C-3D4E5F-6B'
            THEN 'PASS the EUR correction keeps its VAT in PLN' ELSE error('FAIL EUR KOR') END
FROM kinds_in WHERE number = 'KOR/2026/12/002';

-- Step 7: the 381 is negated in FA(3)
SELECT CASE WHEN content LIKE '%<P_15>-295.20</P_15>%' AND content LIKE '%<RodzajFaktury>KOR</RodzajFaktury>%'
            THEN 'PASS the 381 is negated in FA(3)' ELSE error('FAIL KOR sign') END
FROM kor1_text;
