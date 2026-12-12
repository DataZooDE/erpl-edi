#pragma once

// PDF/A-3 attachment extraction (S-8 decision: C++ over zlib, behind this interface).
// Reads the document catalogue: /Names /EmbeddedFiles name tree and the /AF array,
// decompresses /EF /F streams (FlateDecode only), and reads the XMP metadata stream.
// Hardened: every object, nesting level and decoded byte is charged to the
// ParseContext; reference cycles are detected; encrypted PDFs are refused.

#include "edi_core.hpp"

#include <functional>
#include <string>
#include <vector>

namespace edi {

struct PdfAttachment {
	std::string name;         // file name from the filespec (/UF preferred over /F), UTF-8
	std::string mime;         // /Subtype of the embedded file stream, e.g. "text/xml" (decoded from "#2F")
	std::string relationship; // /AFRelationship, e.g. "Alternative", "Data", "Source"; "" if absent
	std::string description;  // /Desc, UTF-8; "" if absent
	std::string content;      // decoded bytes ("" when !decoded)
	bool decoded = false;     // false: skipped by a decode_if selector, or decoding failed (see decode_error)
	std::string decode_error; // "[rule] message" when decoding this attachment failed on its own; "" otherwise
};

struct PdfInfo {
	bool is_pdf = false;
	std::string version;              // from the header, e.g. "1.7"
	std::vector<PdfAttachment> attachments;
	std::string xmp;                  // raw XMP packet (UTF-8), "" if none
	// Factur-X/ZUGFeRD XMP extension properties, "" if absent:
	std::string fx_document_type;     // fx:DocumentType, e.g. "INVOICE"
	std::string fx_document_file_name;
	std::string fx_version;           // fx:Version, e.g. "1.0", "2p0"
	std::string fx_conformance_level; // fx:ConformanceLevel, e.g. "EN 16931", "BASIC WL"
	//! Objects a hybrid-reference file lists as free in its table but as in use in the same section's
	//! /XRefStm; the stream wins (ADR 0002), and readers that ignore /XRefStm see a different file.
	uint32_t hybrid_overrides = 0;
	//! The trailer/startxref/xref could not be used and the objects were recovered by scanning the bytes
	//! (typically a truncated download). `damaged_reason` is a short plain-English clause, no trailing dot.
	bool damaged = false;
	std::string damaged_reason;
};

//! Attachment selection for ReadPdf. All callbacks see metadata only (content empty, decoded false).
struct PdfSelection {
	//! Decode this attachment? (null: all)
	std::function<bool(const PdfAttachment &meta)> decode_if;
	//! Decode order: lower first, ties in document order (null: document order).
	std::function<int(const PdfAttachment &meta)> rank;
};

//! True if the bytes start with "%PDF-" (after at most 1024 bytes of junk, as readers allow).
bool LooksLikePdf(ByteView bytes);

//! Parse the PDF structure and extract attachments + XMP. Throws EdiError
//! (kind Pdf for malformed/encrypted files, Limit for limit hits).
//! Decoding one attachment can fail on its own (corrupt/unsupported filter, over the remaining decoded
//! budget): that attachment gets decoded=false + decode_error ("[rule] message"), its partial output is
//! not charged, and the others are still read. Cancellation, limit.work/depth/nodes/input_bytes,
//! encryption and structural errors still throw.
PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx);

//! Same, but only attachments for which `decode_if(meta)` returns true are decompressed. The selector sees
//! name/mime/relationship/description (content empty, decoded false); skipped attachments keep empty
//! content and decoded == false and cost no decoded-byte budget. ReadPdf(bytes, ctx) decodes all.
PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx, const std::function<bool(const PdfAttachment &meta)> &decode_if);

//! Same with a decode order (see PdfSelection). attachments stay in document order.
PdfInfo ReadPdf(ByteView bytes, ParseContext &ctx, const PdfSelection &selection);

} // namespace edi
