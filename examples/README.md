# Examples

One runnable script per task. Each starts with the situation it is written for, shows its results, and ends with
checks that `make examples` runs (`scripts/run_examples.sh -v` shows the results too). Run one from a checkout of this
repository, with erpl_edi installed (see the [README](../README.md#install)):

```text
duckdb -unsigned -cmd "LOAD erpl_edi" < examples/01_ap_inbox.sql
```

| Example | You want to | Guide |
|---|---|---|
| [01_ap_inbox.sql](01_ap_inbox.sql) | read a mixed inbox of ZUGFeRD PDFs, CII and UBL into one table and check the totals | [01](../docs/guides/01-reading-an-inbox.md) |
| [02_validation.sql](02_validation.sql) | check files against their XML schema before they enter the books | [02](../docs/guides/02-validation.md) |
| [03_daily_inbox_job.sql](03_daily_inbox_job.sql) | run a daily job over an inbox folder: new files only, broken files as rows | [01](../docs/guides/01-reading-an-inbox.md#6-the-daily-job) |
| [04_invoic02_mapping.sql](04_invoic02_mapping.sql) | map invoices to SAP INVOIC02 fields with your own mapping table | [04](../docs/guides/04-invoices-to-sap-idocs.md) |
| [05_billing_to_xrechnung.sql](05_billing_to_xrechnung.sql) | write XRechnung files from ERP billing tables | [05](../docs/guides/05-writing-invoices.md) |
| [06_edi_inbox.sql](06_edi_inbox.sql) | read EDIFACT INVOIC and X12 810 next to an XRechnung | [06](../docs/guides/06-edi.md) |
| [07_billing_to_zugferd.sql](07_billing_to_zugferd.sql) | write ZUGFeRD PDF invoices | [07](../docs/guides/07-zugferd-pdf.md) |
| [08_billing_to_edi.sql](08_billing_to_edi.sql) | write EDIFACT INVOIC and X12 810 interchanges with control numbers | [06](../docs/guides/06-edi.md#write-edifact-and-x12) |
| [09_asn_and_forecast.sql](09_asn_and_forecast.sql) | read ASNs, order confirmations and an 830 forecast as weekly demand | [08](../docs/guides/08-orders-and-despatch.md) |
| [10_billing_to_ksef.sql](10_billing_to_ksef.sql) | write Polish KSeF FA(3) invoices, corrections included | [09](../docs/guides/09-ksef.md#5-writing-fa3) |
| [11_order_to_asn.sql](11_order_to_asn.sql) | follow one purchase order through its confirmation and despatch advice, with the open quantity per line | [08](../docs/guides/08-orders-and-despatch.md) |
| [12_ksef_login.sql](12_ksef_login.sql) | sign the KSeF login request, verify it, and see what a changed request gives | [09](../docs/guides/09-ksef.md#6-the-ksef-login-xades) |
| [13_invoices_to_idoc_file.sql](13_invoices_to_idoc_file.sql) | write an INVOIC02 IDoc file from invoices with erpl_idoc, and read it back | [04](../docs/guides/04-invoices-to-sap-idocs.md#4-records-validation-and-the-file) |
| [14_sap_billing_to_xrechnung.sql](14_sap_billing_to_xrechnung.sql) | turn SAP's INVOIC02 billing IDocs into XRechnung files, completed from master data and checked | [04](../docs/guides/04-invoices-to-sap-idocs.md#sap-billing-to-xrechnung) |
| [15_llm_fallback.sql](15_llm_fallback.sql) | read a PDF without XML with an LLM, store the result, read only new files; prints SKIP without a secret | [10](../docs/guides/10-llm-extraction.md) |
| [16_partner_rules.sql](16_partner_rules.sql) | correct what a partner means differently, with rules in plain SQL, and check the rules | [06](../docs/guides/06-edi.md#partner-rules) |
