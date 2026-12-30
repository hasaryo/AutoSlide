// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/Planner.h"
#include "core/Fingerprint.h"
#include "core/PathUtil.h"
#include "core/Writer.h"

#include <algorithm>

namespace AutoSlide
{
	namespace
	{
		bool MatchesAnyGlob(const std::vector<std::string>& globs, const std::string& stem)
		{
			for (const auto& g : globs) {
				if (g.empty()) {
					continue;
				}
				std::string normG = PathUtil::NormalizeDataRelPath(g);
				if (PathUtil::GlobMatchInsens(normG, stem) ||
					PathUtil::GlobMatchInsens(normG, stem + "_0.nif") ||
					PathUtil::GlobMatchInsens(normG, stem + "_1.nif") ||
					PathUtil::GlobMatchInsens(normG, stem + ".nif")) {
					return true;
				}
			}
			return false;
		}

		// Raise this when a change makes AutoSlide able to build something it could not build before.
		constexpr int kAttemptVersion = 1;

		std::string AttemptId(const std::string& fingerprint, const std::string& sources)
		{
			return Fingerprint::Sha256Hex16("attempt-v" + std::to_string(kAttemptVersion) + '|' + fingerprint + '|' + sources);
		}

		bool SkipIfFailedBefore(const Manifest& manifest, const PlannedUnit& unit, const std::string& setName, PlanResult& result)
		{
			const auto* failure = manifest.FindFailure(unit.outputStem);
			if (!failure || failure->attempt != unit.attempt) {
				return false;
			}
			result.skipped.push_back(SkippedUnit{ unit.outputStem, setName, SkipReason::FailedBefore, failure->reason });
			return true;
		}

		// expectedRelNifs leaves the .tri out on purpose: some sets have no sliders and never get one.
		bool IsManifestFastUpToDate(
			const Manifest& manifest,
			const std::string& stem,
			const std::string& expectedFp,
			const std::filesystem::path& outDir,
			const std::filesystem::path& dataDir,
			const std::vector<std::string>& expectedRelNifs)
		{
			const auto m = manifest.Find(stem);
			if (!m || m->fingerprint != expectedFp || m->fileStamps.empty()) {
				return false;
			}

			for (const auto& rel : expectedRelNifs) {
				const std::string norm = PathUtil::NormalizeDataRelPath(rel);
				bool found = false;
				for (const auto& st : m->fileStamps) {
					if (st.relPath == norm) {
						found = true;
						break;
					}
				}
				if (!found) {
					return false;
				}
			}

			const auto& baseDir = m->keptInstalled ? dataDir : outDir;
			std::error_code ec;
			for (const auto& st : m->fileStamps) {
				const auto p = baseDir / PathUtil::Utf8Path(st.relPath);
				if (!std::filesystem::is_regular_file(p, ec)) {
					return false;
				}
				const auto sz = std::filesystem::file_size(p, ec);
				if (ec || static_cast<std::uint64_t>(sz) != st.fileSize) {
					return false;
				}
				const auto wt = std::filesystem::last_write_time(p, ec);
				if (ec || static_cast<std::int64_t>(wt.time_since_epoch().count()) != st.mtimeTicks) {
					return false;
				}
			}

			return true;
		}

		// Puts finished outputs back on record when the manifest does not know them (or knows them by
		// different timestamps), so that they are neither rebuilt nor inspected again on every launch.
		void RecoverFinishedUnit(
			PlanResult& result,
			const std::string& stem,
			const std::string& setName,
			const std::string& fp,
			const std::string& presetName,
			const std::filesystem::path& outDir,
			const std::vector<std::string>& relFiles)
		{
			ManifestEntry entry;
			entry.setName = setName;
			entry.fingerprint = fp;
			entry.preset = presetName;
			entry.outputs = relFiles;
			for (const auto& rel : relFiles) {
				entry.fileStamps.push_back(Writer::StampFile(outDir, rel));
			}
			result.recovered.push_back(RecoveredUnit{ stem, std::move(entry) });
			result.skipped.push_back(SkippedUnit{
				stem,
				setName,
				SkipReason::UpToDate,
				"Finished files found on disk" });
		}
	}

