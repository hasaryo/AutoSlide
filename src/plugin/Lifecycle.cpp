// SPDX-License-Identifier: GPL-3.0-or-later
#include "Lifecycle.h"
#include "ArmaIndex.h"
#include "LoadGate.h"
#include "OutputMount.h"
#include "Refresh.h"
#include "ResourceProbe.h"
#include "Settings.h"
#include "SkeeBridge.h"

#include "bodyslide/BuildPipeline.h"
#include "core/BsaIndex.h"
#include "core/Catalog.h"
#include "core/Fingerprint.h"
#include "core/InstalledBody.h"
#include "core/Manifest.h"
#include "core/PathUtil.h"
#include "core/Planner.h"
#include "core/ProjectLocator.h"
#include "core/Scheduler.h"
#include "core/Writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <utility>

namespace AutoSlide::Lifecycle
{
	namespace
	{
		std::filesystem::path GetDataDir()
		{
			return std::filesystem::path(L"Data");
		}

		struct EarlyPassState
		{
			std::thread thread;
			std::atomic<bool> done{ false };

			ProjectLocation location;
			Catalog catalog;
			BsaIndex bsaIndex;
			Manifest manifest;
			// Real folder (output mod or MO2's Overwrite) that outputs are written to. Empty = write to Data\.
			std::filesystem::path outputDir;
			std::filesystem::path overwriteDir;  // MO2 only
			std::string outputModName;
			// The mod manager does not show the output folder in Data\, so only OutputMount makes it visible.
			bool outputHiddenFromData = false;
			std::size_t outputModPriorityRank = (std::numeric_limits<std::size_t>::max)();
			std::string femalePreset;  // empty = zeroed sliders
			std::string malePreset;
			const CatalogSetEntry* femaleBodyWinner = nullptr;
			const CatalogSetEntry* maleBodyWinner = nullptr;
			std::string femaleRefFp;
			std::string maleRefFp;
		};

		// Everything that owns a thread is never destroyed: closing the game in the middle of a build
		// would otherwise run the destructor of a thread that is still joinable and crash on exit.
		EarlyPassState& g_early = *new EarlyPassState;

		bool WritesOutsideData()
		{
			return !g_early.outputDir.empty();
		}

		std::filesystem::path GetOutputDir()
		{
			return WritesOutsideData() ? g_early.outputDir : GetDataDir();
		}

		std::filesystem::path GetManifestPath()
		{
			return GetOutputDir() / "SKSE" / "Plugins" / "AutoSlide" / "manifest.json";
		}

		std::filesystem::path GetBackupDir()
		{
			return GetOutputDir() / "SKSE" / "Plugins" / "AutoSlide" / "Backup";
		}

		// The output folder is shown in Data\ when AutoSlide's record is the same in both places.
		bool IsOutputHiddenFromData()
		{
			const auto rel = std::filesystem::path("SKSE") / "Plugins" / "AutoSlide" / "manifest.json";
			const auto read = [](const std::filesystem::path& path) {
				std::ifstream in(path, std::ios::binary);
				return in ? std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) : std::string{};
			};
			const std::string own = read(g_early.outputDir / rel);
			return !own.empty() && own != read(GetDataDir() / rel);
		}

		std::string CurrentUtcIso8601()
		{
			const auto now = std::chrono::system_clock::now();
			const std::time_t tt = std::chrono::system_clock::to_time_t(now);
			std::tm tmUtc{};
			gmtime_s(&tmUtc, &tt);
			std::ostringstream oss;
			oss << std::put_time(&tmUtc, "%Y-%m-%dT%H:%M:%SZ");
			return oss.str();
		}

		ArmaIndexData g_armaIndex;
		Scheduler& g_scheduler = *new Scheduler;

		constexpr auto kManifestSaveInterval = std::chrono::seconds(5);
		std::mutex g_manifestMutex;
		std::chrono::steady_clock::time_point g_lastManifestSave;

		std::atomic<bool> g_inGame{ false };
		std::atomic<bool> g_gatePassed{ false };
		std::atomic<bool> g_sessionBuiltNew{ false };

		std::mutex g_verifyMutex;
		std::string g_sampleVerifyRelNif;
		std::string g_sampleVerifyFp;
		bool g_sampleVerifyExistsInData = false;

		// Puts the output folder above everything else, so that meshes built in this session are used
		// without a restart. Not done otherwise: patches made from these meshes later, like PGPatcher's,
		// have to win over them.
		void EnsureOutputMountVerifiedOnMainThread()
		{
			if (!WritesOutsideData() ||
				!(g_sessionBuiltNew.load(std::memory_order_acquire) || g_early.outputHiddenFromData)) {
				return;
			}
			OutputMount::EnsureMounted(g_early.outputDir);
			std::string relNif;
			std::string fp;
			{
				std::lock_guard<std::mutex> lock(g_verifyMutex);
				relNif = g_sampleVerifyRelNif;
				fp = g_sampleVerifyFp;
			}
			if (!relNif.empty() && !fp.empty()) {
				OutputMount::VerifyOverridesData(relNif, fp);
			}
		}

