-- 07: write ZUGFeRD PDF invoices from billing data.
--
-- You develop the billing run of an ERP and your customers want invoices they can read and a machine can
-- process. A ZUGFeRD invoice is a PDF with the invoice XML inside. You want to write the PDFs, with your logo
-- and a footer, straight from a query, and then read them back to prove the XML inside says the same.
--
-- Run it from a checkout of the repository (it writes files under build/example-out/):
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/07_billing_to_zugferd.sql
-- checks: 4
-- Expected values are worked out by hand in the comments. make oracle runs veraPDF and Mustang on such PDFs.

-- one row per invoice, its columns named as in erpl_edi_model(); totals and the VAT breakdown are computed
CREATE TABLE billing AS
SELECT number, DATE '2026-12-15' AS issue_date, DATE '2027-01-14' AS due_date, 'EUR' AS currency,
       '04011000-12345-34' AS buyer_reference,
       {'name': 'Muster Pumpen GmbH', 'vat_id': 'DE123456789',
        'address': {'lines': ['Industriestraße 5'], 'postcode': '10115', 'city': 'Berlin', 'country': 'DE'},
        'contact': {'name': 'Erika Muster', 'phone': '+49 30 1234567', 'email': 'rechnung@muster-pumpen.example'},
        'electronic_address': {'scheme': 'EM', 'id': 'rechnung@muster-pumpen.example'}} AS seller,
       {'name': buyer, 'address': {'postcode': '20095', 'city': 'Hamburg', 'country': 'DE'},
        'electronic_address': {'scheme': 'EM', 'id': 'eingang@stadtwerke.example'}} AS buyer,
       {'means_code': '58', 'accounts': [{'iban': 'DE02120300000000202051'}]} AS payment,
       [{'id': '1', 'quantity': pumps, 'unit': 'H87', 'price': {'net': 249.00}, 'vat': {'category': 'S', 'rate': 19},
         'item': {'name': 'Kreiselpumpe KP-40'}},
        {'id': '2', 'quantity': 1, 'unit': 'H87', 'price': {'net': 39.90}, 'vat': {'category': 'S', 'rate': 7},
         'item': {'name': 'Fachbuch Pumpen'}}] AS lines
FROM (VALUES ('RE-2026-0201', 'Stadtwerke Musterstadt', 4), ('RE-2026-0202', 'Hafenbetriebe Nord GmbH', 2))
     t(number, buyer, pumps);

-- Step 1. Check first. The PDF adds no rule of its own, so this is the check of the XML profile.
-- Both problem counts must be 0 for each invoice: it can then be written as a ZUGFeRD PDF and as an XRechnung PDF.
SELECT b.number, len(check_invoice(b, 'zugferd')) AS problems_zugferd,
       len(check_invoice(b, 'zugferd', profile := 'xrechnung')) AS problems_xrechnung
FROM billing b ORDER BY b.number;

-- Step 2. Write: one PDF per invoice, named after its number, with a logo and a footer line of your own.
COPY (SELECT * FROM billing) TO 'build/example-out/zugferd'
  (FORMAT zugferd, logo 'test/data/assets/logo.png', footer 'Muster Pumpen GmbH · Amtsgericht Berlin HRB 12345',
   OVERWRITE);

-- Step 3. Read the PDFs back as invoices. The XML inside carries the computed totals.
SELECT parse_filename(filename) AS file, number, container, format, profile, buyer.name AS buyer,
       totals.line_net, totals.tax, totals.payable
FROM read_invoice('build/example-out/zugferd/*.pdf') ORDER BY number;

-- Step 4. The same rows as XRechnung PDFs, with English labels. The XML inside is XRechnung,
-- and it carries the buyer reference (Leitweg-ID) that public customers need.
COPY (SELECT * FROM billing) TO 'build/example-out/zugferd-xrechnung'
  (FORMAT zugferd, profile 'xrechnung', language 'en', OVERWRITE);
SELECT parse_filename(filename) AS file, number, profile, buyer_reference
FROM read_invoice('build/example-out/zugferd-xrechnung/*.pdf') ORDER BY number;

-- Step 5. One PDF as a BLOB, for example to attach it to an e-mail. It starts with %PDF-,
-- and the same row gives the same bytes each time.
SELECT number, octet_length(to_zugferd_pdf(b)) AS pdf_bytes, md5(to_zugferd_pdf(b)) = md5(to_zugferd_pdf(b)) AS same_bytes
FROM billing b ORDER BY number;

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- Step 1: the PDF adds no rule of its own, so this is the CII check of the profile
SELECT CASE WHEN count(*) = 2 AND bool_and(len(check_invoice(b, 'zugferd')) = 0)
             AND bool_and(len(check_invoice(b, 'zugferd', profile := 'xrechnung')) = 0)
            THEN 'PASS both invoices can be written as ZUGFeRD and as XRechnung PDF' ELSE error('FAIL check_invoice') END
FROM billing b;

-- Step 3: the PDFs read back as the invoices, with the totals computed from the lines.
--   RE-2026-0201: 4 × 249.00 = 996.00 at 19 %, 39.90 at 7 %; lines 1035.90.
--     VAT 996.00 × 19 % = 189.24, 39.90 × 7 % = 2.793 → 2.79; 192.03 in all; payable 1227.93.
--   RE-2026-0202: 2 × 249.00 = 498.00, VAT 94.62 + 2.79 = 97.41; lines 537.90; payable 635.31.
SELECT CASE WHEN list(parse_filename(filename) ORDER BY number) = ['RE-2026-0201.pdf', 'RE-2026-0202.pdf']
             AND bool_and(status = 'ok' AND format = 'zugferd' AND container = 'pdf' AND profile = 'EN16931')
             AND list(totals.line_net::VARCHAR ORDER BY number) = ['1035.9000', '537.9000']
             AND list(totals.tax::VARCHAR ORDER BY number) = ['192.0300', '97.4100']
             AND list(totals.payable::VARCHAR ORDER BY number) = ['1227.9300', '635.3100']
             AND list(buyer.name ORDER BY number) = ['Stadtwerke Musterstadt', 'Hafenbetriebe Nord GmbH']
            THEN 'PASS the PDFs read back as the invoices, with the computed totals' ELSE error('FAIL read back') END
FROM read_invoice('build/example-out/zugferd/*.pdf');

-- Step 4: the XRechnung profile in English: the XML inside is XRechnung CII
SELECT CASE WHEN count(*) = 2 AND bool_and(profile = 'XRECHNUNG' AND buyer_reference = '04011000-12345-34')
            THEN 'PASS the XRechnung PDFs carry the Leitweg-ID' ELSE error('FAIL xrechnung profile') END
FROM read_invoice('build/example-out/zugferd-xrechnung/*.pdf');

-- Step 5: one PDF as a BLOB; the same row gives the same bytes
SELECT CASE WHEN bool_and(starts_with(to_zugferd_pdf(b)::VARCHAR, '%PDF-'))
             AND bool_and(md5(to_zugferd_pdf(b)) = md5(to_zugferd_pdf(b)))
            THEN 'PASS to_zugferd_pdf returns the same PDF each time' ELSE error('FAIL to_zugferd_pdf') END
FROM billing b;
