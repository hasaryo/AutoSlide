// SPDX-License-Identifier: GPL-3.0-or-later
/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-09, 2026-12-13, 2026-12-26 for AutoSlide (headless C++23 port, GPL-3.0-or-later).

#pragma once

#include "SliderDefault.h"
#include "components/BuildSelection.h"
#include "components/SliderPresets.h"
#include "components/SliderSet.h"
#include "files/TriFile.h"

#include <NifFile.hpp>

#include <string>
#include <vector>

namespace AutoSlide
{
	struct BuildRequest
	{
		std::string setName;
		std::string sourceOspFile;
		std::string projectPath;
		std::string outputDataDir;

		const PresetCollection* presets = nullptr;
		std::string presetName;
		const BuildSelection* buildSelection = nullptr;
		// Used instead of the set's own defaults, see Catalog::DefaultsToMatchBody.
		std::vector<SliderDefault> sliderDefaults;

		bool buildTriMorphs = true;
		bool forceNormals = false;
		bool stampAutoSlideMarker = true;
		std::string fingerprint;
		bool skipExistingNonBodyTri = true;
	};

	struct BuildInMemoryResult
	{
		enum class Status
		{
			Ok,
			FailedOpenOsp,
			FailedLoadNif,
			UnsupportedNifVersion,
			VertexCountMismatch
		};

		Status status = Status::Ok;
		std::string errorMessage;
		std::vector<std::string> warnings;
		bool genWeights = false;
		bool hasTri = false;
		std::string outputStem;
		nifly::NifFile nifBig;
		nifly::NifFile nifSmall;
		TriFile tri;
	};

	class BuildPipeline
	{
	public:
		static BuildInMemoryResult BuildInMemory(const BuildRequest& req);

		static std::string GetBodyTriPathTrimmed(const std::string& outputFilePath);
		static void StampAutoSlideMarker(nifly::NifFile& nif, const std::string& fingerprint, bool presetBaked = false);
	};
}
