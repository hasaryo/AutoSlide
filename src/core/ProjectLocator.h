// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>

namespace AutoSlide
{
	struct ProjectLocation
	{
		std::filesystem::path projectPath;
		std::filesystem::path configXmlPath;
		std::filesystem::path bodySlideXmlPath;
		std::filesystem::path buildSelectionXmlPath;
		bool found = false;
	};

	class ProjectLocator
	{
	public:
		// Precedence:
		// 1. Explicit INI sBodySlidePath (if non-empty and contains SliderSets/)
		// 2. Virtual <dataDir>\CalienteTools\BodySlide (if contains SliderSets/)
		// 3. Virtual <dataDir>\Tools\BodySlide (if contains SliderSets/)
		// 4. Hardcoded <ProjectPath> in Config.xml (found in #2/#3) as last fallback
		static ProjectLocation Locate(const std::filesystem::path& dataDir, const std::string& iniOverridePath = "");
	};
}
