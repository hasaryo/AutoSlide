// SPDX-License-Identifier: GPL-3.0-or-later
/*
BodySlide and Outfit Studio
See the included LICENSE file
*/
// Modified 2026-12-09, 2026-12-13, 2026-12-26 for AutoSlide (headless C++23 port, GPL-3.0-or-later).

#include "BuildPipeline.h"

#include "components/DiffData.h"
#include "components/SliderManager.h"
#include "core/Fingerprint.h"
#include "utils/PlatformUtil.h"
#include "utils/ProjectUtil.h"
#include "utils/StringStuff.h"
#include "wxshim.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <regex>
#include <unordered_map>

using namespace nifly;

namespace AutoSlide
{
	bool ChangesShape(const SliderData& slider)
	{
		return !slider.bHidden && !slider.bZap && !slider.bUV && !slider.bClamp && !slider.bToggle;
	}

	namespace
	{
		struct ContinuousRange
		{
			uint16_t index = 0;
			size_t length = 0;
		};

		std::vector<ContinuousRange> FindContinuousRanges(const std::vector<uint16_t>& source)
		{
			std::vector<ContinuousRange> ranges;
			if (source.empty()) {
				return ranges;
			}

			size_t startIndex = 0;
			size_t endIndex = 1;
			int lastValue = static_cast<int>(source[0]);

			for (; endIndex < source.size(); ++endIndex) {
				int value = static_cast<int>(source[endIndex]);
				if (value != lastValue + 1) {
					ranges.emplace_back(ContinuousRange{ source[startIndex], endIndex - startIndex });
					startIndex = endIndex;
				}
				lastValue = value;
			}

			ranges.emplace_back(ContinuousRange{ source[startIndex], endIndex - startIndex });
			return ranges;
		}

		void SetTriData(NifFile& nif, const std::string& triPath)
		{
			auto& hdr = nif.GetHeader();
			std::vector<uint32_t> obsoleteIds;

			for (uint32_t id = 0; id < hdr.GetNumBlocks(); ++id) {
				auto stringExtraData = hdr.GetBlock<NiStringExtraData>(id);
				if (stringExtraData && stringExtraData->name.get() == "BODYTRI") {
					obsoleteIds.push_back(id);
				}
			}

			for (auto it = obsoleteIds.rbegin(); it != obsoleteIds.rend(); ++it) {
				hdr.DeleteBlock(*it);
			}

			NiAVObject* target = nullptr;
			for (auto* shape : nif.GetShapes()) {
				if (shape && shape->GetNumVertices() > 0) {
					target = shape;
					break;
				}
			}

			if (!target) {
				return;
			}

			auto triExtraData = std::make_unique<NiStringExtraData>();
			triExtraData->name.get() = "BODYTRI";
			triExtraData->stringData.get() = triPath;
			nif.AssignExtraData(target, std::move(triExtraData));
		}

		void SetLockedNormalsData(NifFile& nif, SliderSet& sliderSet)
		{
			auto& hdr = nif.GetHeader();

			for (auto it = sliderSet.ShapesBegin(); it != sliderSet.ShapesEnd(); ++it) {
				if (!it->second.lockNormals) {
					continue;
				}

				auto shape = nif.FindBlockByName<NiShape>(it->first);
				if (!shape) {
					continue;
				}

				uint32_t numVerts = shape->GetNumVertices();
				if (numVerts == 0) {
					continue;
				}

				NiIntegersExtraData* lockedNormalsData = nullptr;
				for (auto& extraDataRef : shape->extraDataRefs) {
					auto integersExtraData = hdr.GetBlock<NiIntegersExtraData>(extraDataRef);
					if (integersExtraData && integersExtraData->name == "LOCKEDNORM") {
						lockedNormalsData = integersExtraData;
						break;
					}
				}

				if (!lockedNormalsData) {
					auto newExtraData = std::make_unique<NiIntegersExtraData>();
					newExtraData->name.get() = "LOCKEDNORM";
					lockedNormalsData = newExtraData.get();
					nif.AssignExtraData(shape, std::move(newExtraData));
				}

				lockedNormalsData->integersData.resize(numVerts);
				for (uint32_t i = 0; i < numVerts; ++i) {
					lockedNormalsData->integersData[i] = static_cast<int>(i);
				}
			}
		}