		std::mutex g_lateMutex;
		std::vector<std::string> g_lateBuiltStems;
		bool g_lateReplacedTri = false;

		std::thread& g_foreignCheckThread = *new std::thread;

		enum class PlanPhase
		{
			Idle,
			Planning,
			ProbingBsa,
			Ready
		};

		std::mutex g_planMutex;
		std::condition_variable g_planCv;
		PlanPhase g_planPhase = PlanPhase::Idle;
		std::thread& g_planThread = *new std::thread;
		std::atomic<bool> g_planStarted{ false };
		std::atomic<std::size_t> g_planDone{ 0 };
		std::atomic<std::size_t> g_planTotal{ 0 };
		Stage1PlanResult g_pendingStage1;
		std::size_t g_bsaProbeIndex = 0;
		bool g_overrideUnmorphedBsa = true;
		std::chrono::steady_clock::time_point g_bsaProbeStart;

		void RunEarlyPass()
		{
			const auto dataDir = GetDataDir();
			const std::string dataDirUtf8 = PathUtil::PathToUtf8(std::filesystem::absolute(dataDir));

			g_early.location = ProjectLocator::Locate(dataDir, Settings::GetBodySlidePath());
			if (!g_early.location.found) {
				logs::warn("EarlyPass: no BodySlide SliderSets folder found under Data or configured path");
				g_early.done.store(true, std::memory_order_release);
				return;
			}

			logs::info("EarlyPass: located BodySlide project at '{}'", PathUtil::PathToUtf8(g_early.location.projectPath));

			g_early.catalog.Scan(g_early.location);
			logs::info("EarlyPass: scanned {} SliderSet(s)", g_early.catalog.AllSets().size());
			if (!g_early.catalog.Mo2ProfileName().empty()) {
				logs::info("EarlyPass: detected MO2 profile '{}' ({} enabled mod(s)) for conflict resolution",
					g_early.catalog.Mo2ProfileName(), g_early.catalog.Mo2EnabledModCount());
			}

			const std::string outputModSetting = Settings::GetOutputMod();
			const auto mo2Out = g_early.catalog.ResolveMo2OutputMod(outputModSetting, dataDir);
			g_early.overwriteDir = mo2Out.overwriteDir;
			if (const std::string outputPath = Settings::GetOutputPath(); !outputPath.empty()) {
				const auto dir = PathUtil::PathFromSetting(outputPath);
				std::error_code ec;
				std::filesystem::create_directories(dir, ec);
				if (std::filesystem::is_directory(dir, ec)) {
					g_early.outputDir = dir;
					logs::info("EarlyPass: writing to '{}' (sOutputPath)", PathUtil::PathToUtf8(dir));
				} else {
					logs::warn("EarlyPass: ignoring sOutputPath '{}': the folder '{}' does not exist and could not be created",
						outputPath, PathUtil::PathToUtf8(dir));
				}
			}
			if (!g_early.outputDir.empty()) {
				// sOutputPath decides
			} else if (mo2Out.status == Mo2OutputModResult::Status::Enabled) {
				g_early.outputDir = mo2Out.dir;
				g_early.outputModName = mo2Out.matchedModName;
				g_early.outputModPriorityRank = mo2Out.priorityRank;
				logs::info(
					"EarlyPass: detected enabled MO2 output mod '{}' -> writing directly to '{}' (Overwrite will stay clean)",
					g_early.outputModName,
					PathUtil::PathToUtf8(g_early.outputDir));
			} else if (mo2Out.status != Mo2OutputModResult::Status::NoMo2Detected) {
				const char* reason = outputModSetting.empty()                                      ? "sOutputMod is empty" :
				                     mo2Out.status == Mo2OutputModResult::Status::DisabledInModlist ? "the mod is disabled" :
				                     mo2Out.status == Mo2OutputModResult::Status::DirMissing        ? "the mod's folder does not exist" :
				                                                                                      "there is no such mod in the profile";
				// The real folder, not Data\: MO2 redirects a write over an existing Data\ file into the mod
				// that owns the file, which would replace the originals inside other mods.
				std::error_code ec;
				std::filesystem::create_directories(mo2Out.overwriteDir, ec);
				if (std::filesystem::is_directory(mo2Out.overwriteDir, ec)) {
					g_early.outputDir = mo2Out.overwriteDir;
				}
				logs::info("EarlyPass: not using MO2 output mod '{}' (profile '{}'): {}; writing to '{}'",
					outputModSetting, mo2Out.profileName, reason, PathUtil::PathToUtf8(GetOutputDir()));
			} else {
				logs::info("EarlyPass: MO2 not detected; writing to Data\\ (replaced meshes are saved to '{}')",
					PathUtil::PathToUtf8(GetBackupDir()));
			}

			g_early.manifest.Load(GetManifestPath());
			g_early.outputHiddenFromData = WritesOutsideData() && IsOutputHiddenFromData();
			if (g_early.outputHiddenFromData) {
				logs::info("EarlyPass: the game does not see '{}' in Data\\, so AutoSlide shows its meshes to the game itself",
					PathUtil::PathToUtf8(g_early.outputDir));
			}

			const std::string presetSetting = Settings::GetPreset();
			if (!presetSetting.empty() && !PathUtil::EqualsInsens(presetSetting, "auto") &&
				!PathUtil::EqualsInsens(presetSetting, "@body") && !g_early.catalog.FindPreset(presetSetting)) {
				logs::warn("EarlyPass: there is no BodySlide preset named '{}'; using sPreset=auto instead", presetSetting);
			}
			const std::string inGameBodyMod = Catalog::FindInGameBodyMod(dataDir);
			InstalledBodies installedBodies;
			std::unordered_map<std::string, PresetChoice> presets;
			for (const auto& bodyStem : { kFemaleBodyStem, kMaleBodyStem }) {
				auto preset = g_early.catalog.ChoosePresetBySetting(presetSetting, inGameBodyMod, bodyStem);
				const auto& installed = installedBodies[bodyStem] = InspectInstalledBody(
					g_early.catalog, g_early.manifest, dataDir, g_early.location.projectPath, bodyStem, !preset.has_value());
				presets[bodyStem] = preset ? *preset : g_early.catalog.ChoosePresetOfBody(bodyStem, dataDirUtf8, installed);
				if (!preset && !installed.setNames.empty() && !installed.preset && !installed.builtByAutoSlide) {
					logs::warn("EarlyPass: your {} body matches no installed preset, so armor cannot be built in exactly its shape. "
					           "If you moved sliders by hand, save them as a preset in BodySlide and build the body again",
						bodyStem == kFemaleBodyStem ? "female" : "male");
				}
			}
			g_early.femalePreset = presets[kFemaleBodyStem].name;
			g_early.malePreset = presets[kMaleBodyStem].name;

			g_early.catalog.ResolveConflicts(Settings::GetOutputChoices(), dataDirUtf8, installedBodies, Settings::GetNeverBuildNames());
			if (g_early.outputModPriorityRank > 0 &&
				g_early.outputModPriorityRank != (std::numeric_limits<std::size_t>::max)()) {
				std::string shadowingMod;
				std::size_t bestShadowRank = g_early.outputModPriorityRank;
				for (const auto& [_, entry] : g_early.catalog.WinnersByStem()) {
					if (entry && entry->mo2PriorityRank < bestShadowRank) {
						bestShadowRank = entry->mo2PriorityRank;
						shadowingMod = entry->mo2ModName;
					}
				}
				if (!shadowingMod.empty()) {
					logs::warn(
						"EarlyPass: MO2 mod '{}' sits below '{}' in priority; move '{}' to the bottom of MO2's left pane so its outputs win on subsequent launches",
						g_early.outputModName,
						shadowingMod,
						g_early.outputModName);
				}
			}
			for (const auto& bodyStem : { kFemaleBodyStem, kMaleBodyStem }) {
				if (const auto* bodyWinner = g_early.catalog.FindWinnerByStem(bodyStem)) {
					const auto& preset = presets[bodyStem];
					logs::info("EarlyPass: {} body '{}' (mod: '{}'); it and its armor use {} ({})",
						bodyStem == kFemaleBodyStem ? "female" : "male",
						bodyWinner->name,
						bodyWinner->mo2ModName.empty() ? "Data" : bodyWinner->mo2ModName,
						preset.name.empty() ? "the neutral shape" : "preset '" + preset.name + "'",
						preset.reason);
					if (bodyStem == kFemaleBodyStem) {
						g_early.femaleBodyWinner = bodyWinner;
						g_early.femaleRefFp = Fingerprint::ComputeReferenceBodyFingerprint(*bodyWinner, g_early.location.projectPath);
					} else {
						g_early.maleBodyWinner = bodyWinner;
						g_early.maleRefFp = Fingerprint::ComputeReferenceBodyFingerprint(*bodyWinner, g_early.location.projectPath);
					}
				}
			}
			if (!g_early.femaleBodyWinner && !g_early.maleBodyWinner) {
				logs::warn("EarlyPass: no body mod with BodySlide files found, so armor without BodySlide files gets no morphs");
			}
			for (const auto& cr : g_early.catalog.ConflictLog()) {
				logs::debug("Conflict '{}' -> '{}' ({}, {} candidates)",
					cr.outputStem, cr.winnerSetName, cr.reason, cr.candidates.size());
			}

			g_early.bsaIndex.Build(dataDir);
			for (const auto& w : g_early.bsaIndex.Warnings()) {
				logs::warn("EarlyPass BSA: {}", w);
			}
			logs::info("EarlyPass: indexed {} BSA archive(s), {} entries",
				g_early.bsaIndex.ArchiveCount(), g_early.bsaIndex.EntryCount());

			// Clean up any stale *.autoslide.tmp left by a previous crash
			const auto outDir = GetOutputDir();
			std::vector<std::filesystem::path> cleanupDirs;
			cleanupDirs.push_back(GetManifestPath().parent_path());
			std::unordered_set<std::wstring> seenDirs;
			for (const auto& [stem, _] : g_early.catalog.WinnersByStem()) {
				const auto dir = (outDir / PathUtil::Utf8Path(stem)).parent_path();
				if (seenDirs.insert(dir.native()).second) {
					cleanupDirs.push_back(dir);
				}
			}
			for (const auto& [stem, _] : g_early.manifest.Entries()) {
				const auto dir = (outDir / PathUtil::Utf8Path(stem)).parent_path();
				if (seenDirs.insert(dir.native()).second) {
					cleanupDirs.push_back(dir);
				}
			}
			const std::size_t removedTmp = Writer::CleanupStaleTempFiles(cleanupDirs);
			if (removedTmp > 0) {
				logs::info("EarlyPass: cleaned {} stale *.autoslide.tmp file(s)", removedTmp);
			}

			g_early.done.store(true, std::memory_order_release);
		}

