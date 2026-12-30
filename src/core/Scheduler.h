// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bodyslide/AutoConform.h"
#include "bodyslide/BuildPipeline.h"
#include "core/Manifest.h"
#include "core/Planner.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace AutoSlide
{
	struct SchedulerProgress
	{
		std::size_t total = 0;
		std::size_t completed = 0;
		std::size_t succeeded = 0;
		std::size_t failed = 0;
		std::size_t skipped = 0;
		// Units a loading save waits for (priority <= kLastGatedPriority).
		std::size_t gatedTotal = 0;
		std::size_t gatedCompleted = 0;
		bool idle = true;
		bool replacedAnyTri = false;
		std::string currentSetName;
	};

	struct UnitOutcome
	{
		std::string outputStem;
		std::string setName;
		std::string presetName;
		std::string fingerprint;
		std::string attempt;
		int priority = 0;
		bool success = false;
		bool skipped = false;
		// The mesh itself is the reason it was not built, so trying again would give the same result.
		bool wouldFailAgain = false;
		// The player's own mesh was already the same, so nothing was written.
		// committedFileStamps then describe that mesh.
		bool keptInstalled = false;
		std::string installedDetail;  // why an existing mesh was not kept
		bool isConform = false;
		bool replacedTri = false;
		bool genWeights = false;
		std::size_t conformedShapes = 0;
		std::size_t conformedSliders = 0;
		std::vector<std::string> committedRelPaths;
		std::vector<ManifestFileStamp> committedFileStamps;
		std::vector<std::string> warnings;
		std::string errorMessage;
	};

	struct SchedulerConfig
	{
		std::filesystem::path dataDir;
		// When non-empty, outputs are committed here while source inputs are read from dataDir.
		std::filesystem::path outputDir;
		// Originals of meshes that get replaced or reshaped are kept here. Empty = no backups.
		std::filesystem::path backupDir;
		std::filesystem::path projectPath;
		const PresetCollection* presets = nullptr;
		const BuildSelection* buildSelection = nullptr;
		bool buildTriMorphs = true;
		bool stampAutoSlideMarker = true;
		std::size_t numThreads = 2;

		const CatalogSetEntry* femaleRefBody = nullptr;
		const CatalogSetEntry* maleRefBody = nullptr;
		ConformOptions conformOptions;
	};

	class Scheduler
	{
	public:
		using UnitCallback = std::function<void(const UnitOutcome&)>;
		using CompleteCallback = std::function<void()>;

		Scheduler() = default;
		~Scheduler();

		Scheduler(const Scheduler&) = delete;
		Scheduler& operator=(const Scheduler&) = delete;

		void Start(
			const SchedulerConfig& config,
			std::vector<PlannedUnit> units,
			UnitCallback onUnit = nullptr,
			CompleteCallback onComplete = nullptr);

		// How many of the numThreads workers may build at the same time. Can be changed while running.
		void SetWorkerLimit(std::size_t limit);

		// Waits up to timeout for all queued work to complete. Returns true if idle.
		bool WaitSlice(std::chrono::milliseconds timeout);

		// Same, but only for the units a loading save has to wait for.
		bool WaitGated(std::chrono::milliseconds timeout);

		bool IsIdle() const;
		bool HasGatedWork() const;
		SchedulerProgress GetProgress() const;
		bool ConsumeReplacedAnyTri();

		void RequestStop();
		void Join();

	private:
		void WorkerLoop();
		UnitOutcome RunUnit(PlannedUnit& item);
		void RunBodySlideSet(PlannedUnit& item, UnitOutcome& outcome);
		void RunConform(PlannedUnit& item, UnitOutcome& outcome);
		const std::filesystem::path& OutputDir() const noexcept;
		bool IsIdleLocked() const noexcept;
		const ConformReference* GetOrLoadReference(ReferenceBodyKind kind, std::string& outError);

		SchedulerConfig config_;
		UnitCallback onUnit_;
		CompleteCallback onComplete_;

		std::mutex refLoadMutex_;
		std::shared_ptr<ConformReference> femaleRef_;
		std::shared_ptr<ConformReference> maleRef_;
		bool femaleRefAttempted_ = false;
		bool maleRefAttempted_ = false;
		std::string femaleRefError_;
		std::string maleRefError_;

		mutable std::mutex mutex_;
		std::condition_variable cvWork_;
		std::condition_variable cvDone_;
		std::vector<PlannedUnit> units_;  // in build order
		std::size_t next_ = 0;
		std::vector<std::thread> workers_;

		std::size_t workerLimit_ = (std::numeric_limits<std::size_t>::max)();
		std::size_t completed_ = 0;
		std::size_t gatedTotal_ = 0;
		std::size_t gatedCompleted_ = 0;
		std::size_t succeeded_ = 0;
		std::size_t failed_ = 0;
		std::size_t skipped_ = 0;
		std::size_t activeWorkers_ = 0;
		bool stopRequested_ = false;
		bool replacedAnyTri_ = false;
		std::string currentSetName_;
	};
}
