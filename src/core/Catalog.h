// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "SliderDefault.h"
#include "components/BuildSelection.h"
#include "components/SliderGroup.h"
#include "components/SliderPresets.h"
#include "core/ProjectLocator.h"

#include <cstddef>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AutoSlide
{
	inline const std::string kFemaleBodyStem = "meshes\\actors\\character\\character assets\\femalebody";
	inline const std::string kMaleBodyStem = "meshes\\actors\\character\\character assets\\malebody";

	struct CatalogSetEntry
	{
		std::string name;
		std::string sourceFile;
		std::string dataFolder;
		std::string inputFile;
		std::string outputPath;
		std::string outputFile;
		std::string outputStem;  // lowercase normalized relative to Data\, e.g. "meshes\armor\iron\cuirass"
		bool genWeights = false;
		bool preventMorphFile = false;
		bool keepZappedShapes = false;
		bool isAddOn = false;
		std::size_t scanOrder = 0;
		std::string mo2ModName;
		std::size_t mo2PriorityRank = (std::numeric_limits<std::size_t>::max)();
		std::vector<std::string> sliderNames;
		std::vector<SliderDefault> sliderDefaults;  // of visible shape sliders, only those that are not 0
		std::vector<std::string> groups;
	};

	struct ConflictResolution
	{
		std::string outputStem;
		std::string winnerSetName;
		std::string reason;
		std::vector<std::string> candidates;
	};

	struct Mo2OutputModResult
	{
		enum class Status
		{
			Enabled,
			DisabledInModlist,
			NotInModlist,
			DirMissing,
			NoMo2Detected
		};

		Status status = Status::NoMo2Detected;
		std::filesystem::path dir;
		std::filesystem::path overwriteDir;  // set whenever MO2 was detected
		std::string matchedModName;
		std::string profileName;
		std::size_t priorityRank = (std::numeric_limits<std::size_t>::max)();
	};

	struct PresetChoice
	{
		std::string name;    // empty = zeroed sliders
		std::string reason;  // for the log
	};

	// What the player's current body mesh was made from, see InspectInstalledBody.
	struct InstalledBody
	{
		std::vector<std::string> setNames;  // BodySlide sets with the same shapes, usually one
		std::optional<std::string> preset;  // "" = zeroed sliders, not set = no installed preset fits
		bool builtByAutoSlide = false;
		std::filesystem::file_time_type time{};
	};
	using InstalledBodies = std::unordered_map<std::string, InstalledBody>;  // by output stem

	class Catalog
	{
	public:
		bool Scan(const ProjectLocation& loc);

		// Resolves outputStem -> winning CatalogSetEntry* in strict precedence:
		// 1. INI [OutputChoice]
		// 2. BuildSelection.xml <OutputChoice>
		// 3. BuildSelection.xml latest <Built>
		// 4. MO2 mod priority rank (highest enabled mod in modlist.txt)
		// 5. The set the installed body was made from
		// 6. Non-underwear / non-nevernude / non-uniboob filter
		// 7. Shared groups with the winning body sets
		// 8. Body-stem modern family tie-breaker (3BA/3BBB/BHUNP/UBE over base CBBE)
		// 9. First in scan order (*.osp before *.xml)
		// For a body mesh, 3 goes before 2, and both only count if they agree with the installed body
		// or are newer than the one AutoSlide built.
		// neverBuild: set and group names, with '*' as wildcard, that never win (sNeverBuild). Body, hands
		// and feet are not affected. A mesh whose sets are all left out gets no winner, see IsExcluded.
		void ResolveConflicts(
			const std::unordered_map<std::string, std::string>& iniOutputChoices,
			const std::string& dataFolder,
			const InstalledBodies& installedBodies = {},
			const std::vector<std::string>& neverBuild = {});

		// Whether ResolveConflicts left out every set of this mesh.
		bool IsExcluded(const std::string& stem) const;

		// The slider values that armor has to start from to have the shape of this body when no preset sets them,
		// or nothing if its own defaults already do. Many HIMBO refits have the default values of an older,
		// more muscular HIMBO, while HIMBO's body starts at 0: they come out larger than the body.
		// Also nothing for sets that have at least as many sliders in common with otherBody, the other sex.
		static std::vector<SliderDefault> DefaultsToMatchBody(
			const CatalogSetEntry& set,
			const CatalogSetEntry& body,
			const CatalogSetEntry* otherBody);

		// The installed mod that shapes bodies in game through morphs, or empty if there is none.
		static std::string FindInGameBodyMod(const std::filesystem::path& dataDir);

		// Finds an installed preset, ignoring case.
		std::optional<std::string> FindPreset(const std::string& name) const;

		// Whether BodySlide offers the preset for this body, i.e. they have a group in common.
		bool PresetFits(const std::string& presetName, const std::string& bodyStem) const;

		// The preset that sPreset asks for, or nothing if it has to follow the body (ChoosePresetOfBody):
		//   (empty) = zeroed sliders
		//   auto    = zeroed sliders if inGameBodyMod applies the shape in game, otherwise follow the body
		//   @body   = follow the body
		//   <name>  = that preset. Same as auto if it is not installed, or only made for the other sex
		std::optional<PresetChoice> ChoosePresetBySetting(
			const std::string& setting,
			const std::string& inGameBodyMod,
			const std::string& bodyStem) const;

		// The preset of the player's own body: the one its mesh was made with, unless AutoSlide built that
		// mesh and the player has picked a preset in BodySlide since.
		PresetChoice ChoosePresetOfBody(
			const std::string& bodyStem,
			const std::string& dataFolder,
			const InstalledBody& installed) const;

		static bool IsBodyStem(const std::string& normalizedStem);
		static bool IsSkinStem(const std::string& normalizedStem);

		[[nodiscard]] const std::string& Mo2ProfileName() const noexcept { return mo2ProfileName_; }
		[[nodiscard]] std::size_t Mo2EnabledModCount() const noexcept { return mo2EnabledModCount_; }
		[[nodiscard]] const std::filesystem::path& Mo2InstanceRoot() const noexcept { return mo2InstanceRoot_; }
		[[nodiscard]] Mo2OutputModResult ResolveMo2OutputMod(
			std::string_view modName,
			const std::filesystem::path& fallbackProbeDataDir = {}) const;
		static Mo2OutputModResult ResolveMo2OutputModFromInstance(
			const std::filesystem::path& instanceRoot,
			std::string_view modName);
		void SetMo2PriorityOverridesForTesting(const std::unordered_map<std::string, std::size_t>& setNameToRank);

		const std::vector<CatalogSetEntry>& AllSets() const noexcept { return sets_; }
		const std::unordered_map<std::string, const CatalogSetEntry*>& WinnersByStem() const noexcept { return winnersByStem_; }
		const std::vector<ConflictResolution>& ConflictLog() const noexcept { return conflictLog_; }

		const PresetCollection& Presets() const noexcept { return presets_; }
		const BuildSelection& GetBuildSelection() const noexcept { return buildSelection_; }
		const SliderSetGroupCollection& Groups() const noexcept { return groups_; }
		const std::string& SelectedPresetFromBodySlideXml() const noexcept { return selectedPreset_; }

		const CatalogSetEntry* FindSetByName(const std::string& name) const;
		const CatalogSetEntry* FindWinnerByStem(const std::string& stem) const;

	private:
		struct BodySlidePreset
		{
			PresetChoice choice;
			std::filesystem::file_time_type time{};
		};

		// What BodySlide itself remembers about this body.
		std::optional<BodySlidePreset> FindBodySlidePreset(const std::string& bodyStem, const std::string& dataFolder) const;

		ProjectLocation location_;
		std::vector<CatalogSetEntry> sets_;
		std::unordered_map<std::string, std::size_t> setIndexByLowerName_;
		std::unordered_map<std::string, std::vector<std::size_t>> candidatesByStem_;
		std::unordered_map<std::string, const CatalogSetEntry*> winnersByStem_;
		std::unordered_set<std::string> excludedStems_;
		std::vector<ConflictResolution> conflictLog_;

		SliderSetGroupCollection groups_;
		PresetCollection presets_;
		BuildSelection buildSelection_;
		std::string selectedPreset_;
		std::string mo2ProfileName_;
		std::size_t mo2EnabledModCount_ = 0;
		std::filesystem::path mo2InstanceRoot_;
	};
}
