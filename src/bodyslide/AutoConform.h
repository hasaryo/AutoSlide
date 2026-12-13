// SPDX-License-Identifier: GPL-3.0-or-later
/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-12, 2026-12-13 for AutoSlide (headless C++23 auto-conform port, GPL-3.0-or-later).

#pragma once

#include "components/SliderPresets.h"
#include "core/Catalog.h"
#include "core/Writer.h"
#include "files/TriFile.h"

#include <KDMatcher.hpp>
#include <NifFile.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace AutoSlide
{
	enum class ReferenceBodyKind
	{
		FemaleBody,
		MaleBody
	};

	struct ConformOptions
	{
		float proximityRadius = 10.0f;
		int maxResults = 10;
		int smoothIterations = 2;
		float smoothStrength = 0.5f;
		bool noSqueeze = false;
	};

	struct ConformSlider
	{
		std::string name;
		std::vector<nifly::Vector3> deltas;
		std::vector<std::uint8_t> hasDelta;
	};

	struct ConformReference
	{
		std::string setName;
		std::string outputStem;
		std::string fingerprint;
		std::string refShapeName;
		nifly::MatTransform refShapeToGlobal;
		std::vector<nifly::Vector3> refGlobalVerts;
		std::unique_ptr<nifly::kd_tree<std::uint16_t>> refTree;
		std::vector<ConformSlider> sliders;

		static bool Load(
			const CatalogSetEntry& bodyEntry,
			const std::filesystem::path& projectPath,
			ConformReference& outRef,
			std::string& outError);

		// Thread-safe nearest-neighbor / radius query against refTree->root using caller-owned outResults.
		void QueryNearest(
			const nifly::Vector3& pt,
			float radius,
			std::vector<nifly::kd_query_result<std::uint16_t>>& outResults) const;
	};

	struct ConformRequest
	{
		std::string outputStem;
		OutputNifLayout layout = OutputNifLayout::GenWeights;
		std::filesystem::path dataDir;

		// Optional in-memory NIF buffers (used for BSA-archived armors).
		// When non-empty, NIFs are loaded from these buffers instead of disk.
		std::string memNifSmall;
		std::string memNifBig;

		const ConformReference* reference = nullptr;
		ConformOptions options;

		const PresetCollection* presets = nullptr;
		std::string presetName;

		bool stampAutoSlideMarker = true;
		std::string fingerprint;
		bool skipIfAlreadyMorphed = true;
	};

	struct ConformInMemoryResult
	{
		enum class Status
		{
			Ok,
			AlreadyMorphed,
			NotEligible,
			UnsupportedNifVersion,
			FailedLoadNif,
			VertexCountMismatch,
			NoMorphsGenerated
		};

		Status status = Status::Ok;
		std::string errorMessage;
		std::vector<std::string> warnings;
		OutputNifLayout layout = OutputNifLayout::GenWeights;
		bool hasTri = false;
		bool presetBaked = false;  // the preset changed vertices, so this is no longer the original shape
		std::size_t conformedShapes = 0;
		std::size_t conformedSliders = 0;
		nifly::NifFile nifBig;
		nifly::NifFile nifSmall;
		TriFile tri;
	};

	class AutoConform
	{
	public:
		static ConformInMemoryResult ConformInMemory(const ConformRequest& req);
	};
}
