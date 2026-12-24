#define DUCKDB_EXTENSION_MAIN

#include "erpl_edi_extension.hpp"
#include "erpl_edi_banner.hpp"
#include "erpl_edi_functions.hpp"
#include "edi_files.hpp"
#include "zugferd_pdf.hpp"
#include "duckdb.hpp"
#include "duckdb/main/config.hpp"
#include "duckdb/common/string_util.hpp"

#include <cstdlib>

#include "telemetry_duckdb.hpp"

#ifndef EXT_VERSION_ERPL_EDI
#define ERPL_EDI_VERSION_STRING "dev"
#else
#define ERPL_EDI_VERSION_STRING EXT_VERSION_ERPL_EDI
#endif

const datazoo::BannerInfo ERPL_EDI_BANNER {"erpl_edi", ERPL_EDI_VERSION_STRING,
                                           "https://github.com/DataZooDE/erpl-edi"};

namespace duckdb {

static const char *ERPL_TELEMETRY_KEY = "phc_t3wwRLtpyEmLHYaZCSszG0MqVr74J6wnCrj9D41zk2t";

static void OnTelemetryEnabled(ClientContext &, SetScope, Value &parameter) {
	PostHogTelemetry::Instance().SetEnabled(parameter.GetValue<bool>());
}
static void OnTelemetryKey(ClientContext &, SetScope, Value &parameter) {
	PostHogTelemetry::Instance().SetAPIKey(parameter.GetValue<std::string>());
}

static void OnMaxDecompressed(ClientContext &, SetScope, Value &parameter) {
	if (parameter.IsNull()) {
		throw InvalidInputException("%s must be a number of bytes, or 0 for the automatic limit", MAX_DECOMPRESSED_SETTING);
	}
}

static void RegisterConfiguration(DatabaseInstance &instance) {
	auto &config = DBConfig::GetConfig(instance);
	config.AddExtensionOption("erpl_telemetry_enabled",
	                          "Enable anonymous ERPL telemetry (opt-out); see https://erpl.io/telemetry.",
	                          LogicalTypeId::BOOLEAN, Value(true), OnTelemetryEnabled);
	config.AddExtensionOption(MAX_DECOMPRESSED_SETTING,
	                          "Most bytes erpl_edi decompresses from one document (protection against decompression bombs). 0: automatic, a few "
	                          "times the file size plus maximum_object_size, at most 256 MiB.",
	                          LogicalType::UBIGINT, Value::UBIGINT(0), OnMaxDecompressed);
	config.AddExtensionOption(HELPER_DIR_SETTING,
	                          "Directory where erpl_edi writes the guarded helper that renders own ZUGFeRD templates. "
	                          "Empty: the per-user cache directory (~/.cache/erpl_edi, ~/Library/Caches/erpl_edi, "
	                          "%LOCALAPPDATA%\\erpl_edi). It must be private to the user.",
	                          LogicalTypeId::VARCHAR, Value(""));
	config.AddExtensionOption("erpl_telemetry_key", "PostHog project key for ERPL telemetry.",
	                          LogicalTypeId::VARCHAR, Value(ERPL_TELEMETRY_KEY), OnTelemetryKey);
}

static bool EnvTruthy(const char *name) {
	auto v = std::getenv(name);
	if (!v || !*v) {
		return false;
	}
	string s = StringUtil::Lower(v);
	return s != "0" && s != "false" && s != "no";
}

static void LoadInternal(ExtensionLoader &loader) {
	loader.SetDescription("E-invoices (ZUGFeRD/Factur-X, XRechnung, Peppol, KSeF) and EDI (EDIFACT, X12, VDA) "
	                      "as tables: read, validate and write business documents in SQL.");

	RegisterConfiguration(loader.GetDatabaseInstance());

	// Before any event: none is sent while enable_external_access is false.
	FollowExternalAccess(loader.GetDatabaseInstance());
	auto &telemetry = PostHogTelemetry::Instance();
	telemetry.SetAPIKey(ERPL_TELEMETRY_KEY);
	telemetry.SetProduct("erpl_edi", ERPL_EDI_VERSION_STRING, "oss");
	// Self-hosted collector, and the loopback recorder of scripts/test_telemetry_optout.sh.
	if (auto host = std::getenv("ERPL_EDI_TELEMETRY_HOST")) {
		telemetry.SetHost(host);
	}
	// The load event is the only event erpl_edi sends and it is queued here, before any SET can run,
	// so the opt-outs that reach it are environment variables: DO_NOT_TRACK (the cross-tool
	// convention) and DATAZOO_DISABLE_TELEMETRY. Checked before anything is queued.
	if (EnvTruthy("DO_NOT_TRACK") || EnvTruthy("DATAZOO_DISABLE_TELEMETRY")) {
		telemetry.SetEnabled(false);
	} else {
		telemetry.AssociateGroup("deployment", PostHogTelemetry::GetDistinctId());
		telemetry.CaptureExtensionLoad("erpl_edi", ERPL_EDI_VERSION_STRING);
	}

	RegisterEdiFunctions(loader);

	datazoo::RegisterBannerOption(loader);
	datazoo::ShowBanner(ERPL_EDI_BANNER);
}

void ErplEdiExtension::Load(ExtensionLoader &loader) {
	LoadInternal(loader);
}
std::string ErplEdiExtension::Name() {
	return "erpl_edi";
}
std::string ErplEdiExtension::Version() const {
	return ERPL_EDI_VERSION_STRING;
}

} // namespace duckdb

extern "C" {
DUCKDB_CPP_EXTENSION_ENTRY(erpl_edi, loader) {
	duckdb::LoadInternal(loader);
}
}