		void FinishBuiltShapes(
			NifFile& nifBig,
			NifFile* nifSmall,
			SliderSet& set,
			const std::unordered_map<std::string, std::vector<uint16_t>>& zapIndices,
			bool forceNormals)
		{
			const bool keepZappedShapes = set.KeepZappedShapes();
			const std::vector<uint16_t> noZaps;
			std::vector<Vector3> verts;

			auto finishShape = [&](NifFile& nif, NiShape* shape, const SliderSetShape& shapeData, const std::vector<uint16_t>& zaps) {
				if (!shape) {
					return false;
				}

				if (!nif.GetVertsForShape(shape, verts)) {
					return false;
				}

				if (!shapeData.lockNormals) {
					nif.CalcNormalsForShape(shape, forceNormals, shapeData.smoothSeamNormals);
				}

				nif.CalcTangentsForShape(shape);

				if (keepZappedShapes && zaps.size() == verts.size()) {
					shape->flags |= 1;
				} else {
					if (nif.DeleteVertsForShape(shape, zaps)) {
						nif.DeleteShape(shape);
					}
				}
				return true;
			};

			for (auto it = set.ShapesBegin(); it != set.ShapesEnd(); ++it) {
				auto zapIt = zapIndices.find(it->first);
				const auto& shapeZaps = zapIt != zapIndices.end() ? zapIt->second : noZaps;

				if (!finishShape(nifBig, nifBig.FindBlockByName<NiShape>(it->first), it->second, shapeZaps)) {
					continue;
				}

				if (nifSmall) {
					finishShape(*nifSmall, nifSmall->FindBlockByName<NiShape>(it->first), it->second, shapeZaps);
				}
			}
		}

		bool BuildMorphTriInMemory(
			SliderSet& sliderSet,
			NifFile& nifBig,
			DiffDataSets& currentDiffs,
			const std::unordered_map<std::string, std::vector<uint16_t>>& zapIndices,
			TriFile& outTri)
		{
			bool anyAdded = false;

			for (auto targetShape = sliderSet.ShapesBegin(); targetShape != sliderSet.ShapesEnd(); ++targetShape) {
				auto shape = nifBig.FindBlockByName<NiShape>(targetShape->first);
				if (!shape) {
					continue;
				}

				auto zapIt = zapIndices.find(targetShape->first);
				const std::vector<uint16_t> emptyZaps;
				const std::vector<uint16_t>& shapeZapIndices = zapIt != zapIndices.end() ? zapIt->second : emptyZaps;

				int shapeVertCount = shape->GetNumVertices();
				shapeVertCount += static_cast<int>(shapeZapIndices.size());

				if (shapeVertCount <= 0) {
					continue;
				}

				if (!shapeZapIndices.empty() && shapeZapIndices.back() >= shapeVertCount) {
					continue;
				}

				auto zapRanges = FindContinuousRanges(shapeZapIndices);

				for (size_t s = 0; s < sliderSet.size(); ++s) {
					std::string dn = sliderSet[s].TargetDataName(targetShape->second.targetShape);
					std::string target = targetShape->second.targetShape;
					if (dn.empty()) {
						continue;
					}

					if (!sliderSet[s].bClamp && !sliderSet[s].bZap) {
						MorphDataPtr morph = std::make_shared<MorphData>();
						morph->name = sliderSet[s].name;

						if (sliderSet[s].bUV) {
							morph->type = MORPHTYPE_UV;

							std::vector<Vector2> uvs(static_cast<size_t>(shapeVertCount));
							currentDiffs.ApplyUVDiff(dn, target, 1.0f, &uvs);

							for (auto range = zapRanges.rbegin(); range != zapRanges.rend(); ++range) {
								const auto start = uvs.cbegin() + range->index;
								uvs.erase(start, start + range->length);
							}

							uint16_t i = 0;
							for (auto& uv : uvs) {
								Vector3 v(uv.u, uv.v, 0.0f);
								if (!v.IsZero(true)) {
									morph->offsets.emplace(i, v);
								}
								++i;
							}
						} else {
							morph->type = MORPHTYPE_POSITION;

							std::vector<Vector3> verts(static_cast<size_t>(shapeVertCount));
							currentDiffs.ApplyDiff(dn, target, 1.0f, &verts);

							for (auto range = zapRanges.rbegin(); range != zapRanges.rend(); ++range) {
								const auto start = verts.cbegin() + range->index;
								verts.erase(start, start + range->length);
							}

							uint16_t i = 0;
							for (auto& v : verts) {
								if (!v.IsZero(true)) {
									morph->offsets.emplace(i, v);
								}
								++i;
							}
						}

						if (!morph->offsets.empty()) {
							outTri.AddMorph(targetShape->first, morph);
							anyAdded = true;
						}
					}
				}
			}

			return anyAdded || outTri.GetShapeCount(MORPHTYPE_POSITION) == 0;
		}
	}

