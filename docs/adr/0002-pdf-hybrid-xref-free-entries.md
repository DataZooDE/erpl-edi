# ADR 0002: hybrid-reference PDFs: /XRefStm overrides free entries of the same table

Status: accepted, 2026-12-11 (crew finding F8).

## Context
A hybrid-reference PDF has a classic xref table plus an `/XRefStm` cross-reference stream for
objects in object streams. Writers that target old readers mark those objects free (`f`) in the
classic table. qpdf 12.4.2 keeps the free entry: in `hybrid_xref.pdf` it finds no attachments.
It does fill gaps (objects without a table entry), as in `hybrid_gap.pdf`.

## Decision
erpl_edi lets an `/XRefStm` entry replace a *free* entry of the same table section (never an
entry of a newer section). The embedded invoice in such a file is read rather than silently
lost. This deliberately diverges from qpdf; both cases are fixtures (`hybrid_xref.pdf`,
`hybrid_gap.pdf`) in `test/sql/hostile.test` and `test/cpp/test_pdf.cpp`.

## Consequences
A crafted file can expose an object that a table-only reader treats as deleted. That object is
still parsed under every limit; the outcome is at worst an invoice read that qpdf would not show.
