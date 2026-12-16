// SPDX-License-Identifier: GPL-3.0-or-later
#include "Settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <mutex>
#include <thread>

namespace AutoSlide::Settings
{
	namespace
	{
		constexpr const char* kIniPath = "Data/SKSE/Plugins/AutoSlide.ini";

		struct ConfigData
		{
			bool enabled = true;
			std::string preset = "auto";
			std::string bodySlidePath;
			std::string outputMod = "AutoSlide Output";
			std::string outputPath;
			bool buildBody = true;
			bool buildTriMorphs = true;
			bool buildWorldModels = true;
			bool buildUnreferenced = false;
			bool overrideUnmorphedBsa = true;
			LooseFilePolicy looseFilePolicy = LooseFilePolicy::All;
			std::uint32_t threads = 0;
			float gateTimeoutSec = 120.0f;
			bool showProgressWindow = true;
			float progressWindowDelaySec = 2.0f;
			bool refreshLoadedActors = true;
			std::vector<std::string> alwaysBuildGlobs;
			std::vector<std::string> neverBuild;
			bool debugLogging = false;
			bool autoConform = true;
			bool autoConformBsa = true;
			ConformOptions conformOptions;
			std::unordered_map<std::string, std::string> outputChoices;
		};

		std::mutex g_mutex;
		ConfigData g_cfg;

		std::string_view Trim(std::string_view sv) noexcept
		{
			constexpr std::string_view ws = " \t\r\n";
			const auto first = sv.find_first_not_of(ws);
			if (first == std::string_view::npos) {
				return {};
			}
			const auto last = sv.find_last_not_of(ws);
			return sv.substr(first, last - first + 1);
		}

		std::string ToLowerAscii(std::string_view sv)
		{
			std::string out(sv);
			for (char& ch : out) {
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			}
			return out;
		}

		std::string_view StripComment(std::string_view line) noexcept
		{
			const auto semi = line.find(';');
			const auto hash = line.find('#');
			const auto cut = (std::min)(semi, hash);
			return cut == std::string_view::npos ? line : line.substr(0, cut);
		}