	std::string BuildPipeline::GetBodyTriPathTrimmed(const std::string& outputFilePath)
	{
		std::string triPathTrimmed = outputFilePath + ".tri";
		triPathTrimmed = std::regex_replace(triPathTrimmed, std::regex("/+|\\\\+"), "\\");
		triPathTrimmed = std::regex_replace(triPathTrimmed, std::regex(".*meshes\\\\", std::regex_constants::icase), "");
		return triPathTrimmed;
	}

	void BuildPipeline::StampAutoSlideMarker(nifly::NifFile& nif, const std::string& fingerprint, bool presetBaked)
	{
		auto* root = nif.GetRootNode();
		if (!root) {
			return;
		}

		auto& hdr = nif.GetHeader();
		std::vector<uint32_t> obsoleteIds;
		for (uint32_t id = 0; id < hdr.GetNumBlocks(); ++id) {
			auto* strData = hdr.GetBlock<NiStringExtraData>(id);
			if (strData && strData->name.get() == "AutoSlide") {
				obsoleteIds.push_back(id);
			}
		}
		for (auto it = obsoleteIds.rbegin(); it != obsoleteIds.rend(); ++it) {
			hdr.DeleteBlock(*it);
		}

		auto extra = std::make_unique<NiStringExtraData>();
		extra->name.get() = "AutoSlide";
		extra->stringData.get() = Fingerprint::FormatMarker(fingerprint, presetBaked);
		nif.AssignExtraData(root, std::move(extra));
	}

