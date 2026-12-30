// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Scheduler.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <exception>

namespace AutoSlide
{
	namespace
	{
		void RecordCommit(CommitResult&& commit, bool replacedTri, UnitOutcome& outcome)
		{
			if (commit.status != CommitStatus::Ok) {
				outcome.errorMessage = std::move(commit.errorMessage);
				return;
			}
			outcome.success = true;
			outcome.replacedTri = replacedTri;
			outcome.committedRelPaths = std::move(commit.committedRelPaths);
			outcome.committedFileStamps = std::move(commit.committedFileStamps);
		}
	}

	Scheduler::~Scheduler()
	{
		RequestStop();
		Join();
	}

	void Scheduler::Start(
		const SchedulerConfig& config,
		std::vector<PlannedUnit> units,
		UnitCallback onUnit,
		CompleteCallback onComplete)
	{
		Join();

		{
			std::lock_guard<std::mutex> lock(mutex_);
			config_ = config;
			onUnit_ = std::move(onUnit);
			onComplete_ = std::move(onComplete);
			units_ = std::move(units);
			std::ranges::stable_sort(units_, {}, &PlannedUnit::priority);
			next_ = 0;
			completed_ = 0;
			gatedTotal_ = static_cast<std::size_t>(std::ranges::count_if(units_, [](const PlannedUnit& u) {
				return u.priority <= kLastGatedPriority;
			}));
			gatedCompleted_ = 0;
			succeeded_ = 0;
			failed_ = 0;
			skipped_ = 0;
			activeWorkers_ = 0;
			stopRequested_ = false;
			replacedAnyTri_ = false;
			currentSetName_.clear();

			{
				std::lock_guard<std::mutex> refLock(refLoadMutex_);
				femaleRef_.reset();
				maleRef_.reset();
				femaleRefAttempted_ = false;
				maleRefAttempted_ = false;
				femaleRefError_.clear();
				maleRefError_.clear();
			}
		}

		if (units_.empty()) {
			if (onComplete_) {
				onComplete_();
			}
			return;
		}

		const std::size_t count = std::clamp<std::size_t>(config.numThreads == 0 ? 2 : config.numThreads, 1, 16);
		workers_.reserve(count);
		for (std::size_t i = 0; i < count; ++i) {
			workers_.emplace_back(&Scheduler::WorkerLoop, this);
		}
	}

