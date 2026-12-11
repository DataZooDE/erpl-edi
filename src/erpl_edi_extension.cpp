#define DUCKDB_EXTENSION_MAIN

#include "erpl_edi_extension.hpp"
#include "erpl_edi_banner.hpp"
#include "erpl_edi_functions.hpp"
#include "duckdb.hpp"
#include "duckdb/main/config.hpp"

#include "telemetry.hpp"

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

static void RegisterConfiguration(DatabaseInstance &instance) {
	auto &config = DBConfig::GetConfig(instance);
	config.AddExtensionOption("erpl_telemetry_enabled",
	                          "Enable anonymous ERPL telemetry (opt-out); see https://erpl.io/telemetry.",
	                          LogicalTypeId::BOOLEAN, Value(true), OnTelemetryEnabled);
	config.AddExtensionOption("erpl_telemetry_key", "PostHog project key for ERPL telemetry.",
	                          LogicalTypeId::VARCHAR, Value(ERPL_TELEMETRY_KEY), OnTelemetryKey);
}

static void LoadInternal(ExtensionLoader &loader) {
	loader.SetDescription("E-invoices (ZUGFeRD/Factur-X, XRechnung, Peppol, KSeF) and EDI (EDIFACT, X12, VDA) "
	                      "as tables: read, validate and write business documents in SQL.");

	PostHogTelemetry::Instance().SetAPIKey(ERPL_TELEMETRY_KEY);
	PostHogTelemetry::Instance().SetProduct("erpl_edi", ERPL_EDI_VERSION_STRING, "oss");
	PostHogTelemetry::Instance().AssociateGroup("deployment", PostHogTelemetry::GetDistinctId());
	PostHogTelemetry::Instance().CaptureExtensionLoad("erpl_edi", ERPL_EDI_VERSION_STRING);
	RegisterConfiguration(loader.GetDatabaseInstance());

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