		// g_manifestMutex must be held.
		void SaveManifestLocked()
		{
			if (!g_early.manifest.SaveAtomic(GetManifestPath())) {
				logs::warn("Failed to save manifest to '{}'", PathUtil::PathToUtf8(GetManifestPath()));
			}
			g_lastManifestSave = std::chrono::steady_clock::now();
		}

		// Reloads the actors wearing armor that was finished after the save had started loading.
		void RefreshLateBuiltActors(bool batchDone)
		{
			if (!g_inGame.load(std::memory_order_acquire)) {
				return;
			}
			std::vector<std::string> stems;
			bool replacedTri = false;
			{
				std::lock_guard<std::mutex> lock(g_lateMutex);
				if (g_lateBuiltStems.empty() && !(batchDone && g_lateReplacedTri)) {
					return;
				}
				stems.swap(g_lateBuiltStems);
				replacedTri = std::exchange(g_lateReplacedTri, false);
			}
			if (auto* taskIfc = SKSE::GetTaskInterface(); taskIfc && WritesOutsideData()) {
				taskIfc->AddTask([]() {
					EnsureOutputMountVerifiedOnMainThread();
				});
			}
			Refresh::QueueActorsForBuiltStems(g_armaIndex, stems, replacedTri);
		}

		void RememberSampleForMountCheck(const UnitOutcome& out)
		{
			const auto nif = std::ranges::find_if(out.committedRelPaths, [](const std::string& rel) {
				return PathUtil::ToLowerAscii(rel).ends_with(".nif");
			});
			if (nif == out.committedRelPaths.end()) {
				return;
			}
			std::error_code ec;
			const bool existsInData = std::filesystem::is_regular_file(GetDataDir() / PathUtil::Utf8Path(*nif), ec);
			std::lock_guard<std::mutex> lock(g_verifyMutex);
			if (g_sampleVerifyRelNif.empty() || (!g_sampleVerifyExistsInData && existsInData)) {
				g_sampleVerifyRelNif = *nif;
				g_sampleVerifyFp = out.fingerprint;
				g_sampleVerifyExistsInData = existsInData;
			}
		}