	void Scheduler::SetWorkerLimit(std::size_t limit)
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			workerLimit_ = (std::max)(limit, std::size_t{ 1 });
		}
		cvWork_.notify_all();
	}

	bool Scheduler::IsIdleLocked() const noexcept
	{
		return next_ >= units_.size() && activeWorkers_ == 0;
	}

	bool Scheduler::WaitSlice(std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lock(mutex_);
		return cvDone_.wait_for(lock, timeout, [this]() {
			return IsIdleLocked() || stopRequested_;
		});
	}

	bool Scheduler::WaitGated(std::chrono::milliseconds timeout)
	{
		std::unique_lock<std::mutex> lock(mutex_);
		return cvDone_.wait_for(lock, timeout, [this]() {
			return gatedCompleted_ >= gatedTotal_ || stopRequested_;
		});
	}

	bool Scheduler::IsIdle() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return IsIdleLocked();
	}

	bool Scheduler::HasGatedWork() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return gatedCompleted_ < gatedTotal_ && !stopRequested_;
	}

	SchedulerProgress Scheduler::GetProgress() const
	{
		std::lock_guard<std::mutex> lock(mutex_);
		SchedulerProgress p;
		p.total = units_.size();
		p.completed = completed_;
		p.succeeded = succeeded_;
		p.failed = failed_;
		p.skipped = skipped_;
		p.gatedTotal = gatedTotal_;
		p.gatedCompleted = gatedCompleted_;
		p.idle = IsIdleLocked();
		p.replacedAnyTri = replacedAnyTri_;
		p.currentSetName = currentSetName_;
		return p;
	}

	bool Scheduler::ConsumeReplacedAnyTri()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		const bool was = replacedAnyTri_;
		replacedAnyTri_ = false;
		return was;
	}

	void Scheduler::RequestStop()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stopRequested_ = true;
		}
		cvWork_.notify_all();
		cvDone_.notify_all();
	}

	void Scheduler::Join()
	{
		RequestStop();
		for (auto& w : workers_) {
			if (w.joinable()) {
				w.join();
			}
		}
		workers_.clear();
	}

	const std::filesystem::path& Scheduler::OutputDir() const noexcept
	{
		return config_.outputDir.empty() ? config_.dataDir : config_.outputDir;
	}

	const ConformReference* Scheduler::GetOrLoadReference(ReferenceBodyKind kind, std::string& outError)
	{
		std::lock_guard<std::mutex> lock(refLoadMutex_);
		if (kind == ReferenceBodyKind::FemaleBody) {
			if (!femaleRefAttempted_) {
				femaleRefAttempted_ = true;
				if (config_.femaleRefBody) {
					auto ref = std::make_shared<ConformReference>();
					if (ConformReference::Load(*config_.femaleRefBody, config_.projectPath, *ref, femaleRefError_)) {
						femaleRef_ = std::move(ref);
					}
				} else {
					femaleRefError_ = "No female reference body SliderSet available";
				}
			}
			if (!femaleRef_) {
				outError = femaleRefError_;
			}
			return femaleRef_.get();
		} else {
			if (!maleRefAttempted_) {
				maleRefAttempted_ = true;
				if (config_.maleRefBody) {
					auto ref = std::make_shared<ConformReference>();
					if (ConformReference::Load(*config_.maleRefBody, config_.projectPath, *ref, maleRefError_)) {
						maleRef_ = std::move(ref);
					}
				} else {
					maleRefError_ = "No male reference body SliderSet available";
				}
			}
			if (!maleRef_) {
				outError = maleRefError_;
			}
			return maleRef_.get();
		}
	}

	void Scheduler::RunConform(PlannedUnit& item, UnitOutcome& outcome)
	{
		const ConformReference* ref = GetOrLoadReference(item.refKind, outcome.errorMessage);
		if (!ref) {
			if (outcome.errorMessage.empty()) {
				outcome.errorMessage = "Failed to load reference body";
			}
			return;
		}

		const auto relNifs = Writer::NifRelPaths(item.outputStem, item.layout);
		const bool fromArchive = !item.memNifBig.empty();

		ConformRequest creq;
		creq.outputStem = item.outputStem;
		creq.layout = item.layout;
		creq.dataDir = config_.dataDir;
		creq.memNifSmall = std::move(item.memNifSmall);
		creq.memNifBig = std::move(item.memNifBig);
		creq.reference = ref;
		creq.options = config_.conformOptions;
		creq.presets = config_.presets;
		creq.presetName = item.presetName;
		creq.stampAutoSlideMarker = config_.stampAutoSlideMarker;
		creq.fingerprint = item.fingerprint;
		creq.skipIfAlreadyMorphed = true;

		OwnershipInfo source;
		if (!fromArchive) {
			source = Writer::ReadAutoSlideMarker(config_.dataDir / PathUtil::Utf8Path(relNifs.front()));
			if (source.presetBaked) {
				// Our own earlier output, already shaped by a preset. Shaping it again would add both
				// presets up, so start over from the original.
				creq.dataDir = config_.backupDir;
			}
		}

		auto conformed = AutoConform::ConformInMemory(creq);
		outcome.warnings = std::move(conformed.warnings);
		outcome.genWeights = (conformed.layout == OutputNifLayout::GenWeights);
		outcome.conformedShapes = conformed.conformedShapes;
		outcome.conformedSliders = conformed.conformedSliders;
		outcome.errorMessage = std::move(conformed.errorMessage);
		// Not with a file that could not be read or an original from the backup folder: neither is part of the attempt.
		outcome.wouldFailAgain = !source.presetBaked &&
			(conformed.status == ConformInMemoryResult::Status::NotEligible ||
				conformed.status == ConformInMemoryResult::Status::NoMorphsGenerated ||
				conformed.status == ConformInMemoryResult::Status::UnsupportedNifVersion ||
				conformed.status == ConformInMemoryResult::Status::VertexCountMismatch);

		if (conformed.status == ConformInMemoryResult::Status::NotEligible ||
			conformed.status == ConformInMemoryResult::Status::AlreadyMorphed ||
			conformed.status == ConformInMemoryResult::Status::NoMorphsGenerated) {
			outcome.skipped = true;
			return;
		}
		if (conformed.status != ConformInMemoryResult::Status::Ok) {
			if (source.presetBaked) {
				outcome.errorMessage += " (the original mesh is needed to change the preset; delete this armor's "
				                        "AutoSlide meshes so that the original is used again)";
			}
			return;
		}

		if (conformed.presetBaked && !source.presetBaked && !config_.backupDir.empty()) {
			for (std::size_t i = 0; i < relNifs.size(); ++i) {
				std::error_code ec;
				if (source.ownership == FileOwnership::Owned &&
					std::filesystem::is_regular_file(config_.backupDir / PathUtil::Utf8Path(relNifs[i]), ec)) {
					continue;  // the real original was saved when it was first replaced
				}
				const bool isSmall = item.layout == OutputNifLayout::GenWeights && i == 0;
				const bool saved = fromArchive
					? Writer::BackupBytes(isSmall ? creq.memNifSmall : creq.memNifBig, config_.backupDir, relNifs[i], outcome.errorMessage)
					: Writer::BackupFile(config_.dataDir / PathUtil::Utf8Path(relNifs[i]), config_.backupDir, relNifs[i], outcome.errorMessage);
				if (!saved) {
					return;
				}
			}
		}

		CommitRequest wreq;
		wreq.dataDir = OutputDir();
		wreq.outputStem = item.outputStem;
		wreq.genWeights = (conformed.layout == OutputNifLayout::GenWeights);
		wreq.explicitLayout = conformed.layout;
		wreq.allowForeignOverwrite = item.allowForeignOverwrite;
		wreq.backupDir = config_.backupDir;
		wreq.nifBig = &conformed.nifBig;
		wreq.nifSmall = (conformed.layout == OutputNifLayout::GenWeights) ? &conformed.nifSmall : nullptr;
		wreq.tri = conformed.hasTri ? &conformed.tri : nullptr;
		RecordCommit(Writer::CommitUnit(wreq), item.replacesExistingTri && conformed.hasTri, outcome);
	}

	void Scheduler::RunBodySlideSet(PlannedUnit& item, UnitOutcome& outcome)
	{
		BuildRequest req;
		req.setName = item.setEntry->name;
		req.sourceOspFile = item.setEntry->sourceFile;
		req.projectPath = PathUtil::PathToUtf8(config_.projectPath);
		req.outputDataDir = PathUtil::PathToUtf8(config_.dataDir);
		req.presets = config_.presets;
		req.presetName = item.presetName;
		req.buildSelection = config_.buildSelection;
		req.sliderDefaults = item.sliderDefaults;
		req.buildTriMorphs = config_.buildTriMorphs;
		req.stampAutoSlideMarker = config_.stampAutoSlideMarker;
		req.fingerprint = item.fingerprint;

		auto built = BuildPipeline::BuildInMemory(req);
		outcome.warnings = std::move(built.warnings);
		outcome.genWeights = built.genWeights;
		if (built.status != BuildInMemoryResult::Status::Ok) {
			outcome.errorMessage = std::move(built.errorMessage);
			std::error_code ec;
			const auto inputNif = config_.projectPath / "ShapeData" / PathUtil::Utf8Path(item.setEntry->dataFolder) /
			                      PathUtil::Utf8Path(item.setEntry->inputFile);
			// Only what the input mesh alone decides: the slider data files are not part of the fingerprint.
			outcome.wouldFailAgain =
				built.status == BuildInMemoryResult::Status::UnsupportedNifVersion ||
				(built.status == BuildInMemoryResult::Status::FailedLoadNif && !std::filesystem::exists(inputNif, ec) && !ec);
			return;
		}

		if (!item.installedRelNifs.empty()) {
			auto installed = Writer::CompareInstalledMeshes(built, config_.dataDir, item.installedRelNifs);
			if (installed.matches) {
				outcome.success = true;
				outcome.keptInstalled = true;
				outcome.committedFileStamps = std::move(installed.fileStamps);
				return;
			}
			outcome.installedDetail = std::move(installed.detail);
		}

		CommitRequest creq;
		creq.dataDir = OutputDir();
		creq.outputStem = item.setEntry->outputStem;
		creq.genWeights = built.genWeights;
		creq.allowForeignOverwrite = item.allowForeignOverwrite;
		creq.backupDir = config_.backupDir;
		creq.nifBig = &built.nifBig;
		creq.nifSmall = built.genWeights ? &built.nifSmall : nullptr;
		creq.tri = built.hasTri ? &built.tri : nullptr;
		RecordCommit(Writer::CommitUnit(creq), item.replacesExistingTri && built.hasTri, outcome);
	}

	UnitOutcome Scheduler::RunUnit(PlannedUnit& item)
	{
		UnitOutcome outcome;
		outcome.isConform = item.kind == UnitKind::AutoConform;
		outcome.outputStem = item.setEntry ? item.setEntry->outputStem : item.outputStem;
		outcome.setName = item.setEntry ? item.setEntry->name : "AutoConform";
		outcome.presetName = item.presetName;
		outcome.fingerprint = item.fingerprint;
		outcome.attempt = item.attempt;
		outcome.priority = item.priority;

		// One broken mesh must not take the game down with it.
		try {
			if (outcome.isConform) {
				RunConform(item, outcome);
			} else if (item.setEntry) {
				RunBodySlideSet(item, outcome);
			}
		} catch (const std::exception& e) {
			outcome.success = false;
			outcome.errorMessage = std::string("Unexpected error: ") + e.what();
		}
		return outcome;
	}

	void Scheduler::WorkerLoop()
	{
		// The game always goes first when both want the CPU.
		::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

		for (;;) {
			PlannedUnit item;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cvWork_.wait(lock, [this]() {
					return stopRequested_ || next_ >= units_.size() || activeWorkers_ < workerLimit_;
				});
				if (stopRequested_ || next_ >= units_.size()) {
					return;
				}

				item = std::move(units_[next_++]);
				++activeWorkers_;
				currentSetName_ = item.setEntry ? item.setEntry->name : item.outputStem;
			}

			const UnitOutcome outcome = RunUnit(item);

			// Reported while this worker still counts as active, so that nobody sees the batch as
			// finished before its last result has been recorded.
			if (onUnit_) {
				onUnit_(outcome);
			}

			bool allDone = false;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				++completed_;
				if (outcome.priority <= kLastGatedPriority) {
					++gatedCompleted_;
				}
				if (outcome.skipped) {
					++skipped_;
				} else if (outcome.success) {
					++succeeded_;
					replacedAnyTri_ = replacedAnyTri_ || outcome.replacedTri;
				} else {
					++failed_;
				}
				--activeWorkers_;
				allDone = IsIdleLocked();
			}
			cvWork_.notify_all();

			if (allDone) {
				{
					std::lock_guard<std::mutex> refLock(refLoadMutex_);
					femaleRef_.reset();
					maleRef_.reset();
				}
				if (onComplete_) {
					onComplete_();
				}
			}
			cvDone_.notify_all();
		}
	}
}
