# Fixture catalogue (research date 2026-12-11)
Verified = checked via `gh api` (licence file/SPDX + tree listing) on that date. SHAs are commit/tag SHAs; file SHA-256s NOT yet computed (do at fetch-manifest time), except where stated.
Provenance caveat: a repo licence covers the repo author's contribution, not necessarily third-party content copied in (FeRD/CEN/GS1 material).

## 1. XRechnung
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| itplr-kosit/xrechnung-testsuite | tag v2026-08-31 = 44c3905c69ca236aa3b94c04be1b7e9bd066ba03 (release zip xrechnung-3.0.2-testsuite-2026-08-31.zip) | Apache-2.0 (LICENSE file, verified yes) | src/test/business-cases/standard: 66 xml (01.01a..01.xx, *_ubl.xml + *_uncefact.xml pairs); business-cases/extension: 6 (04.01a-04.04a ubl, 04.05a uncefact, 05.01a ubl); technical-cases/cius: 12; technical-cases/cvd: 2. 90 xml total. | COMMIT (CII + UBL, ground truth for XRechnung) |
| itplr-kosit/validator-configuration-xrechnung | tag v2026-08-31 = b436fc4bf05ad501ab5cbb4a53fdffee3d4e18be; asset xrechnung-3.0.2-validator-configuration-2026-08-31.zip (499607 B) | Apache-2.0 (SPDX; verified yes) | scenarios.xml, XSDs, XSLT/Schematron for UBL/CII/CN | FETCH (oracle config, not fixture) |

## 2. ZUGFeRD / Factur-X
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| ZUGFeRD/mustangproject | master 9728e23956a93bf312dfde66aaded2cd415c6484; release core-2.27.0 = f1ff6cbc7b0bf992346346f334067809c640e53a | Apache-2.0 (LICENSE+NOTICE, verified yes) | library/src/test/resources/ZF252_Beispiele/{0. MINIMUM(2), 1. BASIC WL(2), 2. BASIC(3), 3. EN16931(26), 4. EXTENDED(29), 5. XRECHNUNG(8)} dirs each with .xml + *_fx.pdf (FeRD official examples v2.5.2, re-hosted; FeRD provenance unclear); also loose: EN16931_Einfach.pdf, XRECHNUNG_*.ubl.xml (4), cii/ (11), ubl/ (11), factur-x*.xml, ORDER-X_EX01_ORDER_FULL_DATA-COMFORT.pdf + order-x.xml, zugferd_invoice.pdf, veraPDFtestsuite6-7-11-t01-fail-a.pdf, MustangGnuaccounting*.pdf | COMMIT selected small XML/PDFs (repo licence); prefer fetch for the ZF252 FeRD set if FeRD terms are a concern |
| ZUGFeRD/corpus | master 02d4b5684738cb2d9faac2cec6599dc0e86c16d5 | Apache-2.0 (LICENSE; XML-Rechnung/LICENSE also Apache-2.0; verified yes). README: XML-Rechnung/ derived from FeRD Infopaket via Mustang | XML-Rechnung/CII 27, UBL 28, FX 26 PDFs (EN16931 + XRECHNUNG); ZUGFeRDv2/correct 97 files (FNFE, intarsys, Mustangproject, PHP gpFacturX, symtrax - third-party, mixed provenance), ZUGFeRDv2/fail 24, ZUGFeRDv1 21+3, fatturaPA 15, PEPPOL/Valid 2 (Qvalia), unstructured/ 1 real Hetzner PDF (privacy: do NOT commit), other/eicar.* | COMMIT XML-Rechnung/{CII,UBL}; FETCH PDFs + third-party dirs. Good negative cases in ZUGFeRDv2/fail |
| akretion/factur-x | master d0c39409ec2d058ef461d1107791c5dce0f2e513 (tag 7.10) | BSD (README + LICENSE.txt "All rights reserved... " BSD-style; GitHub SPDX NOASSERTION; verified partly) | tests/fixtures/xml: factur-x-{minimum,basicwl,basic,en16931,extended}.xml, zugferd-{basic,comfort,extended}.xml, order-x-{basic,comfort}.xml, ubl-21-en16931.xml, ubl-21-extended-ctc-fr.xml; pdf/invoice_EN16931.pdf | COMMIT (BSD-2/3 permissive; keep notice) - only source with MINIMUM/BASIC-WL XML as small clean files besides Mustang |
| FeRD ZUGFeRD 2.6 package | https://www.ferd-net.de/fileadmin/user_upload/FeRD/Downloads/ZUGFeRD_2.6/ZUGFeRD_2.6.0_DE_examples.zip (12693025 B, sha256 fa0a80008e38130c6d5afcea1921b07bf169d7fed0b68d239fd769ebee55368e, fetched 2026-12-11); landing https://www.ferd-net.de/download-zugferd | NO licence statement found on download pages or in zip (Readme.txt only says examples German, fictional VAT IDs; (c) AWV e.V.) -> not verified | folders 0 MINIMUM / 1 BASIC-WL (both flagged "nicht mehr unterstuetzt" in 2.6) / 2 BASIC / 3 EN16931 / 4 EXTENDED / 5 XRECHNUNG, xml + pdf | FETCH only (URL + SHA-256). Note: URL is versioned and may be replaced when 2.7 ships; pin sha |
| ConnectingEurope/eInvoicing-EN16931 (CEN) | master b17b2695e5e3e021945c38658326b78a76f80f84, tag validation-1.3.17 | SPDX NOASSERTION; no LICENSE found at root (unverified) | cii/examples 15, ubl/examples 17 | FETCH |