		void OnUnitFinished(const UnitOutcome& out)
		{
			if (out.wouldFailAgain) {
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				g_early.manifest.SetFailure(out.outputStem, ManifestFailure{ out.attempt, out.errorMessage });
				if (std::chrono::steady_clock::now() - g_lastManifestSave >= kManifestSaveInterval) {
					SaveManifestLocked();
				}
			}
			if (out.skipped) {
				logs::info("Skipped '{}' ({})", out.outputStem, out.errorMessage);
				return;
			}
			if (!out.success) {
				logs::warn("Failed '{}': {}", out.isConform ? out.outputStem : out.setName, out.errorMessage);
				return;
			}

			if (out.keptInstalled) {
				logs::info("Kept your own '{}' ('{}'): already the same as this build", out.outputStem, out.setName);
			} else if (out.isConform) {
				logs::info("Conformed '{}' ({} shape(s), {} slider(s), {} file(s))",
					out.outputStem, out.conformedShapes, out.conformedSliders, out.committedRelPaths.size());
			} else {
				logs::info("Built '{}' -> '{}' ({} file(s){}{})", out.setName, out.outputStem, out.committedRelPaths.size(),
					out.installedDetail.empty() ? "" : ", installed mesh not used: ", out.installedDetail);
			}
			for (const auto& w : out.warnings) {
				logs::warn("Build warning '{}': {}", out.isConform ? out.outputStem : out.setName, w);
			}

			if (!out.keptInstalled) {
				if (WritesOutsideData()) {
					RememberSampleForMountCheck(out);
					g_sessionBuiltNew.store(true, std::memory_order_release);
				}
				if (g_gatePassed.load(std::memory_order_acquire)) {
					std::lock_guard<std::mutex> lock(g_lateMutex);
					// A wig looks the same before and after, so reloading its wearer would only cause flicker.
					if (out.priority != kPriorityHair) {
						g_lateBuiltStems.push_back(out.outputStem);
					}
					g_lateReplacedTri = g_lateReplacedTri || out.replacedTri;
				}
			}

			bool saved = false;
			{
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				g_early.manifest.Upsert(out.outputStem, ManifestEntry{
					out.setName,
					"",
					out.fingerprint,
					out.presetName,
					out.committedRelPaths,
					CurrentUtcIso8601(),
					out.committedFileStamps,
					out.keptInstalled
				});
				// Saved along the way as well, so that closing the game early loses nothing.
				if (std::chrono::steady_clock::now() - g_lastManifestSave >= kManifestSaveInterval) {
					SaveManifestLocked();
					saved = true;
				}
			}
			if (saved) {
				RefreshLateBuiltActors(false);
			}
		}

