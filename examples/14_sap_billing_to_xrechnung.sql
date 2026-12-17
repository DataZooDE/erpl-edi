-- 14: turn SAP billing IDocs into XRechnung files.
--
-- You run SAP SD. A German public customer, Beispiel Stadtwerke AG, wants its invoices as XRechnung, and your SAP
-- sends billing documents only as INVOIC02 IDocs (output to a file port). You want to read the IDocs SAP wrote, add
-- what an IDoc does not carry from your own master data, check every invoice, and write an XRechnung file only for
-- those that are complete. The file port's folder also holds an IDoc of a US customer that must not go out.
-- It follows docs/guides/04-invoices-to-sap-idocs.md, section 6 ("SAP billing to XRechnung").
--
-- Run it from a checkout of the repository (it writes build/example-out/sap-billing-xrechnung/):
--   duckdb -unsigned -cmd "LOAD erpl_edi" < examples/14_sap_billing_to_xrechnung.sql
-- Prerequisites: erpl_edi loaded, and erpl_idoc v2026.12.18 or later, which the first statement installs from the
-- community repository (scripts/run_examples.sh loads the local build instead, and reports SKIP-IDOC-R1 without one).
-- checks: 8
-- Expected values are read by hand from the IDoc files: test/data/committed/idoc/samples/synthetic/HAND-READ.md and
-- README.md (the German invoice, arithmetic included), and ADR 0011 "Tests 1" (the US excerpt).

INSTALL erpl_idoc FROM community; LOAD erpl_idoc;

-- Step 1. Your SD output's mapping, read backwards ('in'): what your output tax codes mean, and how customers pay
-- (SEPA credit transfer to the bank account SAP puts in E1EDK28; the IDoc does not say the payment means).
CREATE TABLE sd_billing_map (kind VARCHAR, source VARCHAR, target VARCHAR, direction VARCHAR, note VARCHAR);
INSERT INTO sd_billing_map VALUES
  ('tax_code', 'S/19', 'A1', 'in', 'output tax, 19 %'),
  ('tax_code', 'S/7', 'A2', 'in', 'output tax, 7 %'),
  ('payment_means', '*', '58', NULL, 'SEPA credit transfer to the accounts in E1EDK28');

-- Step 2. Read the IDocs of the file port: one row per IDoc, in read_invoice's columns.
CREATE TABLE idoc AS
FROM invoic02_to_invoice(['test/data/committed/idoc/samples/synthetic/invoic02_de_sd_billing.idoc',
                          'test/data/committed/idoc/samples/blueseer/ACME_IDOC_INVOIC02out.txt'],
                         'test/data/committed/idoc/invoic02.dict.csv', mapping := 'sd_billing_map');
SELECT number, issue_date, currency, seller.name AS seller, buyer.name AS buyer, len(lines) AS lines,
       totals.payable, status
FROM idoc ORDER BY number;
-- The US IDoc reads with warnings: it is an excerpt (its lines do not add up), its tax is US sales tax, and it has
-- segments the invoice cannot hold. Each warning names its record:
SELECT number, w.rule, w.location FROM idoc, unnest(warnings) AS t(w)
WHERE w.severity <> 'info' ORDER BY number, w.rule, w.location;

-- Step 3. What XRechnung needs and an IDoc does not carry: the buyer reference (BT-10, the Leitweg-ID), both
-- electronic addresses (BT-34, BT-49) and a contact at the seller (BT-41, BT-43).
SELECT i.number, p.rule, p.location FROM idoc i, unnest(check_invoice(i, 'xrechnung')) AS t(p)
WHERE i.status = 'ok' ORDER BY ALL;