	Stage1PlanResult Planner::PlanStage1(
		const Catalog& catalog,
		const BsaIndex& bsaIndex,
		const Manifest& manifest,
		const PlannerConfig& config,
		const std::unordered_set<std::string>& referencedStems,
		const std::unordered_map<std::string, ArmaStemMeta>* stemMeta)
	{
		Stage1PlanResult stage1;
		PlanResult& result = stage1.partial;

		const std::filesystem::path& outDir = config.outputDir.empty() ? config.dataDir : config.outputDir;
		const bool splitOutput = !config.outputDir.empty() &&
			!PathUtil::EqualsInsens(PathUtil::PathToUtf8(outDir), PathUtil::PathToUtf8(config.dataDir));

		if (config.progressTotal) {
			config.progressTotal->store(catalog.WinnersByStem().size() + (stemMeta ? stemMeta->size() : 0));
		}
		const auto countProgress = [&config]() {
			if (config.progressDone) {
				config.progressDone->fetch_add(1);
			}
		};

		const auto presetFor = [&](const std::string& stem) -> const std::string& {
			if (stemMeta) {
				if (const auto it = stemMeta->find(stem); it != stemMeta->end() && it->second.isMale && !it->second.isFemale) {
					return config.malePresetName;
				}
			}
			return config.presetName;
		};

		for (const auto& [stem, entry] : catalog.WinnersByStem()) {
			countProgress();
			if (!entry) {
				continue;
			}
			const std::string& presetName = presetFor(stem);

			if (!Catalog::IsSkinStem(stem) && MatchesAnyGlob(config.neverBuildGlobs, stem)) {
				result.skipped.push_back(SkippedUnit{ stem, entry->name, SkipReason::Excluded, "sNeverBuild" });
				continue;
			}

			const bool isReferenced = referencedStems.contains(stem);
			const bool isAlwaysBuild = MatchesAnyGlob(config.alwaysBuildGlobs, stem);

			if (!isReferenced && !isAlwaysBuild && !config.buildUnreferenced) {
				result.skipped.push_back(SkippedUnit{
					stem,
					entry->name,
					SkipReason::Unreferenced,
					"Not referenced by any loaded ARMA/ARMO or sAlwaysBuild" });
				continue;
			}

			const bool isSkin = Catalog::IsSkinStem(stem);
			if (isSkin && !config.buildBody && !isAlwaysBuild) {
				result.skipped.push_back(SkippedUnit{
					stem,
					entry->name,
					SkipReason::BodyDisabled,
					"bBuildBody=false" });
				if (Catalog::IsBodyStem(stem)) {
					const auto installed = config.dataDir / PathUtil::Utf8Path(stem + (entry->genWeights ? "_0.nif" : ".nif"));
					std::error_code ec;
					if (std::filesystem::is_regular_file(installed, ec)) {
						result.foreignBodyChecks.push_back(ForeignBodyCheck{ stem, entry->name, presetName, installed });
					}
				}
				continue;
			}

			int priority = kPriorityUnreferenced;
			if (isReferenced) {
				bool isHair = false;
				if (stemMeta) {
					if (const auto it = stemMeta->find(stem); it != stemMeta->end()) {
						isHair = IsHairOnlySlotMask(it->second.slotMask);
					}
				}
				priority = isSkin ? kPrioritySkin : (isHair ? kPriorityHair : kPriorityArmor);
			}
			if (isAlwaysBuild) {
				priority = (std::min)(priority, static_cast<int>(kPriorityAlwaysBuild));
			}

			const auto sliderDefaults = config.maleBody
				? Catalog::DefaultsToMatchBody(*entry, *config.maleBody, config.femaleBody)
				: std::vector<SliderDefault>{};
			const std::string fp = Fingerprint::ComputeUnitFingerprint(
				*entry,
				config.projectPath,
				presetName,
				&catalog.Presets(),
				&catalog.GetBuildSelection(),
				config.buildTriMorphs,
				sliderDefaults);

			// Check loose files in outputDir (and dataDir when splitOutput)
			std::vector<std::filesystem::path> expectedOutNifs;
			std::vector<std::filesystem::path> expectedDataNifs;
			std::vector<std::string> expectedRelNifs;
			if (entry->genWeights) {
				expectedRelNifs.push_back(stem + "_0.nif");
				expectedRelNifs.push_back(stem + "_1.nif");
			} else {
				expectedRelNifs.push_back(stem + ".nif");
			}
			for (const auto& rel : expectedRelNifs) {
				expectedOutNifs.push_back(outDir / PathUtil::Utf8Path(rel));
				if (splitOutput) {
					expectedDataNifs.push_back(config.dataDir / PathUtil::Utf8Path(rel));
				}
			}

			const bool needsTri = config.buildTriMorphs && !entry->preventMorphFile;
			if (IsManifestFastUpToDate(manifest, stem, fp, outDir, config.dataDir, expectedRelNifs)) {
				result.skipped.push_back(SkippedUnit{
					stem,
					entry->name,
					SkipReason::UpToDate,
					"Manifest file stamps match" });
				continue;
			}

			bool anyOutExists = false;
			bool allOutExist = true;
			bool anyOwnedInOut = false;
			bool anyForeignInOut = false;
			bool allOwnedMatchFpInOut = true;
			bool allForeignMorphedInOut = true;
			std::filesystem::path firstOutLoosePath;
			std::error_code ec;

			const bool checkBodyTri = config.looseFilePolicy == LooseFilePolicy::Unmorphed;
			for (const auto& p : expectedOutNifs) {
				const auto own = Writer::ReadLooseNifInfo(p, checkBodyTri);
				if (own.ownership == FileOwnership::Missing) {
					allOutExist = false;
					allOwnedMatchFpInOut = false;
				} else {
					if (!anyOutExists) {
						firstOutLoosePath = p;
					}
					anyOutExists = true;
					if (own.ownership == FileOwnership::Foreign || own.ownership == FileOwnership::Corrupt) {
						anyForeignInOut = true;
						allOwnedMatchFpInOut = false;
						if (checkBodyTri) {
							if (!own.hasBodyTri) {
								allForeignMorphedInOut = false;
							} else {
								const std::string relTri = PathUtil::NormalizeMeshRelPath(own.bodyTriPath);
								const auto triOutDisk = outDir / PathUtil::Utf8Path(relTri);
								const auto triDataDisk = config.dataDir / PathUtil::Utf8Path(relTri);
								if (!std::filesystem::is_regular_file(triOutDisk, ec) &&
									(!splitOutput || !std::filesystem::is_regular_file(triDataDisk, ec)) &&
									!bsaIndex.Contains(relTri)) {
									allForeignMorphedInOut = false;
								}
							}
						}
					} else {
						anyOwnedInOut = true;
						if (own.fingerprint != fp) {
							allOwnedMatchFpInOut = false;
						}
					}
				}
			}

			// Foreign file handling in outDir
			if (anyForeignInOut) {
				const bool shouldProtect = (config.looseFilePolicy == LooseFilePolicy::Protect) ||
				                           (config.looseFilePolicy == LooseFilePolicy::Unmorphed && allForeignMorphedInOut);
				if (shouldProtect) {
					result.skipped.push_back(SkippedUnit{
						stem,
						entry->name,
						SkipReason::ForeignFile,
						config.looseFilePolicy == LooseFilePolicy::Unmorphed
							? "Existing loose file already carries BODYTRI"
							: "Existing loose file lacks AutoSlide marker" });

					if (Catalog::IsBodyStem(stem) && !firstOutLoosePath.empty()) {
						result.foreignBodyChecks.push_back(ForeignBodyCheck{
							stem,
							entry->name,
							presetName,
							firstOutLoosePath });
					}
					continue;
				}
			}

			bool anyLooseInData = false;
			if (splitOutput) {
				bool anyForeignInData = false;
				bool allForeignMorphedInData = true;
				std::filesystem::path firstDataLoosePath;

				if (config.looseFilePolicy == LooseFilePolicy::All) {
					for (const auto& p : expectedDataNifs) {
						if (std::filesystem::is_regular_file(p, ec)) {
							anyLooseInData = true;
							break;
						}
					}
				} else {
					for (const auto& p : expectedDataNifs) {
						const auto own = Writer::ReadLooseNifInfo(p, checkBodyTri);
						if (own.ownership != FileOwnership::Missing) {
							if (!anyLooseInData) {
								firstDataLoosePath = p;
							}
							anyLooseInData = true;
							if (own.ownership == FileOwnership::Foreign || own.ownership == FileOwnership::Corrupt) {
								anyForeignInData = true;
								if (checkBodyTri) {
									if (!own.hasBodyTri) {
										allForeignMorphedInData = false;
									} else {
										const std::string relTri = PathUtil::NormalizeMeshRelPath(own.bodyTriPath);
										const auto triDataDisk = config.dataDir / PathUtil::Utf8Path(relTri);
										const auto triOutDisk = outDir / PathUtil::Utf8Path(relTri);
										if (!std::filesystem::is_regular_file(triDataDisk, ec) &&
											!std::filesystem::is_regular_file(triOutDisk, ec) &&
											!bsaIndex.Contains(relTri)) {
											allForeignMorphedInData = false;
										}
									}
								}
							}
						}
					}

					if (anyForeignInData) {
						const bool shouldProtect = (config.looseFilePolicy == LooseFilePolicy::Protect) ||
						                           (config.looseFilePolicy == LooseFilePolicy::Unmorphed && allForeignMorphedInData);
						if (shouldProtect) {
							result.skipped.push_back(SkippedUnit{
								stem,
								entry->name,
								SkipReason::ForeignFile,
								config.looseFilePolicy == LooseFilePolicy::Unmorphed
									? "Existing loose file already carries BODYTRI"
									: "Existing loose file lacks AutoSlide marker" });

							if (Catalog::IsBodyStem(stem) && !firstDataLoosePath.empty()) {
								result.foreignBodyChecks.push_back(ForeignBodyCheck{
									stem,
									entry->name,
									presetName,
									firstDataLoosePath });
							}
							continue;
						}
					}
				}
			}

			const std::filesystem::path triOutPath = std::filesystem::path((outDir / PathUtil::Utf8Path(stem)).native() + L".tri");
			const bool triExistsInOut = std::filesystem::is_regular_file(triOutPath, ec);
			const bool triExistsInData = splitOutput &&
				std::filesystem::is_regular_file(std::filesystem::path((config.dataDir / PathUtil::Utf8Path(stem)).native() + L".tri"), ec);

			// Up-to-date check for owned units
			if (allOutExist && allOwnedMatchFpInOut && (!needsTri || triExistsInOut)) {
				std::vector<std::string> finished = expectedRelNifs;
				if (needsTri) {
					finished.push_back(stem + ".tri");
				}
				RecoverFinishedUnit(result, stem, entry->name, fp, presetName, outDir, finished);
				continue;
			}

			PlannedUnit unit;
			unit.kind = UnitKind::BodySlideSet;
			unit.priority = priority;
			unit.setEntry = entry;
			unit.outputStem = stem;
			unit.presetName = presetName;
			unit.sliderDefaults = sliderDefaults;
			unit.layout = entry->genWeights ? OutputNifLayout::GenWeights : OutputNifLayout::SingleNoSuffix;
			unit.fingerprint = fp;
			unit.replacesExistingTri = needsTri && (triExistsInOut || triExistsInData || bsaIndex.Contains(stem + ".tri"));
			unit.allowForeignOverwrite = anyForeignInOut;
			if (!anyOwnedInOut && (splitOutput ? anyLooseInData : allOutExist)) {
				unit.installedRelNifs = expectedRelNifs;
			}
			unit.attempt = AttemptId(fp, "");
			if (SkipIfFailedBefore(manifest, unit, entry->name, result)) {
				continue;
			}

			// Defer BSA archive probe when no loose files exist
			if (!anyOutExists && !anyLooseInData && !expectedRelNifs.empty()) {
				bool inBsa = false;
				for (const auto& rel : expectedRelNifs) {
					if (bsaIndex.Contains(rel)) {
						inBsa = true;
						break;
					}
				}

				if (inBsa) {
					stage1.pendingBsaProbes.push_back(PendingBsaProbe{
						std::move(unit),
						expectedRelNifs.front(),
						std::string{},
						needsTri,
						false });
					continue;
				}
				if (unit.priority == kPriorityHair) {
					unit.priority = kPriorityNewHair;
				}
			}

			result.units.push_back(std::move(unit));
		}

		// Auto-Conform planning for referenced armors lacking BodySlide .osp projects
		if (config.autoConform && config.buildTriMorphs && stemMeta) {
			// Files the BodySlide sets write. A conform stem can name one of them: an armor path read as
			// "x_1" lands on the x_1.nif of the GenWeights set "x". Conforming it would overwrite the set's
			// file, and the two would then rebuild each other on every launch.
			std::unordered_set<std::string> setOutputs;
			for (const auto& [setStem, setEntry] : catalog.WinnersByStem()) {
				if (setEntry) {
					for (auto& rel : Writer::NifRelPaths(setStem, setEntry->genWeights ? OutputNifLayout::GenWeights : OutputNifLayout::SingleNoSuffix)) {
						setOutputs.insert(std::move(rel));
					}
				}
			}

			for (const auto& [stem, meta] : *stemMeta) {
				countProgress();
				// Its BodySlide sets were left out on purpose, so it must not be conformed instead.
				if (catalog.IsExcluded(stem) || (!Catalog::IsSkinStem(stem) && MatchesAnyGlob(config.neverBuildGlobs, stem))) {
					result.skipped.push_back(SkippedUnit{ stem, "AutoConform", SkipReason::Excluded, "sNeverBuild" });
					continue;
				}
				if (catalog.WinnersByStem().contains(stem) ||
					Catalog::IsSkinStem(stem) ||
					meta.isWorldModelOnly ||
					!meta.isNpcRace ||
					!IsConformableBipedSlotMask(meta.slotMask)) {
					continue;
				}
				std::string setOutput;
				for (const auto& rel : { stem + "_0.nif", stem + "_1.nif", stem + ".nif" }) {
					if (setOutputs.contains(rel)) {
						setOutput = rel;
						break;
					}
				}
				if (!setOutput.empty()) {
					result.skipped.push_back(SkippedUnit{
						stem,
						"AutoConform",
						SkipReason::SetOutput,
						"'" + setOutput + "' is written by a BodySlide set" });
					continue;
				}

				ReferenceBodyKind refKind = ReferenceBodyKind::FemaleBody;
				std::string refFp;
				const std::vector<std::string>* refSliders = nullptr;
				if (meta.isFemale && !config.femaleRefFp.empty()) {
					refKind = ReferenceBodyKind::FemaleBody;
					refFp = config.femaleRefFp;
					refSliders = config.femaleRefSliders;
				} else if (meta.isMale && !config.maleRefFp.empty()) {
					refKind = ReferenceBodyKind::MaleBody;
					refFp = config.maleRefFp;
					refSliders = config.maleRefSliders;
				} else {
					continue;
				}

				const std::string& presetName = refKind == ReferenceBodyKind::MaleBody ? config.malePresetName : config.presetName;
				const std::string conformFp = Fingerprint::ComputeConformFingerprint(
					stem,
					refFp,
					config.conformOptions.proximityRadius,
					config.conformOptions.maxResults,
					config.conformOptions.smoothIterations,
					config.conformOptions.smoothStrength,
					presetName,
					&catalog.Presets(),
					refSliders);

				const std::filesystem::path dataBasePath = config.dataDir / PathUtil::Utf8Path(stem);
				const std::filesystem::path dataZero(dataBasePath.native() + L"_0.nif");
				const std::filesystem::path dataOne(dataBasePath.native() + L"_1.nif");
				const std::filesystem::path dataSingle(dataBasePath.native() + L".nif");

				const std::filesystem::path outBasePath = outDir / PathUtil::Utf8Path(stem);
				const std::filesystem::path outZero(outBasePath.native() + L"_0.nif");
				const std::filesystem::path outOne(outBasePath.native() + L"_1.nif");
				const std::filesystem::path outSingle(outBasePath.native() + L".nif");

				std::error_code ec;
				const bool hasZero = std::filesystem::is_regular_file(dataZero, ec);
				const bool hasOne = std::filesystem::is_regular_file(dataOne, ec);
				const bool hasSingle = std::filesystem::is_regular_file(dataSingle, ec);

				if (splitOutput && !hasZero && !hasOne && !hasSingle) {
					const bool hasOutZero = std::filesystem::is_regular_file(outZero, ec);
					const bool hasOutOne = std::filesystem::is_regular_file(outOne, ec);
					const bool hasOutSingle = std::filesystem::is_regular_file(outSingle, ec);
					if (hasOutZero || hasOutOne || hasOutSingle) {
						std::vector<std::string> outExpected;
						if (hasOutZero && hasOutOne) {
							outExpected = { stem + "_0.nif", stem + "_1.nif" };
						} else if (hasOutSingle) {
							outExpected = { stem + ".nif" };
						} else if (hasOutZero) {
							outExpected = { stem + "_0.nif" };
						} else {
							outExpected = { stem + "_1.nif" };
						}
						if (IsManifestFastUpToDate(manifest, stem, conformFp, outDir, config.dataDir, outExpected)) {
							result.skipped.push_back(SkippedUnit{
								stem,
								"AutoConform",
								SkipReason::UpToDate,
								"Manifest file stamps match" });
							continue;
						}
						const bool finished = std::ranges::all_of(outExpected, [&](const std::string& rel) {
							const auto own = Writer::ReadAutoSlideMarker(outDir / PathUtil::Utf8Path(rel));
							return own.ownership == FileOwnership::Owned && own.fingerprint == conformFp;
						});
						if (finished && std::filesystem::is_regular_file(outDir / PathUtil::Utf8Path(stem + ".tri"), ec)) {
							outExpected.push_back(stem + ".tri");
							RecoverFinishedUnit(result, stem, "AutoConform", conformFp, presetName, outDir, outExpected);
							continue;
						}
					}
				}

				if (hasZero || hasOne || hasSingle) {
					OutputNifLayout layout = OutputNifLayout::GenWeights;
					std::vector<std::string> relNifs;
					std::vector<std::filesystem::path> outDiskNifs;
					std::vector<std::filesystem::path> dataDiskNifs;
					if (hasZero && hasOne) {
						layout = OutputNifLayout::GenWeights;
						relNifs = { stem + "_0.nif", stem + "_1.nif" };
						outDiskNifs = { outZero, outOne };
						dataDiskNifs = { dataZero, dataOne };
					} else if (hasSingle) {
						layout = OutputNifLayout::SingleNoSuffix;
						relNifs = { stem + ".nif" };
						outDiskNifs = { outSingle };
						dataDiskNifs = { dataSingle };
					} else if (hasZero) {
						layout = OutputNifLayout::SingleZeroOnly;
						relNifs = { stem + "_0.nif" };
						outDiskNifs = { outZero };
						dataDiskNifs = { dataZero };
					} else {
						layout = OutputNifLayout::SingleOneOnly;
						relNifs = { stem + "_1.nif" };
						outDiskNifs = { outOne };
						dataDiskNifs = { dataOne };
					}

					if (IsManifestFastUpToDate(manifest, stem, conformFp, outDir, config.dataDir, relNifs)) {
						result.skipped.push_back(SkippedUnit{
							stem,
							"AutoConform",
							SkipReason::UpToDate,
							"Manifest file stamps match" });
						continue;
					}

					bool allOutExist = true;
					bool anyForeignInOut = false;
					bool allOwnedMatchFpInOut = true;
					bool allForeignMorphedInOut = true;
					for (const auto& p : outDiskNifs) {
						const auto own = Writer::ReadLooseNifInfo(p, /*checkBodyTri=*/true);
						if (own.ownership == FileOwnership::Missing) {
							allOutExist = false;
							allOwnedMatchFpInOut = false;
						} else if (own.ownership == FileOwnership::Foreign || own.ownership == FileOwnership::Corrupt) {
							anyForeignInOut = true;
							allOwnedMatchFpInOut = false;
							if (!own.hasBodyTri) {
								allForeignMorphedInOut = false;
							} else {
								const std::string relTri = PathUtil::NormalizeMeshRelPath(own.bodyTriPath);
								const auto triOutDisk = outDir / PathUtil::Utf8Path(relTri);
								const auto triDataDisk = config.dataDir / PathUtil::Utf8Path(relTri);
								if (!std::filesystem::is_regular_file(triOutDisk, ec) &&
									(!splitOutput || !std::filesystem::is_regular_file(triDataDisk, ec)) &&
									!bsaIndex.Contains(relTri)) {
									allForeignMorphedInOut = false;
								}
							}
						} else if (own.fingerprint != conformFp) {
							allOwnedMatchFpInOut = false;
						}
					}

					const std::filesystem::path triOutPath = std::filesystem::path(outBasePath.native() + L".tri");
					const bool triExistsInOut = std::filesystem::is_regular_file(triOutPath, ec);

					if (allOutExist && !anyForeignInOut && allOwnedMatchFpInOut && triExistsInOut) {
						relNifs.push_back(stem + ".tri");
						RecoverFinishedUnit(result, stem, "AutoConform", conformFp, presetName, outDir, relNifs);
						continue;
					}

					if (anyForeignInOut) {
						if (allForeignMorphedInOut) {
							result.skipped.push_back(SkippedUnit{
								stem,
								"AutoConform",
								SkipReason::ForeignFile,
								"Existing loose armor already has author BODYTRI morphs" });
							continue;
						}
						if (config.looseFilePolicy == LooseFilePolicy::Protect) {
							result.skipped.push_back(SkippedUnit{
								stem,
								"AutoConform",
								SkipReason::ForeignFile,
								"Protected foreign loose file (sLooseFilePolicy=protect)" });
							continue;
						}
					}

					if (splitOutput) {
						bool anyForeignInData = false;
						bool allForeignMorphedInData = true;
						for (const auto& p : dataDiskNifs) {
							const auto own = Writer::ReadLooseNifInfo(p, /*checkBodyTri=*/true);
							if (own.ownership == FileOwnership::Foreign || own.ownership == FileOwnership::Corrupt) {
								anyForeignInData = true;
								if (!own.hasBodyTri) {
									allForeignMorphedInData = false;
								} else {
									const std::string relTri = PathUtil::NormalizeMeshRelPath(own.bodyTriPath);
									const auto triDataDisk = config.dataDir / PathUtil::Utf8Path(relTri);
									const auto triOutDisk = outDir / PathUtil::Utf8Path(relTri);
									if (!std::filesystem::is_regular_file(triDataDisk, ec) &&
										!std::filesystem::is_regular_file(triOutDisk, ec) &&
										!bsaIndex.Contains(relTri)) {
										allForeignMorphedInData = false;
									}
								}
							}
						}

						if (anyForeignInData) {
							if (allForeignMorphedInData) {
								result.skipped.push_back(SkippedUnit{
									stem,
									"AutoConform",
									SkipReason::ForeignFile,
									"Existing loose armor already has author BODYTRI morphs" });
								continue;
							}
							if (config.looseFilePolicy == LooseFilePolicy::Protect) {
								result.skipped.push_back(SkippedUnit{
									stem,
									"AutoConform",
									SkipReason::ForeignFile,
									"Protected foreign loose file (sLooseFilePolicy=protect)" });
								continue;
							}
						}
					}

					const bool triExistsInData = splitOutput &&
						std::filesystem::is_regular_file(std::filesystem::path(dataBasePath.native() + L".tri"), ec);

					PlannedUnit unit;
					unit.kind = UnitKind::AutoConform;
					unit.priority = kPriorityArmor;
					unit.setEntry = nullptr;
					unit.outputStem = stem;
					unit.presetName = presetName;
					unit.refKind = refKind;
					unit.layout = layout;
					unit.fingerprint = conformFp;
					unit.replacesExistingTri = triExistsInOut || triExistsInData || bsaIndex.Contains(stem + ".tri");
					unit.allowForeignOverwrite = anyForeignInOut;
					std::string sources;
					for (const auto& rel : relNifs) {
						const auto stamp = Writer::StampFile(config.dataDir, rel);
						sources += std::to_string(stamp.fileSize) + ':' + std::to_string(stamp.mtimeTicks) + '|';
					}
					unit.attempt = AttemptId(conformFp, sources);
					if (SkipIfFailedBefore(manifest, unit, "AutoConform", result)) {
						continue;
					}
					result.units.push_back(std::move(unit));
				} else if (config.autoConformBsa) {
					const std::string relZero = stem + "_0.nif";
					const std::string relOne = stem + "_1.nif";
					const std::string relSingle = stem + ".nif";
					const bool bsaZero = bsaIndex.Contains(relZero);
					const bool bsaOne = bsaIndex.Contains(relOne);
					const bool bsaSingle = bsaIndex.Contains(relSingle);
					if (!bsaZero && !bsaOne && !bsaSingle) {
						continue;
					}

					OutputNifLayout layout = OutputNifLayout::GenWeights;
					std::string probePrimary;
					std::string probeSecondary;
					if (bsaZero && bsaOne) {
						layout = OutputNifLayout::GenWeights;
						probePrimary = relOne;
						probeSecondary = relZero;
					} else if (bsaSingle) {
						layout = OutputNifLayout::SingleNoSuffix;
						probePrimary = relSingle;
					} else if (bsaZero) {
						layout = OutputNifLayout::SingleZeroOnly;
						probePrimary = relZero;
					} else {
						layout = OutputNifLayout::SingleOneOnly;
						probePrimary = relOne;
					}

					PlannedUnit unit;
					unit.kind = UnitKind::AutoConform;
					unit.priority = kPriorityArmor;
					unit.setEntry = nullptr;
					unit.outputStem = stem;
					unit.presetName = presetName;
					unit.refKind = refKind;
					unit.layout = layout;
					unit.fingerprint = conformFp;
					unit.replacesExistingTri = bsaIndex.Contains(stem + ".tri");
					unit.allowForeignOverwrite = false;
					unit.attempt = AttemptId(conformFp, "bsa " + std::to_string(bsaIndex.ArchiveStamp(probePrimary)) + '|' +
						std::to_string(bsaIndex.ArchiveStamp(probeSecondary)));
					if (SkipIfFailedBefore(manifest, unit, "AutoConform", result)) {
						continue;
					}

					stage1.pendingBsaProbes.push_back(PendingBsaProbe{
						std::move(unit),
						probePrimary,
						probeSecondary,
						true,
						true });
				}
			}
		}

		return stage1;
	}