		void OnAllUnitsFinished()
		{
			{
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				SaveManifestLocked();
			}
			const auto prog = g_scheduler.GetProgress();
			logs::info("All builds finished ({} unit(s), {} succeeded, {} failed, {} skipped)",
				prog.total, prog.succeeded, prog.failed, prog.skipped);
			RefreshLateBuiltActors(true);
		}

		// MO2's Overwrite wins over every mod, so meshes that BodySlide left there hide the ones in the
		// output mod from the next launch on.
		void WarnAboutMeshesInOverwrite(const PlanResult& plan)
		{
			if (g_early.overwriteDir.empty() || g_early.outputDir == g_early.overwriteDir) {
				return;
			}
			std::unordered_set<std::string> hidden;
			const auto check = [&hidden](const std::string& relPath) {
				std::error_code ec;
				if (std::filesystem::is_regular_file(g_early.overwriteDir / PathUtil::Utf8Path(relPath), ec)) {
					hidden.insert(relPath);
				}
			};
			for (const auto& u : plan.units) {
				for (const auto& rel : Writer::NifRelPaths(u.outputStem, u.layout)) {
					check(rel);
				}
			}
			{
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				for (const auto& [_, entry] : g_early.manifest.Entries()) {
					if (!entry.keptInstalled) {
						for (const auto& st : entry.fileStamps) {
							check(st.relPath);
						}
					}
				}
			}
			if (!hidden.empty()) {
				logs::warn("{} file(s) in MO2's Overwrite folder hide the ones AutoSlide builds (for example '{}'). "
				           "Right-click Overwrite in MO2, choose 'Create Mod' and place that mod above '{}'",
					hidden.size(), *hidden.begin(),
					g_early.outputModName.empty() ? PathUtil::PathToUtf8(g_early.outputDir) : g_early.outputModName);
			}
		}