-- Step 4. Add them from master data: your customers' Leitweg-IDs and e-invoice addresses, joined by the customer
-- number (the bill-to partner's PARTN, an id without a scheme), and your own billing contact. The US customer has no
-- row, so it keeps its BT-10 and BT-49 errors and is never written half done.
CREATE TABLE customers (kunnr VARCHAR, leitweg_id VARCHAR, einvoice_mail VARCHAR);
INSERT INTO customers VALUES ('0000200100', '04011000-12345-03', 'eingangsrechnungen@stadtwerke.example');

CREATE TABLE completed AS
SELECT i.* REPLACE (
         c.leitweg_id AS buyer_reference,
         struct_update(i.buyer, electronic_address := {'scheme': 'EM', 'id': c.einvoice_mail}) AS buyer,
         struct_update(i.seller, electronic_address := {'scheme': 'EM', 'id': 'rechnung@pumpenwerk.example'},
                       contact := {'name': 'Debitorenbuchhaltung', 'phone': i.seller.contact.phone,
                                   'email': 'rechnung@pumpenwerk.example'}) AS seller)
FROM idoc i
LEFT JOIN customers c ON c.kunnr = list_filter(i.buyer.ids, lambda x: x.scheme IS NULL)[1].id;

-- Step 5. What XRechnung cannot hold: the IDoc's control record (envelope, SAP's transport data) and the delivery
-- note per line (XRechnung has one per invoice, BT-16, which E1EDK02 012 fills). Leave them out and check again.
CREATE TABLE billing AS
SELECT * REPLACE (NULL AS envelope,
                  list_transform(lines, lambda l: struct_update(l, despatch_advice_reference := NULL)) AS lines)
FROM completed;
SELECT b.number, b.status, len(check_invoice(b, 'xrechnung')) AS problems FROM billing b ORDER BY b.number;

-- Step 6. Write only what read cleanly and is complete; the rest stays for a person.
COPY (FROM billing b WHERE b.status = 'ok' AND len(check_invoice(b, 'xrechnung')) = 0)
  TO 'build/example-out/sap-billing-xrechnung' (FORMAT xrechnung, OVERWRITE);

-- Step 7. Read the file back: what the customer receives.
SELECT number, issue_date, due_date, buyer_reference, buyer.name AS buyer, totals.payable, payment.means_code,
       payment.accounts[1].iban AS iban, payment.terms, status
FROM read_invoice('build/example-out/sap-billing-xrechnung/*.xml');

-- checks (run by scripts/run_examples.sh)
.mode list
.headers off

-- the German IDoc reads cleanly; the US excerpt is a warning (ADR 0011 Tests 1: number 0012345678)
SELECT CASE WHEN list(number || ':' || status ORDER BY number) = ['0012345678:warning', '0090012345:ok']
            THEN 'PASS step 2: two IDocs, the German one ok, the US excerpt a warning' ELSE error('FAIL step 2: ' || list(number || ':' || status ORDER BY number)::VARCHAR) END
FROM idoc;

-- the US excerpt: lines 474.37 + 306.94 = 781.31, E1EDS01 010 says 7349.68 (map.totals); tax O1 with a jurisdiction
-- code (map.other_tax)
SELECT CASE WHEN list_has_all(list(DISTINCT w.rule), ['map.totals', 'map.other_tax'])
            THEN 'PASS step 2: the US excerpt warns about its totals and its US tax' ELSE error('FAIL step 2: US warnings') END
FROM idoc, unnest(warnings) AS t(w) WHERE number = '0012345678' AND w.severity <> 'info';

-- exactly the five terms of ADR 0011 "What is lossy" that INVOIC02 lacks (BT-10, BT-34, BT-41/43, BT-49)
SELECT CASE WHEN list(p.location ORDER BY p.location) = ['buyer.electronic_address', 'buyer_reference', 'seller.contact.email',
                                                       'seller.contact.name', 'seller.electronic_address']
                 AND bool_and(p.rule = 'write.missing')
            THEN 'PASS step 3: check_invoice names the five terms an IDoc does not carry' ELSE error('FAIL step 3') END