		bool TryParseBool(std::string_view val, bool& out) noexcept
		{
			const auto lower = ToLowerAscii(val);
			if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
				out = true;
				return true;
			}
			if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
				out = false;
				return true;
			}
			return false;
		}

		std::vector<std::string> ParseCommaList(std::string_view val)
		{
			std::vector<std::string> out;
			std::size_t start = 0;
			while (start <= val.size()) {
				const auto comma = val.find(',', start);
				const auto part = comma == std::string_view::npos ? val.substr(start) : val.substr(start, comma - start);
				const auto trimmed = Trim(part);
				if (!trimmed.empty()) {
					out.emplace_back(trimmed);
				}
				if (comma == std::string_view::npos) {
					break;
				}
				start = comma + 1;
			}
			return out;
		}
	}

	void Load()
	{
		ConfigData data;

		std::ifstream file(kIniPath);
		if (file.is_open()) {
			std::string currentSection;
			std::string rawLine;
			std::size_t lineNum = 0;

			while (std::getline(file, rawLine)) {
				++lineNum;
				std::string_view line(rawLine);

				if (lineNum == 1 && line.size() >= 3 &&
					static_cast<unsigned char>(line[0]) == 0xEF &&
					static_cast<unsigned char>(line[1]) == 0xBB &&
					static_cast<unsigned char>(line[2]) == 0xBF) {
					line.remove_prefix(3);
				}

				line = Trim(StripComment(line));
				if (line.empty()) {
					continue;
				}

				if (line.front() == '[' && line.back() == ']') {
					currentSection = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
					continue;
				}

				const auto eq = line.find('=');
				if (eq == std::string_view::npos) {
					continue;
				}

				const auto rawKey = Trim(line.substr(0, eq));
				const auto key = ToLowerAscii(rawKey);
				const auto val = Trim(line.substr(eq + 1));

				if (currentSection == "outputchoice") {
					if (!rawKey.empty() && !val.empty()) {
						data.outputChoices[std::string(rawKey)] = std::string(val);
					}
					continue;
				}

				if (currentSection != "general") {
					continue;
				}

				if (key == "benabled") {
					TryParseBool(val, data.enabled);
				} else if (key == "spreset") {
					data.preset = std::string(val);
				} else if (key == "sbodyslidepath") {
					data.bodySlidePath = std::string(val);
				} else if (key == "soutputmod") {
					data.outputMod = std::string(val);
				} else if (key == "soutputpath") {
					data.outputPath = std::string(val);
				} else if (key == "bbuildbody") {
					TryParseBool(val, data.buildBody);
				} else if (key == "bbuildtrimorphs") {
					TryParseBool(val, data.buildTriMorphs);
				} else if (key == "bbuildworldmodels") {
					TryParseBool(val, data.buildWorldModels);
				} else if (key == "bbuildunreferenced") {
					TryParseBool(val, data.buildUnreferenced);
				} else if (key == "boverrideunmorphedbsa") {
					TryParseBool(val, data.overrideUnmorphedBsa);
				} else if (key == "sloosefilepolicy") {
					const auto lowerVal = ToLowerAscii(val);
					if (lowerVal == "all") {
						data.looseFilePolicy = LooseFilePolicy::All;
					} else if (lowerVal == "unmorphed") {
						data.looseFilePolicy = LooseFilePolicy::Unmorphed;
					} else if (lowerVal == "protect") {
						data.looseFilePolicy = LooseFilePolicy::Protect;
					}
				} else if (key == "ithreads") {
					try {
						const int v = std::stoi(std::string(val));
						data.threads = static_cast<std::uint32_t>(std::clamp(v, 0, 16));
					} catch (...) {
					}
				} else if (key == "fgatetimeoutsec") {
					try {
						const float v = std::stof(std::string(val));
						if (std::isfinite(v)) {
							data.gateTimeoutSec = std::clamp(v, 0.0f, 600.0f);
						}
					} catch (...) {
					}
				} else if (key == "bshowprogresswindow") {
					TryParseBool(val, data.showProgressWindow);
				} else if (key == "fprogresswindowdelaysec") {
					try {
						const float v = std::stof(std::string(val));
						if (std::isfinite(v)) {
							data.progressWindowDelaySec = std::clamp(v, 0.0f, 60.0f);
						}
					} catch (...) {
					}
				} else if (key == "brefreshloadedactors") {
					TryParseBool(val, data.refreshLoadedActors);
				} else if (key == "salwaysbuild") {
					data.alwaysBuildGlobs = ParseCommaList(val);
				} else if (key == "sneverbuild") {
					data.neverBuild = ParseCommaList(val);
				} else if (key == "bdebuglogging") {
					TryParseBool(val, data.debugLogging);
				} else if (key == "bautoconform") {
					TryParseBool(val, data.autoConform);
				} else if (key == "bautoconformbsa") {
					TryParseBool(val, data.autoConformBsa);
				} else if (key == "fautoconformradius") {
					try {
						const float v = std::stof(std::string(val));
						if (std::isfinite(v)) {
							data.conformOptions.proximityRadius = std::clamp(v, 1.0f, 50.0f);
						}
					} catch (...) {
					}
				} else if (key == "iautoconformmaxresults") {
					try {
						const int v = std::stoi(std::string(val));
						data.conformOptions.maxResults = std::clamp(v, 1, 64);
					} catch (...) {
					}
				} else if (key == "iautoconformsmoothiterations") {
					try {
						const int v = std::stoi(std::string(val));
						data.conformOptions.smoothIterations = std::clamp(v, 0, 16);
					} catch (...) {
					}
				} else if (key == "fautoconformsmoothstrength") {
					try {
						const float v = std::stof(std::string(val));
						if (std::isfinite(v)) {
							data.conformOptions.smoothStrength = std::clamp(v, 0.0f, 1.0f);
						}
					} catch (...) {
					}
				}
			}
		} else {
			logs::info("INI not found at '{}'; using defaults", kIniPath);
		}

		std::lock_guard<std::mutex> lock(g_mutex);
		g_cfg = std::move(data);
	}

	bool IsEnabled()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.enabled;
	}

	std::string GetPreset()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.preset;
	}

	std::string GetBodySlidePath()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.bodySlidePath;
	}

	std::string GetOutputMod()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.outputMod;
	}

	std::string GetOutputPath()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.outputPath;
	}

	bool BuildBody()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.buildBody;
	}

	bool BuildTriMorphs()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.buildTriMorphs;
	}

	bool BuildWorldModels()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.buildWorldModels;
	}

	bool BuildUnreferenced()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.buildUnreferenced;
	}

	bool OverrideUnmorphedBsa()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.overrideUnmorphedBsa;
	}

	LooseFilePolicy GetLooseFilePolicy()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.looseFilePolicy;
	}

	std::uint32_t GetThreads(bool inGame)
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		if (g_cfg.threads > 0) {
			return g_cfg.threads;
		}
		const int hw = static_cast<int>(std::thread::hardware_concurrency());
		return static_cast<std::uint32_t>(inGame ? std::clamp(hw / 4, 1, 2) : std::clamp(hw - 2, 1, 8));
	}

	float GetGateTimeoutSec()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.gateTimeoutSec;
	}

	bool ShowProgressWindow()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.showProgressWindow;
	}

	float GetProgressWindowDelaySec()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.progressWindowDelaySec;
	}

	bool RefreshLoadedActors()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.refreshLoadedActors;
	}

	std::vector<std::string> GetAlwaysBuildGlobs()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.alwaysBuildGlobs;
	}

	std::vector<std::string> GetNeverBuildPaths()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		std::vector<std::string> out;
		std::ranges::copy_if(g_cfg.neverBuild, std::back_inserter(out), [](const std::string& e) { return e.find_first_of("\\/") != std::string::npos; });
		return out;
	}

	std::vector<std::string> GetNeverBuildNames()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		std::vector<std::string> out;
		std::ranges::copy_if(g_cfg.neverBuild, std::back_inserter(out), [](const std::string& e) { return e.find_first_of("\\/") == std::string::npos; });
		return out;
	}

	bool DebugLogging()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.debugLogging;
	}

	bool AutoConform()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.autoConform;
	}

	bool AutoConformBsa()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.autoConformBsa;
	}

	ConformOptions GetConformOptions()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.conformOptions;
	}

	std::unordered_map<std::string, std::string> GetOutputChoices()
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		return g_cfg.outputChoices;
	}
}