		void LaunchPlannedWork(PlanResult&& plan)
		{
			const auto gated = std::ranges::count_if(plan.units, [](const PlannedUnit& u) {
				return u.priority <= kLastGatedPriority;
			});
			logs::info("Planner: {} unit(s) queued ({} before a save can load, {} wig/extra unit(s) in the background), "
			           "{} skipped, {} finished earlier and put back on record, {} foreign body check(s)",
				plan.units.size(), gated, plan.units.size() - static_cast<std::size_t>(gated),
				plan.skipped.size(), plan.recovered.size(), plan.foreignBodyChecks.size());

			if (!plan.recovered.empty()) {
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				for (auto& r : plan.recovered) {
					r.entry.builtAtUtc = CurrentUtcIso8601();
					g_early.manifest.Upsert(r.outputStem, std::move(r.entry));
				}
				SaveManifestLocked();
			}

			std::size_t keptForeign = 0;
			std::size_t leftOut = 0;
			std::size_t failedBefore = 0;
			for (const auto& s : plan.skipped) {
				if (s.reason == SkipReason::ForeignFile) {
					++keptForeign;
					logs::debug("Kept existing '{}' ('{}'): {}", s.outputStem, s.setName, s.detail);
				} else if (s.reason == SkipReason::Excluded) {
					++leftOut;
					logs::debug("Left out '{}' ('{}'): sNeverBuild", s.outputStem, s.setName);
				} else if (s.reason == SkipReason::SetOutput) {
					logs::debug("Not conforming '{}': {}", s.outputStem, s.detail);
				} else if (s.reason == SkipReason::FailedBefore) {
					++failedBefore;
					logs::debug("Not trying '{}' ('{}') again: {}", s.outputStem, s.setName, s.detail);
				}
			}
			if (leftOut > 0) {
				logs::info("Left out {} mesh(es) because of sNeverBuild (bDebugLogging = true lists them)", leftOut);
			}
			if (failedBefore > 0) {
				logs::info("Left alone {} mesh(es) that could not be built before and have not changed since "
				           "(bDebugLogging = true lists them)", failedBefore);
			}
			if (keptForeign > 0) {
				logs::info("Kept {} existing mesh(es) without comparing them, because of sLooseFilePolicy or morphs made by "
				           "their author (bDebugLogging = true lists them)", keptForeign);
			}

			if (!plan.foreignBodyChecks.empty()) {
				auto checks = std::move(plan.foreignBodyChecks);
				const auto projPath = g_early.location.projectPath;
				if (g_foreignCheckThread.joinable()) {
					g_foreignCheckThread.join();
				}
				g_foreignCheckThread = std::thread([checks = std::move(checks), projPath]() {
					for (const auto& chk : checks) {
						const auto* entry = g_early.catalog.FindSetByName(chk.setName);
						if (!entry) {
							continue;
						}
						BuildRequest breq;
						breq.setName = entry->name;
						breq.sourceOspFile = entry->sourceFile;
						breq.projectPath = PathUtil::PathToUtf8(projPath);
						breq.presets = &g_early.catalog.Presets();
						breq.presetName = chk.presetName;
						breq.buildSelection = &g_early.catalog.GetBuildSelection();
						const auto mm = Writer::CheckInstalledBodyMismatch(chk.looseBodyNifPath, breq);
						if (mm.mismatchDetected) {
							logs::warn(
								"Your own body mesh '{}' is kept, but armor uses {}, which is a different shape ({}). They may not fit together",
								PathUtil::PathToUtf8(chk.looseBodyNifPath),
								breq.presetName.empty() ? "the neutral shape" : "preset '" + breq.presetName + "'",
								mm.detail);
						}
					}
				});
			}

			if (plan.units.empty()) {
				return;
			}

			SchedulerConfig scfg;
			scfg.dataDir = GetDataDir();
			scfg.outputDir = g_early.outputDir;
			scfg.backupDir = GetBackupDir();
			scfg.projectPath = g_early.location.projectPath;
			scfg.presets = &g_early.catalog.Presets();
			scfg.buildSelection = &g_early.catalog.GetBuildSelection();
			scfg.buildTriMorphs = Settings::BuildTriMorphs();
			scfg.stampAutoSlideMarker = true;
			const std::size_t idleThreads = Settings::GetThreads(false);
			const std::size_t inGameThreads = Settings::GetThreads(true);
			scfg.numThreads = (std::max)(idleThreads, inGameThreads);
			scfg.femaleRefBody = g_early.femaleBodyWinner;
			scfg.maleRefBody = g_early.maleBodyWinner;
			scfg.conformOptions = Settings::GetConformOptions();

			logs::info("Building with {} thread(s), {} while playing", idleThreads, inGameThreads);
			g_scheduler.SetWorkerLimit(g_gatePassed.load(std::memory_order_acquire) ? inGameThreads : idleThreads);
			{
				std::lock_guard<std::mutex> lock(g_manifestMutex);
				g_lastManifestSave = std::chrono::steady_clock::now();
			}
			g_scheduler.Start(scfg, std::move(plan.units), OnUnitFinished, OnAllUnitsFinished);
		}

		void OnProbeBsaBatchTask();

