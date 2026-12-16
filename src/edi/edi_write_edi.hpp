#pragma once
// Writing an invoice as EDIFACT INVOIC (D96A, D01B) or X12 810 (004010, 005010): ADR 0006, decisions 11-18.
//
// A writer turns one completed invoice (edi_complete ran first) into one interchange with one message, as the bytes
// that are sent: ISO 8859-1 for EDIFACT (UNOC), ASCII for X12. What the message cannot carry is a Write diagnostic,
// never a silent change: a character outside the repertoire (write.value), a value too long (write.value for codes and
// numbers, write.not_carried for text), content without a place (write.not_carried). Routing metadata without meaning
// in EDI (specification_id, business_process, electronic addresses) is an Info note. No DuckDB.

#include "edi_core.hpp"
#include "edi_model.hpp"

#include <set>
#include <utility>
#include <string>
#include <vector>

namespace edi {

enum class EdiTarget { Edifact, X12 };

//! The interchange around the message. It comes from COPY options, never from the row (decision 10).
struct EdiWriteEnvelope {
	std::string sender, sender_scheme;     // UNB S002 0004:0007 / ISA06, ISA05
	std::string receiver, receiver_scheme; // UNB S003 0010:0007 / ISA08, ISA07
	std::string control;                   // UNB 0020 / ISA13 = GS06 (digits)
	std::string version;                   // D96A | D01B | 004010 | 005010; empty = the target's default
	std::string date;                      // CCYYMMDD, local time of the sender (no zone on the wire)
	std::string time;                      // HHMM, local time
	bool test = false;                     // UNB 0035 1 / ISA15 T
	bool acknowledgement = false;          // UNB 0031 1 (CONTRL) / ISA14 1 (TA1, 997 by agreement)
	std::string group_sender, group_receiver; // X12 GS02, GS03 (application ids); empty = sender, receiver
};

//! The default version of a target: D96A, 004010.
const char *DefaultEdiVersion(EdiTarget target);
//! The versions a target offers, as a user reads them: "'D96A' or 'D01B'".
const char *EdiVersions(EdiTarget target);

//! The problems of an envelope (decisions 11, 12), each naming its option: empty when it can be written.
std::vector<std::string> CheckEnvelope(EdiTarget target, const EdiWriteEnvelope &env);
//! Whether `control` can be an EDIFACT interchange reference (UNB 0020) or an X12 control number (ISA13).
bool IsControlNumber(EdiTarget target, const std::string &control);

struct EdiWritten {
	std::string payload;              // the interchange as sent; empty when a problem is an error
	std::vector<Diagnostic> problems; // Write diagnostics, in the order found
	std::vector<std::string> dropped; // model paths left out or cut (only under allow_lossy)
	std::set<std::string> carried;    // model paths the interchange carries as given: what the self-check compares
	std::vector<std::pair<std::string, std::string>> moved; // list entries that read back at another index
	std::set<std::string> derived; // paths the reader derives (sums, defaults): compared when it fills them
	std::set<std::string> numeric; // carried numbers, compared by value; every other value is compared as text
};

//! Serialises a completed invoice. `env` must have passed CheckEnvelope.
EdiWritten WriteEdifact(const Invoice &inv, const EdiWriteEnvelope &env, bool allow_lossy);
EdiWritten WriteX12(const Invoice &inv, const EdiWriteEnvelope &env, bool allow_lossy);

//! Decision 17: reads the interchange back with the E1a reader (tokeniser, structure check, mapping) and compares every
//! carried path with the invoice it was written from. Each difference, and each warning of the reader, is a
//! write.internal error: a bug of the writer, never of the data.
std::vector<Diagnostic> SelfCheckEdi(EdiTarget target, const Invoice &completed, const EdiWritten &written);

// ---- closed maps, shared with the reader (edi_map_edi.cpp); "" when the table has no entry ------------------------

//! UN/ECE Rec 20 unit → X12 355 (C62 → EA, HUR → HR, …), and back.
std::string X12UnitFor(const std::string &rec20);
std::string Rec20ForX12Unit(const std::string &x12);
//! ISO 6523 ICD scheme of a party id → EDIFACT C082 3055 (0088 → 9, 0060 → 16) / X12 N103 (0088 → UL, 0060 → 1).
std::string EdifactAgencyFor(const std::string &icd);
std::string X12IdQualifierFor(const std::string &icd);

} // namespace edi
