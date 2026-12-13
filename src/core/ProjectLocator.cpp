// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/ProjectLocator.h"
#include "core/PathUtil.h"

#include <tinyxml2.h>

namespace AutoSlide
{
	namespace
	{
		bool HasSliderSets(const std::filesystem::path& dir)
		{
			std::error_code ec;
			return !dir.empty() && std::filesystem::is_directory(dir / "SliderSets", ec);
		}

		std::string ReadConfigProjectPath(const std::filesystem::path& configXml)
		{
			std::error_code ec;
			if (!std::filesystem::is_regular_file(configXml, ec)) {
				return {};
			}

			FILE* fp = nullptr;
			if (_wfopen_s(&fp, configXml.c_str(), L"rb") != 0 || !fp) {
				return {};
			}

			tinyxml2::XMLDocument doc;
			const auto err = doc.LoadFile(fp);
			fclose(fp);
			if (err != tinyxml2::XML_SUCCESS) {
				return {};
			}

			auto* root = doc.FirstChildElement("Config");
			if (!root) {
				return {};
			}

			auto* projElem = root->FirstChildElement("ProjectPath");
			if (!projElem || !projElem->GetText()) {
				return {};
			}

			return projElem->GetText();
		}

		void PopulateAuxFiles(ProjectLocation& loc)
		{
			std::error_code ec;
			auto cfg = loc.projectPath / "Config.xml";
			if (std::filesystem::is_regular_file(cfg, ec)) {
				loc.configXmlPath = cfg;
			}
			auto bsXml = loc.projectPath / "BodySlide.xml";
			if (std::filesystem::is_regular_file(bsXml, ec)) {
				loc.bodySlideXmlPath = bsXml;
			}
			auto selXml = loc.projectPath / "BuildSelection.xml";
			if (std::filesystem::is_regular_file(selXml, ec)) {
				loc.buildSelectionXmlPath = selXml;
			}
		}
	}

	ProjectLocation ProjectLocator::Locate(const std::filesystem::path& dataDir, const std::string& iniOverridePath)
	{
		ProjectLocation loc;

		if (!iniOverridePath.empty()) {
			auto overrideDir = PathUtil::Utf8Path(iniOverridePath);
			if (HasSliderSets(overrideDir)) {
				loc.projectPath = overrideDir;
				loc.found = true;
				PopulateAuxFiles(loc);
				return loc;
			}
		}

		const std::filesystem::path calienteDir = dataDir / "CalienteTools" / "BodySlide";
		if (HasSliderSets(calienteDir)) {
			loc.projectPath = calienteDir;
			loc.found = true;
			PopulateAuxFiles(loc);
			return loc;
		}

		const std::filesystem::path toolsDir = dataDir / "Tools" / "BodySlide";
		if (HasSliderSets(toolsDir)) {
			loc.projectPath = toolsDir;
			loc.found = true;
			PopulateAuxFiles(loc);
			return loc;
		}

		// Last fallback: Config.xml <ProjectPath> in either virtual BodySlide folder
		for (const auto& candidateRoot : { calienteDir, toolsDir }) {
			std::string cfgProj = ReadConfigProjectPath(candidateRoot / "Config.xml");
			if (!cfgProj.empty()) {
				auto cfgDir = PathUtil::Utf8Path(cfgProj);
				if (HasSliderSets(cfgDir)) {
					loc.projectPath = cfgDir;
					loc.found = true;
					PopulateAuxFiles(loc);
					if (loc.configXmlPath.empty()) {
						std::error_code ec;
						if (std::filesystem::is_regular_file(candidateRoot / "Config.xml", ec)) {
							loc.configXmlPath = candidateRoot / "Config.xml";
						}
					}
					return loc;
				}
			}
		}

		return loc;
	}
}
