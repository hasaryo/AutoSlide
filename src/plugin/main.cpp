// SPDX-License-Identifier: GPL-3.0-or-later
#include "Lifecycle.h"
#include "Settings.h"

namespace
{
	bool SetupLog()
	{
		auto path = logs::log_directory();
		if (!path) {
			return false;
		}

		*path /= "AutoSlide.log";

		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
		auto logger = std::make_shared<spdlog::logger>("global", std::move(sink));

		logger->set_level(spdlog::level::info);
		logger->flush_on(spdlog::level::info);
		logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");

		spdlog::set_default_logger(std::move(logger));
		return true;
	}

	void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg || !AutoSlide::Settings::IsEnabled()) {
			return;
		}

		switch (a_msg->type) {
		case SKSE::MessagingInterface::kPostPostLoad:
			AutoSlide::Lifecycle::OnPostPostLoad();
			break;
		case SKSE::MessagingInterface::kDataLoaded:
			AutoSlide::Lifecycle::OnDataLoaded();
			break;
		case SKSE::MessagingInterface::kPreLoadGame:
			AutoSlide::Lifecycle::OnPreLoadGame();
			break;
		case SKSE::MessagingInterface::kNewGame:
			AutoSlide::Lifecycle::OnNewGame();
			break;
		case SKSE::MessagingInterface::kPostLoadGame:
			AutoSlide::Lifecycle::OnPostLoadGame();
			break;
		default:
			break;
		}
	}
}

SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse, SKSE::InitInfo{ .log = false });

	if (!SetupLog()) {
		return false;
	}

	const auto runtimeVer = REL::Module::get().version();
	logs::info(
		"{} v{} loaded | Skyrim runtime v{}",
		SKSE::GetPluginName(),
		SKSE::GetPluginVersion().string("."),
		runtimeVer.string("."));

	AutoSlide::Settings::Load();
	if (AutoSlide::Settings::DebugLogging()) {
		spdlog::set_level(spdlog::level::debug);
		spdlog::flush_on(spdlog::level::debug);
	}

	if (!AutoSlide::Settings::IsEnabled()) {
		logs::info("AutoSlide is disabled in AutoSlide.ini (bEnabled=false)");
		return true;
	}

	if (const auto* messaging = SKSE::GetMessagingInterface()) {
		if (!messaging->RegisterListener(OnSKSEMessage)) {
			logs::error("Failed to register SKSE messaging listener");
			return false;
		}
	} else {
		logs::error("SKSE::GetMessagingInterface() returned null");
		return false;
	}

	AutoSlide::Lifecycle::StartEarlyPass();
	return true;
}
