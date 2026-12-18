#pragma once

// LLM extraction, the core part (ADR 0010 decision 3): endpoint validation, the output schema v1 in each provider's
// dialect, the prompt invoice-v2, the Gemini and OpenAI request bodies and the response -> edi::Invoice parser. No DuckDB headers, no sockets: the
// DuckDB layer (register_llm.cpp) owns secrets, HTTP and settings and hands bytes in and out.
//
// The response is hostile input (partly written by whoever wrote the PDF): it is bounded before parsing
// (kMaxResponseBytes), parsed under ParseContext limits (depth, nodes, decoded bytes), and only read as data against the
// allowlist. Hard failures are EdiError{kind = DiagKind::Llm, rule = "llm.*"}; values are never truncated.

#include "edi_core.hpp"
#include "edi_map_common.hpp"
#include "edi_model.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace edi {
namespace llm {

// ---- endpoints (decision 5, F10) ------------------------------------------------------------------------------------

enum class Provider { Gemini, OpenAi };

//! A canonical origin plus base path. `base_path` is "" or starts with '/' and has no trailing '/'.
struct Endpoint {
	std::string scheme; // "https" (official) or "http" (loopback only)
	std::string host;   // "generativelanguage.googleapis.com", "127.0.0.1", "[::1]"
	uint16_t port = 0;  // always explicit: 443 for https, the given port or 80 for http
	std::string base_path;
	bool loopback = false;
	//! "scheme://host:port": the key of the origin (the cache key of decision 15 adds base_path).
	std::string Origin() const;
	//! Origin() + base_path.
	std::string Base() const;
};

//! The fixed official origin of a provider.
Endpoint DefaultEndpoint(Provider provider);

//! Parses a secret's ENDPOINT. Accepted: the provider's own https origin (optionally ":443", no path), or
//! "http://" + a literal loopback IP (127.0.0.0/8 as a canonical dotted quad, or "[::1]") + optional ":port" +
//! optional base path. Everything else throws EdiError{Llm, "llm.config"}: other schemes, upper-case schemes or hosts,
//! userinfo, query, fragment, control characters, whitespace, host names other than the official one (localhost
//! too), trailing dots, 0.0.0.0, short or octal IPv4 forms (127.1, 0177.0.0.1), IPv4-mapped IPv6, percent-escapes,
//! "..". The message never quotes the input (it may hold a key pasted by mistake).
Endpoint ParseEndpoint(Provider provider, const std::string &text);

// ---- schema v1 (decision 11) ---------------------------------------------------------------------------------------

enum class ValueKind {
	Text,     // VARCHAR
	Decimal,  // DECIMAL: Decimal::Parse ("-1234.50"); anything else is map.value
	Date,     // DATE: "YYYY-MM-DD"
	Flag,     // BOOLEAN: "true" / "false"
	TextList, // VARCHAR[] (address lines)
	Kind,     // document_kind: not a model field
	Control   // other_taxes: "true" / "false", an answer about the document, not a model field
};

//! One allowlisted leaf of the invoice model, by its SQL path ("lines[].price.net"), with the description the schema
//! gives the model (from src/edi_model_catalog.cpp, the DuckDB-layer catalogue, shortened where it talks about SQL).
struct FieldSpec {
	const char *path;
	ValueKind kind;
	const char *description;
	//! Decimal only: the DECIMAL(width, scale) of the SQL column (src/edi_types.cpp). A value with more digits before
	//! the point is map.value in the core, before the confidence step (edi_value_check.hpp).
	int width = 0, scale = 0;
};

//! The allowlist of schema v1, in schema order. `document_kind` is first.
const std::vector<FieldSpec> &InvoiceFieldsV1();

//! "invoice-fields-v2".
extern const char *const kSchemaVersion;

//! The JSON Schema of the response in Gemini's dialect (type/properties/required/items/description only; every scalar
//! is a string, every property required, "" for not printed). Properties are in allowlist order; the bytes are
//! stable (no whitespace).
std::string GeminiResponseSchema();

//! The same schema (the same field table, the same tree, the same descriptions) in OpenAI's strict json_schema dialect
//! (Structured Outputs, https://developers.openai.com/api/docs/guides/structured-outputs): every object has
//! "additionalProperties":false and lists all its properties in "required"; a scalar leaf is
//! {"type":["string","null"]} (null or "" for not printed: both read as absent); a list is a non-null array. No
//! keyword outside type/properties/required/additionalProperties/items/description. Byte-stable, no whitespace.
std::string OpenAiResponseSchema();

// ---- prompt (decision 13) ------------------------------------------------------------------------------------------

//! "invoice-v2". Only the current version is kept; earlier ones are in the history.
extern const char *const kPromptVersion;
//! The embedded prompt text (src/edi/llm/prompts/invoice_v2.inc).
const std::string &Prompt();
//! Lower-case hex SHA-256 of what the version stands for: Prompt(), "\n", GeminiResponseSchema(), "\n",
//! OpenAiResponseSchema() (the schema descriptions are part of the prompt).
std::string PromptSha256();

// ---- requests ------------------------------------------------------------------------------------------------------

//! Standard base64 with '=' padding, no line breaks.
std::string Base64Encode(ByteView bytes);

//! The model a release pins per provider (llm_model overrides it).
extern const char *const kDefaultGeminiModel;
extern const char *const kDefaultOpenAiModel;
//! kDefaultGeminiModel or kDefaultOpenAiModel.
const char *DefaultModel(Provider provider);

//! A model id must match [A-Za-z0-9._-]{1,64} and not be "." or "..", else EdiError{Llm, "llm.config"} (the message
//! never quotes it). Every provider: Gemini puts it into the URL path, OpenAI into the body.
void CheckModelId(const std::string &model);

//! The path of the generateContent call: "/v1beta/models/<model>:generateContent" (CheckModelId first).
std::string GeminiPath(const std::string &model);

//! The JSON body of generateContent: the prompt as systemInstruction, the PDF as inline_data in the user turn,
//! temperature 0, JSON output against `schema`. Fixed key order, no whitespace: identical bytes on every platform for
//! the same input. Strings are made valid UTF-8 first.
std::string GeminiRequestBody(ByteView pdf, const std::string &prompt, const std::string &schema);

//! The JSON body of generateContent for llm_input := 'images' (decision 6): the prompt as systemInstruction; in the user
//! turn one inline_data image/png part per page (in page order), then, when any page has text, the text layer as
//! marked data (one text part: a fixed sentence, then a JSON array with one string per page), then the instruction;
//! the same generationConfig as GeminiRequestBody. Nothing else of the PDF. Fixed bytes for the same input. No pages
//! is EdiError{Llm, "internal"} (a caller's bug).
std::string GeminiImagesRequestBody(const std::vector<std::string> &pngs, const std::vector<std::string> &page_texts,
                                    const std::string &prompt, const std::string &schema);

//! The path of OpenAI's Responses API: "/v1/responses".
const char *OpenAiPath();

//! The JSON body of POST /v1/responses (https://developers.openai.com/api/reference/resources/responses/methods/create)
//! for the whole PDF: {"model", "instructions": prompt, "input": [one user message: an input_file part (filename
//! "document.pdf", never the user's file name; file_data a data:application/pdf;base64 URL), then the instruction as
//! input_text], "text": {"format": {"type":"json_schema","name":"invoice","strict":true,"schema"}}, "store":false}.
//! No temperature: GPT-6 models refuse it unless reasoning effort is "none", and the default model reasons; no tools.
//! Fixed key order, no whitespace; CheckModelId(model) first.
std::string OpenAiRequestBody(const std::string &model, ByteView pdf, const std::string &prompt,
                              const std::string &schema);

//! The same for llm_input := 'images': one input_image part per page (image_url a data:image/png;base64 URL, detail
//! "high"), in page order; then, when any page has text, the text layer as marked data in one input_text part (the
//! same sentence and JSON array of page strings as GeminiImagesRequestBody); then the instruction. No pages is
//! EdiError{Llm, "internal"}.
std::string OpenAiImagesRequestBody(const std::string &model, const std::vector<std::string> &pngs,
                                    const std::vector<std::string> &page_texts, const std::string &prompt,
                                    const std::string &schema);

// ---- JSON ----------------------------------------------------------------------------------------------------------

//! A parsed JSON value. Strings are valid UTF-8 (lone surrogates and invalid bytes become U+FFFD); numbers keep their
//! literal text; object members keep their order.
struct JsonValue {
	enum Type { Null, Bool, Number, String, Array, Object };
	Type type = Null;
	bool flag = false;
	std::string text; // String: the decoded string; Number: the literal
	std::vector<JsonValue> items;
	std::vector<std::pair<std::string, JsonValue>> members;
	//! The member `key` of an object, or nullptr.
	const JsonValue *Get(const char *key) const;
};

//! Strict RFC 8259 JSON (one value, surrounding whitespace only), bounded by ctx: CheckDepth per nesting level, a node
//! per value (ChargeNodes), CheckCancel every 4096 values. Not JSON is EdiError{Llm, "llm.schema"}; a key that
//! appears twice in one object too (no silent "last one wins").
JsonValue ParseJson(ByteView text, ParseContext &ctx);

// ---- response ------------------------------------------------------------------------------------------------------

//! Wire cap for one response body (decision 3): checked before any parsing.
constexpr uint64_t kMaxResponseBytes = 8ull << 20;
//! Longest value accepted for a Text field, and for Decimal/Date/Flag/Kind fields; longer is llm.schema (never cut).
constexpr size_t kMaxTextValue = 2000;
constexpr size_t kMaxCodeValue = 64;
//! At most this many elements in one list (lines, vat_breakdown, ...); more is llm.schema.
constexpr size_t kMaxListItems = 10000;

struct Extraction {
	Invoice invoice;
	std::string document_kind; // "invoice", "credit_note", "other" or "" (as returned, trimmed)
	//! other_taxes: the totals include a tax other than VAT (also when the answer is neither "true" nor "false"); the
	//! total with tax and the amount due are then not checked.
	bool other_taxes = false;
	//! map.value (a value that does not convert: the field stays empty), llm.schema infos (unknown keys dropped),
	//! map.totals / map.totals_unchecked (CheckTotals).
	std::vector<Diagnostic> warnings;
	//! Every non-empty value as the model returned it (trimmed), keyed by its map.value location with 1-based
	//! indexes: "totals.payable", "lines[3].price.net", "seller.address.lines[2]". Input to the confidence step.
	std::map<std::string, std::string> raw;
	//! Values the answer did not give but that follow from it (llm.derived), keyed like raw, with the raw keys they
	//! follow from: their confidence is the lowest of those. Today only totals.tax = 0 of a 0 % invoice.
	std::map<std::string, std::vector<std::string>> derived;
};

//! The model's JSON object (the schema above) -> an Extraction. `text` is the JSON text itself (provider-neutral).
//! Throws EdiError{Llm, "llm.schema"} for text that is not one JSON object, a structural mismatch (an object or list
//! where a value belongs or the reverse), an over-long value or list; limit.* from ctx for depth and nodes.
//! Unknown keys are dropped with an info llm.schema. Runs CheckTotals; never CompleteInvoice.
Extraction ParseInvoiceJson(ByteView text, ParseContext &ctx);

//! A whole generateContent response body -> an Extraction. Before parsing: more than kMaxResponseBytes is
//! llm.limit. promptFeedback.blockReason or a safety-type finishReason is llm.refused; MAX_TOKENS is llm.truncated;
//! a body that is not the generateContent shape, has no candidate text, or whose text is not schema JSON is
//! llm.schema. Parts marked "thought" are skipped; the text parts of the first candidate are joined.
Extraction ParseGeminiResponse(ByteView body, ParseContext &ctx);

//! A whole Responses API body (https://developers.openai.com/api/docs/guides/structured-outputs, "handle incomplete or
//! refused responses") -> an Extraction, with the caps and rules of ParseGeminiResponse. status "incomplete":
//! incomplete_details.reason "content_filter" is llm.refused, any other reason (max_output_tokens, ...) llm.truncated;
//! status "failed" is llm.http; another status that is not "completed" is llm.schema. A content item of type
//! "refusal" in an output message is llm.refused (its text is never quoted). The output_text parts of the "message"
//! items are joined (reasoning items are skipped); none is llm.schema.
Extraction ParseOpenAiResponse(ByteView body, ParseContext &ctx);

//! ParseGeminiResponse or ParseOpenAiResponse. Both require document_kind to be invoice, credit_note or other (else
//! llm.schema: an empty or kind-less answer never becomes an 'extracted' row); ParseInvoiceJson alone does not.
Extraction ParseResponse(Provider provider, ByteView body, ParseContext &ctx);

//! What an error body (non-2xx) may tell, by fixed words only. Gemini: `code` is a google.rpc status word
//! (error.status), `key_invalid` from a detail with reason API_KEY_INVALID. OpenAI: `code` is error.code (else
//! error.type) when it is a known word (invalid_api_key, insufficient_quota, rate_limit_exceeded, ...), `key_invalid`
//! for invalid_api_key, `quota` for a billing refusal that a retry cannot cure (type or code insufficient_quota,
//! credit_balance_exhausted, project_spend_limit_exceeded, organization_spend_limit_exceeded). Gemini `quota`: code
//! 402 or payment_required (Prepay credit depleted), or a message naming the project's spending cap or Prepay credit
//! (the spending-cap 429 is RESOURCE_EXHAUSTED like a rate limit; only its message differs). Never throws; an
//! unknown or unparsable body gives an empty `code`.
struct ProviderError {
	std::string code;
	bool key_invalid = false;
	bool quota = false;
};
ProviderError ParseErrorBody(Provider provider, ByteView body);

//! The totals checker of edi_map_common on an LLM invoice: findings as Diagnostics (kind Mapping), location "totals"
//! for the three document relationships, then the per-row VAT relation of CheckVatRows (LLM path only), location
//! "vat_breakdown[N]" (1-based). ParseInvoiceJson calls it; exposed for the confidence step.
//! The tax the LLM rows' totals check uses: StatedOrSummedTax, or not known (the total with tax and the amount due are
//! not checked) when the answer says the totals include a tax other than VAT (other_taxes).
TaxForCheck TaxForTotals(const Invoice &invoice, bool other_taxes);
//! The LLM rows' totals check: the shared checker with TotalsSigns::Magnitudes (prompt invoice-v2) and TaxForTotals,
//! then the per-row VAT relation.
void CheckTotals(const Invoice &invoice, std::vector<Diagnostic> &out, bool other_taxes = false);

} // namespace llm
} // namespace edi