	BuildInMemoryResult BuildPipeline::BuildInMemory(const BuildRequest& req)
	{
		BuildInMemoryResult result;

		ProjectUtil::SetProjectPath(req.projectPath);

		SliderSetFile sliderDoc;
		sliderDoc.Open(req.sourceOspFile);
		if (sliderDoc.fail()) {
			result.status = BuildInMemoryResult::Status::FailedOpenOsp;
			result.errorMessage = "Unable to open slider set file: " + req.sourceOspFile;
			return result;
		}

		SliderSet currentSet;
		if (sliderDoc.GetSet(req.setName, currentSet, true, "", true) != 0) {
			result.status = BuildInMemoryResult::Status::FailedOpenOsp;
			result.errorMessage = "Unable to get slider set '" + req.setName + "' from file: " + req.sourceOspFile;
			return result;
		}

		currentSet.SetBaseDataPath(req.projectPath + PathSepStr + "ShapeData");
		result.genWeights = currentSet.GenWeights();
		result.outputStem = currentSet.GetOutputFilePath();

		for (const auto& w : currentSet.GetResolveStatus().warnings) {
			result.warnings.push_back(w);
		}

		{
			std::fstream inFile;
			PlatformUtil::OpenFileStream(inFile, currentSet.GetInputFileName(), std::ios::in | std::ios::binary);
			if (result.nifBig.Load(inFile) != 0 || !result.nifBig.IsValid()) {
				result.status = BuildInMemoryResult::Status::FailedLoadNif;
				result.errorMessage = "Unable to load input nif: " + currentSet.GetInputFileName();
				return result;
			}
		}

		const auto& ver = result.nifBig.GetHeader().GetVersion();
		if (!ver.IsSSE()) {
			result.status = BuildInMemoryResult::Status::UnsupportedNifVersion;
			result.errorMessage = "Unsupported NIF stream version " + std::to_string(ver.Stream()) +
			                      " (expected Skyrim SE stream 100) for input: " + currentSet.GetInputFileName();
			return result;
		}

		if (result.genWeights) {
			result.nifSmall.CopyFrom(result.nifBig);
		}

		DiffDataSets currentDiffs;
		currentSet.LoadSetDiffData(currentDiffs);

		for (const auto& def : req.sliderDefaults) {
			for (size_t s = 0; s < currentSet.size(); ++s) {
				auto& slider = currentSet[s];
				if (slider.name == def.name && ChangesShape(slider)) {
					slider.defSmallValue = def.small;
					slider.defBigValue = def.big;
				}
			}
		}

		auto getPresetBig = [&](const std::string& sliderName, float defVal) -> float {
			float val = defVal;
			if (req.presets && !req.presetName.empty()) {
				const_cast<PresetCollection*>(req.presets)->GetBigPreset(req.presetName, sliderName, val);
			}
			return val;
		};
		auto getPresetSmall = [&](const std::string& sliderName, float defVal) -> float {
			float val = defVal;
			if (req.presets && !req.presetName.empty()) {
				const_cast<PresetCollection*>(req.presets)->GetSmallPreset(req.presetName, sliderName, val);
			}
			return val;
		};
		auto hasZapChoice = [&](const std::string& sliderName, bool& outChoice) -> bool {
			if (!req.buildSelection) {
				return false;
			}
			auto* bs = const_cast<BuildSelection*>(req.buildSelection);
			if (bs->HasZapChoice(currentSet.GetName(), sliderName)) {
				outChoice = bs->GetZapChoice(currentSet.GetName(), sliderName);
				return true;
			}
			return false;
		};

		// Pass 1: collect clamps and apply zapToggles
		std::vector<size_t> clamps;
		for (size_t s = 0; s < currentSet.size(); ++s) {
			const std::string& name = currentSet[s].name;

			if (currentSet[s].bClamp) {
				clamps.push_back(s);
				continue;
			}

			if (currentSet[s].bZap && !currentSet[s].bUV) {
				float vbig = getPresetBig(name, currentSet[s].defBigValue / 100.0f);
				if (!currentSet[s].bHidden) {
					bool zapChoice = false;
					if (hasZapChoice(name, zapChoice)) {
						vbig = zapChoice ? 1.0f : 0.0f;
					}
				}

				if (vbig != currentSet[s].defBigValue / 100.0f) {
					for (auto& zapToggle : currentSet[s].zapToggles) {
						auto& slider = currentSet[zapToggle];
						slider.defBigValue = 100.0f - slider.defBigValue;
						slider.defSmallValue = 100.0f - slider.defSmallValue;
					}
				}
			}
		}

		// Pass 2: build slider vectors and apply toggle overrides
		std::vector<Slider> batchSlidersBig;
		std::vector<Slider> batchSlidersSmall;
		batchSlidersBig.reserve(currentSet.size());
		batchSlidersSmall.reserve(currentSet.size());

		for (size_t s = 0; s < currentSet.size(); ++s) {
			const std::string& name = currentSet[s].name;
			Slider sliderValue = Slider::FromData(currentSet[s]);
			sliderValue.linkedDataSets.clear();

			sliderValue.value = getPresetBig(name, currentSet[s].defBigValue / 100.0f);
			batchSlidersBig.push_back(sliderValue);

			sliderValue.value = 0.0f;
			if (result.genWeights) {
				sliderValue.value = getPresetSmall(name, currentSet[s].defSmallValue / 100.0f);
			}
			batchSlidersSmall.push_back(std::move(sliderValue));
		}

		std::vector<int> forcedBig;
		std::vector<float> valuesBig = ToggledSliderValues(batchSlidersBig, &forcedBig);
		std::vector<float> valuesSmall = ToggledSliderValues(batchSlidersSmall);

		// Pass 3: shape vertices and UVs
		std::vector<Vector3> vertsLow;
		std::vector<Vector3> vertsHigh;
		std::vector<Vector2> uvsLow;
		std::vector<Vector2> uvsHigh;
		std::vector<uint16_t> zapIdx;
		std::unordered_map<std::string, std::vector<uint16_t>> zapIdxAll;

		for (auto it = currentSet.ShapesBegin(); it != currentSet.ShapesEnd(); ++it) {
			auto shape = result.nifBig.FindBlockByName<NiShape>(it->first);
			if (!result.nifBig.GetVertsForShape(shape, vertsHigh)) {
				continue;
			}
			result.nifBig.GetUvsForShape(shape, uvsHigh);

			NiShape* shapeSmall = nullptr;
			if (result.genWeights) {
				shapeSmall = result.nifSmall.FindBlockByName<NiShape>(it->first);
				if (!result.nifSmall.GetVertsForShape(shapeSmall, vertsLow)) {
					continue;
				}
				result.nifSmall.GetUvsForShape(shapeSmall, uvsLow);
			}

			zapIdxAll.emplace(it->first, std::vector<uint16_t>());

			for (size_t s = 0; s < currentSet.size(); ++s) {
				const std::string& name = currentSet[s].name;
				const std::string& target = it->second.targetShape;
				std::string dn = currentSet[s].TargetDataName(target);
				if (dn.empty()) {
					continue;
				}

				float vbig = valuesBig[s];
				float vsmall = result.genWeights ? valuesSmall[s] : 0.0f;

				// Apply invert BEFORE zap test (matches BodySlideAppBuild.cpp)
				if (currentSet[s].bInvert) {
					vbig = 1.0f - vbig;
					if (result.genWeights) {
						vsmall = 1.0f - vsmall;
					}
				}

				if (currentSet[s].bZap && !currentSet[s].bUV) {
					if (!currentSet[s].bHidden && forcedBig[s] < 0) {
						bool zapChoice = false;
						if (hasZapChoice(name, zapChoice)) {
							vbig = zapChoice ? 1.0f : 0.0f;
						}
					}

					if (vbig > 0.0f) {
						currentDiffs.GetDiffIndices(dn, target, zapIdx);
						zapIdxAll[it->first] = zapIdx;
					}
					continue;
				}

				if (currentSet[s].bUV) {
					currentDiffs.ApplyUVDiff(dn, target, vbig, &uvsHigh);
				} else {
					currentDiffs.ApplyDiff(dn, target, vbig, &vertsHigh);
				}

				if (result.genWeights) {
					if (currentSet[s].bUV) {
						currentDiffs.ApplyUVDiff(dn, target, vsmall, &uvsLow);
					} else {
						currentDiffs.ApplyDiff(dn, target, vsmall, &vertsLow);
					}
				}
			}

			for (size_t c : clamps) {
				std::string dn = currentSet[c].TargetDataName(it->second.targetShape);
				const std::string& target = it->second.targetShape;
				if (currentSet[c].defBigValue > 0.0f) {
					currentDiffs.ApplyClamp(dn, target, &vertsHigh);
				}
				if (result.genWeights && currentSet[c].defSmallValue > 0.0f) {
					currentDiffs.ApplyClamp(dn, target, &vertsLow);
				}
			}

			result.nifBig.SetVertsForShape(shape, vertsHigh);
			result.nifBig.SetUvsForShape(shape, uvsHigh);

			if (result.genWeights && shapeSmall) {
				result.nifSmall.SetVertsForShape(shapeSmall, vertsLow);
				result.nifSmall.SetUvsForShape(shapeSmall, uvsLow);
			}

			zapIdx.clear();
		}

		NifFile* builtSmall = result.genWeights ? &result.nifSmall : nullptr;
		FinishBuiltShapes(result.nifBig, builtSmall, currentSet, zapIdxAll, req.forceNormals);

		// Verify matching _0 / _1 vertex counts per shape
		if (builtSmall) {
			const auto shapesBig = result.nifBig.GetShapes();
			const auto shapesSmall = builtSmall->GetShapes();
			if (shapesBig.size() != shapesSmall.size()) {
				result.status = BuildInMemoryResult::Status::VertexCountMismatch;
				result.errorMessage = "Shape count mismatch between _1 and _0 NIFs for set '" + req.setName + "'";
				return result;
			}
			for (auto* sBig : shapesBig) {
				auto* sSmall = builtSmall->FindBlockByName<NiShape>(sBig->name.get());
				if (!sSmall || sBig->GetNumVertices() != sSmall->GetNumVertices()) {
					result.status = BuildInMemoryResult::Status::VertexCountMismatch;
					result.errorMessage = "Vertex count mismatch on shape '" + sBig->name.get() + "' for set '" + req.setName + "'";
					return result;
				}
			}
		}

		// Morphs
		bool triKeep = currentSet.PreventMorphFile();
		if (req.buildTriMorphs && !triKeep && req.skipExistingNonBodyTri && !req.outputDataDir.empty()) {
			std::string existingTriPath = req.outputDataDir;
			if (!existingTriPath.empty() && existingTriPath.back() != '\\' && existingTriPath.back() != '/') {
				existingTriPath.push_back('\\');
			}
			existingTriPath += currentSet.GetOutputFilePath() + ".tri";
			if (PlatformUtil::FileExists(existingTriPath) && !IsBodyTriFile(existingTriPath)) {
				triKeep = true;
				result.warnings.push_back("Preserved existing non-body TRI file: " + existingTriPath);
			}
		}

		if (req.buildTriMorphs && !triKeep) {
			BuildMorphTriInMemory(currentSet, result.nifBig, currentDiffs, zapIdxAll, result.tri);
			result.hasTri = true;

			const std::string triPathTrimmed = GetBodyTriPathTrimmed(currentSet.GetOutputFilePath());
			SetTriData(result.nifBig, triPathTrimmed);
			if (builtSmall) {
				SetTriData(*builtSmall, triPathTrimmed);
			}

			for (auto it = currentSet.ShapesBegin(); it != currentSet.ShapesEnd(); ++it) {
				result.nifBig.SetShapeDynamic(it->first);
				if (builtSmall) {
					builtSmall->SetShapeDynamic(it->first);
				}
			}

			SetLockedNormalsData(result.nifBig, currentSet);
			if (builtSmall) {
				SetLockedNormalsData(*builtSmall, currentSet);
			}
		}

		if (req.stampAutoSlideMarker && !req.fingerprint.empty()) {
			StampAutoSlideMarker(result.nifBig, req.fingerprint);
			if (builtSmall) {
				StampAutoSlideMarker(*builtSmall, req.fingerprint);
			}
		}

		return result;
	}
}