FROM idoc i, unnest(check_invoice(i, 'xrechnung')) AS t(p) WHERE i.number = '0090012345';

-- after the master data only what XRechnung cannot hold: the envelope and the two lines' delivery notes
SELECT CASE WHEN list(p.rule || ' ' || p.location ORDER BY p.location) = ['write.not_carried envelope',
                      'write.not_carried lines[1].despatch_advice_reference', 'write.not_carried lines[2].despatch_advice_reference']
            THEN 'PASS step 4: the German invoice is complete but for what XRechnung cannot hold' ELSE error('FAIL step 4') END
FROM completed i, unnest(check_invoice(i, 'xrechnung')) AS t(p) WHERE i.number = '0090012345';

-- the US customer has no master data row: its buyer reference (BT-10) is still missing
SELECT CASE WHEN count(*) = 1 THEN 'PASS step 5: the US invoice still lacks its buyer reference, so it is not written'
            ELSE error('FAIL step 5') END
FROM billing b, unnest(check_invoice(b, 'xrechnung')) AS t(p)
WHERE b.number = '0012345678' AND p.rule = 'write.missing' AND p.location = 'buyer_reference';

-- one file, the German invoice: number 0090012345 (E1EDK01 BELNR), issue date 2026-12-15 (E1EDK03 012), due
-- 2027-01-14 (E1EDK03 028 = 024 2026-12-15 + 30 days), gross 6110.18 (5149.70 + 960.48), our Leitweg-ID, SEPA 58,
-- the IBAN of E1EDK28 and the 2 % / 14 days of E1EDK18 001
SELECT CASE WHEN count(*) = 1 AND min(number) = '0090012345' AND min(issue_date) = DATE '2026-12-15'
                 AND min(due_date) = DATE '2027-01-14' AND min(totals.payable) = 6110.18
                 AND min(buyer_reference) = '04011000-12345-03' AND min(payment.means_code) = '58'
                 AND min(payment.accounts[1].iban) = 'DE02120300000000202051'
                 AND min(payment.terms) = '#SKONTO#TAGE=14#PROZENT=2.00#' AND min(status) = 'ok'
            THEN 'PASS step 7: one XRechnung file, with the IDoc''s values and the master data' ELSE error('FAIL step 7: the file') END
FROM read_invoice('build/example-out/sap-billing-xrechnung/*.xml');

-- the VAT breakdown of E1EDK04: A1 19 % 950.00 on 5000.00, A2 7 % 10.48 on 149.70 (149.70 x 0.07 = 10.479)
SELECT CASE WHEN list(v.category || ' ' || v.rate::DECIMAL(5,2) || ' ' || v.taxable::DECIMAL(19,2) || ' ' || v.tax::DECIMAL(19,2)
                      ORDER BY v.rate DESC) = ['S 19.00 5000.00 950.00', 'S 7.00 149.70 10.48']
            THEN 'PASS step 7: VAT 19 % and 7 % as in E1EDK04' ELSE error('FAIL step 7: VAT breakdown') END
FROM read_invoice('build/example-out/sap-billing-xrechnung/*.xml'), unnest(vat_breakdown) AS t(v);

-- the two lines: 4 x 1250.00 = 5000.00 Kreiselpumpe KP-40, 3 x 49.90 = 149.70 Wartungshandbuch Pumpen; PCE is H87
SELECT CASE WHEN list(l.id || ' ' || l.quantity::DECIMAL(9,0) || ' ' || l.unit || ' ' || l.net_amount::DECIMAL(19,2) || ' ' || l.item.name
                      ORDER BY l.id) = ['000010 4 H87 5000.00 Kreiselpumpe KP-40', '000020 3 H87 149.70 Wartungshandbuch Pumpen']
            THEN 'PASS step 7: the two lines of the IDoc' ELSE error('FAIL step 7: lines') END
FROM read_invoice('build/example-out/sap-billing-xrechnung/*.xml'), unnest(lines) AS t(l);
