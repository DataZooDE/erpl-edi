# LLM test-set fixtures (ADR 0010)

- `invoice_EN16931-stripped.pdf`: `../akretion/pdf/invoice_EN16931.pdf` (Factur-X EN 16931, from the akretion
  factur-x library, see `../akretion/LICENSE.txt`) with its embedded e-invoice removed, so it reads as a plain PDF
  (`format = 'none'`, `status = 'unrecognised'`, warning `read.not_an_invoice`). Same licence as the source: the
  BSD-style licence in `../akretion/LICENSE.txt`, copyright 2016-2023 Alexis de Lattre.
  - Made with the dev-only tool `rust/erpl-edi-llmtools` (`make llmtools`):
    `rust/target/release/erpl-edi-llmtools strip test/data/committed/akretion/pdf/invoice_EN16931.pdf test/data/committed/llm/invoice_EN16931-stripped.pdf`
  - Removed: the `factur-x.xml` file spec and its embedded stream, its entry in `/Names /EmbeddedFiles` and in the
    catalog `/AF` array, and the Factur-X PDF/A extension schema and `fx:` properties from the XMP metadata (now an
    empty `rdf:Bag`; the stream is written unfiltered). Kept unchanged: the page, fonts, text, the `/Info` dictionary,
    the other XMP properties (title and description name the invoice number, as the page does) and the second
    attachment `Bon_de_livraison.pdf` (a delivery note PDF).
  - Reproducible: `/ID` is the SHA-256 of the source file, so the same input gives the same bytes;
    `scripts/llmtools_check.sh` (`make llmtools_check`) fails when a fresh strip differs from this file.
  - SHA-256 `abe4b2ff0d62029d0000399f50bd310b1425dfa7493a9b71b026ca080ae78daf` (source
    `e340194b514ed7d01dfc7dca60ddc81bbee718756e29830dda227d65fe6de7f0`).

Stripped copies of the external fixtures (`test/data/external/**`) are not committed; make them locally with the
same command.
