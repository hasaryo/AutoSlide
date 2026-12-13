// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/InstalledBody.h"
#include "bodyslide/BuildPipeline.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#include <NifFile.hpp>

#include <algorithm>
#include <exception>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace AutoSlide
{
	namespace
	{
		// The bodies in CBBE's installer are up to 0.03 away from what its presets build today. Presets
		// that really differ are more than a full unit apart.
		constexpr float kSamePresetDistance = 0.05f;
		constexpr float kIdenticalDistance = 0.001f;

		bool LoadNif(const std::filesystem::path& path, nifly::NifFile& outNif)
		{
			std::ifstream in(path, std::ios::in | std::ios::binary);
			return in.is_open() && outNif.Load(in) == 0 && outNif.IsValid();
		}

		const nifly::NiShape* FindSameShape(const nifly::NifFile& nif, const nifly::NiShape& shape)
		{
			const auto* same = nif.FindBlockByName<nifly::NiShape>(shape.name.get());
			return same && same->GetNumVertices() == shape.GetNumVertices() ? same : nullptr;
		}

		std::set<std::string> BoneNames(const nifly::NifFile& nif)
		{
			std::set<std::string> names;
			for (auto* shape : nif.GetShapes()) {
				std::vector<std::string> bones;
				nif.GetShapeBoneList(shape, bones);
				names.insert(bones.begin(), bones.end());
			}
			return names;
		}

		// Vertices in shapes that only one of the bodies has, then bones that only one of them has.
		using Difference = std::pair<std::size_t, std::size_t>;

		// Not set if the bodies have hardly anything in common.
		std::optional<Difference> CompareShapes(const nifly::NifFile& built, const nifly::NifFile& installed)
		{
			std::size_t shared = 0;
			std::size_t notBuilt = 0;
			std::size_t notInstalled = 0;
			for (const auto* shape : installed.GetShapes()) {
				(FindSameShape(built, *shape) ? shared : notBuilt) += shape->GetNumVertices();
			}
			for (const auto* shape : built.GetShapes()) {
				notInstalled += FindSameShape(installed, *shape) ? 0 : shape->GetNumVertices();
			}
			if (shared <= notBuilt) {
				return std::nullopt;
			}
			std::vector<std::string> bones;
			std::ranges::set_symmetric_difference(BoneNames(built), BoneNames(installed), std::back_inserter(bones));
			return Difference{ notBuilt + notInstalled, bones.size() };
		}

		// Largest distance between the same vertices of two bodies.
		float LargestDistance(const nifly::NifFile& built, const nifly::NifFile& installed)
		{
			float largest = 0.0f;
			std::vector<nifly::Vector3> builtVerts;
			std::vector<nifly::Vector3> installedVerts;
			for (auto* shape : installed.GetShapes()) {
				auto* same = const_cast<nifly::NiShape*>(FindSameShape(built, *shape));
				if (!same || !built.GetVertsForShape(same, builtVerts) || !installed.GetVertsForShape(shape, installedVerts)) {
					continue;
				}
				for (std::size_t i = 0; i < builtVerts.size() && i < installedVerts.size(); ++i) {
					largest = (std::max)(largest, builtVerts[i].DistanceTo(installedVerts[i]));
				}
			}
			return largest;
		}

		void Inspect(
			const Catalog& catalog,
			const Manifest& manifest,
			const std::filesystem::path& dataDir,
			const std::filesystem::path& projectPath,
			const std::string& bodyStem,
			bool findPreset,
			InstalledBody& out)
		{
			std::vector<const CatalogSetEntry*> candidates;
			for (const auto& set : catalog.AllSets()) {
				if (set.outputStem == bodyStem) {
					candidates.push_back(&set);
				}
			}

			std::error_code ec;
			auto bigPath = dataDir / PathUtil::Utf8Path(bodyStem + "_1.nif");
			if (!std::filesystem::is_regular_file(bigPath, ec)) {
				bigPath = dataDir / PathUtil::Utf8Path(bodyStem + ".nif");
			}
			const auto ownership = Writer::ReadAutoSlideMarker(bigPath).ownership;
			if (candidates.empty() || ownership == FileOwnership::Missing) {
				return;
			}
			out.builtByAutoSlide = ownership == FileOwnership::Owned;
			out.time = std::filesystem::last_write_time(bigPath, ec);

			// The manifest already knows this body, unless its files have changed since.
			if (const auto known = manifest.Find(bodyStem);
				known && !known->fileStamps.empty() && catalog.FindSetByName(known->setName) &&
				(known->preset.empty() || catalog.FindPreset(known->preset)) &&
				std::ranges::all_of(known->fileStamps, [&](const ManifestFileStamp& stamp) {
					const auto now = Writer::StampFile(dataDir, stamp.relPath);
					return now.fileSize == stamp.fileSize && now.mtimeTicks == stamp.mtimeTicks;
				})) {
				out.setNames = { known->setName };
				out.preset = known->preset;
				return;
			}

			if (candidates.size() == 1 && !findPreset) {
				return;
			}
			nifly::NifFile big;
			nifly::NifFile small;
			if (!LoadNif(bigPath, big)) {
				return;
			}
			const bool hasSmall = LoadNif(dataDir / PathUtil::Utf8Path(bodyStem + "_0.nif"), small);

			const auto build = [&](const CatalogSetEntry& set, const std::string& preset) {
				BuildRequest req;
				req.setName = set.name;
				req.sourceOspFile = set.sourceFile;
				req.projectPath = PathUtil::PathToUtf8(projectPath);
				req.presets = &catalog.Presets();
				req.presetName = preset;
				req.buildSelection = &catalog.GetBuildSelection();
				req.buildTriMorphs = false;
				req.stampAutoSlideMarker = false;
				return BuildPipeline::BuildInMemory(req);
			};
			const auto distance = [&](const BuildInMemoryResult& built) {
				const float atFullWeight = LargestDistance(built.nifBig, big);
				return built.genWeights && hasSmall ? (std::max)(atFullWeight, LargestDistance(built.nifSmall, small)) : atFullWeight;
			};

			const CatalogSetEntry* closestSet = nullptr;
			Difference smallest;
			float closest = 0.0f;
			for (const auto* set : candidates) {
				const auto built = build(*set, "");
				const auto difference = built.status == BuildInMemoryResult::Status::Ok ? CompareShapes(built.nifBig, big) : std::nullopt;
				if (!difference || (closestSet && *difference > smallest)) {
					continue;
				}
				if (!closestSet || *difference < smallest) {
					closestSet = set;
					smallest = *difference;
					closest = distance(built);
					out.setNames.clear();
				}
				out.setNames.push_back(set->name);
			}
			if (!closestSet) {
				return;
			}

			if (closest <= kSamePresetDistance) {
				out.preset = "";
			}
			if (!findPreset) {
				return;
			}
			std::vector<std::string> presetNames;
			const_cast<PresetCollection&>(catalog.Presets()).GetPresetNames(presetNames);
			// Trying all of them can take a while, and the one BodySlide used last is the most likely.
			const auto usedLast = catalog.ChoosePresetOfBody(bodyStem, PathUtil::PathToUtf8(std::filesystem::absolute(dataDir)), {}).name;
			std::ranges::stable_partition(presetNames, [&](const std::string& name) { return name == usedLast; });
			for (const auto& name : presetNames) {
				if (closest <= kIdenticalDistance) {
					break;
				}
				if (!catalog.PresetFits(name, bodyStem)) {
					continue;
				}
				const float current = distance(build(*closestSet, name));
				if (current < closest) {
					closest = current;
					if (current <= kSamePresetDistance) {
						out.preset = name;
					}
				}
			}
		}
	}

	InstalledBody InspectInstalledBody(
		const Catalog& catalog,
		const Manifest& manifest,
		const std::filesystem::path& dataDir,
		const std::filesystem::path& projectPath,
		const std::string& bodyStem,
		bool findPreset)
	{
		InstalledBody out;
		try {
			Inspect(catalog, manifest, dataDir, projectPath, bodyStem, findPreset, out);
		} catch (const std::exception&) {
			// A broken body mesh is simply not recognized.
		}
		return out;
	}
}