		bool StepBsaProbes(std::chrono::milliseconds budget, std::size_t& outDone, std::size_t& outTotal)
		{
			{
				std::lock_guard<std::mutex> lock(g_planMutex);
				if (g_planPhase != PlanPhase::ProbingBsa) {
					outDone = 0;
					outTotal = 0;
					return g_planPhase == PlanPhase::Ready || g_planPhase == PlanPhase::Idle;
				}
				outTotal = g_pendingStage1.pendingBsaProbes.size();
				outDone = g_bsaProbeIndex;
			}

			if (budget.count() <= 0) {
				return false;
			}

			const auto start = std::chrono::steady_clock::now();
			while (g_bsaProbeIndex < g_pendingStage1.pendingBsaProbes.size()) {
				const auto& item = g_pendingStage1.pendingBsaProbes[g_bsaProbeIndex];
				if (item.isConform) {
					ProbeResult probePrimary;
					std::string bytesPrimary;
					std::string bytesSecondary;
					const auto status = ResourceProbe::ReadArchiveNifForConform(item.probeRelNif, bytesPrimary, &probePrimary);
					if (status == ArchiveConformReadStatus::Eligible && !item.probeRelNifSecondary.empty()) {
						const auto secStatus = ResourceProbe::ReadArchiveNifForConform(item.probeRelNifSecondary, bytesSecondary);
						if (secStatus != ArchiveConformReadStatus::Eligible) {
							bytesPrimary.clear();
							bytesSecondary.clear();
						}
					}
					Planner::ResolveConformBsaProbe(
						item,
						probePrimary,
						std::move(bytesPrimary),
						std::move(bytesSecondary),
						g_pendingStage1.partial);
				} else {
					const ProbeResult probe = ResourceProbe::ProbeArchiveNif(item.probeRelNif);
					Planner::ResolveBsaProbe(item, probe, g_overrideUnmorphedBsa, g_pendingStage1.partial);
				}
				++g_bsaProbeIndex;
				outDone = g_bsaProbeIndex;

				if (std::chrono::steady_clock::now() - start >= budget) {
					break;
				}
			}

			if (g_bsaProbeIndex >= g_pendingStage1.pendingBsaProbes.size()) {
				const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - g_bsaProbeStart).count();
				logs::info("BSA probe finished in {} ms ({} archive candidate(s))", elapsedMs, outTotal);

				Planner::FinalizePlanOrder(g_pendingStage1.partial);
				LaunchPlannedWork(std::move(g_pendingStage1.partial));
				g_pendingStage1 = Stage1PlanResult{};
				g_bsaProbeIndex = 0;

				{
					std::lock_guard<std::mutex> lock(g_planMutex);
					g_planPhase = PlanPhase::Ready;
				}
				g_planCv.notify_all();
				return true;
			}