	void Planner::ResolveBsaProbe(
		const PendingBsaProbe& item,
		const ProbeResult& probe,
		bool overrideUnmorphedBsa,
		PlanResult& outPlan)
	{
		if (probe.existsInVfs) {
			const bool alreadyMorphed = probe.hasBodyTri && (!item.needsTri || probe.hasTriFile);
			if (alreadyMorphed || !overrideUnmorphedBsa) {
				outPlan.skipped.push_back(SkippedUnit{
					item.candidate.setEntry->outputStem,
					item.candidate.setEntry->name,
					SkipReason::ArchiveAlreadyMorphed,
					alreadyMorphed ? "BSA NIF already carries BODYTRI" : "bOverrideUnmorphedBsa=false" });
				return;
			}
		}

		outPlan.units.push_back(item.candidate);
	}

	void Planner::ResolveConformBsaProbe(
		const PendingBsaProbe& item,
		const ProbeResult& probePrimary,
		std::string&& bytesPrimary,
		std::string&& bytesSecondary,
		PlanResult& outPlan)
	{
		if (!probePrimary.existsInVfs || (probePrimary.hasBodyTri && probePrimary.hasTriFile) || bytesPrimary.empty()) {
			outPlan.skipped.push_back(SkippedUnit{
				item.candidate.outputStem,
				"AutoConform",
				SkipReason::ArchiveAlreadyMorphed,
				probePrimary.hasBodyTri ? "BSA armor already carries BODYTRI" : "BSA armor not eligible for auto-conform" });
			return;
		}

		PlannedUnit unit = item.candidate;
		unit.memNifBig = std::move(bytesPrimary);
		unit.memNifSmall = std::move(bytesSecondary);
		outPlan.units.push_back(std::move(unit));
	}

	void Planner::FinalizePlanOrder(PlanResult& plan)
	{
		std::stable_sort(plan.units.begin(), plan.units.end(), [](const PlannedUnit& a, const PlannedUnit& b) {
			if (a.priority != b.priority) {
				return a.priority < b.priority;
			}
			return a.outputStem < b.outputStem;
		});
	}

	PlanResult Planner::Plan(
		const Catalog& catalog,
		const BsaIndex& bsaIndex,
		const Manifest& manifest,
		const PlannerConfig& config,
		const std::unordered_set<std::string>& referencedStems,
		const ProbeFn& probeFn,
		const std::unordered_map<std::string, ArmaStemMeta>* stemMeta)
	{
		auto stage1 = PlanStage1(catalog, bsaIndex, manifest, config, referencedStems, stemMeta);
		for (const auto& pending : stage1.pendingBsaProbes) {
			if (pending.isConform) {
				continue;
			}
			if (probeFn) {
				ResolveBsaProbe(pending, probeFn(pending.probeRelNif), config.overrideUnmorphedBsa, stage1.partial);
			} else {
				stage1.partial.units.push_back(pending.candidate);
			}
		}
		FinalizePlanOrder(stage1.partial);
		return std::move(stage1.partial);
	}
}
