// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bodyslide/AutoConform.h"
#include "core/Planner.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace AutoSlide::Settings
{
	void Load();

	bool IsEnabled();
	std::string GetPreset();
	std::string GetBodySlidePath();
	std::string GetOutputMod();
	std::string GetOutputPath();
	bool BuildBody();
	bool BuildTriMorphs();
	bool BuildWorldModels();
	bool BuildUnreferenced();
	bool OverrideUnmorphedBsa();
	LooseFilePolicy GetLooseFilePolicy();
	// With iThreads=0: most of the CPU while the player waits for us, very little of it during play.
	std::uint32_t GetThreads(bool inGame);
	float GetGateTimeoutSec();
	bool ShowProgressWindow();
	float GetProgressWindowDelaySec();
	bool RefreshLoadedActors();
	std::vector<std::string> GetAlwaysBuildGlobs();
	// sNeverBuild, split into mesh paths (entries with a slash) and set or group names.
	std::vector<std::string> GetNeverBuildPaths();
	std::vector<std::string> GetNeverBuildNames();
	bool DebugLogging();
	bool AutoConform();
	bool AutoConformBsa();
	ConformOptions GetConformOptions();
	std::unordered_map<std::string, std::string> GetOutputChoices();
}
