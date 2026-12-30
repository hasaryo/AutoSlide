// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "SliderDefault.h"
#include "components/BuildSelection.h"
#include "components/SliderPresets.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace AutoSlide
{
	struct CatalogSetEntry;

	class Fingerprint
	{
	public:
		static std::string Sha256Hex(std::string_view data);
		static std::string Sha256Hex16(std::string_view data);

		static std::string ComputeUnitFingerprint(
			const CatalogSetEntry& setEntry,
			const std::filesystem::path& projectPath,
			const std::string& presetName,
			const PresetCollection* presets,
			const BuildSelection* buildSelection,
			bool buildTriMorphs,
			const std::vector<SliderDefault>& sliderDefaults = {});

		static std::string ComputeReferenceBodyFingerprint(
			const CatalogSetEntry& bodyEntry,
			const std::filesystem::path& projectPath);

		static std::string ComputeConformFingerprint(
			std::string_view outputStem,
			std::string_view refFp,
			float proximityRadius,
			int maxResults,
			int smoothIterations,
			float smoothStrength,
			std::string_view presetName,
			const PresetCollection* presets,
			const std::vector<std::string>* refSliderNames = nullptr);

		// Marker stored in every NIF AutoSlide writes. presetBaked records that an Auto-Conformed mesh had
		// a preset applied, so its vertices are no longer those of the original armor.
		static std::string FormatMarker(std::string_view fpHex16, bool presetBaked = false);
		static std::optional<std::string> ParseMarker(std::string_view marker);
		static bool MarkerHasBakedPreset(std::string_view marker);
	};
}