## 3. Peppol
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| OpenPEPPOL/peppol-bis-invoice-3 | tag 3.1.0 = 35f81dfd97a01043af84e4c546686fd6ff824877 | NONE found (no LICENSE, no SPDX) -> verified NO | rules/examples: base-example.xml, base-example_profile02, Allowance-example, Vat-category-S/E/O/Z, base-creditnote-correction, base-negative-inv-correction, sales-order-example (10); national-examples GR 2, NO 1; rules/unit-UBL-PEPPOL (68), unit-CII-PEPPOL (49) unit test cases | FETCH |
| OpenPEPPOL/poacc-upgrade-3 | tag 3.0.17 = 08e0408427c858f7bebc372ea92f34252f799ce9 | NONE found | rules/examples (~60 xml): Order_Example, OrderResponse_Example, OrderResponseAdvanced, OrderChange, OrderCancellation, OrderAgreement, DespatchAdvice_Example + "Despatch Advice use cases" 1-5, Order use cases UC1-6, Order-response UC1-5, Invoice response T111, Catalogue, PunchOut; also rules/use-case-examples | FETCH |

## 4. KSeF FA(3)
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| CIRFMF/ksef-docs | tag 2.11.0 = 2db2e8a6bd7f658063003608919c942ae77e1c27 (main 5e35900a...) | MIT (LICENSE.txt, verified yes) | faktury/schemy/FA/schemat_FA(3)_v1-0E.xsd (+FA(2), bazowe/*.xsd), FA_RR(1), PEF(3)/PEF_KOR(3) xsd; UPO example xml (6). NO sample invoices | COMMIT XSD |
| CIRFMF/ksef-client-csharp | main d4d9dc43a0521e4af3f73f02215937b8159fd538 | MIT (LICENCE.txt, yes) | KSeF.Client.Tests.Core/Templates/invoice-template-fa-3*.xml (fa-3, with-attachment, custom-Subject2/3, multiple-Subject3, disallowed-unicode, pef*, fa-2, fa-rr-1); templates contain placeholders (#nip# etc.) -> substitute before schema validation | COMMIT (after placeholder fill-in) |
| CIRFMF/ksef-client-java | main 14dbb86e88ae840fd09be5e4e0f4b23025145420 | MIT (LICENSE.md, yes) | demo-web-app/src/integrationTest/resources/xml/invoices/sample/invoice-template*.xml (FA(3), RR, PEF) | COMMIT (alt.) |
| crd.gov.pl schemat | https://crd.gov.pl/wzor/2025/06/25/13775/schemat.xsd (HTTP 200) | official MF, terms unverified | FA(3) XSD canonical URL | FETCH |

## 5. EDIFACT / EANCOM / ODETTE
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| xlate/staedi | master 8a142472e96121b2218d67313dc04add21602c9b | Apache-2.0 (yes) | src/test/resources/EDIFACT/: invoic_d93a_una, invoic_d97b(+_una,_bad), orders-with-group, pnrgov, baplie-test, wrapped_invoic*, empty-segment*; TRADACOMS 4 | COMMIT |
| smooks/smooks-edi-cartridge (smooks-edifact-cartridge) | master b60b715cfc84cfffdecb1cfbbf7065af08107ecd | Apache-2.0 OR LGPL-3.0-or-later (dual; choose Apache; LICENSE.Apache-2.0 present; yes) | edg/src/test/resources: invoic/invoic.txt, recadv/recadv.txt (RECADV!), paxlst/*.txt; ect/.../testfiles/d93a-invoic-1/input.edi, d96a-invoic-1/input.edi; d96a.zip, d01b.zip, d03b.zip, d08a.zip etc. = UNECE directory zips (UNECE terms unverified) | COMMIT samples; do not commit the directory zips |
| estratocloud/edifact | master 44ca9f16fd1713dfc7fda0e71e48d9c6da2a378f | Apache-2.0 | tests/data/order.edi, multibyte.edi, tradacoms.edi | COMMIT |
| apiome/apiome | main 57a8f454f9b8543303592ff2ccf48defa0999547 | Apache-2.0 | apiome-ui/examples/edifact/: 01 minimal ORDERS D96A, 02 INVOIC D96A, 03 DESADV D01B, 04 multi-message group, 05 EANCOM ORDERS, 06 ODETTE DELFOR, 07 control-count mismatch (negative), 08 nested groups, 09 interchange-set (contrl, orders, ...) - synthetic, likely LLM-authored; only repo found with DELFOR under permissive licence | COMMIT (treat as synthetic; validate vs a real parser) |
| ediflow-lib/core | main bf59d5b697df3c043dc90affaf211745c4cd635f | MIT | examples/cli/eancom/*/desadv.edi, edifact/*/orders.edi, packages/edifact/test/integration/fixtures: desadv d96a/d20b, invoic d01b/d20b, orders d96a/d20b, negative/ (missing UNB/UNH, bad order) | COMMIT (synthetic) |
| jacob-elektronik/gofact | master c30b32292948a14e5eb211b0044aee561ed675ca | MIT | example/edi_messages: eancom_ord.edi, message.edi, testorder.edi, message_err*.edi (negative), huge_file2.edi (perf) | COMMIT |
| markrobert71/EDIBlime | main 73b99dae4f11e57c040e3b1681f9a845ae813e72 | MIT | samples/orders.edi (+x12 PO, tradacoms) | COMMIT |
| nerdocs/pydifact | master | MIT | message definitions (d23a messages deljit.xml etc.) - not sample interchanges; tests/data not inspected | unverified |
| pagero/integration-resources | main 023823f886b9de1fcc32e3ae36f95239ce3bc7a2 | NONE (verified no) | example-files: UNEDIFACT D96A INVOIC (6), DESADV, ORDERS, ORDRSP (3+6 ESAP), IFTMIN, IFTSTA, PRICAT, freight INVOIC, ANSI X12 810 (8) - realistic vendor examples | FETCH |
| FrendsPlatform/Frends.Edifact | main | none | TestFiles/D96A_INVOIC.txt, D96A_ORDRSP.txt | FETCH |
| hellooops/vscode-edi-support | main | NOASSERTION | docs/*.edifact, DESADV, ORDERS samples | FETCH (licence unverified) |
| pdenno/moss | main | none | docs/svn/trunk/example-data/{deljit,recadv}.edi (ODETTE-era DELJIT, RECADV) | FETCH (only DELJIT found) |
| nick-manasys/edi-parser | wip_nick | NOASSERTION | systests/.../edifact/d96b/FKARE_830.edi (DELFOR), d93a-d96a DESADV/ORDERS/INVOIC, many negative cases | FETCH (unverified licence) |
| Aditya469/JustInTime | main | none | "EDI Files/*.EDI" DELFOR D.. (6+) - possibly real customer data | UNUSABLE (no licence, privacy) |
| bots-edi/bots | master | GPL-3.0 | no standalone sample files located | UNUSABLE (GPL; do not copy) |
| theMenschMaschine/EDIFACT-VAL, imapanda/libredi | | AGPL-3.0 | INVOIC roundtrip data | UNUSABLE |
| UNECE UNTDID directories (D96A, D01B, D07A) | unece.org/trade/uncefact/unedifact/download ; service.unece.org/trade/untdid/<ver>/ | UNVERIFIED: unece.org returned HTTP 403 to automated curl/WebFetch; I did not bypass (browser UA spoof blocked by policy). Retry with `uvx rodney` per CLAUDE.md or manually | message/segment/element directory (trmd/trsd/tred) | FETCH (verify terms manually) |
Committed for E1a (2026-12-15, pinned in `test/data/MANIFEST.toml` with SHA-256, under `test/data/committed/<source>/`
with the source's LICENSE): staedi 0cbcfeec (invoic_d93a_una, invoic_d97b, invoic_d97b_bad, invoic_d97b_una,
wrapped_invoic_d97b, orders-with-group; x12 simple810, invoice810_po850_dual), smooks (invoic.txt,
INVOIC_D.03B_Interchange_with_UNA.txt; Apache-2.0 chosen of the dual licence), stupidedi (004010 IN810 pass 1; the
X348/X357 technical-report fixtures stay fetch-only: derived from X12 material), EDI.Net (MIT: edifact.ORDRSP,
edifact.Issue288.D01B.INVOIC, x12.810a). The hand-written error cases are in `test/data/edi_edge/` (README there).

ENGDAT: only parser source (schlatterbeck/trackersync engdatv2.py) found; no sample interchange. DELJIT: only pdenno/moss. RECADV: smooks (permissive) + moss + edispark-v3 (unlicensed).

## 6. ANSI X12
| Source | Pin | Licence | Content | Rec |
|---|---|---|---|---|
| kputnam/stupidedi | master 6ba837e6afabcb560885c14fc8307529985e337f | BSD-3-Clause (yes) | spec/fixtures: 149 .edi; pass cases for 810 (004010/IN810 + X348 aerospace basic-invoice, credit-card-invoice), 850 (PO850, X357 basic-po, taxexempt-po), 855 (PR855, X358 accepted/rejected/minor-changes), 830 (PS830 pass; PO830 fail), 997 (FA997 pass), 856 (SH856 fail only), 860 (PC860 fail), 862 (SS862 fail), 861-style RE944/AR943, plus 5010 HIPAA 270/271/276/277/278/820/824/834/835/837/997/999 | COMMIT (best X12 source; 856/860/862/861 only as "fail"/other cases) |
| xlate/staedi | as above | Apache-2.0 | src/test/resources/x12: invoice810_po850_dual, 997 (empty, extra delimiter, invalid), 999, ts214, 210, 837 | COMMIT |
| azoner/pyx12 | master e180324eeb2abab4e29dee181f4f053f134652de | BSD-3-style (LICENSE.txt, John Holland; SPDX NOASSERTION; verified by text) | pyx12/examples + tests: 834 only | COMMIT 834 if needed (low value) |
| imsweb/x12-parser | master 0ad82249... | BSD-3-style (LICENSE text, SPDX NOASSERTION) | 837/277/999 healthcare only | optional |
| EdiFabric/edifabric-examples-edifact, Competec/edi-resources | | none | | FETCH/unusable |
| javillegasna/oxedi | master 8ec19224... | MIT | crates/oxedi_core/tests/fixtures: 837/835 samples named after payers (blue_cross_nc, emedny, united) - possible real PHI/payer data | UNUSABLE until audited |
| alitrack/duckdb-x12 | main 3390c594... | MIT | 28 files, no sample interchange found | n/a (competing/prior-art reference) |
| pagero ANSI X12 810 (8 files) | | none | | FETCH |
No permissive source found for 861 (receiving advice) or 860/856/862/830 pass cases beyond stupidedi.

## 7. VDA (4905, 4906, 4913, 4915, 4938, 4984, 4987)
No public sample files found on GitHub (code and repo search) or web search. Only specs (VDA 4905/4913 PDFs on supplier portals: zkw-group.com, Auria; IBM Gentran VDA user guide PDF with a tutorial sample; Edifabric VDA 4905 template page with sample - licence/terms unverified, vendor material). Unusable for commit; build synthetic fixtures from the specs (128-byte records).

## 8. Validators / oracles
| Tool | URL / pin | Licence | Docker | Note |
|---|---|---|---|---|
| KoSIT validator | https://github.com/itplr-kosit/validator/releases/download/v1.6.3/validator-1.6.3-standalone.jar (10648594 B; tag v1.6.3 = ddef538a1744fd827606172135d1201623a68e19) | Apache-2.0 | none official; community: apps4everything/kosit-docker, flexness/xrechnung-validator-docker, Malythix/xrechnung-validator (Apache-2.0), exsemt/xrechnung-kosit-validator (MIT) | needs config zip above; run `java -jar ... -s scenarios.xml -h -r out file.xml` |
| Mustang CLI | https://github.com/ZUGFeRD/mustangproject/releases/download/core-2.27.0/Mustang-CLI-2.27.0.jar (59419500 B) | Apache-2.0 | none found | `--action validate/extract/ubl`; wraps veraPDF + schematron |
| Peppol validator (phive) | phax/phive (Apache-2.0, release phive-parent-pom-13.0.2; no CLI asset on GitHub releases found, distributed as Maven artefacts; phive-rules NOASSERTION) | Apache-2.0 | none verified | use as Java library / Maven; unverified runnable CLI jar |
| veraPDF | veraPDF-library v1.30.4; installer https://software.verapdf.org/rel/verapdf-installer.zip (HTTP 200) | dual GPL-3.0 / MPL-2.0 (LICENSE.GPL + LICENSE.MPL) | community images only (unverified) | use MPL option; oracle only, never bundle |
| EU DSS | esig/dss 6.5.1 (GitHub) | LGPL-2.1 | demo webapp images exist (unverified) | for PAdES/signature checks only |

## 9. SAP IDoc definitions (P6, INVOIC02)

`test/data/committed/idoc/invoic02.dict.csv` (442 fields), `invoic02.structure.csv` (29 segments) and
`invoic02.qualifiers.csv` (domain fixed values with source URLs).

**Status: docs-derived, release 750, unconfirmed against a live S/4.** Not read from an SAP system (the
a4h trial has no INVOIC basic or message type) and not written from memory: two independent
transcriptions of third-party copies of SAP documentation agreed on all 432 ECC fields; the definition was
then extended to release 750 (E2EDP01011, E2EDP02002, E2EDP19003, E1IDOCENHANCEMENT), with segment lengths
matching a real release-750 sample IDoc. Both erpl-idoc validators return no rows for it. Copied 2026-12-11.

Baseline (ECC 6.0 era, 432 fields):

| id | Source | Used for |
|---|---|---|
| SOURCE-1 | kupdf.net re-host of a WE60 export "SAP Structure of Basic IDOC Type INVOIC02": https://kupdf.net/download/sap-structure-of-basic-idoc-type-invoic02_5af4870ae2b6f5bf7b7e68e8_pdf (third party) | segments, order, occurrences; per field name, type, offset, length, description |
| SOURCE-2 | sapdatasheet.org DDIC pages, `https://www.sapdatasheet.org/abap/tabl/<segment>.html` and `/abap/doma/<domain>.html` (third party, CRM snapshot) | data elements; domain fixed values (qualifiers.csv) |
| SOURCE-3 | beyondse16.com, https://beyondse16.com/2020/04/16/complete-segment-list-of-sap-idoc-invoic02-invoice-billing-document/ (third party) | hierarchy cross-check |
| SOURCE-4 | SAP Help, Logistics Invoice Verification, "Inbound Processing of IDocs Received", https://help.sap.com/saphelp_sfin100/helpdata/en/30/6fb6531de6b64ce10000000a174cb4/content.htm (SAP) | qualifier usage for inbound invoices: BSART INVO/CRME; PARVW LF/RS/RE; E1EDK02 009; IDDAT 012/024; E1EDK18 001-004; E1EDP02 001/016; E1EDP19 003/002; E1EDP26 003/005; SUMID 011/010 |
| SOURCE-5 | ecosio, https://ecosio.com/en/blog/composition-and-structure-of-a-invoic-idoc-in-sap-erp/ and https://ecosio.com/en/blog/idocs-in-s4hana/ (third party) | cross-check; list of S/4 additions |

Release-750 additions:

| id | Source | Used for |
|---|---|---|
| X1 | https://github.com/Saumasis-Official/Sales-Portal/blob/HEAD/sales-portal-mt-ecom/src/utils/PO_ORDERS05_VEN.xsd (SAP-generated ORDERS05 schema) | names, order, lengths, descriptions of the added E1EDP01/02/19 fields |
| X2 | https://github.com/espoon-voltti/evaka/blob/HEAD/service/src/main/idoc-schema/ORDERS05.xsd | cross-check; E1IDOCENHANCEMENT placement in ORDERS05 |
| X3 | https://github.com/golden-on/hybris_tp/blob/HEAD/hybris/hybris/bin/modules/sap-asynchronous-order-management/saporderexchange/resources/schema/orders05/ORDERS05.XSD | intermediate segment versions |
| X4 | https://github.com/greltel/IDoctor/tree/HEAD/transpiler/ddic (`e1edp01.tabl.xml`, `e1edp19.tabl.xml`) | cross-check of names, order, lengths, CHAR type |
| X5 | https://github.com/blueseerERP/blueseer/blob/master/sf/edi/sampledata/ACME_IDOC_INVOIC02out.txt (sample flat INVOIC02, DOCREL 750) | segment definition names and SDATA lengths 625/186/282: the consistency check |
| X6 | erpl-idoc `test/fixtures/idocs/FLIGHTBOOKING_CREATEFROMDAT01.dict.csv` / `.structure.csv` (a real SAP export) | E1IDOCENHANCEMENT fields and placement |
| X7 | https://ecosio.com/en/blog/idocs-in-s4hana/ | candidate list of S/4 additions |
| X8 | Braun EDI, WE60 export "Structure of extension ZINVOIC1" (basic type INVOIC01), https://www.cs.hs-rm.de/~werntges/lv/edi/specs_EN/SAPdoc/zinvoic1_d.htm (third-party copy of SAP-generated documentation, fetched 2026-12-17) | one literal offset independent of the CSV: E1EDK01, segment definition E2EDK01005, BELNR "Position in Segment : 010, Offset : 0146. external length : 000035", counted from the start of the data record (ACTION at 0063), so SDATA offset 83. `scripts/test_golden_idoc.py` checks it against the dictionary and both samples |

Samples (ADR 0011, committed under `test/data/committed/idoc/samples/`, MANIFEST source `idoc`):

| id | File | Licence | What it is |
|---|---|---|---|
| X5 | `samples/blueseer/ACME_IDOC_INVOIC02out.txt` (SHA-256 `cffa28d1…4b72`), with `samples/blueseer/LICENSE`, from blueseerERP/blueseer at `17a891d1857df02f868f64ae8fc769531beff47a` (`sf/edi/sampledata/`) | MIT | A real SD billing output (direction 1, DOCREL 750, CIMTYP `ZINVOIC02_EXT`), an excerpt: SEGNUM gaps, 2 of 11 items, lines do not add up to the totals. USD, US jurisdiction tax. Hand-read values: `samples/blueseer/HAND-READ.md` |
| X9 | `samples/blueseer/ACME_IDOC_ORDERS05.txt` (SHA-256 `574f5fa3…0135`), same repository, commit and licence as X5 | MIT | A real ORDERS05 (MESTYP ORDERS, 1 control and 24 data records): the IDoc that is not an invoice (test/sql/invoic02_read_mistakes.test, status `not_an_invoice`) |
| S1 | `samples/synthetic/invoic02_de_sd_billing.idoc` (SHA-256 `978fae82…71c8`) | written for erpl_edi | **SYNTHETIC** (ADR 0011 decision 14): a German SD billing INVOIC02 hand-made from X5's record sequence, EUR, VAT 19 % and 7 %, RS/AG/RE/WE, E1EDK28 IBAN, consistent totals (arithmetic in `samples/synthetic/README.md`). Written by `scripts/gen_invoic02_de_sample.py`; `sap_idoc_validate` returns no rows. A real German SD billing IDoc replaces it when one exists |

Hostile IDoc files (`test/data/hostile/idoc/`, written by `scripts/gen_hostile_idoc.py` from X5; `--check` compares):
`short_500.idoc`, X5's first 500 bytes (too short to detect the framing: erpl_idoc's error), and
`blueseer_cut_3000.txt`, X5's first 3000 bytes (a file cut inside a record, which erpl_idoc reads without an error:
ADR 0011 decision 10).

`codegen/golden_idoc.py` is the independent slicer over these files (ADR 0011 step 1); the golden records of
`invoice_to_invoic02` before the ADR 0011 refactor are under `test/data/golden/invoic02_records/`
(`scripts/freeze_invoic02_golden.sh`).

**Correction 2026-12-12, `invoic02.structure.csv` column `hlevel`:** E1EDK01 2 → 1. The transcription
derived the level as "top segment = 2, child = parent + 1"; SAP stores a top segment that occurs once
(occmax 1) at level 1 and only repeating top segments at 2 (IDOCTYPE_CREATE refused level 2 for E1EDK01 on
a4h, message EA 762). E1EDK01 is the only top segment with occmax 1, so it is the only row that changed.
Verified for every segment in the real release-750 sample X5 (E2EDK01005 at HLEVEL 01, the other top
segments at 02, children at 03, E1EDPT2 at 04) and against a4h's ZINVOIC02 read with `sap_idoc_structure`
(all 29 levels equal). `sap_idoc_validate` could not catch this: it checks records against the same tree.

Known gaps (from the transcription notes): 132 baseline fields and the 8 added fields have no data
element; `mandatory` is false for every field by convention; E1IDOCENHANCEMENT's position and occmax in
INVOIC02 are unsourced; E1EDP01 REQ_SEG_LONG, STK_SEG_LONG, EXPECTED_VALUE and LIMIT_AMOUNT (later
versions) are left out; qualifiers.csv comes from a CRM snapshot, so a given ERP release may have more or
fewer fixed values.

| erpl_idoc v2.0.1 extension | community-extensions, latest (v2026.12.09 on 2026-12-11), via `make idoc_extension` | BSL (erpl_idoc) | test dependency only; not linked, not shipped | FETCH (build/erpl_idoc_ext) |
|---|---|---|---|---|

## Gaps
- VDA: nothing public.
- EDIFACT DELJIT/ENGDAT/ODETTE-genuine: only unlicensed (moss) or synthetic (apiome); ENGDAT none. RECADV: smooks only. DELFOR: apiome (synthetic) + unlicensed.
- X12 861, 856/860/862 valid ("pass") samples: none permissive; 810/850/855/830/997 covered by stupidedi.
- Peppol examples and pagero: no licence -> fetch only.
- FeRD official packages: no licence statement; MINIMUM/BASIC-WL now unsupported in 2.6 (keep via Mustang ZF252 copy).
- KSeF: no official ready-to-validate FA(3) sample invoice (templates with placeholders only).
- UNECE directories: terms unverified (403).
- Not done: SHA-256 per fixture, running validators against the candidate files, Docker image verification.
