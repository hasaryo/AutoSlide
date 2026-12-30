// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bodyslide/AutoConform.h"
#include "core/ArmaStemMeta.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Manifest.h"
#include "core/ProbeResult.h"
#include "core/Writer.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AutoSlide
{
	using ProbeFn = std::function<ProbeResult(const std::string& relNifPath)>;

	enum class LooseFilePolicy
	{
		All,       // Build over foreign loose NIFs so no BodySlide Output mod is required
		Unmorphed, // Build over foreign loose NIFs only when they lack BODYTRI / .tri
		Protect    // Never overwrite foreign loose NIFs lacking the AutoSlide marker
	};

	// Build order. A save only loads once everything up to kLastGatedPriority is done;
	// later tiers finish in the background while playing.
	enum UnitPriority : int
	{
		kPrioritySkin = 0,         // body, hands, feet
		kPriorityArmor = 1,        // worn armor and clothing, with or without BodySlide files
		kPriorityAlwaysBuild = 2,  // sAlwaysBuild
		kPriorityNewHair = 3,      // wigs without any mesh yet: invisible until they are built
		kPriorityHair = 4,         // wigs that have one: big, slow, and usable as they are
		kPriorityUnreferenced = 5  // bBuildUnreferenced
	};
	inline constexpr int kLastGatedPriority = kPriorityNewHair;

	struct PlannerConfig
	{
		std::filesystem::path dataDir;
		// When non-empty, AutoSlide writes/checks its own outputs here while reading loose source/foreign files from dataDir.
		std::filesystem::path outputDir;
		std::filesystem::path projectPath;
		std::string presetName;      // empty = zeroed sliders
		std::string malePresetName;  // for armor only men wear, and the male body
		bool buildTriMorphs = true;
		bool buildUnreferenced = false;
		bool overrideUnmorphedBsa = true;
		LooseFilePolicy looseFilePolicy = LooseFilePolicy::All;
		// False leaves body, hands and feet to the player (sAlwaysBuild still applies).
		bool buildBody = true;
		std::vector<std::string> alwaysBuildGlobs;
		// Paths from sNeverBuild: never built, nor conformed. Body, hands and feet are not affected.
		std::vector<std::string> neverBuildGlobs;

		// Optional progress counters, readable from another thread while planning runs.
		std::atomic<std::size_t>* progressDone = nullptr;
		std::atomic<std::size_t>* progressTotal = nullptr;

		bool autoConform = true;
		bool autoConformBsa = true;
		ConformOptions conformOptions;
		std::string femaleRefSetName;
		std::string femaleRefFp;
		const std::vector<std::string>* femaleRefSliders = nullptr;
		std::string maleRefSetName;
		std::string maleRefFp;
		const std::vector<std::string>* maleRefSliders = nullptr;
		// The body sets themselves, for Catalog::DefaultsToMatchBody.
		const CatalogSetEntry* femaleBody = nullptr;
		const CatalogSetEntry* maleBody = nullptr;
	};

	enum class UnitKind
	{
		BodySlideSet,
		AutoConform
	};

	struct PlannedUnit
	{
		UnitKind kind = UnitKind::BodySlideSet;
		int priority = kPrioritySkin;
		const CatalogSetEntry* setEntry = nullptr;
		std::string outputStem;
		std::string presetName;
		std::vector<SliderDefault> sliderDefaults;
		ReferenceBodyKind refKind = ReferenceBodyKind::FemaleBody;
		OutputNifLayout layout = OutputNifLayout::GenWeights;
		std::string fingerprint;
		// Identifies everything that decides whether this can be built. If it fails, it is not tried again
		// until this changes.
		std::string attempt;
		bool replacesExistingTri = false;
		bool allowForeignOverwrite = false;
		std::string memNifSmall;
		std::string memNifBig;

		// Set when the player already has these meshes loose under Data\ (relative paths).
		// Nothing is written if they turn out to be the same as this build.
		std::vector<std::string> installedRelNifs;
	};

	enum class SkipReason
	{
		Unreferenced,
		UpToDate,
		ForeignFile,
		ArchiveAlreadyMorphed,
		BodyDisabled,
		Excluded,  // sNeverBuild
		SetOutput,  // Auto-Conform stem whose files a BodySlide set writes
		FailedBefore  // and nothing it depends on has changed since
	};

	struct SkippedUnit
	{
		std::string outputStem;
		std::string setName;
		SkipReason reason = SkipReason::Unreferenced;
		std::string detail;
	};

	// A body mesh that is left to the player. Worth a warning if the armor will not fit it.
	struct ForeignBodyCheck
	{
		std::string outputStem;
		std::string setName;
		std::string presetName;
		std::filesystem::path looseBodyNifPath;
	};

	// Finished outputs found on disk that the manifest did not list, e.g. because the game was
	// closed before the whole batch completed. The caller should add them to the manifest.
	struct RecoveredUnit
	{
		std::string outputStem;
		ManifestEntry entry;
	};

	struct PlanResult
	{
		std::vector<PlannedUnit> units;
		std::vector<SkippedUnit> skipped;
		std::vector<ForeignBodyCheck> foreignBodyChecks;
		std::vector<RecoveredUnit> recovered;
	};

	struct PendingBsaProbe
	{
		PlannedUnit candidate;
		std::string probeRelNif;
		std::string probeRelNifSecondary;
		bool needsTri = false;
		bool isConform = false;
	};

	struct Stage1PlanResult
	{
		PlanResult partial;
		std::vector<PendingBsaProbe> pendingBsaProbes;
	};

	class Planner
	{
	public:
		static Stage1PlanResult PlanStage1(
			const Catalog& catalog,
			const BsaIndex& bsaIndex,
			const Manifest& manifest,
			const PlannerConfig& config,
			const std::unordered_set<std::string>& referencedStems,
			const std::unordered_map<std::string, ArmaStemMeta>* stemMeta = nullptr);

		static void ResolveBsaProbe(
			const PendingBsaProbe& item,
			const ProbeResult& probe,
			bool overrideUnmorphedBsa,
			PlanResult& outPlan);

		static void ResolveConformBsaProbe(
			const PendingBsaProbe& item,
			const ProbeResult& probePrimary,
			std::string&& bytesPrimary,
			std::string&& bytesSecondary,
			PlanResult& outPlan);

		static void FinalizePlanOrder(PlanResult& plan);

		static PlanResult Plan(
			const Catalog& catalog,
			const BsaIndex& bsaIndex,
			const Manifest& manifest,
			const PlannerConfig& config,
			const std::unordered_set<std::string>& referencedStems,
			const ProbeFn& probeFn,
			const std::unordered_map<std::string, ArmaStemMeta>* stemMeta = nullptr);
	};
}