			return false;
		}

		void OnProbeBsaBatchTask()
		{
			std::size_t done = 0;
			std::size_t total = 0;
			if (!StepBsaProbes(std::chrono::milliseconds(8), done, total)) {
				if (auto* taskIfc = SKSE::GetTaskInterface()) {
					taskIfc->AddTask([]() {
						OnProbeBsaBatchTask();
					});
				}
			}
		}

		void RunBackgroundPlan()
		{
			if (g_early.thread.joinable()) {
				g_early.thread.join();
			}

			if (!g_early.location.found) {
				{
					std::lock_guard<std::mutex> lock(g_planMutex);
					g_planPhase = PlanPhase::Ready;
				}
				g_planCv.notify_all();
				return;
			}

			PlannerConfig pcfg;
			pcfg.dataDir = GetDataDir();
			pcfg.outputDir = g_early.outputDir;
			pcfg.projectPath = g_early.location.projectPath;
			pcfg.presetName = g_early.femalePreset;
			pcfg.malePresetName = g_early.malePreset;
			pcfg.buildBody = Settings::BuildBody();
			pcfg.progressDone = &g_planDone;
			pcfg.progressTotal = &g_planTotal;
			pcfg.buildTriMorphs = Settings::BuildTriMorphs();
			pcfg.buildUnreferenced = Settings::BuildUnreferenced();
			pcfg.overrideUnmorphedBsa = Settings::OverrideUnmorphedBsa();
			pcfg.looseFilePolicy = Settings::GetLooseFilePolicy();
			pcfg.alwaysBuildGlobs = Settings::GetAlwaysBuildGlobs();
			pcfg.neverBuildGlobs = Settings::GetNeverBuildPaths();
			pcfg.autoConform = Settings::AutoConform();
			pcfg.autoConformBsa = Settings::AutoConformBsa();
			pcfg.conformOptions = Settings::GetConformOptions();
			if (g_early.femaleBodyWinner) {
				pcfg.femaleRefSetName = g_early.femaleBodyWinner->name;
				pcfg.femaleRefFp = g_early.femaleRefFp;
				pcfg.femaleRefSliders = &g_early.femaleBodyWinner->sliderNames;
				pcfg.femaleBody = g_early.femaleBodyWinner;
			}
			if (g_early.maleBodyWinner) {
				pcfg.maleRefSetName = g_early.maleBodyWinner->name;
				pcfg.maleRefFp = g_early.maleRefFp;
				pcfg.maleRefSliders = &g_early.maleBodyWinner->sliderNames;
				pcfg.maleBody = g_early.maleBodyWinner;
			}

			const auto t0 = std::chrono::steady_clock::now();
			auto stage1 = Planner::PlanStage1(
				g_early.catalog,
				g_early.bsaIndex,
				g_early.manifest,
				pcfg,
				g_armaIndex.referencedStems,
				&g_armaIndex.stemMeta);
			const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - t0).count();

			logs::info(
				"PlanStage1 finished in {} ms ({} immediate unit(s), {} archive probe(s), {} skipped)",
				elapsedMs,
				stage1.partial.units.size(),
				stage1.pendingBsaProbes.size(),
				stage1.partial.skipped.size());

			WarnAboutMeshesInOverwrite(stage1.partial);

			if (stage1.pendingBsaProbes.empty()) {
				Planner::FinalizePlanOrder(stage1.partial);
				LaunchPlannedWork(std::move(stage1.partial));
				{
					std::lock_guard<std::mutex> lock(g_planMutex);
					g_planPhase = PlanPhase::Ready;
				}
				g_planCv.notify_all();
				return;
			}

			{
				std::lock_guard<std::mutex> lock(g_planMutex);
				g_pendingStage1 = std::move(stage1);
				g_bsaProbeIndex = 0;
				g_overrideUnmorphedBsa = pcfg.overrideUnmorphedBsa;
				g_bsaProbeStart = std::chrono::steady_clock::now();
				g_planPhase = PlanPhase::ProbingBsa;
			}
			g_planCv.notify_all();

			if (auto* taskIfc = SKSE::GetTaskInterface()) {
				taskIfc->AddTask([]() {
					OnProbeBsaBatchTask();
				});
			}
		}

		LoadGate::PreBuildStatus StepPreBuildForLoadGate(std::chrono::milliseconds budget)
		{
			LoadGate::PreBuildStatus status;
			PlanPhase phase = PlanPhase::Idle;
			{
				std::unique_lock<std::mutex> lock(g_planMutex);
				if (g_planPhase == PlanPhase::Planning && budget.count() > 0) {
					g_planCv.wait_for(lock, budget, []() {
						return g_planPhase != PlanPhase::Planning;
					});
				}
				phase = g_planPhase;
			}

			if (phase == PlanPhase::Ready || phase == PlanPhase::Idle) {
				status.ready = true;
				return status;
			}

			if (phase == PlanPhase::Planning) {
				status.ready = false;
				status.completed = g_planDone.load();
				status.total = g_planTotal.load();
				status.statusText = L"AutoSlide: Scanning armor meshes...";
				return status;
			}

			// ProbingBsa on main thread
			std::size_t done = 0;
			std::size_t total = 0;
			if (StepBsaProbes(budget, done, total)) {
				status.ready = true;
				status.completed = total;
				status.total = total;
				return status;
			}

			status.ready = false;
			status.completed = done;
			status.total = total;
			status.statusText = L"AutoSlide: Checking archive meshes (" +
			                    std::to_wstring(done) + L" / " + std::to_wstring(total) + L")";
			return status;
		}

		// Runs once, on the main thread: normally one frame after kDataLoaded, or right away if a save
		// starts loading before that.
		void OnPostDataLoadedTask()
		{
			if (g_planStarted.exchange(true)) {
				return;
			}
			g_armaIndex = ArmaIndex::Build(Settings::BuildWorldModels());

			{
				std::lock_guard<std::mutex> lock(g_planMutex);
				g_planPhase = PlanPhase::Planning;
			}
			g_planThread = std::thread(RunBackgroundPlan);
		}

		void WaitForBuilds()
		{
			OnPostDataLoadedTask();
			g_scheduler.SetWorkerLimit(Settings::GetThreads(false));
			LoadGate::Wait(g_scheduler, StepPreBuildForLoadGate);
			g_scheduler.SetWorkerLimit(Settings::GetThreads(true));
			g_gatePassed.store(true, std::memory_order_release);
			EnsureOutputMountVerifiedOnMainThread();
		}
	}

	void StartEarlyPass()
	{
		g_early.thread = std::thread(RunEarlyPass);
	}

	void OnPostPostLoad()
	{
		SkeeBridge::TryAcquire();
	}

	void OnDataLoaded()
	{
		if (!SkeeBridge::IsAvailable()) {
			if (!SkeeBridge::TryAcquire()) {
				logs::warn("RaceMenu SKEE BodyMorph interface not detected; built armors/TRIs will still be written to Data\\");
			}
		}

		if (auto* taskIfc = SKSE::GetTaskInterface()) {
			taskIfc->AddTask([]() {
				OnPostDataLoadedTask();
			});
		} else {
			OnPostDataLoadedTask();
		}
	}

	void OnPreLoadGame()
	{
		WaitForBuilds();
	}

	void OnNewGame()
	{
		WaitForBuilds();
		g_inGame.store(true, std::memory_order_release);
	}

	void OnPostLoadGame()
	{
		g_inGame.store(true, std::memory_order_release);
		EnsureOutputMountVerifiedOnMainThread();
		RefreshLateBuiltActors(true);
	}
}
